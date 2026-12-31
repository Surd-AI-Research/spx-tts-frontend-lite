#include "unit_context.h"

#include "context_features.h"
#include "sparse_terms.h"
#include "unit_model.inc"

#include <limits>

namespace spx_g2p {
namespace {

#include "unit_inch_columns.inc"
#include "unit_spaced_in.inc"
#include "unit_quoted_columns.inc"

enum class Mode { alias, spaced_in, inch, quoted };

constexpr unsigned bit(UnitIntent intent) { return 1u << static_cast<unsigned>(intent); }

unsigned unit_mask(std::u32string_view alias) {
    constexpr unsigned physical = bit(UnitIntent::unit);
    constexpr unsigned text = bit(UnitIntent::text);
    constexpr unsigned temperature = bit(UnitIntent::temperature);
    if (alias.size() == 2 && (alias[0] == U'i' || alias[0] == U'I') && (alias[1] == U'n' || alias[1] == U'N')) return physical | text;
    if (alias.size() != 1) return 0;
    switch (alias[0]) {
        case U'A': case U'a': case U'G': case U'g': return physical | text;
        case U'M': case U'm': return physical | bit(UnitIntent::duration);
        case U'F': case U'f': return text | temperature | bit(UnitIntent::capacitance);
        case U'C': case U'c': return text | temperature | bit(UnitIntent::charge);
        case U'K': case U'k': return text | temperature;
        default: return 0;
    }
}

bool digit(char32_t c) { return c >= U'0' && c <= U'9'; }
bool blank(char32_t c) { return c == U' ' || c == U'\t' || c == U'\r' || c == 0xa0; }

size_t number_start(std::u32string_view text, size_t end) {
    while (end && blank(text[end - 1])) --end;
    size_t at = end;
    while (at) {
        const size_t pos = at - 1;
        const auto c = text[pos];
        if (!digit(c) && !((c == U'.' || c == U',') && pos && pos + 1 < end && digit(text[pos - 1]) && digit(text[pos + 1]))) break;
        --at;
    }
    if (at && (text[at - 1] == U'+' || text[at - 1] == U'-' || text[at - 1] == U'−')) --at;
    return at;
}

UnitIntent score_unit(std::u32string_view text, size_t start, size_t end,
                      std::u32string_view alias, float margin, Mode mode) {
    using namespace unit_model;
    const auto mask = unit_mask(alias);
    if (!mask) return UnitIntent::unknown;
    size_t left = start, right = end;
    while (left && start - left < kWindow && !context_boundary(text[left - 1])) --left;
    while (right < text.size() && right - end < kWindow && !context_boundary(text[right])) ++right;
    if (left == start && right == end) return UnitIntent::unknown;
    std::array<int32_t, kWidth> hidden{};
    const auto embed = [&](auto& values, const auto& weights) {
        accumulate_context(values, weights, text.substr(left, start - left), 1);
        accumulate_context(values, weights, text.substr(end, right - end), 2);
        accumulate_context(values, weights, alias, 3);
    };
    embed(hidden, kEmbeddings);
    if (mode == Mode::spaced_in) {
        std::array<int32_t, std::size(kSpacedInColumns)> tuned{};
        embed(tuned, kSpacedInEmbedding);
        for (size_t i = 0; i < tuned.size(); ++i) hidden[kSpacedInColumns[i]] = tuned[i];
    } else if (mode != Mode::alias) {
        // Pool the tuned columns with identical features and quantization.
        // All other columns and the six-way readout remain shared.
        std::array<int32_t, std::size(kInchColumns)> tuned{};
        embed(tuned, kInchEmbedding);
        for (size_t i = 0; i < tuned.size(); ++i) hidden[kInchColumns[i]] = tuned[i];
    }
    if (mode == Mode::quoted) {
        std::array<int32_t, std::size(kQuotedColumns)> tuned{};
        embed(tuned, kQuotedEmbedding);
        for (size_t i = 0; i < tuned.size(); ++i) hidden[kQuotedColumns[i]] = tuned[i];
    }
    int32_t best = std::numeric_limits<int32_t>::min(), second = best;
    UnitIntent result = UnitIntent::unknown;
    for (unsigned row = 0; row < static_cast<unsigned>(UnitIntent::unknown); ++row) {
        if (!(mask & (1u << row))) continue;
        int32_t score = kBias[0][row];
        for (unsigned col = 0; col < kWidth; ++col) score += std::max<int32_t>(hidden[col], 0) * kOutput[row][col];
        if (score > best) { second = best; best = score; result = static_cast<UnitIntent>(row); }
        else if (score > second) second = score;
    }
    return (best - second) * kScoreScale >= margin ? result : UnitIntent::unknown;
}

}  // namespace

UnitIntent classify_unit(std::u32string_view text, size_t number_end, size_t suffix, size_t width,
                         float margin, size_t field_start) {
    // A fractional operand is one quantity. The numerator and slash should
    // not contribute lexical features to the duration versus length decision.
    const auto start = field_start <= number_end ? field_start : number_start(text, number_end);
    // Only "in" has two letters among the ambiguous aliases.
    const auto mode = width == 2 && suffix > number_end ? Mode::spaced_in : Mode::alias;
    return score_unit(text, start, suffix + width,
                      text.substr(suffix, width), margin, mode);
}

bool infer_quoted_inches(std::u32string_view text, size_t start, size_t end) {
    return score_unit(text, start, end, U"in", 1.0f, Mode::quoted) == UnitIntent::unit;
}

bool infer_inches(std::u32string_view text, size_t start, size_t end) {
    return score_unit(text, start, end, U"in", 1.0f, Mode::inch) == UnitIntent::unit;
}

namespace {

// Mask the number and suffix. Both classifiers use the same bounded
// left/right word hashes, including Chinese unigrams and bigrams.
template<bool field = false, bool phrase = false, size_t classes, size_t count>
void score_context(std::u32string_view text, size_t start, size_t end,
                   const SparseTerms<classes, count>& table, int (&scores)[classes], unsigned right_words = 4,
                   unsigned left_words = 4, unsigned window = 32, bool distant = false) {
    for (unsigned side = 0; side < 2; ++side) {
        const auto add = [&](std::u32string_view token, unsigned weight, unsigned position) {
            uint32_t hash = 2166136261u ^ (position * 16777619u);
            for (auto c : token) {
                if (c >= U'A' && c <= U'Z') c += U'a' - U'A';
                hash = (hash ^ c) * 16777619u;
            }
            if (const auto* row = table.find(hash))
                for (size_t i = 0; i < classes; ++i) scores[i] += row[i] * static_cast<int>(weight);
        };
        const auto limit = std::min<size_t>(window, side ? text.size() - end : start);
        const auto at = [&](size_t i) { return side ? text[end + i] : text[start - i - 1]; };
        const auto type = [](char32_t c) {
            if (c >= 0x3400 && c <= 0x9fff) return 2;
            if ((c >= U'a' && c <= U'z') || (c >= U'A' && c <= U'Z')) return 1;
            if (digit(c) || context_boundary(c) || c == U'，' || c == U'！' || c == U'？' || c == U'；') return -1;
            return 0;
        };
        // Scanning backwards, keep the first four words of the question.
        std::u32string_view opening[4]{};
        unsigned english_words = 0;
        unsigned distance = 0;
        for (size_t i = 0; i < limit && distance < (side ? right_words : left_words);) {
            const int kind = type(at(i));
            if (kind < 0) break;
            if (!kind) { ++i; continue; }
            const size_t first = i++;
            while (i < limit && type(at(i)) == kind) ++i;
            auto word = text.substr(side ? end + first : start - i, i - first);
            if (kind == 1) {
                add(word, distance < 4 ? 4 - distance : 1, side);
                if constexpr (phrase) {
                    if (side && !distance && i < limit && at(i) == U' ') {
                        auto finish = i + 1;
                        while (finish < limit && type(at(finish)) == 1) ++finish;
                        if (finish > i + 1) add(text.substr(end + first, finish - first), 4, 3);
                    }
                }
                if constexpr (field) {
                    if (!side && !distance) add(word, 4, 2);
                    if (distant && !side) {
                        if (distance >= 2) add(word, 4, 4);
                        opening[english_words++ % 4] = word;
                    }
                }
            }
            else {
                for (size_t width : {1u, 2u})
                    for (size_t j = 0; j < 8 && j + width <= word.size(); ++j)
                        add(word.substr(side ? j : word.size() - j - width, width), 4 - j / 2, side);
            }
            ++distance;
        }
        if constexpr (field) {
            if (distant && !side && english_words >= 6) {
                for (auto word : opening)
                    if (!word.empty()) add(word, 4, 5);
            }
        }
    }
}
}  // namespace

ReferenceIntent route_reference(std::u32string_view text, size_t start, size_t end) {
    static constexpr ContextTerm<2> model[]{
#include "route_context.inc"
    };
    static constexpr auto table = split_terms(model);
    int scores[2]{};
    score_context(text, start, end, table, scores, 7, 5);
    if (scores[0] >= 40) return ReferenceIntent::reference;
    if (scores[1] >= 40) return ReferenceIntent::measurement;
    return ReferenceIntent::unknown;
}

bool euro_reference(std::u32string_view text, size_t start, size_t end, bool event) {
    static constexpr ContextTerm<2> model[]{
#include "euro_context.inc"
    };
    static constexpr auto table = split_terms(model);
    int scores[2]{};
    score_context(text, start, end, table, scores);
    return scores[event ? 1 : 0] >= 40;
}

ReferenceIntent domain_reference(std::u32string_view text, size_t start, size_t end, bool baseball) {
    static constexpr ContextTerm<2> model[]{
#include "domain_references.inc"
    };
    static constexpr auto table = split_terms(model);
    int scores[2]{};
    score_context(text, start, end, table, scores);
    if (scores[baseball ? 1 : 0] >= 40) return ReferenceIntent::reference;
    // Require multiple power cues before overriding a competing label
    // (e.g. "panel" alone also occurs in equipment identifiers).
    if (!baseball && scores[0] <= -300) return ReferenceIntent::measurement;
    return ReferenceIntent::unknown;
}

ReferenceIntent classify_reference(std::u32string_view text, size_t start, size_t end) {
#include "reference_model.inc"
    int score[1]{};
    static constexpr auto table = split_terms(model);
    score_context(text, start, end, table, score);
    if (score[0] >= threshold) return ReferenceIntent::reference;
    if (score[0] <= -threshold) return ReferenceIntent::measurement;
    return ReferenceIntent::unknown;
}

ReferenceIntent classify_spatial_d(std::u32string_view text, size_t start, size_t end) {
    static constexpr ContextTerm<1> model[]{
#include "spatial_roles.inc"
    };
    static constexpr auto table = split_terms(model);
    int scores[1]{};
    score_context<true>(text, start, end, table, scores, 1, 2);
    if (scores[0] >= 48) return ReferenceIntent::reference;
    if (scores[0] <= -48) return ReferenceIntent::measurement;
    return ReferenceIntent::unknown;
}

bool infer_decimal_point(std::u32string_view text, size_t start, size_t end,
                         std::u32string_view unit_hint) {
    static constexpr ContextTerm<1> model[]{
#include "decimal_context.inc"
    };
    static constexpr auto table = split_terms(model);
    int scores[1]{};
    score_context<true>(text, start, end, table, scores, unit_hint.empty() ? 4 : 0);
    if (!unit_hint.empty()) score_context(unit_hint, 0, 0, table, scores);
    return scores[0] >= 48;
}

YearLabel classify_year_question(std::u32string_view question) {
    static constexpr ContextTerm<1> model[]{
#include "year_questions.inc"
    };
    static constexpr auto table = split_terms(model);
    const auto year = question.rfind(U'年');
    if (year == question.npos) return YearLabel::unknown;
    // A follow-up asking how long ago or how old takes precedence.
    if (question.substr(year + 1).find_first_of(U"几幾多久歲岁") != question.npos)
        return YearLabel::unknown;
    int score[1]{};
    score_context(question, year + 1, year + 1, table, score, 0, 1);
    if (score[0] >= 48) return YearLabel::calendar;
    if (score[0] <= -48) return YearLabel::duration;
    return YearLabel::unknown;
}

YearLabel classify_year_label(std::u32string_view label) {
    static constexpr ContextTerm<1> model[]{
#include "year_labels.inc"
    };
    static constexpr auto table = split_terms(model);
    if (label.size() < 2) return YearLabel::unknown;
    // A distant date cannot turn an unrecognized field into a year.
    int adjacent[1]{}, score[1]{};
    score_context(label.substr(label.size() - 2), 2, 2, table, adjacent, 0, 1);
    if (!adjacent[0]) return YearLabel::unknown;
    score_context(label, label.size(), label.size(), table, score, 0, 1);
    if (score[0] >= 48 && adjacent[0] > 0) return YearLabel::calendar;
    if (score[0] <= -48 && adjacent[0] < 0) return YearLabel::duration;
    return YearLabel::unknown;
}

bool infer_calendar_role(std::u32string_view text, size_t label_end, CalendarRole role) {
    static constexpr ContextTerm<2> model[]{
#include "date_fields.inc"
    };
    static constexpr auto table = split_terms(model);
    const auto column = static_cast<unsigned>(role);
    int scores[2]{};
    // Require calendar evidence in the adjacent bigram as well. An
    // occasion further back can refer to a price or a fraction of a cake.
    if (label_end < 2) return false;
    score_context(text.substr(label_end - 2, 2), 2, 2, table, scores, 0, 1);
    if (scores[column] <= 0) return false;
    scores[column] = 0;
    score_context(text, label_end, label_end, table, scores, 0, 1);
    return scores[column] >= 48;
}

bool infer_amperage(std::u32string_view text, size_t start, size_t end) {
    static constexpr ContextTerm<1> model[]{
#include "amperage_roles.inc"
    };
    static constexpr auto table = split_terms(model);
    int scores[1]{};
    score_context<true>(text, start, end, table, scores, 0);
    return scores[0] >= 48;
}

AnswerRole classify_answer(std::u32string_view question) {
    static constexpr ContextTerm<3> model[]{
#include "identifier_questions.inc"
    };
    static constexpr auto table = split_terms(model);
    int score[3]{};
    score_context<true>(question, question.size(), question.size(), table, score, 0, 20, 112, true);
    // Do not resolve conflicting high-confidence roles by column order.
    const bool id = score[0] >= 48, math = score[1] >= 48, span = score[2] >= 48;
    if (id + math + span != 1) return AnswerRole::unknown;
    return id ? AnswerRole::identifier : math ? AnswerRole::arithmetic : AnswerRole::interval;
}

static int field_margin(std::u32string_view text, size_t start, size_t end, FieldRole role, unsigned right = 1) {
    static constexpr ContextTerm<2> model[]{
#include "field_roles.inc"
    };
    static constexpr auto table = split_terms(model);
    int scores[2]{};
    score_context<true>(text, start, end, table, scores, right);
    return scores[static_cast<unsigned>(role)];
}

bool infer_dimension_id(std::u32string_view text, size_t start, size_t end) {
    static constexpr ContextTerm<1> model[]{
#include "dimension_roles.inc"
    };
    static constexpr auto table = split_terms(model);
    int scores[1]{};
    score_context<true>(text, start, end, table, scores, 4, 6);
    return scores[0] >= 48;
}

bool infer_series_id(std::u32string_view text, size_t start, size_t end) {
    static constexpr ContextTerm<1> model[]{
#include "series_roles.inc"
    };
    static constexpr auto table = split_terms(model);
    int scores[1]{};
    score_context<true>(text, start, end, table, scores, 1);
    return scores[0] >= 48;
}

bool infer_dollar_label(std::u32string_view text, size_t start, size_t end, bool compound) {
    static constexpr ContextTerm<1> model[]{
#include "dollar_fields.inc"
    };
    static constexpr auto table = split_terms(model);
    int scores[1]{};
    score_context<true>(text, start, end, table, scores, 1);
    // A weak positive alone cannot override ordinary prices. For a
    // compound token require agreement from the deployed money column.
    return scores[0] >= 48 || (compound && scores[0] > 0 &&
        field_margin(text, start, end, FieldRole::money) >= 48);
}

bool infer_field_id(std::u32string_view text, size_t start, size_t end, FieldRole role) {
    return field_margin(text, start, end, role) >= 48;
}

bool infer_suffix_role(std::u32string_view text, size_t start, size_t end, SuffixRole role) {
    static constexpr ContextTerm<2> model[]{
#include "suffix_roles.inc"
    };
    if (role == SuffixRole::product) {
        // Limit model-name evidence to the adjacent word, optionally
        // across a copula. A verb in "the model loads in 4s" breaks it.
        size_t first = start;
        for (int i = 0; i < 2; ++i) {
            while (first && blank(text[first - 1])) --first;
            const auto last = first;
            while (first && ((text[first - 1] >= U'a' && text[first - 1] <= U'z') ||
                             (text[first - 1] >= U'A' && text[first - 1] <= U'Z'))) --first;
            const auto word = text.substr(first, last - first);
            if (word != U"is" && word != U"was" && word != U"IS" && word != U"WAS") break;
        }
        // Strong timing evidence can sit beyond the local product window.
        if (field_margin(text, start, end, FieldRole::seconds, 0) <= -32) return false;
        text = text.substr(first);
        start -= first;
        end -= first;
    }
    int scores[2]{};
    static constexpr auto table = split_terms(model);
    score_context(text, start, end, table, scores, 1);
    return scores[static_cast<unsigned>(role)] >= 80;
}

namespace {
constexpr std::u32string_view digit_links[]{U" and ", U" or ", U", ", U", and ", U", or "};

size_t digit_list_start(std::u32string_view text, size_t start) {
    // A coordinated list shares its governing verb. Ignore only complete
    // single-digit items so "waited 4s and drew 5s" retains the new verb.
    for (unsigned items = 0; items < 8; ++items) {
        const auto prefix = text.substr(0, start);
        size_t link = 0;
        for (const auto sep : digit_links) {
            if (prefix.size() >= sep.size() && prefix.substr(prefix.size() - sep.size()) == sep)
                link = sep.size();
        }
        if (!link || start < link + 2) break;
        const size_t prev = start - link - 2;
        if (!digit(text[prev]) || text[prev + 1] != U's' || (prev && !blank(text[prev - 1]))) break;
        start = prev;
    }
    return start;
}

size_t digit_list_end(std::u32string_view text, size_t end) {
    for (unsigned items = 0; items < 8; ++items) {
        size_t next = end;
        for (const auto sep : digit_links)
            if (text.substr(end, sep.size()) == sep) next = end + sep.size();
        if (next == end || next + 2 > text.size() || !digit(text[next]) || text[next + 1] != U's') break;
        if (next + 2 < text.size() && !blank(text[next + 2]) && !context_boundary(text[next + 2])) break;
        end = next + 2;
    }
    return end;
}

DigitSuffix suffix_intent(const int (&scores)[2]) {
    if (scores[0] >= 18 && scores[0] - scores[1] >= 12) return DigitSuffix::literal;
    if (scores[1] >= 18 && scores[1] - scores[0] >= 12) return DigitSuffix::seconds;
    return DigitSuffix::unknown;
}

bool suffix_definition(std::u32string_view text, size_t end) {
    // Match a relation and a complete noun within the model's five-word
    // window. The vocabulary has no role labels; the model scores both.
    if (end == text.size() || !blank(text[end])) return false;
    char32_t buffer[32];
    size_t size = 0;
    for (auto c : text.substr(end, 32)) {
        if (blank(c)) {
            if (size && buffer[size - 1] != U' ') buffer[size++] = U' ';
        } else if (c >= U'A' && c <= U'Z') buffer[size++] = c + U'a' - U'A';
        else if (c >= U'a' && c <= U'z') buffer[size++] = c;
        else break;
    }
    std::u32string_view tail(buffer, size);
    auto word = [&]() {
        const auto space = tail.find(U' ');
        const auto token = tail.substr(0, space);
        tail.remove_prefix(space == tail.npos ? tail.size() : space + 1);
        return token;
    };
    const auto link = word();
    const bool stands = link == U"stands";
    if (stands ? word() != U"for" :
        (link != U"is" && link != U"was" && link != U"means" && link != U"denotes" &&
         link != U"indicates" && link != U"represents" && link != U"as")) return false;
    auto noun = word();
    const bool article = noun == U"a" || noun == U"an" || noun == U"the" ||
                         noun == U"your" || noun == U"our" || noun == U"my" || noun == U"its" ||
                         noun == U"his" || noun == U"her" || noun == U"their";
    if (article) noun = word();
    // Accept one descriptive modifier, but never skip a negation.
    constexpr std::u32string_view modifiers[]{U"new", U"old", U"short", U"long", U"current",
        U"default", U"maximum", U"minimum", U"valid", U"required", U"initial", U"temporary"};
    if (std::find(std::begin(modifiers), std::end(modifiers), noun) != std::end(modifiers)) {
        noun = word();
        if (stands && article) tail = {};
    }
    static constexpr uint32_t terms[]{
#include "suffix_definition_terms.inc"
    };
    uint32_t hash = 2166136261u;
    for (auto c : noun) hash = (hash ^ c) * 16777619u;
    if (std::binary_search(std::begin(terms), std::end(terms), hash)) return true;
    if (tail.empty()) return false;
    hash = (hash ^ U' ') * 16777619u;
    for (auto c : word()) hash = (hash ^ c) * 16777619u;
    return std::binary_search(std::begin(terms), std::end(terms), hash);
}
}  // namespace

DigitSuffix classify_digit_suffix(std::u32string_view text, size_t start, size_t end) {
    static constexpr ContextTerm<2> model[]{
#include "suffix_fields.inc"
    };
    static constexpr auto table = split_terms(model);
    int scores[2]{};
    // A field name can be several tokens beyond the value ("as the new PIN").
    // Mask the whole coordinated field before taking the left/right window.
    score_context<true, true>(text, digit_list_start(text, start), digit_list_end(text, end), table, scores);
    return suffix_intent(scores);
}

DigitSuffix classify_suffix_definition(std::u32string_view text, size_t start, size_t end) {
    end = digit_list_end(text, end);
    if (!suffix_definition(text, end)) return DigitSuffix::unknown;
    static constexpr ContextTerm<2> definitions[]{
#include "suffix_definitions.inc"
    };
    static constexpr auto tuned = split_terms(definitions);
    int scores[2]{};
    score_context<true, true>(text, digit_list_start(text, start), end, tuned, scores, 5);
    return suffix_intent(scores);
}

bool infer_digit_plural(std::u32string_view text, size_t start, size_t end) {
    static constexpr ContextTerm<1> model[]{
#include "digit_plural_model.inc"
    };
    start = digit_list_start(text, start);
    int score[1]{};
    static constexpr auto table = split_terms(model);
    score_context(text, start, end, table, score, 1);
    // Negative prior of two logits. Require positive evidence before
    // overriding the normal unit and identifier paths.
    return score[0] >= 80;
}

SecondsIntent classify_era(std::u32string_view text, size_t start, size_t end) {
    static constexpr ContextTerm<2> model[]{
#include "era_context.inc"
    };
    static constexpr auto table = split_terms(model);
    int score[2]{};
    score_context<true, true>(text, start, end, table, score, 1);
    if (score[1] >= 48) return SecondsIntent::seconds;
    if (score[0] >= 48) return SecondsIntent::decade;
    return SecondsIntent::unknown;
}

SecondsIntent classify_seconds(std::u32string_view text, size_t start, size_t end) {
    static constexpr ContextTerm<1> model[]{
#include "seconds_model.inc"
    };
    int score[1]{};
    static constexpr auto table = split_terms(model);
    score_context(text, start, end, table, score, 1);
    if (score[0] >= 48) return SecondsIntent::seconds;
    if (score[0] <= -48) return SecondsIntent::decade;
    return SecondsIntent::unknown;
}

// The suffix and the numeric value are masked. Each side contributes at
// most four words, with Chinese unigrams and bigrams nearest the quantity.
ScaleIntent classify_scale(std::u32string_view text, size_t start, size_t end) {
    constexpr unsigned classes = static_cast<unsigned>(ScaleIntent::unknown);
    static constexpr ContextTerm<classes> model[]{
#include "scale_model.inc"
    };
    int scores[classes]{};
    static constexpr auto table = split_terms(model);
    score_context(text, start, end, table, scores);
    const auto best = std::max_element(std::begin(scores), std::end(scores));
    for (const auto& score : scores)
        if (&score != best && *best - score < 112) return ScaleIntent::unknown;
    return static_cast<ScaleIntent>(best - scores);
}

}  // namespace spx_g2p
