#pragma once

#include <string_view>

#include "unit_context.h"

namespace spx_g2p {

struct UnitName {
    std::u32string_view suffix;
    const char* zh;
    const char* singular;
    const char* plural;
    bool case_sensitive = false;
};

const UnitName* measurement_unit(std::u32string_view text, size_t number_end, size_t suffix,
                                 size_t range_start = std::u32string_view::npos,
                                 ScaleIntent scale = ScaleIntent::unknown);
bool spelled_english_unit(std::u32string_view text, size_t at);
enum class UnitPeriod { sentence, continuation, needs_lookahead };

UnitPeriod unit_period(std::string_view text, size_t period);
UnitPeriod unit_period(std::u32string_view text, size_t period);
std::u32string_view expanded_unit_character(char32_t scalar);
bool native_unit_suffix(std::u32string_view text, size_t at);

}  // namespace spx_g2p
