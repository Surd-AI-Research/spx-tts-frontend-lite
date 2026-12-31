#include "number_context.h"
#include "number_model.inc"
#include "english_number_model.inc"
#include "context_features.h"
#include "sparse_terms.h"

#include <algorithm>
#include <array>
#include <limits>

namespace spx_g2p {
namespace {
#include "calendar_columns.inc"
#include "short_year.inc"
#include "english_scalar_columns.inc"
#include "count_noun_columns.inc"
#include "ordinal_columns.inc"
#include "mandarin_count_columns.inc"

template <bool calendar = false, bool scalar = false, bool ordinal = false, bool mandarin_count = false, bool noun = false,
          size_t buckets, size_t width>
NumberDecision score_number(std::u32string_view text, size_t start, size_t end, bool colon, unsigned window,
                            const int8_t (&context)[buckets][width], const int8_t (&output)[8][width],
                            const int32_t (&bias)[1][8], float scale) {
    size_t left = start, right = end;
    while (left && start - left < window && !context_boundary(text[left - 1])) --left;
    while (right < text.size() && right - end < window && !context_boundary(text[right])) ++right;
    if (left == start && right == end) return {colon ? NumberUse::clock : NumberUse::quantity, 0};

    std::array<int32_t, width> hidden{};
    accumulate_context(hidden, context, text.substr(left, start - left), 1);
    accumulate_context(hidden, context, text.substr(end, right - end), 2);

    // Pool only the adapted coordinates in addition to the frozen table.
    if constexpr (calendar || scalar || ordinal || mandarin_count || noun) {
        const auto adapt = [&](const auto& columns, const auto& embedding) {
            std::array<int32_t, sizeof(columns) / sizeof(columns[0])> tuned{};
            accumulate_context(tuned, embedding, text.substr(left, start - left), 1);
            accumulate_context(tuned, embedding, text.substr(end, right - end), 2);
            for (size_t i = 0; i < tuned.size(); ++i) hidden[columns[i]] = tuned[i];
        };
        if constexpr (calendar) adapt(kCalendarColumns, kCalendarEmbedding);
        if constexpr (noun) adapt(kCountNounColumns, kCountNounEmbedding);
        if constexpr (scalar) adapt(kScalarColumns, kScalarEmbedding);
        if constexpr (mandarin_count) adapt(kMandarinCountColumns, kMandarinCountEmbedding);
        if constexpr (ordinal) adapt(kOrdinalColumns, kOrdinalEmbedding);
    }

    int32_t best = std::numeric_limits<int32_t>::min(), second = best;
    unsigned label = colon ? 4 : 0;
    for (unsigned row = label, limit = row + ((calendar || ordinal) ? 2 : 4); row < limit; ++row) {
        int32_t score = bias[0][row];
        for (size_t i = 0; i < width; ++i) score += std::max<int32_t>(hidden[i], 0) * output[row][i];
        if (score > best) { second = best; best = score; label = row; }
        else if (score > second) second = score;
    }
    return {static_cast<NumberUse>(label), (best - second) * scale};
}
}  // namespace

NumberDecision classify_number(std::u32string_view text, size_t start, size_t end, bool colon) {
    using namespace number_model;
    return score_number(text, start, end, colon, kWindow, kContext, kOutput, kBias, kScoreScale);
}

float calendar_number_margin(std::u32string_view text, size_t start, size_t end) {
    using namespace number_model;
    const bool short_year = end < text.size() && text[end] == U'年';
    const auto window = short_year ? 7u : kWindow;
    if (short_year && start > 4) {
        // Nearby verbs and duration labels carry more information than a
        // distant name. Retain the full event phrase on the right.
        text.remove_prefix(start - 4);
        end -= start - 4;
        start = 4;
    }
    const auto val = score_number<true>(text, start, end, false, window, kContext, kOutput, kBias, kScoreScale);
    return val.use == NumberUse::digits ? val.margin : -val.margin;
}

bool short_year_interval(std::u32string_view text, size_t start, size_t end, size_t link, size_t tail) {
#include "year_interval_zh.inc"
    static constexpr auto table = split_terms(kYearIntervalZh);
    // Mask both endpoints. Keep the old calendar logit as a prior and
    // use words outside the complete interval to disambiguate it.
    int delta = 0;
    for (unsigned side : {1u, 2u}) {
        uint32_t h = 2166136261u ^ side;
        for (size_t i = 0; i < 4; ++i) {
            if (side == 1 ? i >= start : tail + i >= text.size()) break;
            const auto c = side == 1 ? text[start - i - 1] : text[tail + i];
            if (context_boundary(c)) break;
            h = (h ^ c) * 16777619u;
            if (i || (side == 2 && c == U'间')) {
                if (const auto* row = table.find(h)) delta += row[0];
            }
        }
    }
    const auto prior = text.substr(tail, 2) == U"之间" ? -2.f :
        calendar_number_margin(text.substr(0, link + 1), start, end) - .25f;
    return prior + delta / 8.f >= 0.f;
}

float short_year_margin(std::u32string_view text, size_t start, size_t end, bool& adapted) {
    // Residual on the calendar logits. Anchor features at the masked
    // number and skip the common 年 suffix. Never cross punctuation.
    static_assert(std::size(kShortYearKeys) == std::size(kShortYearWeights));
    // Mask a neighboring year as well, including its first digit.
    for (size_t i = end + 1; i + 2 < text.size() && i < end + 7; ++i) {
        if (text[i] >= U'0' && text[i] <= U'9' && text[i + 1] >= U'0' && text[i + 1] <= U'9' &&
            text[i + 2] == U'年') {
            text = text.substr(0, i);
            break;
        }
    }
    adapted = false;
    auto right = end + 1;
    while (right < text.size() && (text[right] == U' ' || text[right] == U'\t')) ++right;
    int delta = 0;
    const auto add = [&](uint32_t h, int scale = 1) {
        const auto it = std::lower_bound(std::begin(kShortYearKeys), std::end(kShortYearKeys), h);
        if (it != std::end(kShortYearKeys) && *it == h) delta += scale * kShortYearWeights[it - kShortYearKeys];
    };
    // Also score the frame 一…XY with the verb masked, retaining the
    // original lexical features for counterexamples such as 那一年就是.
    if (start >= 4 && text[start - 4] == U'一' && text[start - 3] != U'年' &&
        !context_boundary(text[start - 3]) &&
        !context_boundary(text[start - 2]) && !context_boundary(text[start - 1])) {
        uint32_t h = 2166136261u ^ 3u;
        for (size_t i = 1; i <= 2; ++i) h = (h ^ text[start - i]) * 16777619u;
        add(h);
    }
    bool reporting = false;
    for (unsigned side : {1u, 2u}) {
        uint32_t h = 2166136261u ^ side;
        for (size_t i = 0; i < 4; ++i) {
            if (side == 1 && (i >= start || context_boundary(text[start - i - 1]))) break;
            const bool boundary = side == 2 && (right + i >= text.size() ||
                                                context_boundary(text[right + i]));
            // Match the training sentinel for a complete two-character
            // predicate, e.g. 来的。 versus 来的变化.
            if (boundary && i != 2) break;
            const auto c = boundary ? U'\0' : side == 1 ? text[start - i - 1] : text[right + i];
            const auto folded = c >= U'A' && c <= U'Z' ? c + (U'a' - U'A') : c;
            h = (h ^ folded) * 16777619u;
            // Q12 is not the quarter Q1.
            if (side == 2 && i == 1 && c >= U'0' && c <= U'9' && right + 2 < text.size() &&
                text[right + 2] >= U'0' && text[right + 2] <= U'9') break;
            if (!i) continue;
            add(h);
            if (side == 1 && std::binary_search(std::begin(kShortYearAdapted), std::end(kShortYearAdapted), h))
                adapted = true;
            if (side == 2 && !reporting && std::binary_search(std::begin(kShortYearReporting), std::end(kShortYearReporting), h)) {
                // Contrast 24年同期 with 近24年同期. Score the span once,
                // even when both a short and a longer report term match.
                uint32_t span = 2166136261u ^ 4u;
                for (size_t j = 0; j < 4 && j < start && !context_boundary(text[start - j - 1]); ++j) {
                    span = (span ^ text[start - j - 1]) * 16777619u;
                    add(span, 4);
                }
                adapted = reporting = true;
            }
            if (boundary) break;
        }
    }
    return calendar_number_margin(text, start, end) + delta / 8.f;
}

float calendar_noun_margin(std::u32string_view text, size_t start, size_t end) {
    // A noun phrase ending in "of" is bounded by its head and the first
    // following verb. Distant adjectives should not change the decision.
    auto first = start;
    const auto letter = [](char32_t c) { return (c >= U'a' && c <= U'z') || (c >= U'A' && c <= U'Z'); };
    for (unsigned i = 0; i < 2; ++i) {
        while (first && text[first - 1] == U' ') --first;
        while (first && letter(text[first - 1])) --first;
    }
    if (first && text[first - 1] == U' ') --first;
    auto tail = end;
    while (tail < text.size() && text[tail] == U' ') ++tail;
    while (tail < text.size() && letter(text[tail])) ++tail;
    return calendar_number_margin(text.substr(first, tail - first), start - first, end - first);
}

bool infer_ordinal_repair(std::u32string_view text, size_t start, size_t end) {
    using namespace english_number_model;
    // Limit a long sentence to two preceding words and the following
    // word. A later clause should not change a rank into an identifier.
    auto first = start, last = end;
    const auto split = [](char32_t c) { return c == U' ' || c == U'\t' || context_boundary(c); };
    for (int i = 0; i < 2; ++i) {
        while (first && text[first - 1] == U' ') --first;
        while (first && !split(text[first - 1]) && start - first < kWindow) --first;
    }
    while (last < text.size() && text[last] == U' ') ++last;
    while (last < text.size() && !split(text[last]) && last - end < kWindow) ++last;
    const auto result = score_number<false, false, true>(text.substr(first, last - first),
                                                         start - first, end - first, false, kWindow,
                                                         kContext, kOutput, kBias, kScoreScale);
    return result.use == NumberUse::quantity && result.margin >= .5f;
}

float short_count_margin(std::u32string_view text, size_t start, size_t end) {
    using namespace english_number_model;
    const auto result = score_number<false, true>(text, start, end, false, kWindow,
                                                   kContext, kOutput, kBias, kScoreScale);
    return result.use == NumberUse::quantity ? result.margin : -result.margin;
}

bool infer_mandarin_count(std::u32string_view text, size_t start, size_t end) {
    // Limit the right context to a counter and the next word. A distant
    // phone-related object should not turn the subject into a phone number.
    const auto left = std::min<size_t>(start, 2);
    text = text.substr(start - left, left + (end - start) + 3);
    end = left + (end - start);
    start = left;
    using namespace number_model;
    const auto result = score_number<false, false, false, true>(
        text, start, end, false, kWindow, kContext, kOutput, kBias, kScoreScale);
    return result.use == NumberUse::quantity && result.margin >= 1.f;
}

// Keep the adjacent word, not an identifier or verb in the next clause.
// A trailing s is a candidate only: "works" and "games" have different roles.
bool infer_count_noun(std::u32string_view text, size_t start, size_t end) {
    using namespace english_number_model;
    if (end >= text.size() || text[end] != U' ') return false;
    auto tail = end + 1;
    while (tail < text.size() && tail - end < kWindow && text[tail] >= U'a' && text[tail] <= U'z') ++tail;
    if (tail < end + 4 || text[tail - 1] != U's') return false;
    if (tail < text.size() && ((text[tail] >= U'A' && text[tail] <= U'Z') ||
                               (text[tail] >= U'a' && text[tail] <= U'z') ||
                               (text[tail] >= U'0' && text[tail] <= U'9') || text[tail] == U'_')) return false;
    // Operators and function words can also end in s. They do not
    // supply a count noun, particularly in prices such as "won 50 plus tax".
    const auto word = text.substr(end + 1, tail - end - 1);
    if (word == U"plus" || word == U"minus" || word == U"less" || word == U"versus" ||
        word == U"has" || word == U"was" || word == U"this" || word == U"thus") return false;
    const auto result = score_number<false, false, false, false, true>(
        text.substr(0, tail), start, end, false, kWindow, kContext, kOutput, kBias, kScoreScale);
    return result.use == NumberUse::quantity && result.margin >= .35f;
}

bool infer_english_quantity(std::u32string_view text, size_t start, size_t end) {
    using namespace english_number_model;
    const auto result = score_number(text, start, end, false, kWindow, kContext, kOutput, kBias, kScoreScale);
    return result.use == NumberUse::quantity && result.margin >= .35f;
}

}  // namespace spx_g2p
