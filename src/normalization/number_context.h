#pragma once

#include <cstddef>
#include <string_view>

namespace spx_g2p {

enum class NumberUse { quantity, digits, phone, money, clock, ratio, score, duration };

struct NumberDecision {
    NumberUse use;
    float margin;
};

NumberDecision classify_number(std::u32string_view text, size_t start, size_t end, bool colon);
// Calendar candidates compare the adapted digits and quantity logits.
float calendar_number_margin(std::u32string_view text, size_t start, size_t end);
bool short_year_interval(std::u32string_view text, size_t start, size_t end, size_t link, size_t tail);
float short_year_margin(std::u32string_view text, size_t start, size_t end, bool& adapted);
float calendar_noun_margin(std::u32string_view text, size_t start, size_t end);
// Mask the number and its malformed ending together.
bool infer_ordinal_repair(std::u32string_view text, size_t start, size_t end);
float short_count_margin(std::u32string_view text, size_t start, size_t end);
bool infer_mandarin_count(std::u32string_view text, size_t start, size_t end);
bool infer_count_noun(std::u32string_view text, size_t start, size_t end);
bool infer_english_quantity(std::u32string_view text, size_t start, size_t end);

}  // namespace spx_g2p
