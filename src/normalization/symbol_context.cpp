#include "symbol_context.h"

#include "context_features.h"
#include "sparse_terms.h"
#include "symbol_model.inc"

#include <algorithm>
#include <limits>

namespace spx_g2p {

namespace {
#include "symbol_ids.inc"
#include "absolute_bars.inc"
#include "rank_hash.inc"
#include "attached_sign.inc"
#include "spelled_pairs.inc"
#include "dash_commands.inc"
#include "web_context.inc"
#include "dash_names.inc"
#include "match_scores.inc"
#include "mixed_hyphen.inc"
#include "postfix_ids.inc"
#include "calendar_marks.inc"
#include "month_field.inc"
#include "calendar_headings.inc"
#include "prose_slash.inc"
#include "slash_roles.inc"
#include "fraction_context.inc"

template<size_t N>
std::array<int32_t, N> encode(std::u32string_view text, size_t first, size_t last,
                              const int8_t (&weights)[symbol_model::kBuckets][N]) {
    using namespace symbol_model;
    auto left = first, right = last;
    while (left && first - left < kWindow && !context_boundary(text[left - 1])) --left;
    while (right < text.size() && right - last < kWindow && !context_boundary(text[right])) ++right;
    if (left == first && right == last) return {};

    // Match train_symbol_context.feature_ids. Collapse digit runs so changing
    // the operands doesn't change the learned meaning of the operator.
    std::array<int32_t, N> hidden{};
    const auto side = [&](std::u32string_view source, unsigned index) -> unsigned {
        std::array<char32_t, kWindow> compact{};
        size_t size = 0;
        for (auto c : source) {
            if (c >= U'0' && c <= U'9') {
                if (size && compact[size - 1] == U'0') continue;
                c = U'0';
            }
            compact[size++] = c;
        }
        std::u32string_view context(compact.data(), size);
        while (!context.empty() && (index == 1 ? context.back() : context.front()) == U' ') {
            if (index == 1) context.remove_suffix(1);
            else context.remove_prefix(1);
        }
        if (context.empty()) return 0;
        accumulate_context(hidden, weights, context, index);
        return (index == 1 ? context.back() : context.front()) == U'0' ? 1 : 2;
    };
    const auto lhs = side(text.substr(left, first - left), 1);
    const auto rhs = side(text.substr(last, right - last), 2);
    std::array<int32_t, N> focus{};
    accumulate_context(focus, weights, text.substr(first, last - first), 3);
    for (unsigned i = 0; i < N; ++i)
        hidden[i] += 6 * (focus[i] + weights[kBuckets - 1 - 3 * lhs - rhs][i]);
    return hidden;
}
}  // namespace

static CalendarMark calendar_role(std::u32string_view head, bool capital, char32_t mark) {
    const bool span = mark == U'-' || mark == U',';
    using namespace symbol_model;
    // Same 18-character windows as training. Collapse both numeric fields
    // to fixed masks, so a specific year cannot influence the prediction.
    if (head.empty() || head.size() > (mark == U':' ? 18 : 13)) return CalendarMark::unknown;
    char32_t data[24];
    size_t n = 0;
    if (capital) data[n++] = U'^';
    for (const auto c : head) data[n++] = c;
    if (span) {
        data[n++] = U' ';
        data[n++] = U'0';
    }
    const size_t focus = n;
    data[n++] = mark;
    data[n++] = U'0';
    if (mark == U'(') data[n++] = U')';
    const std::u32string_view field(data, n);
    auto hidden = encode(field, focus, focus + 1, kContext);
    const auto adapt = [&](const auto& columns, const auto& weights) {
        const auto tuned = encode(field, focus, focus + 1, weights);
        for (size_t i = 0; i < tuned.size(); ++i) hidden[columns[i]] = tuned[i];
    };
    if (mark == U':') adapt(kHeadingCols, kHeadingContext);
    else if (mark == U',') adapt(kMonthFieldCols, kMonthFieldContext);
    else adapt(kMarkCols, kMarkContext);
    const auto score = [&](SymbolIntent intent) {
        const auto row = static_cast<unsigned>(intent);
        int32_t value = kBias[0][row];
        for (size_t i = 0; i < kWidth; ++i)
            value += std::max<int32_t>(hidden[i], 0) * kOutput[row][i];
        return value;
    };
    const auto year = score(SymbolIntent::range);
    const auto count = score(SymbolIntent::minus);
    const auto keep = score(SymbolIntent::keep);
    if ((year - std::max(keep, count)) * kScoreScale >= 1.5f) return CalendarMark::year;
    if ((count - std::max(keep, year)) * kScoreScale >= 1.5f) return CalendarMark::quantity;
    return CalendarMark::unknown;
}

bool numbered_month_field(std::u32string_view head) {
    if (head.empty() || head.size() > 13) return false;
    uint32_t key = 2166136261u;
    for (auto c : head) {
        if (c >= U'A' && c <= U'Z') c += U'a' - U'A';
        key = (key ^ c) * 16777619u;
    }
    // Unknown words can collide in the model's small embedding table.
    return std::binary_search(std::begin(kMonthFieldVocabulary), std::end(kMonthFieldVocabulary), key) &&
           calendar_role(head, false, U',') == CalendarMark::quantity;
}

CalendarMark classify_calendar_mark(std::u32string_view head, bool capital, bool span) {
    return calendar_role(head, capital, span ? U'-' : U'(');
}

CalendarMark classify_calendar_heading(std::u32string_view label) {
    const auto gap = label.find(U' ');
    if (gap != label.npos) {
        uint32_t key = 2166136261u;
        for (auto c : label.substr(0, gap)) {
            if (c >= U'A' && c <= U'Z') c += U'a' - U'A';
            key = (key ^ c) * 16777619u;
        }
        if (!std::binary_search(std::begin(kHeadingModifiers), std::end(kHeadingModifiers), key))
            return CalendarMark::unknown;
    }
    if (label.size() > symbol_model::kWindow) label.remove_prefix(label.size() - symbol_model::kWindow);
    return calendar_role(label, false, U':');
}

namespace {
SymbolIntent score_hidden(const std::array<int32_t, symbol_model::kWidth>& hidden,
                          const std::array<SymbolIntent, 3>& intents) {
    using namespace symbol_model;
    int32_t best = std::numeric_limits<int32_t>::min(), second = best;
    SymbolIntent result = SymbolIntent::keep;
    for (auto intent : intents) {
        const auto row = static_cast<unsigned>(intent);
        int32_t score = kBias[0][row];
        for (unsigned i = 0; i < kWidth; ++i)
            score += std::max<int32_t>(hidden[i], 0) * kOutput[row][i];
        if (score > best) {
            second = best;
            best = score;
            result = intent;
        } else if (score > second) second = score;
    }
    return (best - second) * kScoreScale >= 1.5f ? result : SymbolIntent::keep;
}

template<size_t N>
SymbolIntent score_symbol_subset(std::u32string_view text, size_t at, const unsigned (&cols)[N],
                                 const int8_t (&weights)[symbol_model::kBuckets][N],
                                 const std::array<SymbolIntent, 3>& intents) {
    using namespace symbol_model;
    // Full-width adapters replace every column and need only one pass.
    static_assert(N <= kWidth);
    std::array<int32_t, kWidth> hidden{};
    if constexpr (N < kWidth) hidden = encode(text, at, at + 1, kContext);
    const auto tuned = encode(text, at, at + 1, weights);
    for (size_t i = 0; i < tuned.size(); ++i) hidden[cols[i]] = tuned[i];
    return score_hidden(hidden, intents);
}
}  // namespace

AttachedSign classify_attached_sign(std::u32string_view cue) {
    if (cue.size() < 2 || cue.size() > symbol_model::kWindow) return AttachedSign::unknown;
    uint32_t key = 2166136261u;
    for (auto c : cue) {
        if (c >= U'A' && c <= U'Z') c += U'a' - U'A';
        key = (key ^ c) * 16777619u;
    }
    const auto it = std::lower_bound(std::begin(kAttachedVocabulary), std::end(kAttachedVocabulary), key);
    if (it == std::end(kAttachedVocabulary) || *it != key) return AttachedSign::unknown;
    char32_t data[symbol_model::kWindow + 2];
    std::copy(cue.begin(), cue.end(), data);
    data[cue.size()] = U'-';
    data[cue.size() + 1] = U'0';
    auto hidden = encode({data, cue.size() + 2}, cue.size(), cue.size() + 1, symbol_model::kContext);
    const auto& tuned = kAttachedHidden[it - kAttachedVocabulary];
    for (size_t i = 0; i < std::size(kAttachedCols); ++i) hidden[kAttachedCols[i]] = tuned[i];
    // The adapted code logit represents a label requiring unit evidence.
    const auto role = score_hidden(hidden, {SymbolIntent::negative, SymbolIntent::code, SymbolIntent::keep});
    if (role == SymbolIntent::negative) return AttachedSign::negative;
    if (role == SymbolIntent::code) return AttachedSign::measurement;
    return AttachedSign::keep;
}

SymbolIntent rank_cue(std::u32string_view cue) {
    if (cue.empty() || cue.size() > 18) return SymbolIntent::keep;
    char32_t data[20];
    std::copy(cue.begin(), cue.end(), data);
    data[cue.size()] = U'#';
    data[cue.size() + 1] = U'0';
    return score_symbol_subset({data, cue.size() + 2}, cue.size(), kRankCols, kRankContext,
        {SymbolIntent::code, SymbolIntent::literal, SymbolIntent::keep});
}

bool relative_link(std::u32string_view directory, std::u32string_view extension) {
    char32_t context[37];
    const auto n = std::min<size_t>(directory.size(), 18);
    if (extension.size() > 18) return false;
    std::copy_n(directory.end() - n, n, context);
    context[n] = U'/';
    std::copy(extension.begin(), extension.end(), context + n + 1);
    return score_symbol_subset({context, n + 1 + extension.size()}, n, kWebCols, kWebContext,
        {SymbolIntent::keep, SymbolIntent::address, SymbolIntent::punctuation}) == SymbolIntent::address;
}

bool match_score(std::u32string_view text, size_t before, size_t tail, bool headline, bool small) {
    static constexpr auto table = split_terms(kMatchScores);
    int score = 0;
    const auto add = [&](std::u32string_view tag, std::u32string_view word = {}) {
        uint32_t hash = 2166136261u;
        for (auto c : tag) hash = (hash ^ c) * 16777619u;
        for (auto c : word) {
            if (c >= U'A' && c <= U'Z') c += U'a' - U'A';
            hash = (hash ^ c) * 16777619u;
        }
        if (const auto* weight = table.find(hash)) score += weight[0];
    };
    const auto upper = [](char32_t c) { return c >= U'A' && c <= U'Z'; };
    const auto letter = [&](char32_t c) { return upper(c) || (c >= U'a' && c <= U'z'); };
    auto left = before, right = tail;
    std::u32string_view a, b;
    for (unsigned i = 0; i < 2; ++i) {
        if (i && before - left < 32 && left && text[left - 1] == U' ') --left;
        if (i && right - tail < 32 && right < text.size() && text[right] == U' ') ++right;
        const auto end = left, start = right;
        while (left && letter(text[left - 1]) && before - left < 32) --left;
        while (right < text.size() && letter(text[right]) && right - tail < 32) ++right;
        const auto prev = text.substr(left, end - left), next = text.substr(start, right - start);
        if (!i) { a = prev; b = next; }
        if (!prev.empty()) add(i ? U"L1" : U"L0", prev);
        if (!next.empty()) add(i ? U"R1" : U"R0", next);
        if (i && !prev.empty()) add(U"L:", text.substr(left, before - left));
    }
    if (a.empty() && b.empty()) return false;
    if (small && a.size() >= 3 && b.size() >= 3 && upper(a.front()) && upper(b.front())) add(U"opponents");
    if (headline && a.size() >= 4 && b.empty() && std::all_of(a.begin(), a.end(), upper)) {
        add(U"headline");
        add(U"team:", a);
    }
    // Freeze operand values and whitespace, as in train_match_scores.
    constexpr auto window = symbol_model::kWindow;
    std::array<char32_t, 2 * window + 1> field{};
    left = before - std::min<size_t>(before - left, window - 2);
    right = tail + std::min<size_t>(right - tail, window - 2);
    auto pos = std::copy(text.begin() + left, text.begin() + before, field.begin());
    const auto mark = before - left + 2;
    pos = std::copy_n(U" 0-0 ", 5, pos);
    pos = std::copy(text.begin() + tail, text.begin() + right, pos);
    const auto intent = classify_symbol({field.data(), static_cast<size_t>(pos - field.begin())}, mark, mark + 1);
    const char32_t code = U'a' + static_cast<unsigned>(intent);
    add(U"base:", {&code, 1});
    add(U"bias");
    return score >= 8;
}

bool absolute_bars(std::u32string_view cue, bool variable, bool comparison) {
    // The arithmetic logit is shared with minus. The alternative logits
    // preserve literal dictation and non-mathematical separators.
    constexpr auto window = symbol_model::kWindow;
    std::array<char32_t, window + 4> data{};
    if (cue.size() > window) cue.remove_prefix(cue.size() - window);
    auto pos = std::copy(cue.begin(), cue.end(), data.begin());
    *pos++ = U'|';
    *pos++ = variable ? U'a' : U'0';
    *pos++ = U'|';
    if (comparison) *pos++ = U'=';
    return score_symbol_subset({data.data(), static_cast<size_t>(pos - data.begin())}, cue.size(),
        kBarsCols, kBarsContext, {SymbolIntent::minus, SymbolIntent::literal, SymbolIntent::keep}) == SymbolIntent::minus;
}

bool names_dash(std::u32string_view modifier, bool english) {
    // Match the training masks: canonical editing verb and dash width.
    constexpr size_t window = symbol_model::kWindow;
    // Share long -ly endings across stems, keeping short words like daily intact.
    if (english && modifier.size() > 5 &&
        (modifier[modifier.size() - 2] == U'l' || modifier[modifier.size() - 2] == U'L') &&
        (modifier.back() == U'y' || modifier.back() == U'Y'))
        modifier.remove_prefix(modifier.size() - 4);
    const std::u32string_view verb = english ? (modifier.empty() ? U"type" : U" type") : U"输入";
    if (modifier.size() + verb.size() > window)
        modifier.remove_prefix(modifier.size() + verb.size() - window);
    std::array<char32_t, window + 1> buffer{};
    auto tail = std::copy(modifier.begin(), modifier.end(), buffer.begin());
    *std::copy(verb.begin(), verb.end(), tail) = U'-';
    const auto n = modifier.size() + verb.size();
    return score_symbol_subset({buffer.data(), n + 1}, n, kDashNameCols, kDashNameContext,
        {SymbolIntent::literal, SymbolIntent::punctuation, SymbolIntent::keep}) == SymbolIntent::literal;
}

SymbolIntent classify_prose_slash(std::u32string_view text, size_t at) {
    return score_symbol_subset(text, at, kProseCols, kProseContext,
                               {SymbolIntent::choice, SymbolIntent::punctuation, SymbolIntent::literal});
}

SlashRole classify_slash_role(std::u32string_view left, std::u32string_view right,
                              SymbolIntent pair, bool heading) {
    static constexpr auto table = split_terms(kSlashRoles);
    std::array<int, 3> scores{};
    const auto add = [&](std::u32string_view feature, std::u32string_view word = {}) {
        uint32_t hash = 2166136261u;
        for (auto c : feature) hash = (hash ^ c) * 16777619u;
        for (auto c : word) {
            if (c >= U'A' && c <= U'Z') c += U'a' - U'A';
            hash = (hash ^ c) * 16777619u;
        }
        if (const auto* row = table.find(hash))
            for (size_t i = 0; i < scores.size(); ++i) scores[i] += row[i];
    };
    add(U"bias");
    add(pair == SymbolIntent::choice ? U"base0" : pair == SymbolIntent::punctuation ? U"base1" :
        pair == SymbolIntent::literal ? U"base2" : U"base3");
    add(U"word", left);
    add(U"word", right);
    if (heading) add(U"heading");
    if (scores[1] >= std::max(scores[0], scores[2]) + 16) return SlashRole::compound;
    if (heading && scores[2] >= std::max(scores[0], scores[1]) + 8) return SlashRole::heading;
    return SlashRole::unknown;
}

SymbolIntent classify_fraction_slash(std::u32string_view text, size_t at) {
    return score_symbol_subset(text, at, kFractionCols, kFractionContext,
                               {SymbolIntent::fraction, SymbolIntent::code, SymbolIntent::divide});
}

SymbolIntent classify_postfix_pair(char32_t mark, std::u32string_view description) {
    // Mask both operands before taking the window so long IDs retain their description.
    std::array<char32_t, symbol_model::kWindow + 2> field{U'0', mark, U'0', U' '};
    const size_t count = description.copy(field.data() + 4, field.size() - 4);
    return score_symbol_subset({field.data(), count + 4}, 1, kPostfixCols, kPostfixContext,
                               {SymbolIntent::code, SymbolIntent::multiply, SymbolIntent::fraction});
}

static float mixed_name_margin(std::u32string_view left, std::u32string_view right, bool numeric) {
    using namespace symbol_model;
    // Keep the two neighboring words independent of the actual label and
    // number. The Python trainer uses the same six Han characters per side.
    if (left.size() > 6 || right.size() > 6 || (left.empty() && right.empty())) return 0.f;
    char32_t data[16];
    const auto mark = left.copy(data, 6) + 2;
    data[mark - 2] = data[mark - 1] = U'x';
    data[mark] = U'-';
    data[mark + 1] = numeric ? U'0' : U'x';
    const auto length = mark + 2 + right.copy(data + mark + 2, 6);
    const std::u32string_view field(data, length);
    auto hidden = encode(field, mark, mark + 1, kContext);
    const auto tuned = encode(field, mark, mark + 1, kMixedContext);
    for (size_t i = 0; i < tuned.size(); ++i) hidden[kMixedCols[i]] = tuned[i];
    constexpr auto code = static_cast<unsigned>(SymbolIntent::code);
    constexpr auto minus = static_cast<unsigned>(SymbolIntent::minus);
    int32_t margin = kBias[0][code] - kBias[0][minus];
    for (unsigned i = 0; i < kWidth; ++i)
        margin += std::max<int32_t>(hidden[i], 0) * (kOutput[code][i] - kOutput[minus][i]);
    return margin * kScoreScale;
}

bool mixed_name_hyphen(std::u32string_view left, std::u32string_view right, bool numeric) {
    // 的 introduces a modifier. Reconsider the local verb without the
    // modifier, and the noun without 的, using the same trained weights.
    const auto margin = mixed_name_margin(left, right, numeric);
    if (right.size() > 1 && right.front() == U'的') {
        if (left.size() > 2 && mixed_name_margin(left.substr(left.size() - 2), {}, numeric) <= -3.f)
            return false;
        if (margin < 1.8f && mixed_name_margin({}, right.substr(1), numeric) >= 3.f &&
            mixed_name_margin(left, right.substr(1), numeric) >= 1.8f) return true;
    }
    return margin >= 1.8f;
}

namespace {
template<size_t N>
float literal_margin(std::u32string_view text, size_t mark, const unsigned (&cols)[N],
                    const int8_t (&weights)[symbol_model::kBuckets][N]) {
    using namespace symbol_model;
    auto hidden = encode(text, mark, mark + 1, kContext);
    const auto tuned = encode(text, mark, mark + 1, weights);
    for (size_t i = 0; i < tuned.size(); ++i) hidden[cols[i]] = tuned[i];
    constexpr auto code = static_cast<unsigned>(SymbolIntent::code);
    const auto other = static_cast<unsigned>(text[mark] == U'*' ? SymbolIntent::multiply : SymbolIntent::fraction);
    int32_t margin = kBias[0][code] - kBias[0][other];
    for (unsigned i = 0; i < kWidth; ++i)
        margin += std::max<int32_t>(hidden[i], 0) * (kOutput[code][i] - kOutput[other][i]);
    return margin * kScoreScale;
}

}  // namespace

bool is_identifier_separator(std::u32string_view text, size_t mark) {
    return literal_margin(text, mark, kIdCols, kIdContext) >= 1.8f;
}

bool literal_key_field(std::u32string_view label, char32_t mark, bool& known) {
    // The small shared embedding can give unknown modifiers a confident
    // reading. Restrict it to the union of both training classes.
    known = false;
    if (label.empty()) return false;
    uint32_t key = 2166136261u;
    for (auto c : label) {
        if (c >= U'A' && c <= U'Z') c += U'a' - U'A';
        key = (key ^ c) * 16777619u;
    }
    if (!std::binary_search(std::begin(kKeyVocabulary), std::end(kKeyVocabulary), key)) return false;
    known = true;
    // Check the whole label before taking the suffix seen in training.
    constexpr auto limit = symbol_model::kWindow - 2;
    if (label.size() > limit) label.remove_prefix(label.size() - limit);
    char32_t projection[symbol_model::kWindow + 2];
    const auto size = label.size();
    label.copy(projection, size);
    projection[size] = U' ';
    projection[size + 1] = projection[size + 3] = U'0';
    projection[size + 2] = mark;
    return is_identifier_separator({projection, size + 4}, size + 2);
}

static SymbolIntent instruction_pair(std::u32string_view cue, char32_t mark, std::u32string_view tail) {
    // Project onto the same masked instruction as in training. The operands
    // and the subject introducing the instruction cannot affect the decision.
    constexpr size_t window = symbol_model::kWindow;
    char32_t data[2 * window + 1];
    if (cue.empty() || cue.size() > window - 2) return SymbolIntent::keep;
    size_t n = 0;
    for (auto c : cue) data[n++] = c;
    const bool spaced = cue.front() < 128;
    if (spaced) data[n++] = U' ';
    data[n++] = U'0';
    const auto focus = n;
    data[n++] = mark;
    data[n++] = U'0';
    if (!tail.empty()) {
        if (spaced) data[n++] = U' ';
        for (auto c : tail.substr(0, window - (spaced ? 2 : 1))) data[n++] = c;
    }
    if (mark == U'-')
        return score_symbol_subset({data, n}, focus, kCommandCols, kCommandContext,
                                    {SymbolIntent::keep, SymbolIntent::code, SymbolIntent::minus});
    const float score = literal_margin({data, n}, focus, kSpellCols, kSpellContext);
    if (score >= 2.5f) return SymbolIntent::code;
    // A preposed device can supply the context even without a trailing phrase.
    if (score <= -2.5f && mark == U'*' &&
        (!tail.empty() || cue.front() >= 128 || cue.find(U' ') != cue.npos)) return SymbolIntent::multiply;
    return SymbolIntent::keep;
}

SymbolIntent classify_dash_command(std::u32string_view cue, std::u32string_view tail) {
    return instruction_pair(cue, U'-', tail);
}

SymbolIntent classify_spelled_pair(std::u32string_view cue, char32_t mark, std::u32string_view tail) {
    return instruction_pair(cue, mark, tail);
}

SymbolIntent classify_symbol(std::u32string_view text, size_t first, size_t last, float margin) {
    using namespace symbol_model;
    if ((!first || context_boundary(text[first - 1])) &&
        (last == text.size() || context_boundary(text[last]))) return SymbolIntent::keep;
    const auto hidden = encode(text, first, last, kContext);
    static_assert(std::size(kOutput) == static_cast<unsigned>(SymbolIntent::fraction) + 1);
    int32_t best = std::numeric_limits<int32_t>::min(), second = best;
    SymbolIntent result = SymbolIntent::keep;
    for (unsigned row = 0; row < std::size(kOutput); ++row) {
        int32_t score = kBias[0][row];
        for (unsigned col = 0; col < kWidth; ++col)
            score += std::max<int32_t>(hidden[col], 0) * kOutput[row][col];
        if (score > best) {
            second = best;
            best = score;
            result = static_cast<SymbolIntent>(row);
        } else if (score > second) second = score;
    }
    return (best - second) * kScoreScale >= margin ? result : SymbolIntent::keep;
}

}  // namespace spx_g2p
