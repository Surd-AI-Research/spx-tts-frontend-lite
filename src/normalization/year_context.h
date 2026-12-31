#pragma once

#include <string_view>

namespace spx_g2p {

int dash_amount_margin(std::u32string_view text, size_t start, size_t end);
int journal_margin(std::u32string_view text, size_t volume, size_t end);
int dash_year_margin(std::u32string_view text, size_t start, size_t end);
int opening_span_margin(std::u32string_view text, size_t clause);
int year_pair_margin(std::u32string_view text, size_t start, size_t end);
bool calendar_abbreviation(std::u32string_view text, size_t start, size_t end, bool weekday);
enum class TitleRole { unknown, literal, title, street };
TitleRole classify_title(std::u32string_view text, size_t start, size_t end, bool suffix);
enum class EditionReading { unknown, year, count, digits };
EditionReading classify_edition_year(std::u32string_view text, size_t start, size_t end);
bool narrative_year_pair(std::u32string_view text, size_t start, size_t end);
bool infer_english_year(std::u32string_view text, size_t start, size_t end, bool& prose_count);

}  // namespace spx_g2p
