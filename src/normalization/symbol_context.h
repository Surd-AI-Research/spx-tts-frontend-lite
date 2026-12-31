#pragma once

#include <string_view>

namespace spx_g2p {

enum class SymbolIntent {
    keep, literal, negative, positive, range, score, minus, plus, divide,
    multiply, conjunction, punctuation, layout, address, code, choice, fraction
};

enum class CalendarMark { unknown, year, quantity };
bool numbered_month_field(std::u32string_view head);
CalendarMark classify_calendar_heading(std::u32string_view label);
CalendarMark classify_calendar_mark(std::u32string_view head, bool capital, bool span);

enum class AttachedSign { unknown, keep, negative, measurement };
AttachedSign classify_attached_sign(std::u32string_view cue);
SymbolIntent rank_cue(std::u32string_view cue);
bool relative_link(std::u32string_view directory, std::u32string_view extension);
SymbolIntent classify_fraction_slash(std::u32string_view text, size_t at);
enum class SlashRole { unknown, compound, heading };
SlashRole classify_slash_role(std::u32string_view left, std::u32string_view right,
                              SymbolIntent pair, bool heading);
SymbolIntent classify_prose_slash(std::u32string_view text, size_t at);

SymbolIntent classify_postfix_pair(char32_t mark, std::u32string_view description);
bool mixed_name_hyphen(std::u32string_view left, std::u32string_view right, bool numeric);
bool match_score(std::u32string_view text, size_t before, size_t tail, bool headline, bool small);
bool absolute_bars(std::u32string_view cue, bool variable, bool comparison);
bool names_dash(std::u32string_view modifier, bool english);
SymbolIntent classify_dash_command(std::u32string_view cue, std::u32string_view tail);
SymbolIntent classify_spelled_pair(std::u32string_view cue, char32_t mark, std::u32string_view tail);
bool literal_key_field(std::u32string_view label, char32_t mark, bool& known);
bool is_identifier_separator(std::u32string_view text, size_t mark);
SymbolIntent classify_symbol(std::u32string_view text, size_t first, size_t last, float margin = 1.8f);

}  // namespace spx_g2p
