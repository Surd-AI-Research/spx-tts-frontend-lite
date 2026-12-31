#pragma once

#include <string_view>

namespace spx_g2p {

enum class UnitIntent { unit, text, temperature, capacitance, charge, duration, unknown };

enum class ReferenceIntent { reference, measurement, unknown };
ReferenceIntent route_reference(std::u32string_view text, size_t start, size_t end);
bool euro_reference(std::u32string_view text, size_t start, size_t end, bool event);
ReferenceIntent domain_reference(std::u32string_view text, size_t start, size_t end, bool baseball);
ReferenceIntent classify_reference(std::u32string_view text, size_t start, size_t end);

bool infer_quoted_inches(std::u32string_view text, size_t start, size_t end);
bool infer_inches(std::u32string_view text, size_t start, size_t end);

enum class AnswerRole { unknown, identifier, arithmetic, interval };
AnswerRole classify_answer(std::u32string_view question);

enum class FieldRole { seconds, money };
bool infer_decimal_point(std::u32string_view text, size_t start, size_t end,
                         std::u32string_view unit_hint);
enum class YearLabel { unknown, calendar, duration };
YearLabel classify_year_question(std::u32string_view question);
YearLabel classify_year_label(std::u32string_view label);
enum class CalendarRole { date, fraction };
bool infer_calendar_role(std::u32string_view text, size_t label_end, CalendarRole role);
bool infer_amperage(std::u32string_view text, size_t start, size_t end);
ReferenceIntent classify_spatial_d(std::u32string_view text, size_t start, size_t end);
bool infer_dimension_id(std::u32string_view text, size_t start, size_t end);

bool infer_series_id(std::u32string_view text, size_t start, size_t end);
bool infer_dollar_label(std::u32string_view text, size_t start, size_t end, bool compound);
bool infer_field_id(std::u32string_view text, size_t start, size_t end, FieldRole role);

enum class SuffixRole { product, sport };
bool infer_suffix_role(std::u32string_view text, size_t start, size_t end, SuffixRole role);

enum class DigitSuffix { unknown, literal, seconds };
DigitSuffix classify_suffix_definition(std::u32string_view text, size_t start, size_t end);
DigitSuffix classify_digit_suffix(std::u32string_view text, size_t start, size_t end);
bool infer_digit_plural(std::u32string_view text, size_t start, size_t end);

enum class SecondsIntent { seconds, decade, unknown };
SecondsIntent classify_seconds(std::u32string_view text, size_t start, size_t end);
SecondsIntent classify_era(std::u32string_view text, size_t start, size_t end);

enum class ScaleIntent { count, literal, physical, molar, duration, unknown };
ScaleIntent classify_scale(std::u32string_view text, size_t start, size_t end);

// Only ambiguous unit spellings have a model entry. Low-confidence output is unknown.
UnitIntent classify_unit(std::u32string_view text, size_t number_end, size_t suffix, size_t width,
                         float margin = 1.0f, size_t field_start = std::u32string_view::npos);

}  // namespace spx_g2p
