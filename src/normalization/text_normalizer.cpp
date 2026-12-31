#include "text_normalizer.h"
#include "latex.h"

#include "number_context.h"
#include "context_features.h"
#include "pronunciation.h"
#include "symbol_context.h"
#include "symbols.h"
#include "units.h"
#include "unit_context.h"
#include "year_context.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>

namespace spx_g2p {

uint32_t read_scalar(std::string_view text, size_t& at) {
    const unsigned first = static_cast<unsigned char>(text[at++]);
    if (first < 0x80) return first;
    unsigned count;
    uint32_t value, minimum;
    if (first >= 0xc2 && first <= 0xdf) { count = 1; value = first & 31; minimum = 0x80; }
    else if (first >= 0xe0 && first <= 0xef) { count = 2; value = first & 15; minimum = 0x800; }
    else if (first >= 0xf0 && first <= 0xf4) { count = 3; value = first & 7; minimum = 0x10000; }
    else throw std::runtime_error("invalid UTF-8");
    if (count > text.size() - at) throw std::runtime_error("truncated UTF-8");
    while (count--) {
        const unsigned next = static_cast<unsigned char>(text[at++]);
        if ((next & 0xc0) != 0x80) throw std::runtime_error("invalid UTF-8 continuation");
        value = (value << 6) | (next & 63);
    }
    if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff))
        throw std::runtime_error("invalid UTF-8 scalar");
    return value;
}

namespace {

bool han(char32_t c) { return (c >= 0x3400 && c <= 0x9fff) || (c >= 0xf900 && c <= 0xfaff); }
bool digit(char32_t c) { return c >= U'0' && c <= U'9'; }
constexpr char32_t lower(char32_t c) { return c >= U'A' && c <= U'Z' ? c + (U'a' - U'A') : c; }
bool letter(char32_t c) { return lower(c) >= U'a' && lower(c) <= U'z'; }
bool upper_letter(char32_t c) { return c >= U'A' && c <= U'Z'; }
bool blank(char32_t c) { return c == U' ' || c == U'\t' || c == U'\r' || c == 0xa0; }
bool stop(char32_t c) { return c == U'.' || c == U'。' || c == U'?' || c == U'!' || c == U'\n'; }

std::string utf8(char32_t c) {
    std::string out;
    if (c < 0x80) out.push_back(c);
    else if (c < 0x800) {
        out.push_back(0xc0 | (c >> 6));
        out.push_back(0x80 | (c & 63));
    } else if (c < 0x10000) {
        out.push_back(0xe0 | (c >> 12));
        out.push_back(0x80 | ((c >> 6) & 63));
        out.push_back(0x80 | (c & 63));
    }
    return out;
}

std::u32string_view ligature(char32_t c) {
    switch (c) {
        case U'ß': return U"ss";
        case U'ẞ': return U"SS";
        case U'Æ': return U"Ae";
        case U'æ': return U"ae";
        case U'Œ': return U"Oe";
        case U'œ': return U"oe";
        default: return {};
    }
}

char32_t fold(char32_t c) {
    if ((c >= 0xc0 && c <= 0x17f) || (c >= 0x1e00 && c <= 0x1eff)) {
        // Fold Latin letters to their base spelling before tokenization.
        // Empty entries include multiplication and division signs.
        constexpr char bases[] =
#include "latin_bases.inc"
        ;
        static_assert(sizeof(bases) == 192 + 256 + 1);
        const auto base = bases[c < 0x180 ? c - 0xc0 : 192 + c - 0x1e00];
        if (base != ' ') return base;
    }
    if (c >= 0xff01 && c <= 0xff5e) return c - 0xfee0;
    if (c >= 0x1d400 && c <= 0x1d6a3) {
        if (std::u32string_view(U"𝐱𝑥𝒙𝓍𝔁𝔵𝕩𝖝𝗑𝘅𝘹𝙭𝚡").find(c) != std::u32string_view::npos) return U'x';
        if (std::u32string_view(U"𝐲𝑦𝒚𝓎𝔂𝔶𝕪𝖞𝗒𝘆𝘺𝙮𝚢").find(c) != std::u32string_view::npos) return U'y';
        if (std::u32string_view(U"𝐳𝑧𝒛𝓏𝔃𝔷𝕫𝖟𝗓𝘇𝘻𝙯𝚣").find(c) != std::u32string_view::npos) return U'z';
    }
    if (c >= 0x0660 && (c < 0x3400 || c >= 0xa600)) {
        constexpr char32_t decimal_zeroes[]{
#include "unicode_decimal.inc"
        };
        const auto zero = std::upper_bound(std::begin(decimal_zeroes), std::end(decimal_zeroes), c) - 1;
        if (c - *zero < 10) return U'0' + c - *zero;
    }
    switch (c) {
        case U'〇': return U'零';
        case 0x3000: case 0x2007: case 0x2009: case 0x202f: return U' ';
        case U'⁄': case U'∕': return U'/';
        case U'’': case U'‘': return U'\'';
        case U'–': case U'‑': case U'‐': return U'-';
        case U'٫': return U'.';
        case U'٬': return U',';
        case U'￥': return U'¥';
        case U'∶': return U':';
        default: return c;
    }
}

void emit(std::vector<TextUnit>& out, bool english, std::string value) {
    if (!english) {
        if (!out.empty() && out.back().kind == TextKind::mandarin) out.back().text += value;
        else out.push_back({TextKind::mandarin, std::move(value)});
        return;
    }
    // Generated English uses ASCII separators. Move single words directly
    // and avoid constructing a locale-aware stream for each token.
    const auto separator = [](char c) { return c == ' ' || (c >= '\t' && c <= '\r'); };
    size_t pos = 0;
    while (pos < value.size()) {
        while (pos < value.size() && separator(value[pos])) ++pos;
        const auto begin = pos;
        while (pos < value.size() && !separator(value[pos])) ++pos;
        if (begin != pos) {
            if (!begin && pos == value.size()) {
                out.push_back({TextKind::english, std::move(value)});
                return;
            }
            out.push_back({TextKind::english, value.substr(begin, pos - begin)});
        }
    }
}

constexpr const char* zh_digits[]{"零", "一", "二", "三", "四", "五", "六", "七", "八", "九"};
constexpr const char* en_small[]{"zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine",
    "ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};

std::string digit_words(std::string_view digits, bool english, bool phone = false) {
    std::string result;
    for (char c : digits) {
        if (english && !result.empty()) result += ' ';
        result += english ? en_small[c - '0'] : phone && c == '1' ? "幺" : zh_digits[c - '0'];
    }
    return result;
}

uint64_t number(std::string_view digits) {
    uint64_t value = 0;
    for (char c : digits) value = value * 10 + (c - '0');
    return value;
}

std::string en_cardinal(uint64_t value) {
    if (value < 20) return en_small[value];
    if (value < 100) {
        constexpr const char* tens[]{"", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};
        return std::string(tens[value / 10]) + (value % 10 ? " " + en_cardinal(value % 10) : "");
    }
    for (const auto& [scale, word] : std::array<std::pair<uint64_t, const char*>, 5>{{
             {1'000'000'000'000ULL, "trillion"}, {1'000'000'000, "billion"}, {1'000'000, "million"},
             {1'000, "thousand"}, {100, "hundred"}}}) {
        if (value < scale) continue;
        return en_cardinal(value / scale) + " " + word + (value % scale ? " " + en_cardinal(value % scale) : "");
    }
    return {};
}

std::string en_ordinal(uint64_t value) {
    constexpr const char* small[]{"zeroth", "first", "second", "third", "fourth", "fifth", "sixth", "seventh", "eighth", "ninth"};
    if (value < 10) return small[value];
    if (value > 20 && value % 100 < 20 && value % 100)
        return en_cardinal(value / 100 * 100) + " " + en_ordinal(value % 100);
    if (value % 10 && value > 20) return en_cardinal(value / 10 * 10) + " " + small[value % 10];
    if (value == 12) return "twelfth";
    auto word = en_cardinal(value);
    const auto offset = word.find_last_of(' ');
    if (offset != word.npos && word.substr(offset + 1) == "twelve") return word.substr(0, offset + 1) + "twelfth";
    if (word.back() == 'y') { word.pop_back(); return word + "ieth"; }
    return word + "th";
}

std::string zh_cardinal(uint64_t value) {
    if (!value) return "零";
    constexpr const char* small_units[]{"", "十", "百", "千"};
    constexpr const char* groups[]{"", "万", "亿", "兆"};
    std::string digits = std::to_string(value), result;
    bool zero_pending = false;
    for (size_t i = 0; i < digits.size(); ++i) {
        const size_t position = digits.size() - 1 - i;
        const unsigned d = digits[i] - '0';
        if (d) {
            if (zero_pending) result += zh_digits[0];
            if (!(i == 0 && d == 1 && position % 4 == 1)) result += zh_digits[d];
            result += small_units[position % 4];
            zero_pending = false;
        } else if (!result.empty()) zero_pending = true;
        if (position % 4 == 0 && position && digits.substr(i + 1 - std::min<size_t>(i + 1, 4), std::min<size_t>(i + 1, 4)).find_first_not_of('0') != std::string::npos) {
            result += groups[position / 4];
            zero_pending = false;
        }
    }
    return result;
}

std::string cardinal(std::string_view digits, bool english, bool identifier = false) {
    if (identifier || digits.size() > 15 || (digits.size() > 1 && digits.front() == '0')) return digit_words(digits, english);
    return english ? en_cardinal(number(digits)) : zh_cardinal(number(digits));
}

std::string scan_digits(std::u32string_view text, size_t& at) {
    std::string out;
    while (at < text.size() && digit(text[at])) out.push_back(text[at++]);
    return out;
}

std::string scan_whole(std::u32string_view text, size_t& at) {
    auto whole = scan_digits(text, at);
    if (whole.empty() || whole.size() > 3 || whole.front() == '0') return whole;
    while (at + 1 < text.size() && text[at] == U',') {
        size_t next = at + 1;
        const auto group = scan_digits(text, next);
        if (group.size() != 3) break;
        whole += group;
        at = next;
    }
    return whole;
}

bool matches(std::u32string_view text, size_t at, std::u32string_view key) {
    if (at > text.size() || text.size() - at < key.size()) return false;
    for (size_t i = 0; i < key.size(); ++i) if (lower(text[at + i]) != lower(key[i])) return false;
    return true;
}

bool ends_with_word(std::u32string_view text, size_t end, std::u32string_view word) {
    if (end < word.size()) return false;
    const auto start = end - word.size();
    return (!start || !letter(word.front()) || !letter(text[start - 1])) && matches(text, start, word);
}

struct Currency {
    std::u32string_view sign, iso;
    const char* zh;
    const char* zh_minor;
    const char* en;
    const char* en_plural;
    const char* en_minor;
    const char* en_minor_plural;
    unsigned minor_digits = 2;
};
constexpr Currency currencies[]{
    {U"¥", U"cny", "元", "分", "yuan", "yuan", "fen", "fen"},
    {U"$", U"usd", "美元", "美分", "dollar", "dollars", "cent", "cents"},
    {U"€", U"eur", "欧元", "欧分", "euro", "euros", "cent", "cents"},
    {U"£", U"gbp", "英镑", "便士", "pound", "pounds", "penny", "pence"},
    {U"", U"hkd", "港元", "港仙", "Hong Kong dollar", "Hong Kong dollars", "cent", "cents"},
    {U"", U"jpy", "日元", "", "yen", "yen", "", "", 0},
    {U"₩", U"krw", "韩元", "", "won", "won", "", "", 0},
    {U"₹", U"inr", "印度卢比", "派萨", "rupee", "rupees", "paisa", "paise"},
    {U"", U"cad", "加元", "加分", "Canadian dollar", "Canadian dollars", "cent", "cents"},
    {U"", U"aud", "澳元", "澳分", "Australian dollar", "Australian dollars", "cent", "cents"},
    {U"", U"twd", "新台币", "分", "Taiwan dollar", "Taiwan dollars", "cent", "cents"},
    {U"", U"chf", "瑞士法郎", "生丁", "Swiss franc", "Swiss francs", "centime", "centimes"},
    {U"", U"kwd", "科威特第纳尔", "费尔", "Kuwaiti dinar", "Kuwaiti dinars", "fils", "fils", 3},
    {U"", U"bhd", "巴林第纳尔", "费尔", "Bahraini dinar", "Bahraini dinars", "fils", "fils", 3},
    {U"", U"jod", "约旦第纳尔", "费尔", "Jordanian dinar", "Jordanian dinars", "fils", "fils", 3},
    {U"", U"omr", "阿曼里亚尔", "拜萨", "Omani rial", "Omani rials", "baisa", "baisa", 3},
    {U"", U"tnd", "突尼斯第纳尔", "米利姆", "Tunisian dinar", "Tunisian dinars", "millime", "millimes", 3},
    {U"", U"iqd", "伊拉克第纳尔", "费尔", "Iraqi dinar", "Iraqi dinars", "fils", "fils", 3},
    {U"", U"lyd", "利比亚第纳尔", "迪拉姆", "Libyan dinar", "Libyan dinars", "dirham", "dirhams", 3},
};
constexpr Currency iso_currencies[]{
#include "currency_registry.inc"
};

const Currency* iso_currency(std::u32string_view text, size_t at) {
    if (at + 3 > text.size() || (at + 3 < text.size() && letter(text[at + 3]))) return nullptr;
    for (const auto& currency : currencies)
        if (matches(text, at, currency.iso)) return &currency;
    // Uppercase is required for the extended ISO table. Lowercase codes such
    // as try, all and top are ordinary English words.
    const auto code = text.substr(at, 3);
    if (!std::all_of(code.begin(), code.end(), [](char32_t c) { return c >= U'A' && c <= U'Z'; })) return nullptr;
    const char32_t normalized[]{lower(code[0]), lower(code[1]), lower(code[2])};
    const std::u32string_view key(normalized, 3);
    const auto entry = std::lower_bound(std::begin(iso_currencies), std::end(iso_currencies), key,
        [](const Currency& currency, std::u32string_view id) { return currency.iso < id; });
    return entry != std::end(iso_currencies) && entry->iso == key ? entry : nullptr;
}

size_t skip_space(std::u32string_view text, size_t at) {
    while (at < text.size() && blank(text[at])) ++at;
    return at;
}

#include "initials.inc"

int country_weight(std::u32string_view word, unsigned side) {
    uint32_t hash = 2166136261u ^ side;
    for (auto c : word) hash = (hash ^ lower(c)) * 16777619u;
    const auto end = std::end(kCountryKeys);
    const auto it = std::lower_bound(std::begin(kCountryKeys), end, hash);
    return it != end && *it == hash ? kCountryContext[it - kCountryKeys] : 0;
}

bool spell_name(std::u32string_view text, size_t start, size_t end, std::string_view word) {
    if (word.size() < 2 || word.size() > 6 ||
        (start && !blank(text[start - 1]) && text[start - 1] != U'(') ||
        (end < text.size() && !blank(text[end]) && !stop(text[end]) &&
         text[end] != U',' && text[end] != U')')) return false;
    // Base 27 is injective for up to six ASCII letters and fits in uint32_t.
    uint32_t key = 0;
    for (char c : word) {
        if (c < 'A' || c > 'Z') return false;
        key = key * 27 + (c - 'A' + 1);
    }
    // Resolve Roman numerals such as "chapter MD" before spelling the name.
    if (word == "MD") return true;
    if (word == "US") {
        auto left = start;
        while (left && blank(text[left - 1])) --left;
        auto begin = left;
        while (begin && letter(text[begin - 1])) --begin;
        const auto right = skip_space(text, end);
        auto tail = right;
        while (tail < text.size() && letter(text[tail])) ++tail;
        // The currency expander emits a grouped US token. Replaying that
        // reading on a device must retain the token and its original stress.
        // "the US" is also handled as a grouped name in EnglishFrontend.
        if (left - begin == 3 && lower(text[begin]) == U't' && lower(text[begin + 1]) == U'h' &&
            lower(text[begin + 2]) == U'e') return false;
        const auto next = text.substr(right, tail - right);
        if (next == U"dollar" || next == U"dollars") return false;
        const bool title = next.size() >= 2 && next.front() >= U'A' && next.front() <= U'Z' &&
            std::all_of(next.begin() + 1, next.end(), [](char32_t c) { return c >= U'a' && c <= U'z'; });
        return kCountryBias + country_weight(text.substr(begin, left - begin), 0) +
               country_weight(next, 1) + (title ? country_weight({}, 2) : 0) > 0;
    }
    return std::binary_search(std::begin(kConflictingNames), std::end(kConflictingNames), key);
}

enum class TextLanguage { unknown, mandarin, english };

bool language_boundary(std::u32string_view text, size_t at, bool within_clause) {
    const auto c = text[at];
    if (c == U'.' && at && at + 1 < text.size() && digit(text[at - 1]) && digit(text[at + 1])) return false;
    return stop(c) || c == U';' || (within_clause && (c == U',' || c == U'、'));
}

bool unit_component(char32_t c) {
    return letter(c) || c == U'°' || c == U'µ' || c == U'μ' || c == U'Ω' || c == U'Ω'
        || c == U'/' || c == U'²' || c == U'³';
}

TextLanguage language_before(std::u32string_view text, size_t at, bool within_clause) {
    while (at) {
        const auto c = text[--at];
        if (language_boundary(text, at, within_clause)) break;
        if (han(c)) return TextLanguage::mandarin;
        if (!letter(c)) continue;
        const size_t end = at + 1;
        while (at && unit_component(text[at - 1])) --at;
        size_t before = at;
        while (before && blank(text[before - 1])) --before;
        if (before && digit(text[before - 1])) {
            const auto* unit = measurement_unit(text, before, at);
            const bool iso_code = end - at == 3 && iso_currency(text, at);
            if ((unit && at + unit->suffix.size() == end) || iso_code) continue;
        }
        if (!within_clause && end - at == 1) continue;
        return TextLanguage::english;
    }
    return TextLanguage::unknown;
}

TextLanguage language_after(std::u32string_view text, size_t at, bool within_clause) {
    for (; at < text.size() && !language_boundary(text, at, within_clause); ++at) {
        if (han(text[at])) return TextLanguage::mandarin;
        if (unit_component(text[at])) {
            size_t before = at;
            while (before && blank(text[before - 1])) --before;
            if (before && digit(text[before - 1])) {
                if (const auto* unit = measurement_unit(text, before, at)) {
                    at += unit->suffix.size() - 1;
                    continue;
                }
            }
        }
        if (letter(text[at])) {
            if (!within_clause && (at + 1 == text.size() || !letter(text[at + 1]))) continue;
            return TextLanguage::english;
        }
    }
    return TextLanguage::unknown;
}

TextLanguage number_language(std::u32string_view text, size_t from, size_t to, TextLocale locale) {
    if (locale != TextLocale::automatic)
        return locale == TextLocale::english ? TextLanguage::english : TextLanguage::mandarin;
    // For terse lists, only borrow language from adjacent clauses of the same sentence.
    for (const bool within_clause : {true, false}) {
        const auto before = language_before(text, from, within_clause);
        if (before != TextLanguage::unknown) return before;
        const auto after = language_after(text, to, within_clause);
        if (after != TextLanguage::unknown) return after;
    }
    return TextLanguage::unknown;
}

bool number_english(std::u32string_view text, size_t from, size_t to, TextLocale locale = TextLocale::automatic) {
    return number_language(text, from, to, locale) == TextLanguage::english;
}

struct NumberContext {
    TextLanguage language = TextLanguage::unknown;
    size_t end = 0;
};

NumberContext preceding_number_context(std::u32string_view text, size_t at) {
    const auto floor = at > 144 ? at - 144 : 0;
    auto before = at;
    while (before > floor && (blank(text[before - 1]) || text[before - 1] == U'(' ||
                              text[before - 1] == U'[' || text[before - 1] == U'\'' ||
                              text[before - 1] == U'‘' || text[before - 1] == U'"')) --before;
    const auto boundary = [&](size_t end) { return language_boundary(text, end - 1, false); };
    while (before > floor && boundary(before)) {
        // Numeric clauses can continue a list across semicolons and sentence boundaries.
        bool newline = false;
        while (before > floor && (blank(text[before - 1]) || boundary(before) ||
                                  std::u32string_view(U")]}\"”’").find(text[before - 1]) != std::u32string_view::npos)) {
            if (text[before - 1] == U'\n') {
                if (newline) return {};
                newline = true;
            }
            --before;
        }
        const auto language = language_before(text.substr(floor, before - floor), before - floor, false);
        if (language != TextLanguage::unknown) return {language, before};
        if (before == floor) break;
        if (digit(text[before - 1])) {
            auto group_end = before;
            while (before > floor && digit(text[before - 1])) --before;
            while (group_end - before == 3 && before > floor + 1 &&
                   text[before - 1] == U',' && digit(text[before - 2])) {
                group_end = --before;
                while (before > floor && digit(text[before - 1])) --before;
            }
        } else if (before - floor >= 3 && upper_letter(text[before - 1]) && text[before - 2] == U'.' &&
                   upper_letter(text[before - 3])) {
            before -= 3;
            while (before - floor >= 2 && text[before - 1] == U'.' && upper_letter(text[before - 2])) before -= 2;
        } else break;
        while (before > floor && blank(text[before - 1])) --before;
    }
    return {};
}

bool has_quantity_suffix(std::u32string_view text, size_t at) {
    return native_unit_suffix(text, at) || measurement_unit(text, at, at);
}

// Currency lookup runs on ordinary words too. Group aliases by the first
// folded character at compile time. Collisions still use the full match,
// and reverse insertion preserves table order for equally long matches.
template<size_t N>
struct CurrencyIndex {
    static_assert(N < 256);
    uint8_t first[64]{};
    uint8_t next[N]{};

    template<class Entry>
    constexpr explicit CurrencyIndex(const Entry (&items)[N]) {
        for (size_t i = N; i; --i) {
            auto& head = first[lower(items[i - 1].first.front()) % 64];
            next[i - 1] = head;
            head = static_cast<uint8_t>(i);
        }
    }
};

const Currency* currency_token(std::u32string_view text, size_t& at, bool prefix) {
    if (at >= text.size()) return nullptr;
    const auto bucket = lower(text[at]) % 64;
    const auto lookup = [&](std::u32string_view token, const Currency* currency) -> const Currency* {
        if (token.empty() || !matches(text, at, token)) return nullptr;
        const size_t end = at + token.size();
        if (letter(token.back()) && end < text.size() && letter(text[end])) return nullptr;
        if (prefix) {
            size_t digit_at = skip_space(text, end);
            if (digit_at < text.size() && (text[digit_at] == U'+' || text[digit_at] == U'-' || text[digit_at] == U'−')) ++digit_at;
            if (digit_at >= text.size() || (!digit(text[digit_at]) &&
                !((text[digit_at] == U'.' || text[digit_at] == U',') && digit_at + 1 < text.size() && digit(text[digit_at + 1]))))
                return nullptr;
        }
        at = prefix ? skip_space(text, end) : end;
        return currency;
    };
    static constexpr std::pair<std::u32string_view, unsigned> aliases[]{
        {U"人民币", 0}, {U"rmb", 0}, {U"美元", 1}, {U"欧元", 2}, {U"英镑", 3}, {U"港币", 4},
        {U"港元", 4}, {U"日元", 5}, {U"块钱", 0}, {U"元", 0}, {U"dollars", 1}, {U"dollar", 1},
        {U"euros", 2}, {U"euro", 2}, {U"pounds", 3}, {U"pound", 3}, {U"yuan", 0}, {U"yen", 5},
        {U"US$", 1}, {U"HK$", 4}, {U"JP¥", 5}, {U"CN¥", 0}, {U"CA$", 8}, {U"C$", 8},
        {U"AU$", 9}, {U"A$", 9}, {U"NT$", 10}, {U"新台币", 10}, {U"韩元", 6}, {U"won", 6},
        {U"加元", 8}, {U"澳元", 9}, {U"瑞士法郎", 11},
        {U"U.S. dollars", 1}, {U"U.S. dollar", 1}, {U"US dollars", 1}, {U"US dollar", 1},
        {U"Hong Kong dollars", 4}, {U"Hong Kong dollar", 4}, {U"Japanese yen", 5}, {U"Chinese yuan", 0},
        {U"Canadian dollars", 8}, {U"Canadian dollar", 8}, {U"Australian dollars", 9}, {U"Australian dollar", 9},
        {U"US $", 1}, {U"U.S.$", 1}, {U"U.S. $", 1}, {U"$US", 1}, {U"HK $", 4}, {U"CA $", 8},
        {U"AU $", 9}, {U"USD$", 1}, {U"CAD$", 8}, {U"AUD$", 9}, {U"HKD$", 4}, {U"TWD$", 10},
        {U"USD $", 1}, {U"CAD $", 8}, {U"AUD $", 9}, {U"HKD $", 4}, {U"TWD $", 10},
        {U"$USD", 1}, {U"$CAD", 8}, {U"$AUD", 9}, {U"$HKD", 4}, {U"$TWD", 10},
        {U"港幣", 4}, {U"歐元", 2}, {U"英鎊", 3}, {U"人民幣", 0},
        {U"人民币元", 0}, {U"元人民币", 0}, {U"美金", 1},
    };
    // Try the longest matching alias first, so "$US" and "元人民币" are
    // kept together instead of leaving a second currency name in the text.
    const Currency* resolved = nullptr;
    const size_t beginning = at;
    size_t best_end = at;
    bool won_as_verb = false;
    if (prefix && matches(text, beginning, U"won")) {
        auto before = beginning;
        while (before && blank(text[before - 1])) --before;
        // In prose "won" after a subject is normally a verb. Preserve
        // currency prefixes such as Korean won, paid won and bare won.
        const auto after = skip_space(text, beginning + 3);
        auto number_end = after;
        while (number_end < text.size() && digit(text[number_end])) ++number_end;
        const auto dash = skip_space(text, number_end);
        won_as_verb = before && number_end > after && number_end - after <= 3 &&
            dash < text.size() && (text[dash] == U'-' || text[dash] == U':') &&
            !ends_with_word(text, before, U"Korean");
        if (after < number_end && number_end < dash) {
            // A count following a subject can make "won" a verb even
            // outside sport. Keep explicit payment and currency contexts.
            if (before && letter(text[before - 1]) && number_end - after <= 3 &&
                !ends_with_word(text, before, U"Korean") && !ends_with_word(text, before, U"paid") &&
                !ends_with_word(text, before, U"pay") && !ends_with_word(text, before, U"cost") &&
                !ends_with_word(text, before, U"costs") && infer_count_noun(text, after, number_end))
                won_as_verb = true;
            for (const auto prize : {U"medals", U"games", U"titles", U"matches", U"seats", U"races", U"awards",
                                     U"points", U"votes", U"prizes", U"elections", U"gold medals", U"championships"})
                if (matches(text, dash, prize)) { won_as_verb = true; break; }
        }
        for (const auto subject : {U"team", U"side", U"we", U"they", U"I", U"you", U"he", U"she",
                                   U"it", U"who", U"have", U"has", U"had", U"also", U"finally"})
            if (ends_with_word(text, before, subject)) { won_as_verb = true; break; }
    }
    static constexpr CurrencyIndex<std::size(aliases)> aliases_by_initial(aliases);
    for (auto i = aliases_by_initial.first[bucket]; i; i = aliases_by_initial.next[i - 1]) {
        const auto& [alias, index] = aliases[i - 1];
        if (prefix && (alias == U"块钱" || alias == U"元")) continue;
        if (won_as_verb && alias == U"won") continue;
        at = beginning;
        if (const auto* currency = lookup(alias, &currencies[index]); currency && at > best_end) {
            best_end = at;
            resolved = currency;
        }
    }
    static constexpr std::pair<std::u32string_view, std::u32string_view> regional[]{
        {U"S$", U"SGD"}, {U"SG$", U"SGD"}, {U"NZ$", U"NZD"}, {U"MX$", U"MXN"},
        {U"SGD$", U"SGD"}, {U"NZD$", U"NZD"}, {U"MXN$", U"MXN"},
        {U"SGD $", U"SGD"}, {U"NZD $", U"NZD"}, {U"MXN $", U"MXN"},
        {U"$SGD", U"SGD"}, {U"$NZD", U"NZD"}, {U"$MXN", U"MXN"},
        {U"R$", U"BRL"}, {U"MYR", U"MYR"}, {U"RM", U"MYR"}, {U"฿", U"THB"},
        {U"₫", U"VND"}, {U"₱", U"PHP"}, {U"₽", U"RUB"}, {U"₺", U"TRY"},
        {U"₴", U"UAH"}, {U"₪", U"ILS"}, {U"₦", U"NGN"},
    };
    static constexpr CurrencyIndex<std::size(regional)> regional_by_initial(regional);
    for (auto i = regional_by_initial.first[bucket]; i; i = regional_by_initial.next[i - 1]) {
        const auto& [alias, code] = regional[i - 1];
        if (!matches(text, beginning, alias)) continue;
        at = beginning;
        if (const auto* entry = iso_currency(code, 0))
            if (const auto* currency = lookup(alias, entry); currency && at > best_end) {
                best_end = at;
                resolved = currency;
            }
    }
    at = best_end;
    if (resolved) return resolved;
    if (const auto* id = iso_currency(text, at))
        if (const auto* currency = lookup(text.substr(at, 3), id)) return currency;
    for (const auto& entry : currencies) {
        if (const auto* currency = lookup(entry.sign, &entry)) return currency;
    }
    return nullptr;
}

// Only the prefix determines the explicit label. Quantity means no label.
NumberUse number_label(std::u32string_view text, size_t start, bool colon) {
    // Explicit labels establish the reading even if surrounding words suggest a different class.
    struct Cue { std::u32string_view text; NumberUse use; };
    static constexpr Cue labels[]{
        {U"密码", NumberUse::digits}, {U"验证码", NumberUse::digits}, {U"校验码", NumberUse::digits},
        {U"核验码", NumberUse::digits}, {U"确认码", NumberUse::digits}, {U"配对码", NumberUse::digits},
        {U"取件码", NumberUse::digits}, {U"编号", NumberUse::digits},
        {U"序列号", NumberUse::digits}, {U"单号", NumberUse::digits}, {U"口令", NumberUse::digits},
        {U"pin", NumberUse::digits}, {U"password", NumberUse::digits},
        {U"passcode", NumberUse::digits}, {U"otp", NumberUse::digits}, {U"serial number", NumberUse::digits},
        {U"verification code", NumberUse::digits}, {U"confirmation code", NumberUse::digits},
        {U"access code", NumberUse::digits}, {U"security code", NumberUse::digits},
        {U"reference number", NumberUse::digits}, {U"receipt code", NumberUse::digits},
        {U"card ending in", NumberUse::digits}, {U"card ends in", NumberUse::digits},
        {U"account ending in", NumberUse::digits}, {U"account ends in", NumberUse::digits},
        {U"last four digits", NumberUse::digits},
        {U"金额", NumberUse::money}, {U"余额", NumberUse::money}, {U"应付", NumberUse::money},
        {U"实付", NumberUse::money}, {U"价格", NumberUse::money}, {U"总价", NumberUse::money},
        {U"退款", NumberUse::money}, {U"售价", NumberUse::money},
        {U"电话号码", NumberUse::phone}, {U"手机号码", NumberUse::phone}, {U"手机号", NumberUse::phone},
        {U"电话", NumberUse::phone}, {U"热线", NumberUse::phone}, {U"总机", NumberUse::phone}, {U"總機", NumberUse::phone}, {U"分机号", NumberUse::phone},
        {U"拨打", NumberUse::phone}, {U"拨号", NumberUse::phone}, {U"回拨", NumberUse::phone},
        {U"phone number", NumberUse::phone}, {U"telephone", NumberUse::phone},
        {U"support line", NumberUse::phone}, {U"business number", NumberUse::phone},
        {U"contact number", NumberUse::phone}, {U"hotline", NumberUse::phone},
        {U"call", NumberUse::phone}, {U"dial", NumberUse::phone},
        {U"比例", NumberUse::ratio}, {U"配比", NumberUse::ratio}, {U"ratio", NumberUse::ratio}, {U"稀释", NumberUse::ratio},
        {U"比分", NumberUse::score}, {U"score", NumberUse::score},
        {U"爆冷", NumberUse::score}, {U"绝杀", NumberUse::score},
        {U"击败", NumberUse::score}, {U"战胜", NumberUse::score}, {U"扳平", NumberUse::score},
        {U"倒计时", NumberUse::duration}, {U"计时器", NumberUse::duration}, {U"timer", NumberUse::duration},
        {U"countdown", NumberUse::duration}, {U"上午", NumberUse::clock}, {U"下午", NumberUse::clock},
        {U"凌晨", NumberUse::clock}, {U"时刻", NumberUse::clock}, {U"晚上", NumberUse::clock},
        {U"早上", NumberUse::clock}, {U"中午", NumberUse::clock}, {U"午夜", NumberUse::clock},
    };
    if (!start) return NumberUse::quantity;
    size_t before = start;
    while (before && (blank(text[before - 1]) || text[before - 1] == U':' || text[before - 1] == U'=')) --before;
    for (const auto filler : {U"为", U"是", U"到", U"成", U"is", U"are"}) {
        const std::u32string_view word(filler);
        if (before >= word.size() && matches(text, before - word.size(), word)
            && (!letter(word.front()) || before == word.size() || !letter(text[before - word.size() - 1]))) {
            before -= word.size();
            while (before && blank(text[before - 1])) --before;
            break;
        }
    }
    // Reject labels by the adjacent character before comparing the full
    // suffix. Keep table order for overlapping names.
    if (!before) return NumberUse::quantity;
    const auto last = lower(text[before - 1]);
    for (const auto& cue : labels) {
        if ((cue.use >= NumberUse::clock) != colon || before < cue.text.size() ||
            lower(cue.text.back()) != last) continue;
        const size_t at = before - cue.text.size();
        if (matches(text, at, cue.text) && !(at && letter(cue.text.front()) && letter(text[at - 1]))) return cue.use;
    }
    return NumberUse::quantity;
}

NumberUse number_use(std::u32string_view text, size_t start, size_t end, bool colon,
                     NumberUse fallback, float margin, bool explicit_only = false) {
    const auto label = number_label(text, start, colon);
    if (label != NumberUse::quantity) return label;
    if (explicit_only) return fallback;
    const auto learned = classify_number(text, start, end, colon);
    return learned.margin >= margin ? learned.use : fallback;
}

bool english_identifier_context(std::u32string_view text, size_t start) {
    for (auto end = start; end && start - end < 64; --end) {
        if (stop(text[end - 1])) break;
        if (end < start && letter(text[end])) continue;
        for (const auto label : {U"zip code", U"zip codes", U"postal code", U"postal codes",
                                 U"tracking number", U"tracking numbers", U"beacon", U"sku"})
            if (ends_with_word(text, end, label)) return true;
    }
    return false;
}

// A local field can survive a connector ("change the pin to ...") even
// when a trailing command biases the full window towards an amount.
bool short_identifier_label(std::u32string_view text, size_t start) {
    auto end = start;
    while (end && (blank(text[end - 1]) || text[end - 1] == U':' || text[end - 1] == U'=')) --end;
    for (const std::u32string_view link : {U"is", U"was", U"to", U"reads"}) {
        if (!ends_with_word(text, end, link)) continue;
        end -= link.size();
        while (end && blank(text[end - 1])) --end;
        break;
    }
    for (const auto label : {U"phone", U"telephone", U"extension", U"mobile", U"cell", U"fax", U"hotline",
                             U"code", U"id", U"pin", U"otp", U"password", U"passcode", U"identifier",
                             U"phone number", U"serial number", U"account number", U"mobile number",
                             U"fax number", U"telephone number", U"reference number"})
        if (ends_with_word(text, end, label)) return true;
    return false;
}

bool english_comparative_quantity(std::u32string_view text, size_t start) {
    while (start && blank(text[start - 1])) --start;
    for (const auto cue : {U"more than", U"fewer than", U"less than", U"at least", U"at most", U"a total of", U"a score of"})
        if (ends_with_word(text, start, cue)) return true;
    return false;
}

bool english_quantity_noun(std::u32string_view text, size_t at) {
    if (at >= text.size() || !letter(text[at])) return false;
    for (const std::u32string_view noun : {U"roubles", U"rouble", U"rubles", U"ruble",
                                         U"francs", U"franc", U"gulden", U"guilders", U"guilder",
                                         U"copecks", U"copeck", U"kopecks", U"kopeck",
                                         U"pages", U"page", U"chapters", U"chapter", U"copies", U"volumes"}) {
        const auto end = at + noun.size();
        if (matches(text, at, noun) && (end == text.size() || (!letter(text[end]) && !digit(text[end])))) return true;
    }
    return spelled_english_unit(text, at);
}

bool english_count_noun(std::u32string_view text, size_t start, size_t at) {
    if (at >= text.size() || !letter(text[at]) || upper_letter(text[at])) return false;
    for (const std::u32string_view modifier : {U"extra ", U"additional ", U"remaining ", U"local "}) {
        if (!matches(text, at, modifier)) continue;
        at = skip_space(text, at + modifier.size());
        break;
    }
    for (const std::u32string_view noun : {U"debtors", U"felons", U"criminals", U"writs", U"prisoners",
                                           U"passengers", U"officers", U"workers", U"residents", U"people",
                                           U"visitors", U"guests", U"participants", U"customers", U"cases", U"votes", U"seats", U"items", U"copies", U"bills",
                                           U"years", U"months", U"decades", U"centuries",
                                           U"horsemen", U"footmen", U"soldiers", U"sailors", U"hands",
                                           U"chariots", U"eggs", U"parts", U"books", U"novels", U"magazines",
                                           U"pages", U"chapters", U"volumes", U"articles", U"tickets", U"students",
                                           U"words", U"characters", U"sentences", U"paragraphs",
                                           U"homes", U"houses", U"cities", U"villages", U"towns", U"states",
                                           U"countries", U"buildings", U"schools", U"stores", U"locations"}) {
        const auto end = at + noun.size();
        if (!matches(text, at, noun) || (end < text.size() && (letter(text[end]) || digit(text[end])))) continue;
        auto before = start;
        while (before && blank(text[before - 1])) --before;
        for (const std::u32string_view link : {U"is", U"reads"}) {
            if (!ends_with_word(text, before, link)) continue;
            before -= link.size();
            while (before && blank(text[before - 1])) --before;
            break;
        }
        for (const auto field : {U"code", U"identifier", U"version", U"model", U"part", U"serial", U"batch"})
            if (ends_with_word(text, before, field)) return false;
        return true;
    }
    return false;
}

bool english_shared_quantity_suffix(std::u32string_view text, size_t suffix) {
    if (suffix < text.size() && text[suffix] == U',') suffix = skip_space(text, suffix + 1);
    const auto width = matches(text, suffix, U"or ") || matches(text, suffix, U"to ") ? 3 :
        matches(text, suffix, U"and ") ? 4 : 0;
    if (!width) return false;
    const auto start = skip_space(text, suffix + width);
    auto end = start;
    while (end < text.size() && end - start < 7 && digit(text[end])) ++end;
    if (end == start || end - start > 6 || text[start] == U'0') return false;
    if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) {
        ++end;
        while (end < text.size() && digit(text[end])) ++end;
    }
    const auto noun = skip_space(text, end);
    if (const auto* unit = measurement_unit(text, end, noun, start); unit && unit->suffix != U"in") return true;
    if (noun == end || noun >= text.size() || !letter(text[noun])) return false;
    auto currency_end = noun;
    return english_quantity_noun(text, noun) || english_count_noun(text, start, noun) ||
        currency_token(text, currency_end, false);
}

bool english_measurement_predicate(std::u32string_view text, size_t at) {
    const auto trim = [&] { while (at && blank(text[at - 1])) --at; };
    trim();
    if (ends_with_word(text, at, U"or")) {
        at -= 2;
        trim();
        if (at && text[at - 1] == U',') --at;
        trim();
        const auto previous = at;
        while (at && digit(text[at - 1])) --at;
        if (at == previous || previous - at > 6) return false;
        trim();
    }
    size_t verb = 0;
    for (const std::u32string_view cue : {U"be", U"is", U"was", U"equals", U"reached"}) {
        if (ends_with_word(text, at, cue)) {
            verb = cue.size();
            break;
        }
    }
    if (!verb) return false;
    const auto floor = at > 52 ? at - 52 : 0;
    for (auto end = at - verb; end > floor && !language_boundary(text, end - 1, true); --end) {
        if (!blank(text[end])) continue;
        for (const auto identifier : {U"model", U"code", U"serial", U"pin", U"identifier", U"device", U"sensor"})
            if (ends_with_word(text, end, identifier)) return false;
        for (const auto measurement : {U"temperature", U"pressure", U"voltage", U"resistance", U"humidity"})
            if (ends_with_word(text, end, measurement)) return true;
    }
    return false;
}

std::string join(bool english, const std::string& left, const std::string& right) {
    return left + (english ? " " : "") + right;
}

TextLanguage phone_suffix_language(std::u32string_view text, size_t end) {
    auto at = skip_space(text, end);
    for (const std::u32string_view phrase : {U"分别是", U"都是", U"是", U"为"}) {
        if (matches(text, at, phrase)) {
            at = skip_space(text, at + phrase.size());
            break;
        }
    }
    for (const std::u32string_view label : {U"电话", U"手机号码", U"手机号", U"急救电话", U"报警电话", U"火警电话", U"热线", U"紧急号码"})
        if (matches(text, at, label)) return TextLanguage::mandarin;
    for (const std::u32string_view label : {U"is a phone number", U"are phone numbers", U"are emergency numbers", U"is the hotline"}) {
        const size_t past = at + label.size();
        if (matches(text, at, label) && (past == text.size() || !letter(text[past]))) return TextLanguage::english;
    }
    return TextLanguage::unknown;
}

bool phone_alternatives(std::u32string_view text, size_t start, size_t& at, std::string_view first,
                        bool english, std::vector<TextUnit>& out) {
    if (first.size() < 2 || first.size() > 15) return false;
    size_t end = at;
    std::vector<std::string> numbers;
    for (unsigned count = 0; count < 7; ++count) {
        const auto separator = skip_space(text, end);
        if (separator == text.size() || (text[separator] != U'/' && text[separator] != U'\\')) break;
        auto next = skip_space(text, separator + 1);
        auto digits = scan_digits(text, next);
        if (digits.size() < 2 || digits.size() > 15) break;
        // Do not take the first part of a decimal or a colon time as a telephone number.
        if (next + 1 < text.size() && (text[next] == U'.' || text[next] == U':') && digit(text[next + 1])) break;
        numbers.push_back(std::move(digits));
        end = next;
    }
    if (numbers.empty()) return false;
    const auto suffix = phone_suffix_language(text, end);
    if (suffix == TextLanguage::unknown) {
        if (number_use(text, start, end, false, NumberUse::quantity, 1.65f) != NumberUse::phone) return false;
    } else {
        english = suffix == TextLanguage::english;
    }
    emit(out, english, digit_words(first, english, true));
    for (const auto& digits : numbers) {
        emit(out, english, english ? "or" : "或");
        emit(out, english, digit_words(digits, english, true));
    }
    at = end;
    return true;
}

// Only consume the separator when the whole second clock is valid.
// Preserve explicit meridiems, time zone offsets, scores and arithmetic.
std::string clock_interval(std::u32string_view text, size_t before, size_t dash, size_t& end,
                           uint64_t h, uint64_t m, bool english) {
    auto pos = skip_space(text, dash + 1);
    const auto hour = scan_digits(text, pos);
    if (hour.empty() || hour.size() > 2 || pos == text.size() || text[pos++] != U':') return {};
    const auto minute = scan_digits(text, pos);
    if (minute.size() != 2) return {};
    const auto a = number(hour), b = number(minute);
    if (a > 24 || b >= 60 || (a == 24 && b)) return {};
    const auto tail = skip_space(text, pos);
    if ((tail < text.size() && std::u32string_view(U":+-—−=*/^<>×÷").find(text[tail]) != text.npos) ||
        (pos < text.size() && letter(text[pos])) || matches(text, tail, U"am") || matches(text, tail, U"pm") ||
        matches(text, tail, U"a.m.") || matches(text, tail, U"p.m.")) return {};
    for (const auto cue : {U"subtract", U"calculate", U"compute", U"evaluate", U"utc", U"gmt",
                           U"elapsed", U"duration", U"stopwatch", U"remaining", U"timecode",
                           U"计算", U"求值", U"时长", U"耗时", U"剩余", U"用时", U"计时", U"片段"})
        if (ends_with_word(text, before, cue)) return {};
    if (matches(text, tail, U"分钟") || matches(text, tail, U"秒") ||
        matches(text, tail, U"minutes") || matches(text, tail, U"seconds")) return {};
    const auto read = [english](uint64_t hour, uint64_t minute) {
        if (!english) return zh_cardinal(hour) + "点" +
            (minute ? (minute < 10 ? "零" : "") + zh_cardinal(minute) + "分" : "");
        return en_cardinal(hour) + (minute ? (minute < 10 ? " oh " : " ") + en_cardinal(minute)
                                          : (hour > 12 || hour == 0 ? " hundred" : " o'clock"));
    };
    end = pos;
    return read(h, m) + (english ? (ends_with_word(text, before, U"between") ? " and " : " to ") : "到") + read(a, b);
}

std::string colon_reading(std::u32string_view text, size_t start, std::string_view first,
                          size_t& at, bool english) {
    size_t colon = at;
    while (colon < text.size() && blank(text[colon])) ++colon;
    if (colon == text.size() || text[colon] != U':') return {};
    size_t end = colon + 1;
    while (end < text.size() && blank(text[end])) ++end;
    const auto second = scan_digits(text, end);
    if (second.empty()) return {};

    const bool end_of_day = first == "24" && second == "00";
    const bool clock_shape = first.size() <= 2 && second.size() == 2 && (number(first) < 24 || end_of_day) && number(second) < 60;
    const auto suffix = skip_space(text, end);
    const bool duration_suffix = matches(text, suffix, U"分钟");
    const bool minute_suffix = matches(text, suffix, U"分") && !duration_suffix
        && !matches(text, suffix, U"分之") && !matches(text, suffix, U"分贝") && !matches(text, suffix, U"分组");
    bool schedule_suffix = false;
    for (const std::u32string_view cue : {U"要到", U"才到", U"到达", U"出发", U"见面", U"集合", U"开会", U"前到", U"后出发", U"才开门"}) {
        if (matches(text, suffix, cue)) { schedule_suffix = true; break; }
    }
    size_t exact_hour_end = suffix;
    if (matches(text, suffix, U"整点")) exact_hour_end += 2;
    else if (matches(text, suffix, U"整")) {
        const size_t next = suffix + 1;
        if (next == text.size() || stop(text[next]) || text[next] == U',' || blank(text[next])) exact_hour_end = next;
        for (const std::u32string_view cue : {U"到", U"见", U"出发", U"集合", U"开始", U"开会", U"开门", U"关门", U"起飞", U"发车"}) {
            if (matches(text, next, cue)) { exact_hour_end = next; break; }
        }
    }
    auto before = start;
    while (before && blank(text[before - 1])) --before;
    bool english_schedule = false;
    bool english_day_part = false;
    if (english && clock_shape) {
        for (const auto cue : {U"leaves at", U"departs at", U"arrives at", U"starts at", U"opens at",
                               U"closes at", U"lands at", U"takes off at", U"scheduled for"})
            if (ends_with_word(text, before, cue)) { english_schedule = true; break; }
        if (number(first) <= 12 && (ends_with_word(text, before, U"at") || ends_with_word(text, before, U"around") ||
                                  ends_with_word(text, before, U"by"))) {
            for (const std::u32string_view day_part : {U"in the morning", U"in the afternoon", U"in the evening", U"at night"}) {
                const auto next = suffix + day_part.size();
                if (matches(text, suffix, day_part) && (next == text.size() || !letter(text[next]))) {
                    english_day_part = true;
                    break;
                }
            }
        }
    }
    // Two complete H:MM endpoints are stronger evidence than a single
    // colon. Explicit score, ratio and countdown labels take precedence.
    if (clock_shape && suffix < text.size() &&
        (text[suffix] == U'-' || text[suffix] == U'—' || text[suffix] == U'~') &&
        number_use(text, start, end, true, NumberUse::clock, 0, true) == NumberUse::clock) {
        auto span = clock_interval(text, before, suffix, end, number(first), number(second), english);
        if (!span.empty()) {
            at = end;
            return span;
        }
    }

    // Elapsed media position and time remaining take precedence over
    // schedule verbs. Do not reinterpret scores or bare ratios as alarms.
    bool elapsed = false;
    if (!english && second.size() == 2 && number(second) < 60) {
        auto label = before;
        while (label && (blank(text[label-1]) || text[label-1] == U':' || text[label-1] == U'为' ||
                         text[label-1] == U'是')) --label;
        for (const auto cue : {U"播放到",U"已播放",U"播放进度",U"音频进度",U"视频进度",U"视频时长",
                               U"音频时长",U"剩余时长",U"还剩",U"还剩下",U"剩余时间",U"倒计时",U"耗时"})
            if (ends_with_word(text, label, cue)) { elapsed = true; break; }
        if (clock_shape && !elapsed) {
            for (const auto cue : {U"请于",U"请在",U"定于",U"定在",U"早上",U"今晚",U"今早",U"明早",U"明晚",
                                   U"凌晨",U"下午",U"晚上",U"上午",U"中午",U"闹钟",U"发车时间",U"出发时间",U"今天",U"明天",U"后天",U"每天",U"每日",U"今晚",U"每晚",U"早晨",U"次日"})
                if (ends_with_word(text, label, cue)) { schedule_suffix = true; break; }
            const bool weekday = label && std::u32string_view(U"一二三四五六日天").find(text[label - 1]) != text.npos &&
                (ends_with_word(text, label-1, U"周") || ends_with_word(text, label-1, U"星期") ||
                 ends_with_word(text, label-1, U"礼拜"));
            if (weekday || matches(text, suffix, U"的提醒") || matches(text, suffix, U"的预约") ||
                matches(text, suffix, U"的会议") || matches(text, suffix, U"的闹钟") ||
                matches(text, suffix, U"的航班") || matches(text, suffix, U"的火车") ||
                matches(text, suffix, U"的高铁") || matches(text, suffix, U"的列车") ||
                (before && (text[before-1] == U'日' || text[before-1] == U'号')) ||
                (before && (text[before-1] == U'至' || text[before-1] == U'到') &&
                 text.substr(before > 8 ? before-8 : 0, std::min(before,size_t(8))).find(U':') != text.npos))
                schedule_suffix = true;
            if (matches(text, suffix, U"到") || matches(text, suffix, U"至")) {
                auto next = skip_space(text, suffix+1);
                auto hours = scan_digits(text, next);
                if (!hours.empty() && hours.size() <= 2 && number(hours) < 24 && matches(text, next, U":"))
                    schedule_suffix = true;
            }
            if (before && (text[before-1] == U'在' || text[before-1] == U'于' || text[before-1] == U'到' ||
                           text[before-1] == U'从' ||
                           text[before-1] == U'天' || text[before-1] == U'日' || text[before-1] == U'号')) {
                for (const auto cue : {U"开灯",U"关灯",U"打开",U"关闭",U"自动",U"叫醒",U"唤醒",U"提醒",
                    U"播放",U"开机",U"关机",U"开门",U"关门",U"起床",U"启动",U"发车",U"开车",U"开始",U"结束"})
                    if (matches(text, suffix, cue)) { schedule_suffix = true; break; }
            }
        }
    }
    const auto use = duration_suffix || elapsed ? NumberUse::duration :
        clock_shape && (english_schedule || english_day_part || minute_suffix || schedule_suffix ||
                        exact_hour_end > suffix) ? NumberUse::clock :
        number_use(text, start, end, true, clock_shape ? NumberUse::clock : NumberUse::ratio, 1.1f);

    if (use == NumberUse::clock || use == NumberUse::duration) {
        if (first.size() <= 2 && second.size() <= 2 && number(second) < 60
            && (use == NumberUse::duration || number(first) < 24 || end_of_day)) {
            std::string third;
            if (end + 1 < text.size() && text[end] == U':' && digit(text[end + 1])) {
                size_t tail = end + 1;
                auto candidate = scan_digits(text, tail);
                if (candidate.size() == 2 && number(candidate) < 60) {
                    third = std::move(candidate);
                    end = tail;
                }
            }
            at = end;
            const auto a = number(first), b = number(second), c = number(third);
            if (use == NumberUse::duration) {
                if (third.empty() && duration_suffix) at = suffix + 2;
                const auto unit = [&](uint64_t amount, const char* zh, const char* singular, const char* plural) {
                    return english ? en_cardinal(amount) + " " + (amount == 1 ? singular : plural) : zh_cardinal(amount) + zh;
                };
                if (third.empty()) return join(english, unit(a, "分", "minute", "minutes"), unit(b, "秒", "second", "seconds"));
                return join(english, join(english, unit(a, "小时", "hour", "hours"), unit(b, "分", "minute", "minutes")),
                            unit(c, "秒", "second", "seconds"));
            }
            if (!third.empty()) {
                const auto second_suffix = skip_space(text, at);
                if (matches(text, second_suffix, U"秒钟")) at = second_suffix + 2;
                else if (matches(text, second_suffix, U"秒") && !matches(text, second_suffix, U"秒杀")) at = second_suffix + 1;
                if (english) {
                    const auto after = skip_space(text, end);
                    const bool clock_context = ends_with_word(text, before, U"at") ||
                        matches(text, after, U"local time") || matches(text, after, U"UTC") || matches(text, after, U"GMT");
                    if (!clock_context)
                        return en_cardinal(a) + (a == 1 ? " hour " : " hours ") + en_cardinal(b) +
                            (b == 1 ? " minute and " : " minutes and ") + en_cardinal(c) + (c == 1 ? " second" : " seconds");
                    auto clock = en_cardinal(a);
                    clock += b ? (b < 10 ? " oh " : " ") + en_cardinal(b) : " o'clock";
                    if (c) clock += " and " + en_cardinal(c) + (c == 1 ? " second" : " seconds");
                    return clock;
                }
                // A date may already have been expanded by the desktop caller.
                // Keep the same minute padding as the numeric date parser.
                const bool dated = before && (text[before - 1] == U'日' || text[before - 1] == U'号');
                return zh_cardinal(a) + "点" + (dated && b && b < 10 ? "零" : "") +
                    zh_cardinal(b) + "分" + zh_cardinal(c) + "秒";
            }
            if (minute_suffix) at = suffix + 1;
            else if (b == 0 && exact_hour_end > suffix) at = exact_hour_end;
            if (english) {
                if (!b && (matches(text, suffix, U"noon") || matches(text, suffix, U"midnight")))
                    return en_cardinal(a);
                if (!b && a >= 13 && (english_schedule || ends_with_word(text, before, U"at")))
                    return en_cardinal(a) + (english_schedule ? " hundred" : " hundred hours");
                return en_cardinal(a) + (b == 0 ? " o'clock" : (b < 10 ? " oh " : " ") + en_cardinal(b));
            }
            return zh_cardinal(a) + "点" + (b == 0 ? "整" : (b < 10 ? "零" : "") + zh_cardinal(b) + "分");
        }
        // A clock or timer cue with out-of-range minutes keeps its original punctuation.
        return {};
    }

    at = end;
    auto component = [&](std::string_view digits) {
        const auto nonzero = digits.find_first_not_of('0');
        return cardinal(nonzero == digits.npos ? std::string_view("0") : digits.substr(nonzero), english);
    };
    return component(first) + (english ? " to " : "比") + component(second);
}

// Price tags and standalone measurement ranges use the full spoken
// conjunction before the final tens/ones group ("one thousand and five").
// Preserve padded identifiers and the compact convention in running text.
std::string field_cardinal(std::string_view digits) {
    auto value = cardinal(digits, true);
    if (digits.size() < 3 || digits.size() > 15 || digits.front() == '0') return value;
    const auto tail = number(digits.substr(digits.size() - 2));
    if (tail) value.insert(value.size() - en_cardinal(tail).size(), "and ");
    return value;
}

std::string scalar_reading(std::string_view whole, std::string_view decimal, bool english, bool field = false) {
    auto value = field && english ? field_cardinal(whole) : cardinal(whole, english);
    if (!decimal.empty()) value = join(english, join(english, value, english ? "point" : "点"), digit_words(decimal, english));
    return value;
}

std::string with_unit(const std::string& value, const UnitName& unit, bool english, bool singular) {
    if (!english && unit.suffix == U"ppm") return "百万分之" + value;
    if (!english && unit.suffix == U"ppb") return "十亿分之" + value;
    return join(english, value, english ? (singular ? unit.singular : unit.plural) : unit.zh);
}

char32_t scale_letter(char32_t c) {
    if (c == U'm' || c == U'M') return U'M';
    if (c == U'k' || c == U'K') return U'K';
    return c == U'B' ? c : U'\0';
}

// Reject longer units and suffixes within identifiers before model lookup.
char32_t scale_alias(std::u32string_view text, size_t suffix) {
    if (suffix == text.size()) return 0;
    const auto alias = scale_letter(text[suffix]);
    if (!alias) return 0;
    const auto end = suffix + 1;
    if (end == text.size() || blank(text[end]) || stop(text[end]) || han(text[end]) ||
        std::u32string_view(U",;:!?)]}，、；：！？").find(text[end]) != text.npos ||
        (text[end] == U'-' && end + 1 < text.size() && letter(text[end + 1]))) return alias;
    return 0;
}

std::string scaled_count(std::string_view whole, std::string_view decimal, char32_t alias, bool english) {
    if (english) return scalar_reading(whole, decimal, true) +
        (alias == U'K' ? " thousand" : alias == U'M' ? " million" : " billion");
    // Shift the decimal point exactly, without a floating point conversion.
    const size_t shift = alias == U'K' ? 3 : alias == U'M' ? 6 : 9;
    if (whole.size() + shift <= 15 && decimal.size() <= shift) {
        auto digits = std::string(whole);
        digits.append(decimal).append(shift - decimal.size(), '0');
        return zh_cardinal(number(digits));
    }
    return scalar_reading(whole, decimal, false) + (alias == U'K' ? "千" : alias == U'M' ? "百万" : "十亿");
}

bool measurement_range(std::u32string_view text, size_t start, size_t& at, std::string_view whole,
                       std::string_view decimal, char32_t sign, const UnitName* first_unit, TextLocale locale,
                       std::vector<TextUnit>& out) {
    size_t separator = skip_space(text, at);
    const auto first_alias = separator < text.size() && (!first_unit || first_unit->suffix.size() == 1)
        ? scale_letter(text[separator]) : U'\0';
    if (!first_unit && first_alias) separator = skip_space(text, separator + 1);
    if (first_unit) separator = skip_space(text, separator + first_unit->suffix.size());
    char32_t first_rate = U'\0';
    if (!first_unit && separator < text.size() && (text[separator] == U'%' || text[separator] == U'‰')) {
        first_rate = text[separator];
        separator = skip_space(text, separator + 1);
    }
    if (separator >= text.size() || (text[separator] != U'-' && text[separator] != U'~')) return false;
    size_t end = skip_space(text, separator + 1);
    const bool negative_end = end < text.size() && (text[end] == U'-' || text[end] == U'−');
    const bool positive_end = end < text.size() && text[end] == U'+' &&
        (first_unit || first_rate || sign || text[separator] == U'~');
    if (negative_end || positive_end) end = skip_space(text, end + 1);
    const auto last = scan_whole(text, end);
    if (last.empty()) return false;
    std::string last_decimal;
    if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) {
        ++end;
        last_decimal = scan_digits(text, end);
    }
    const auto suffix = skip_space(text, end);
    // Mask both bounds together so the right noun applies to the full
    // range, including a shared suffix ("3-5M views") or two suffixes.
    if (const auto alias = scale_alias(text, suffix); alias && !sign && !negative_end && !positive_end &&
        !first_rate && (!first_unit || first_alias) && classify_scale(text, start, suffix + 1) == ScaleIntent::count) {
        const bool english = number_english(text, start, suffix + 1, locale);
        const auto left = !first_alias && english ? scalar_reading(whole, decimal, true)
            : scaled_count(whole, decimal, first_alias ? first_alias : alias, english);
        emit(out, english, left + (english ? " to " : "到") + scaled_count(last, last_decimal, alias, english));
        at = suffix + 1;
        return true;
    }
    if (first_alias && !first_unit) return false;
    const auto* unit = measurement_unit(text, end, suffix, start);
    if (!unit && !native_unit_suffix(text, suffix)) return false;
    const auto rate = suffix < text.size() ? text[suffix] : U'\0';
    const bool percent = rate == U'%' || rate == U'‰';
    if (first_rate && !percent) return false;
    const size_t past = unit ? suffix + unit->suffix.size() : percent ? suffix + 1 : end;
    const bool english = number_english(text, start, past, locale);
    auto first_value = scalar_reading(whole, decimal, english);
    auto last_value = scalar_reading(last, last_decimal, english);
    if (english && !start && past == text.size() && unit) {
        if (decimal.empty()) first_value = field_cardinal(whole);
        if (last_decimal.empty()) last_value = field_cardinal(last);
    }
    if (sign) first_value = join(english, english ? (sign == U'+' ? "plus" : "minus") : (sign == U'+' ? "正" : "负"), first_value);
    if (negative_end) last_value = join(english, english ? "minus" : "负", last_value);
    if (positive_end) last_value = join(english, english ? "plus" : "正", last_value);
    if (first_unit) first_value = with_unit(first_value, *first_unit, english, whole == "1" && decimal.empty());
    if (unit) last_value = with_unit(last_value, *unit, english, last == "1" && last_decimal.empty());
    if (percent) {
        if (english) {
            if (first_rate) first_value += first_rate == U'%' ? " percent" : " per mille";
            last_value += rate == U'%' ? " percent" : " per mille";
        }
        else {
            first_value = ((first_rate ? first_rate : rate) == U'%' ? "百分之" : "千分之") + first_value;
            last_value = (rate == U'%' ? "百分之" : "千分之") + last_value;
        }
    }
    emit(out, english, first_value + (english ? " to " : "到") + last_value);
    at = past;
    return true;
}

bool blood_pressure(std::u32string_view text, size_t start, size_t& at, std::string_view whole,
                    TextLocale locale, std::vector<TextUnit>& out) {
    const auto separator = skip_space(text, at);
    if (whole.size() > 3 || separator >= text.size() || text[separator] != U'/') return false;
    size_t next = skip_space(text, separator + 1);
    const auto lower_pressure = scan_digits(text, next);
    if (lower_pressure.empty() || lower_pressure.size() > 3) return false;
    const auto suffix = skip_space(text, next);
    const auto* unit = measurement_unit(text, next, suffix);
    const bool native = matches(text, suffix, U"毫米汞柱");
    const bool has_unit = native || (unit && unit->suffix == U"mmHg");
    if (!has_unit) {
        if (whole.size() < 2 || lower_pressure.size() < 2 || (next < text.size() && text[next] == U'/')
            || (next + 1 < text.size() && text[next] == U'.' && digit(text[next + 1]))) return false;
        size_t left = start;
        while (left && !language_boundary(text, left - 1, true)) --left;
        const auto cue = text.substr(left, start - left);
        bool labeled = cue.find(U"血压") != cue.npos;
        for (size_t pos = left; !labeled && pos + 14 <= start; ++pos) labeled = matches(text, pos, U"blood pressure");
        if (!labeled) return false;
    }
    const auto past = has_unit ? suffix + 4 : next;
    const bool english = !native && number_english(text, start, past, locale);
    auto value = cardinal(whole, english) + (english ? " over " : "比") + cardinal(lower_pressure, english);
    if (has_unit) value = native ? value + "毫米汞柱" : with_unit(value, *unit, english, false);
    emit(out, english, std::move(value));
    at = past;
    return true;
}

bool prime_measurement(std::u32string_view text, size_t start, size_t& at, std::string_view first,
                       TextLocale locale, std::vector<TextUnit>& out) {
    const auto suffix = skip_space(text, at);
    if (suffix >= text.size()) return false;
    const auto marker = text[suffix];
    const bool angular = marker == U'°';
    if (!angular && marker != U'′' && marker != U'\'') return false;
    auto end = skip_space(text, suffix + 1);
    const auto second = scan_digits(text, end);
    if (second.empty() || second.size() > 2) return false;
    end = skip_space(text, end);
    if (end >= text.size()) return false;
    if (angular ? (text[end] != U'′' && text[end] != U'\'') : (text[end] != U'″' && text[end] != U'"')) return false;
    ++end;
    std::string third;
    if (angular) {
        auto tail = skip_space(text, end);
        auto digits = scan_digits(text, tail);
        tail = skip_space(text, tail);
        if (!digits.empty() && digits.size() <= 2 && tail < text.size() && (text[tail] == U'″' || text[tail] == U'"')) {
            third = std::move(digits);
            end = tail + 1;
        }
    }
    const bool en = number_english(text, start, end, locale);
    std::string value;
    if (angular) {
        value = cardinal(first, en) + (en ? (first == "1" ? " degree " : " degrees ") : "度")
              + cardinal(second, en) + (en ? (second == "1" ? " minute" : " minutes") : "分");
        if (!third.empty()) value = join(en, value, cardinal(third, en) + (en ? (third == "1" ? " second" : " seconds") : "秒"));
    } else {
        value = cardinal(first, en) + (en ? (first == "1" ? " foot " : " feet ") : "英尺")
              + cardinal(second, en) + (en ? (second == "1" ? " inch" : " inches") : "英寸");
    }
    emit(out, en, std::move(value));
    at = end;
    return true;
}

struct Coordinate {
    std::string whole, decimal, minutes, seconds;
    std::string minute_decimal, second_decimal;
    char32_t direction = 0;
    bool native_direction = false;
};

bool latitude(char32_t direction) { return direction == U'N' || direction == U'S'; }

bool valid_coordinate(const Coordinate& value, bool is_latitude) {
    if (value.whole.empty() || value.whole.size() > 3) return false;
    const unsigned degrees = number(value.whole);
    const unsigned limit = is_latitude ? 90 : 180;
    const bool fractional = value.decimal.find_first_not_of('0') != value.decimal.npos ||
        value.minute_decimal.find_first_not_of('0') != value.minute_decimal.npos ||
        value.second_decimal.find_first_not_of('0') != value.second_decimal.npos;
    return degrees < limit || (degrees == limit && !fractional && !number(value.minutes) && !number(value.seconds));
}

bool coordinate_number(std::u32string_view text, size_t& pos, Coordinate& value) {
    value.whole = scan_digits(text, pos);
    if (value.whole.empty() || value.whole.size() > 3) return false;
    if (pos + 1 < text.size() && text[pos] == U'.' && digit(text[pos + 1])) {
        ++pos;
        value.decimal = scan_digits(text, pos);
    }
    return true;
}

bool directional_coordinate(std::u32string_view text, size_t& pos, Coordinate& value) {
    constexpr std::pair<std::u32string_view, char32_t> directions[]{
        {U"北纬", U'N'}, {U"南纬", U'S'}, {U"东经", U'E'}, {U"西经", U'W'},
        {U"北緯", U'N'}, {U"南緯", U'S'}, {U"東經", U'E'}, {U"西經", U'W'},
    };
    constexpr std::u32string_view compass = U"NSEW";
    for (const auto& [word, direction] : directions) {
        if (!matches(text, pos, word)) continue;
        value.direction = direction;
        value.native_direction = true;
        pos = skip_space(text, pos + word.size());
        break;
    }
    if (!value.direction && pos < text.size() && compass.find(text[pos]) != compass.npos) {
        value.direction = text[pos];
        pos = skip_space(text, pos + 1);
    }
    if (!coordinate_number(text, pos, value)) return false;
    const auto degree = skip_space(text, pos);
    if (degree == text.size() || (text[degree] != U'°' && !(value.native_direction && text[degree] == U'度')))
        return value.native_direction && valid_coordinate(value, latitude(value.direction));
    pos = degree + 1;
    if (value.decimal.empty()) {
        for (const auto marker : {U'′', U'″'}) {
            auto tail = skip_space(text, pos);
            auto digits = scan_digits(text, tail);
            std::string decimal;
            if (tail + 1 < text.size() && text[tail] == U'.' && digit(text[tail + 1])) {
                ++tail;
                decimal = scan_digits(text, tail);
            }
            tail = skip_space(text, tail);
            const auto ascii = marker == U'′' ? U'\'' : U'"';
            const auto native = marker == U'′' ? U'分' : U'秒';
            if (tail == text.size() || digits.empty() ||
                (text[tail] != marker && text[tail] != ascii && !(value.native_direction && text[tail] == native))) break;
            if (digits.size() > 2 || number(digits) >= 60 || !value.minute_decimal.empty()) return false;
            (marker == U'′' ? value.minutes : value.seconds) = std::move(digits);
            (marker == U'′' ? value.minute_decimal : value.second_decimal) = std::move(decimal);
            pos = tail + 1;
        }
    }
    if (!value.direction) {
        const auto suffix = skip_space(text, pos);
        if (suffix == text.size() || compass.find(text[suffix]) == compass.npos ||
            (suffix + 1 < text.size() && letter(text[suffix + 1]))) return false;
        value.direction = text[suffix];
        pos = suffix + 1;
    }
    return (pos == text.size() || (!letter(text[pos]) && !digit(text[pos]))) && valid_coordinate(value, latitude(value.direction));
}

std::string read_coordinate(const Coordinate& coordinate, bool english) {
    const auto degrees = number(coordinate.whole);
    const bool singular = degrees == 1 && coordinate.decimal.find_first_not_of('0') == coordinate.decimal.npos;
    const auto whole = std::to_string(degrees);
    auto value = scalar_reading(whole, coordinate.decimal, english);
    value += english ? (singular ? " degree" : " degrees") : "度";
    const auto add = [&](std::string_view digits, std::string_view fraction, const char* zh, const char* one, const char* many) {
        if (digits.empty()) return;
        const auto count = number(digits);
        const auto reading = scalar_reading(std::to_string(count), fraction, english);
        const bool single = count == 1 && fraction.find_first_not_of('0') == fraction.npos;
        if (english) value += " " + reading + (single ? one : many);
        else value += reading + zh;
    };
    add(coordinate.minutes, coordinate.minute_decimal, "分", " minute", " minutes");
    add(coordinate.seconds, coordinate.second_decimal, "秒", " second", " seconds");
    switch (coordinate.direction) {
        case U'N': return english ? value + " north" : "北纬" + value;
        case U'S': return english ? value + " south" : "南纬" + value;
        case U'E': return english ? value + " east" : "东经" + value;
        case U'W': return english ? value + " west" : "西经" + value;
        default: return value;
    }
}

bool english_labelled_coordinate(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]))) return false;
    const bool is_latitude = matches(text, at, U"latitude ");
    if (!is_latitude && !matches(text, at, U"longitude ")) return false;
    const auto label_end = at + (is_latitude ? 8 : 9);
    auto end = skip_space(text, label_end);
    Coordinate coordinate;
    if (!coordinate_number(text, end, coordinate) || !coordinate.decimal.empty()) return false;
    const auto minute_start = skip_space(text, end);
    if (minute_start == end) return false;
    end = minute_start;
    coordinate.minutes = scan_digits(text, end);
    if (coordinate.minutes.empty() || coordinate.minutes.size() > 2 || number(coordinate.minutes) >= 60) return false;
    if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) {
        ++end;
        coordinate.minute_decimal = scan_digits(text, end);
    }
    const auto suffix = skip_space(text, end);
    if (suffix < text.size() && std::u32string_view(U"NSEW").find(text[suffix]) != std::u32string_view::npos &&
        (suffix + 1 == text.size() || (!letter(text[suffix + 1]) && !digit(text[suffix + 1])))) {
        coordinate.direction = text[suffix];
        if (is_latitude != latitude(coordinate.direction)) return false;
        end = suffix + 1;
    } else if (suffix < text.size()) {
        const auto token = text[suffix];
        if (!stop(token) && token != U',' && token != U';' && token != U')') return false;
    }
    if (!valid_coordinate(coordinate, is_latitude)) return false;
    emit(out, true, std::string(text.begin() + at, text.begin() + label_end));
    emit(out, true, read_coordinate(coordinate, true));
    at = end;
    return true;
}

bool normalize_coordinate(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) || text[at - 1] == U'.' || text[at - 1] == U'-')) return false;
    auto end = at;
    Coordinate first, second;
    std::string altitude, altitude_decimal;
    bool altitude_minus = false;
    bool pair = false;
    bool comma = false;
    if (matches(text, at, U"geo:")) {
        end += 4;
        const auto decimal = [&](Coordinate& coordinate, char32_t positive, char32_t negative) {
            const bool minus = end < text.size() && (text[end] == U'-' || text[end] == U'−');
            end += minus;
            coordinate.direction = minus ? negative : positive;
            return coordinate_number(text, end, coordinate) && valid_coordinate(coordinate, latitude(coordinate.direction));
        };
        if (!decimal(first, U'N', U'S') || end == text.size() || text[end++] != U',') return false;
        if (!decimal(second, U'E', U'W') || (end < text.size() && (letter(text[end]) || digit(text[end])))) return false;
        if (end + 1 < text.size() && text[end] == U',') {
            auto height = end + 1;
            altitude_minus = text[height] == U'-' || text[height] == U'−';
            height += altitude_minus;
            altitude = scan_digits(text, height);
            if (!altitude.empty() && height + 1 < text.size() && text[height] == U'.' && digit(text[height + 1])) {
                ++height;
                altitude_decimal = scan_digits(text, height);
            }
            if (!altitude.empty() && (height == text.size() || !letter(text[height]))) end = height;
            else altitude.clear();
        }
        pair = comma = true;
    } else {
        if (!directional_coordinate(text, end, first)) return false;
        auto tail = skip_space(text, end);
        comma = tail < text.size() && (text[tail] == U',' || text[tail] == U'，' || text[tail] == U'、');
        if (comma) tail = skip_space(text, tail + 1);
        if (directional_coordinate(text, tail, second) && latitude(first.direction) != latitude(second.direction)) {
            end = tail;
            pair = true;
        }
    }
    const bool native = first.native_direction || (pair && second.native_direction);
    const bool english = !(native && locale == TextLocale::automatic) && number_english(text, at, end, locale);
    emit(out, english, read_coordinate(first, english));
    if (pair) {
        if (english && comma) out.push_back({TextKind::punctuation, ","});
        emit(out, english, read_coordinate(second, english));
    }
    if (!altitude.empty()) {
        auto reading = scalar_reading(altitude, altitude_decimal, english);
        if (altitude_minus) reading = join(english, english ? "minus" : "负", reading);
        const bool single = altitude == "1" && altitude_decimal.find_first_not_of('0') == altitude_decimal.npos;
        if (english) {
            out.push_back({TextKind::punctuation, ","});
            emit(out, true, "altitude " + reading + (single ? " meter" : " meters"));
        } else emit(out, false, "海拔" + reading + "米");
    }
    at = end;
    return true;
}

std::string money_reading(const Currency& currency, std::string_view whole, std::string_view decimal,
                          bool english, bool compact = false) {
    const auto first = whole.find_first_not_of('0');
    if (first != whole.npos) whole.remove_prefix(first);
    else whole = "0";
    while (!decimal.empty() && decimal.back() == '0') decimal.remove_suffix(1);
    if (decimal.size() > currency.minor_digits || (!decimal.empty() && !*currency.en_minor)) {
        return join(english, scalar_reading(whole, decimal, english, compact), english ? currency.en_plural : currency.zh);
    }
    unsigned minor = number(decimal);
    for (size_t i = decimal.size(); i < currency.minor_digits; ++i) minor *= 10;
    std::string result;
    if (whole != "0" || !minor) result = join(english, english && compact ? field_cardinal(whole) : cardinal(whole, english),
                                               english ? (whole == "1" ? currency.en : currency.en_plural) : currency.zh);
    if (!minor) return result;
    if (english) return (result.empty() ? result : result + (compact ? " " : " and ")) + en_cardinal(minor) + " "
        + (minor == 1 ? currency.en_minor : currency.en_minor_plural);
    if (&currency == &currencies[0]) {
        if (minor >= 10) result += zh_cardinal(minor / 10) + "角";
        else if (!result.empty()) result += "零";
        if (minor % 10) result += zh_cardinal(minor % 10) + "分";
        return result;
    }
    return result + zh_cardinal(minor) + currency.zh_minor;
}

struct Magnitude {
    const char* spoken;
    size_t end;
};

Magnitude magnitude(std::u32string_view text, size_t at, bool english) {
    const auto begin = skip_space(text, at);
    constexpr std::pair<std::u32string_view, const char*> en[]{
        {U"thousand", "thousand"}, {U"million", "million"}, {U"billion", "billion"}, {U"trillion", "trillion"},
    };
    if (english) {
        for (const auto& [word, spoken] : en) {
            const auto end = begin + word.size();
            if (matches(text, begin, word) && (end == text.size() || !letter(text[end]))) return {spoken, end};
        }
    } else if (begin < text.size()) {
        if (text[begin] == U'万') return {"万", begin + 1};
        if (text[begin] == U'亿') return {"亿", begin + 1};
        if (text[begin] == U'兆') return {"兆", begin + 1};
    }
    return {nullptr, at};
}

std::string currency_value(const Currency& currency, std::string_view whole, std::string_view decimal,
                           const Magnitude& scale, bool english, bool compact = false) {
    if (!scale.spoken) return money_reading(currency, whole, decimal, english, compact);
    // English magnitude names cannot simply follow a Mandarin cardinal:
    // 30 billion is 三百亿, not 三十十亿. Shift decimal digits exactly.
    if (!english) {
        const std::string_view unit(scale.spoken);
        const size_t places = unit == "千" ? 3 : unit == "百万" ? 6 : unit == "千万" ? 7 :
                              unit == "十亿" ? 9 : unit == "百亿" ? 10 : unit == "千亿" ? 11 : 0;
        if (places && whole.size() + places <= 16) {
            auto digits = std::string(whole);
            digits.append(decimal.substr(0, places));
            if (decimal.size() < places) digits.append(places - decimal.size(), '0');
            auto result = zh_cardinal(number(digits));
            if (decimal.size() > places) {
                auto fraction = decimal.substr(places);
                while (!fraction.empty() && fraction.back() == '0') fraction.remove_suffix(1);
                if (!fraction.empty()) result += "点" + digit_words(fraction, false);
            }
            return result + currency.zh;
        }
    }
    const auto value = join(english, scalar_reading(whole, decimal, english), scale.spoken);
    return join(english, value, english ? currency.en_plural : currency.zh);
}

struct AmountNumber {
    std::string whole;
    std::string decimal;
    size_t end;
    bool implicit_zero = false;
};

AmountNumber amount_number(std::u32string_view text, size_t start) {
    auto number_end = start;
    const auto first = scan_digits(text, number_end);
    AmountNumber best{first, {}, number_end};
    const auto decimal_at = [&](AmountNumber value, char32_t separator, bool require_decimal = false) {
        if (value.end + 1 < text.size() && text[value.end] == separator && digit(text[value.end + 1])) {
            ++value.end;
            value.decimal = scan_digits(text, value.end);
        }
        if ((!require_decimal || !value.decimal.empty()) && value.end > best.end) best = std::move(value);
    };
    decimal_at(best, U'.');
    if (!first.empty() && first.size() <= 3 && first.front() != '0') {
        for (const auto grouping : {U',', U'.', U'\'', U' '}) {
            AmountNumber grouped{first, {}, number_end};
            while (grouped.end + 1 < text.size() && text[grouped.end] == grouping && digit(text[grouped.end + 1])) {
                auto end = grouped.end + 1;
                const auto part = scan_digits(text, end);
                if (part.size() != 3 && !(grouping == U',' && part.size() == 2 &&
                    end + 1 < text.size() && text[end] == grouping && digit(text[end + 1]))) break;
                grouped.whole += part;
                grouped.end = end;
                if (part.size() == 3) {
                    decimal_at(grouped, grouping == U'.' ? U',' : U'.', grouping == U'.');
                }
            }
        }
    }
    decimal_at({first, {}, number_end}, U',');
    if (best.whole.empty() && !best.decimal.empty()) {
        best.whole = "0";
        best.implicit_zero = text[start] == U'.';
    }
    return best;
}

struct AmountScale {
    size_t end;
    const char* zh = nullptr;
    const char* en = nullptr;
    TextLanguage language = TextLanguage::unknown;
};

AmountScale amount_scale(std::u32string_view text, size_t at) {
    const auto begin = skip_space(text, at);
    if (begin >= text.size()) return {at};
    if (matches(text, begin, U"百万") || matches(text, begin, U"百萬")) return {begin + 2, "百万", "million"};
    if (matches(text, begin, U"千万") || matches(text, begin, U"千萬")) return {begin + 2, "千万", "ten million"};
    if (matches(text, begin, U"十亿") || matches(text, begin, U"十億")) return {begin + 2, "十亿", "billion"};
    if (matches(text, begin, U"百亿") || matches(text, begin, U"百億")) return {begin + 2, "百亿", "ten billion"};
    if (matches(text, begin, U"千亿") || matches(text, begin, U"千億")) return {begin + 2, "千亿", "hundred billion"};
    const auto c = text[begin];
    if (c == U'万' || c == U'萬') return {begin + 1, "万", "ten thousand"};
    if (c == U'亿' || c == U'億') return {begin + 1, "亿", "hundred million"};
    if (c == U'兆') return {begin + 1, "兆", "trillion"};
    struct Scale { std::u32string_view key; const char* zh; const char* en; };
    constexpr Scale scales[]{
        {U"thousand", "千", "thousand"}, {U"million", "百万", "million"},
        {U"billion", "十亿", "billion"}, {U"trillion", "兆", "trillion"},
        {U"mn", "百万", "million"}, {U"bn", "十亿", "billion"},
        {U"k", "千", "thousand"}, {U"m", "百万", "million"},
        {U"b", "十亿", "billion"}, {U"t", "兆", "trillion"},
    };
    for (const auto& scale : scales) {
        const auto end = begin + scale.key.size();
        if (matches(text, begin, scale.key) && (end == text.size() || !letter(text[end])))
            return {end, scale.zh, scale.en, scale.key.size() > 2 ? TextLanguage::english : TextLanguage::unknown};
    }
    return {at};
}

struct MoneyAmount {
    AmountNumber number;
    AmountScale scale;
    const Currency* currency;
    char32_t sign;
    size_t end;
    bool cents = false;
    TextLanguage currency_word_language = TextLanguage::unknown;
    char32_t bare_sign = 0;
};

const Currency* minor_currency_token(std::u32string_view text, size_t& at, const Currency* currency) {
    struct Alias { std::u32string_view word; unsigned currency; bool generic = false; };
    constexpr Alias aliases[]{
        {U"cents", 1, true}, {U"cent", 1, true}, {U"¢", 1, true}, {U"美分", 1}, {U"欧分", 2},
        {U"penny", 3}, {U"pence", 3}, {U"便士", 3}, {U"港仙", 4},
    };
    for (const auto& alias : aliases) {
        const size_t end = at + alias.word.size();
        if (!matches(text, at, alias.word) || (end < text.size() && letter(text[end]))) continue;
        const auto* unit = &currencies[alias.currency];
        if (currency && currency != unit &&
            (!alias.generic || std::string_view(currency->en_minor) != "cent")) return nullptr;
        at = end;
        return currency ? currency : unit;
    }
    return nullptr;
}

char32_t amount_sign(std::u32string_view text, size_t& at) {
    if (at == text.size() || (text[at] != U'+' && text[at] != U'-' && text[at] != U'−')) return 0;
    const auto sign = text[at++];
    at = skip_space(text, at);
    return sign;
}

// A detached period may separate two label fields. Only join the
// fractional digits with measurement evidence, within the same line.
size_t spaced_decimal_start(std::u32string_view text, size_t start, size_t end, bool currency = false) {
    const auto dot = skip_space(text, end);
    if (dot + 2 >= text.size() || text[dot] != U'.' || !blank(text[dot + 1])) return end;
    const auto first = skip_space(text, dot + 1);
    if (first == text.size() || !digit(text[first])) return end;
    auto tail = first + 1;
    while (tail < text.size() && digit(text[tail])) ++tail;
    if (tail - first > 8 || text.substr(end, first - end).find_first_of(U"\r\n") != text.npos) return end;
    auto left = start;
    while (left && blank(text[left - 1])) --left;
    if (left && text[left - 1] == U'.') {
        auto previous = left - 1;
        while (previous && blank(text[previous - 1])) --previous;
        if (previous && digit(text[previous - 1])) return end;
    }
    if (end - start == 4 && (text[start] == U'1' || text[start] == U'2') &&
        (ends_with_word(text, left, U"in") || ends_with_word(text, left, U"since") ||
         ends_with_word(text, left, U"from") || ends_with_word(text, left, U"until"))) return end;
    const auto next = skip_space(text, tail);
    std::u32string_view hint;
    if (currency) {
        // A new sentence can start with another quantity. Restrict
        // detached minor units to two digits with a clear right edge.
        if (tail - first != 2) return end;
        if (next < text.size() && !stop(text[next]) && text[next] != U',' &&
            text[next] != U')' && text[next] != U';') {
            auto after = next;
            while (after < text.size() && letter(text[after])) ++after;
            const auto word = text.substr(next, after - next);
            if (word != U"for" && word != U"today" && word != U"each" && word != U"per" &&
                word != U"and" && word != U"to" && word != U"on") return end;
        }
        hint = U"currency";
    }
    if (next < text.size()) {
        if (text[next] == U'%' || text[next] == U'‰') hint = U"percent";
        if (matches(text, next, U"in")) {
            const auto after = skip_space(text, next + 2);
            if (after == text.size() || text[after] == U')' || stop(text[after])) hint = U"inches";
        }
        if (text[next] == U'.') {
            const auto other = skip_space(text, next + 1);
            if (other < text.size() && digit(text[other])) return end;
        }
    }
    return infer_decimal_point(text, start, tail, hint) ? first : end;
}

MoneyAmount scan_money(std::u32string_view text, size_t start, bool currency_in_range = false) {
    if (start >= text.size()) return {{}, {}, nullptr, 0, start};
    auto at = start;
    const bool accounting = text[at] == U'(';
    if (accounting) at = skip_space(text, at + 1);
    auto sign = amount_sign(text, at);
    const auto currency_start = at;
    const bool leading_cent = at < text.size() && text[at] == U'¢';
    const auto* prefix = leading_cent ? &currencies[1] :
        at == text.size() || digit(text[at]) ? nullptr : currency_token(text, at, true);
    const bool generic_prefix = prefix && (text[currency_start] == U'$' || text[currency_start] == U'¥') &&
        at == skip_space(text, currency_start + 1);
    if (leading_cent) at = skip_space(text, at + 1);
    if (!sign && prefix) sign = amount_sign(text, at);
    auto digits = amount_number(text, at);
    if (digits.whole.empty()) return {{}, {}, nullptr, 0, start};
    if (prefix && digits.decimal.empty() && digits.end < text.size() && blank(text[digits.end])) {
        const auto first = spaced_decimal_start(text, at, digits.end, true);
        if (first != digits.end) {
            digits.end = first;
            digits.decimal = scan_digits(text, digits.end);
        }
    }
    auto scale = amount_scale(text, digits.end);
    auto suffix = skip_space(text, scale.end);
    const Currency* minor = scale.en ? nullptr : minor_currency_token(text, suffix, prefix);
    if (!minor && !prefix && !scale.en && suffix < text.size() && lower(text[suffix]) == U'p' &&
        (suffix + 1 == text.size() || (!letter(text[suffix + 1]) && !digit(text[suffix + 1])))) {
        auto context = start;
        while (context && start - context < 36 && !language_boundary(text, context - 1, true)) {
            --context;
            if (text[context] == U'£' || (matches(text, context, U"GBP") &&
                (!context || !letter(text[context - 1])) && context + 3 <= start &&
                !letter(text[context + 3]))) {
                minor = &currencies[3];
                ++suffix;
                break;
            }
        }
    }
    const auto* postfix = minor ? minor : currency_token(text, suffix, false);
    if (!prefix && !postfix && !currency_in_range && scale.en) scale = {digits.end};
    const auto* currency = prefix ? prefix : postfix;
    if (minor || (postfix && generic_prefix)) currency = postfix;
    auto end = currency && currency == postfix ? suffix : scale.end;
    if (accounting) {
        const auto close = skip_space(text, end);
        if (close == text.size() || text[close] != U')' || !currency || sign)
            return {{}, {}, nullptr, 0, start};
        sign = U'-';
        end = close + 1;
    }
    const auto suffix_start = skip_space(text, scale.end);
    auto language = TextLanguage::unknown;
    if (postfix && suffix_start < text.size()) {
        if (han(text[suffix_start])) language = TextLanguage::mandarin;
        else if ((minor || suffix_start + 3 < suffix) && letter(text[suffix_start])) language = TextLanguage::english;
    }
    if (prefix && han(text[currency_start]) && language == TextLanguage::unknown) language = TextLanguage::mandarin;
    const char32_t bare_sign = generic_prefix && !postfix ? text[currency_start] : U'\0';
    return {std::move(digits), scale, currency, sign, end, leading_cent || minor, language, bare_sign};
}

std::string render_money(const MoneyAmount& amount, bool english, bool compact = false) {
    const auto& digits = amount.number;
    std::string value;
    if (amount.cents) {
        const auto spoken = scalar_reading(digits.whole, digits.decimal, english);
        const auto& unit = *amount.currency;
        const bool singular = digits.whole == "1" && digits.decimal.find_first_not_of('0') == digits.decimal.npos;
        value = join(english, spoken, english ? (singular ? unit.en_minor : unit.en_minor_plural) : unit.zh_minor);
    } else {
        value = currency_value(*amount.currency, digits.whole, digits.decimal,
                               {english ? amount.scale.en : amount.scale.zh, amount.scale.end}, english, compact);
    }
    // Only decimals still spoken as decimals can omit the unwritten
    // zero. In particular, $.01 keeps its minor-unit reading "one cent".
    if (english && digits.implicit_zero && value.compare(0, 11, "zero point ") == 0)
        value.erase(0, 5);
    if (amount.sign) value = join(english, english ? (amount.sign == U'+' ? "plus" : "minus") :
                                                   (amount.sign == U'+' ? "正" : "负"), value);
    return value;
}

std::u32string_view mandarin_rate_unit(std::u32string_view text, size_t at) {
    constexpr std::u32string_view units[]{
        U"立方厘米", U"立方毫米", U"平方厘米", U"平方毫米", U"平方公里", U"平方千米",
        U"立方米", U"平方米", U"千瓦时", U"毫安时", U"毫米汞柱", U"毫摩尔", U"英里",
        U"公里", U"千米", U"分米", U"厘米", U"毫米", U"微米", U"纳米", U"海里", U"米",
        U"千克", U"公斤", U"毫克", U"微克", U"纳克", U"公吨", U"吨", U"克",
        U"毫升", U"分升", U"微升", U"升", U"摩尔", U"毫秒", U"微秒", U"纳秒",
        U"小时", U"分钟", U"小時", U"秒", U"周", U"天", U"月", U"年",
        U"千帕", U"帕", U"毫安", U"安培", U"毫伏", U"伏特", U"伏", U"千瓦", U"瓦",
        U"千焦", U"焦耳", U"赫兹", U"分贝", U"字节", U"比特", U"转", U"帧", U"次", U"件", U"人", U"台",
    };
    std::u32string_view best;
    for (const auto unit : units)
        if (unit.size() > best.size() && matches(text, at, unit)) best = unit;
    return best;
}

void currency_rate(std::u32string_view text, size_t& at, std::string& value, bool english) {
    const auto slash = skip_space(text, at);
    if (slash >= text.size()) return;
    size_t begin;
    if (text[slash] == U'/') begin = skip_space(text, slash + 1);
    else if (english && slash > at && matches(text, slash, U"per ") && slash + 4 < text.size())
        begin = skip_space(text, slash + 4);
    else return;
    if (!english) {
        const auto unit = mandarin_rate_unit(text, begin);
        if (!unit.empty()) {
            value += "每";
            for (const auto ch : unit) value += utf8(ch);
            at = begin + unit.size();
            return;
        }
    }
    struct Rate { std::u32string_view term; const char* en; const char* zh; };
    constexpr Rate rates[]{
        {U"month", "month", "月"}, {U"mo", "month", "月"}, {U"year", "year", "年"}, {U"yr", "year", "年"},
        {U"week", "week", "周"}, {U"wk", "week", "周"}, {U"day", "day", "天"}, {U"d", "day", "天"},
        {U"hour", "hour", "小时"}, {U"hr", "hour", "小时"}, {U"h", "hour", "小时"},
        {U"share", "share", "股"}, {U"person", "person", "人"}, {U"night", "night", "晚"},
        {U"seat", "seat", "座"}, {U"kWh", "kilowatt hour", "千瓦时"}, {U"kg", "kilogram", "千克"},
        {U"m²", "square meter", "平方米"}, {U"m2", "square meter", "平方米"},
        {U"sq. ft", "square foot", "平方英尺"},
        {U"item", "item", "件"}, {U"ticket", "ticket", "张票"}, {U"dozen", "dozen", "打"},
    };
    for (const auto& rate : rates) {
        const auto end = begin + rate.term.size();
        if (!matches(text, begin, rate.term) || (end < text.size() && letter(text[end]))) continue;
        value += english ? std::string(" per ") + rate.en : std::string("每") + rate.zh;
        at = end;
        return;
    }
    auto number_end = begin;
    const auto count = scan_digits(text, number_end);
    if (count.size() > 9) return;
    const auto unit_at = skip_space(text, number_end);
    if (unit_at == text.size() || (!count.empty() && count.front() == '0')) return;
    const auto* unit = measurement_unit(text, number_end, unit_at);
    if (!unit) return;
    const auto tail = unit_at + unit->suffix.size();
    if (tail < text.size() && (digit(text[tail]) || text[tail] == U'=')) return;
    const bool singular = count.empty() || count == "1";
    const auto* unit_name = english ? (singular ? unit->singular : unit->plural) : unit->zh;
    value += english ? " per " : "每";
    if (!count.empty()) value += cardinal(count, english) + (english ? " " : "");
    value += unit_name;
    at = tail;
}

struct CurrencyCue { char32_t sign; std::u32string_view code, word; };
constexpr CurrencyCue currency_cues[]{
    {U'¥', U"CNY", U"RMB"}, {U'¥', U"CNY", U"yuan"},
    {U'¥', U"JPY", U"Japan"}, {U'¥', U"JPY", U"Japanese"}, {U'¥', U"JPY", U"Tokyo"}, {U'¥', U"JPY", U"Osaka"},
    {U'¥', U"JPY", U"日本"}, {U'¥', U"JPY", U"东京"}, {U'¥', U"JPY", U"東京"}, {U'¥', U"JPY", U"大阪"},
    {U'¥', U"JPY", U"日元"}, {U'¥', U"JPY", U"日圆"}, {U'¥', U"CNY", U"China"}, {U'¥', U"CNY", U"Chinese"},
    {U'¥', U"CNY", U"CNY"}, {U'¥', U"CNY", U"中国"}, {U'¥', U"CNY", U"中國"}, {U'¥', U"CNY", U"人民币"},
    {U'¥', U"CNY", U"人民幣"}, {U'¥', U"CNY", U"上海"}, {U'¥', U"CNY", U"北京"},
    {U'$', U"USD", U"USD"}, {U'$', U"USD", U"U.S."}, {U'$', U"USD", U"United States"}, {U'$', U"USD", U"美元"},
    {U'$', U"USD", U"美国"}, {U'$', U"USD", U"美國"}, {U'$', U"CAD", U"CAD"}, {U'$', U"CAD", U"Canadian"},
    {U'$', U"CAD", U"Canada"}, {U'$', U"CAD", U"加拿大"}, {U'$', U"AUD", U"AUD"}, {U'$', U"AUD", U"Australian"},
    {U'$', U"AUD", U"Australia"}, {U'$', U"AUD", U"澳大利亚"}, {U'$', U"AUD", U"澳大利亞"},
    {U'$', U"NZD", U"NZD"}, {U'$', U"NZD", U"New Zealand"}, {U'$', U"NZD", U"新西兰"}, {U'$', U"NZD", U"紐西蘭"},
    {U'$', U"HKD", U"HKD"}, {U'$', U"HKD", U"Hong Kong"}, {U'$', U"HKD", U"香港"}, {U'$', U"HKD", U"港币"},
    {U'$', U"SGD", U"SGD"}, {U'$', U"SGD", U"Singapore"}, {U'$', U"SGD", U"新加坡"},
    {U'$', U"TWD", U"TWD"}, {U'$', U"TWD", U"Taiwan"}, {U'$', U"TWD", U"台湾"}, {U'$', U"TWD", U"臺灣"},
    {U'$', U"MXN", U"MXN"}, {U'$', U"MXN", U"Mexican"}, {U'$', U"MXN", U"Mexico"}, {U'$', U"MXN", U"墨西哥"},
};

const Currency* scoped_currency(std::u32string_view text, size_t start, size_t end, char32_t sign,
                                const Currency* peer) {
    if (!sign) return nullptr;
    if (peer && std::any_of(std::begin(currency_cues), std::end(currency_cues), [=](const CurrencyCue& cue) {
            return cue.sign == sign && matches(cue.code, 0, peer->iso);
        })) return peer;
    constexpr size_t window = 48;
    size_t best_distance = window + 1;
    std::u32string_view choice;
    const auto scan = [&](size_t from, size_t to, bool before) {
        for (size_t pos = from; pos < to; ++pos) {
            for (const auto& cue : currency_cues) {
                const auto past = pos + cue.word.size();
                if (cue.sign != sign || past > to || !matches(text, pos, cue.word) ||
                    (letter(cue.word.front()) && pos && letter(text[pos - 1])) ||
                    (letter(cue.word.back()) && past < text.size() && letter(text[past]))) continue;
                const auto distance = before ? to - past : pos - from;
                if (distance < best_distance) { best_distance = distance; choice = cue.code; }
                else if (distance == best_distance && choice != cue.code) choice = {};
            }
        }
    };
    auto left = start, right = end;
    while (left && start - left < window && !language_boundary(text, left - 1, true)) --left;
    while (right < text.size() && right - end < window && !language_boundary(text, right, true)) ++right;
    scan(left, start, true);
    scan(end, right, false);
    return iso_currency(choice, 0);
}

std::string english_year(std::string_view digits);

bool normalize_money(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    auto first = scan_money(text, at);
    if (first.number.whole.empty()) return false;
    const auto next = skip_space(text, first.end);
    if (!first.currency && next == at) return false;
    MoneyAmount second{{}, {}, nullptr, 0, next};
    if (next < text.size()) {
        size_t start = next;
        if (text[next] == U'-' || text[next] == U'—' || text[next] == U'~' || text[next] == U'到' || text[next] == U'至') ++start;
        else if (matches(text, next, U"to") && next + 2 < text.size() && blank(text[next + 2])) start += 2;
        if (start != next) {
            second = scan_money(text, skip_space(text, start), first.currency != nullptr);
            const auto tail = skip_space(text, second.end);
            const bool expression = tail < text.size() && (text[tail] == U'=' || text[tail] == U'+');
            const bool plain_tail = !second.currency && tail < text.size() &&
                (letter(text[tail]) || han(text[tail])) && tail == second.end;
            if (second.number.whole.empty() || expression || plain_tail) second.number.whole.clear();
        }
    }
    const bool range = !second.number.whole.empty() && (first.currency || second.currency);
    if (!first.currency && !range) return false;
    auto end = range ? second.end : first.end;
    if (first.bare_sign || second.bare_sign) {
        const auto* first_explicit = first.bare_sign ? nullptr : first.currency;
        const auto* second_explicit = second.bare_sign ? nullptr : second.currency;
        if (const auto* hint = scoped_currency(text, at, end, first.bare_sign, second_explicit)) first.currency = hint;
        if (const auto* hint = scoped_currency(text, at, end, second.bare_sign, first_explicit)) second.currency = hint;
    }
    if (range && !first.scale.en && second.scale.en && (!first.currency || !second.currency))
        first.scale = second.scale;
    if (!first.currency) first.currency = second.currency;
    if (!second.currency) second.currency = first.currency;
    auto language = first.currency_word_language == TextLanguage::unknown ? second.currency_word_language
                                                                         : first.currency_word_language;
    if (language == TextLanguage::unknown) language = first.scale.language;
    if (language != TextLanguage::unknown && locale == TextLocale::automatic) {
        const auto before = language_before(text, at, true);
        const auto after = language_after(text, end, true);
        if (before != TextLanguage::unknown) language = before;
        else if (after != TextLanguage::unknown) language = after;
    }
    // Prices often arrive as their own sentence. Inherit only from the
    // immediately preceding sentence when the amount has no prose of its own.
    if (locale == TextLocale::automatic && language == TextLanguage::unknown &&
        (end == text.size() || (end + 1 == text.size() && stop(text[end])))) {
        auto prior = at;
        while (prior && blank(text[prior - 1])) --prior;
        if (prior && stop(text[prior - 1])) language = language_before(text, prior - 1, false);
        if (!prior && matches(text, at, U"US$")) language = TextLanguage::english;
    }
    const bool english = locale == TextLocale::automatic && language != TextLanguage::unknown ?
        language == TextLanguage::english : number_english(text, at, end, locale);
    // Only plain integer fields following the word Euro can be names.
    // Currency signs, ISO codes, grouped amounts and scales remain prices.
    if (english && !range && !first.scale.en && matches(text, at, U"euro") &&
        at + 4 < end && blank(text[at + 4])) {
        const auto& digits = first.number.whole;
        const bool event = digits.size() == 4 && digits >= "1960" && digits <= "2099";
        const bool standard = digits.size() == 1 && digits[0] >= '1' && digits[0] <= '7';
        const auto start = skip_space(text, at + 4);
        if ((event || standard) && start + digits.size() == end &&
            euro_reference(text, at, end, event)) {
            emit(out, true, "Euro " + english_year(digits));
            at = end;
            return true;
        }
    }
    // A standalone unqualified yen sign in explicit English uses JPY.
    // Regional hints in sentences and explicit ISO codes keep precedence.
    if (locale == TextLocale::english && !at && !range && first.bare_sign == U'¥' &&
        (end == text.size() || (end + 1 == text.size() && stop(text[end]))))
        first.currency = iso_currency(U"JPY", 0);
    // Standalone price fields can use the compact "two pounds ten pence"
    // reading. Keep the conjunction in running prose and spoken sentences.
    const bool compact = english && !at && (end == text.size() ||
        (!range && end < text.size() && text[end] == U'/' && first.number.decimal.empty()));
    auto value = render_money(first, english, compact);
    if (english && !at && end == text.size() && !range && matches(text, at, U"US$")) {
        const auto dollar = value.find(" dollar");
        if (dollar != std::string::npos) value.insert(dollar, " US");
    }
    if (english && matches(text, at, U"US $") && language_before(text, at, true) == TextLanguage::unknown &&
        language_after(text, end, true) == TextLanguage::unknown) value.insert(0, "US ");
    if (range) value += (english ? " to " : "到") + render_money(second, english, compact);
    currency_rate(text, end, value, english);
    emit(out, english, std::move(value));
    at = end;
    return true;
}

bool normalize_exchange(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    const auto* base = iso_currency(text, at);
    if (!base) return false;
    const auto slash = skip_space(text, at + 3);
    if (slash == text.size() || text[slash] != U'/') return false;
    const auto quote_start = skip_space(text, slash + 1);
    const auto* quote = iso_currency(text, quote_start);
    if (!quote || quote == base) return false;
    auto rate_start = skip_space(text, quote_start + 3);
    if (rate_start < text.size() && (text[rate_start] == U'=' || text[rate_start] == U'@' || text[rate_start] == U':'))
        rate_start = skip_space(text, rate_start + 1);
    if (rate_start == quote_start + 3) return false;
    const auto rate = amount_number(text, rate_start);
    if (rate.whole.empty() || (rate.end < text.size() && (letter(text[rate.end]) || text[rate.end] == U'%'))) return false;
    const bool english = number_english(text, at, rate.end, locale);
    const auto name = [english](const Currency& currency) {
        if (&currency == &currencies[0]) return english ? "Chinese yuan" : "人民币";
        if (&currency == &currencies[1]) return english ? "US dollar" : "美元";
        return english ? currency.en : currency.zh;
    };
    const auto pair = std::string(name(*base)) + (english ? " to " : "兑") + name(*quote);
    emit(out, english, pair + (english ? " at " : "") + scalar_reading(rate.whole, rate.decimal, english));
    at = rate.end;
    return true;
}

bool normalize_exchange_amount(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    const auto rate = amount_number(text, at);
    const auto base_at = skip_space(text, rate.end);
    const auto* base = iso_currency(text, base_at);
    if (!base || rate.whole.empty()) return false;
    const auto connector = skip_space(text, base_at + 3);
    auto quote_at = connector;
    if (matches(text, connector, U"to ")) quote_at += 3;
    else if (connector < text.size() && text[connector] == U'兑') ++quote_at;
    else return false;
    quote_at = skip_space(text, quote_at);
    const auto* quote = iso_currency(text, quote_at);
    if (!quote || quote == base || (quote_at + 3 < text.size() && digit(text[quote_at + 3]))) return false;
    auto left = at;
    bool labeled = false;
    while (left && at - left < 48 && !language_boundary(text, left - 1, true)) {
        --left;
        labeled = matches(text, left, U"exchange rate") || matches(text, left, U"汇率") || matches(text, left, U"匯率");
        if (labeled) break;
    }
    if (!labeled) return false;
    const auto end = quote_at + 3;
    const bool english = number_english(text, at, end, locale);
    const auto name = [english](const Currency& currency, bool singular) {
        if (!english) return &currency == &currencies[0] ? "人民币" : currency.zh;
        if (&currency == &currencies[1]) return singular ? "U S dollar" : "U S dollars";
        return singular ? currency.en : currency.en_plural;
    };
    const bool singular = rate.whole == "1" && rate.decimal.find_first_not_of('0') == rate.decimal.npos;
    auto value = join(english, scalar_reading(rate.whole, rate.decimal, english), name(*base, singular));
    value += (english ? " to " : "兑") + std::string(name(*quote, false));
    emit(out, english, std::move(value));
    at = end;
    return true;
}

char32_t superscript_digit(char32_t c);

struct Exponent {
    std::string digits;
    int sign = 0;
};

Exponent read_exponent(std::u32string_view text, size_t& at, bool superscript) {
    Exponent value;
    auto pos = at;
    if (pos < text.size()) {
        const auto c = text[pos];
        if (c == (superscript ? U'⁻' : U'-') || (!superscript && c == U'−')) value.sign = -1;
        if (c == (superscript ? U'⁺' : U'+')) value.sign = 1;
        pos += value.sign != 0;
    }
    while (pos < text.size() && value.digits.size() <= 6) {
        const auto c = superscript ? superscript_digit(text[pos]) : digit(text[pos]) ? text[pos] : U'\0';
        if (!c) break;
        value.digits.push_back(static_cast<char>(c));
        ++pos;
    }
    if (value.digits.size() > 6) value.digits.clear();
    if (!value.digits.empty()) at = pos;
    return value;
}

std::string exponent_reading(const Exponent& exponent, bool english, bool scientific = false) {
    const auto count = number(exponent.digits);
    if (!scientific && !exponent.sign && count == 2) return english ? " squared" : "平方";
    if (!scientific && !exponent.sign && count == 3) return english ? " cubed" : "立方";
    const auto* sign = exponent.sign < 0 ? (english ? "negative " : "负") : exponent.sign ? (english ? "positive " : "正") : "";
    const auto value = sign + cardinal(std::to_string(count), english);
    return english ? " to the power of " + value : "的" + value + "次方";
}

bool per_unit(std::u32string_view text, size_t& at, std::string& value, bool english) {
    const auto slash = skip_space(text, at);
    if (slash >= text.size() || text[slash] != U'/') return false;
    const auto denominator = skip_space(text, slash + 1);
    if (denominator == text.size()) return false;
    if (!english) {
        const auto native = mandarin_rate_unit(text, denominator);
        if (!native.empty()) {
            value += "每";
            for (const auto ch : native) value += utf8(ch);
            at = denominator + native.size();
            return true;
        }
    }
    const auto* unit = measurement_unit(text, denominator, denominator);
    if (!unit) return false;
    const auto unit_end = denominator + unit->suffix.size();
    // Keep a denominator power attached, even if the numerator came from a Chinese unit name.
    auto end = unit_end;
    const bool caret = end < text.size() && text[end] == U'^';
    if (caret) ++end;
    const auto power = read_exponent(text, end, !caret);
    if (caret && power.digits.empty()) return false;
    if (end < text.size() && (digit(text[end]) || letter(text[end]) || text[end] == U'/')) return false;
    if (english) {
        value += std::string(" per ") + unit->singular;
        if (!power.digits.empty()) value += exponent_reading(power, true);
    } else {
        value += "每";
        if (!power.digits.empty()) {
            const auto exponent = exponent_reading(power, false);
            value += exponent == "平方" || exponent == "立方" ? exponent : exponent.substr(std::string_view("的").size());
        }
        value += unit->zh;
    }
    at = end;
    return true;
}

bool normalize_scientific(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    auto pos = at;
    const auto sign = amount_sign(text, pos);
    const auto whole = scan_digits(text, pos);
    std::string fraction;
    if (pos + 1 < text.size() && text[pos] == U'.' && digit(text[pos + 1])) {
        ++pos;
        fraction = scan_digits(text, pos);
    }
    if (whole.empty() && fraction.empty()) return false;
    auto exponent_at = skip_space(text, pos);
    if (exponent_at == text.size()) return false;
    bool superscript = false;
    if (exponent_at == pos && lower(text[exponent_at]) == U'e') ++exponent_at;
    else if (text[exponent_at] == U'×' || text[exponent_at] == U'⋅' || text[exponent_at] == U'*') {
        exponent_at = skip_space(text, exponent_at + 1);
        if (!matches(text, exponent_at, U"10")) return false;
        exponent_at += 2;
        superscript = exponent_at == text.size() || text[exponent_at] != U'^';
        if (!superscript) ++exponent_at;
    } else return false;
    const auto exponent = read_exponent(text, exponent_at, superscript);
    if (exponent.digits.empty()) return false;
    const auto unit_at = skip_space(text, exponent_at);
    const auto* unit = measurement_unit(text, exponent_at, unit_at);
    auto currency_at = unit_at;
    const auto* currency = unit ? nullptr : currency_token(text, currency_at, false);
    if (exponent_at < text.size() && letter(text[exponent_at]) && !unit && !currency) return false;
    const auto end = unit ? unit_at + unit->suffix.size() : currency ? currency_at : exponent_at;
    const bool english = number_english(text, at, end, locale);
    auto value = scalar_reading(whole.empty() ? std::string_view("0") : std::string_view(whole), fraction, english);
    if (sign) value = join(english, english ? (sign == U'+' ? "plus" : "minus") : (sign == U'+' ? "正" : "负"), value);
    value += (english ? " times ten" : "乘以十") + exponent_reading(exponent, english, true);
    if (unit) value = with_unit(value, *unit, english, false);
    if (currency) value = join(english, value, english ? currency->en_plural : currency->zh);
    emit(out, english, std::move(value));
    at = end;
    return true;
}

bool normalize_scripted_variable(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]))) return false;
    auto end = at + 1;
    std::string index;
    while (end < text.size() && index.size() < 6 && text[end] >= U'₀' && text[end] <= U'₉')
        index.push_back('0' + text[end++] - U'₀');
    const auto power = read_exponent(text, end, true);
    if (index.empty() && power.digits.empty()) return false;
    const bool english = number_english(text, at, end, locale);
    emit(out, true, utf8(text[at]));
    if (!index.empty()) emit(out, english, (english ? "subscript " : "下标") + cardinal(index, english));
    if (!power.digits.empty()) emit(out, english, exponent_reading(power, english));
    at = end;
    return true;
}

// A conjunction can continue either a calculation or a dictation.
// Share the initial cue across adjacent, complete pairs only.
bool mathematical_bars(std::u32string_view text, size_t pos, bool variable, bool comparison) {
    for (int count = 0; count < 8; ++count) {
        auto head = pos;
        while (head && (blank(text[head - 1]) || text[head - 1] == U':')) --head;
        if (head && (digit(text[head - 1]) || text[head - 1] == U'|')) return false;
        auto begin = head;
        if (head && han(text[head - 1])) {
            while (begin && head - begin < 2 && han(text[begin - 1])) --begin;
            if (head - begin == 2 && text[begin] == U'请') ++begin;
        } else {
            while (begin && head - begin < 18 && letter(text[begin - 1])) --begin;
            // In A | B | C or |a|b|c| the letters are separate cells.
            if (head - begin == 1 && !comparison) return false;
        }
        const auto cue = text.substr(begin, head - begin);
        auto prior = begin;
        while (prior && blank(text[prior - 1])) --prior;
        if (!prior || text[prior - 1] != U'|') return absolute_bars(cue, variable, comparison);
        if (!(cue == U"和" || cue == U"或" || cue == U"与" || ends_with_word(text, head, U"and") ||
              ends_with_word(text, head, U"or"))) return false;
        const auto end = prior - 1;
        if (!end) return false;
        const auto span = text.substr(end > 96 ? end - 96 : 0, std::min<size_t>(96, end));
        const auto open = span.find_last_of(U"|\r\n");
        if (open == span.npos || span[open] != U'|') return false;
        pos = end - span.size() + open;
    }
    return false;
}

bool math_operand(std::u32string_view text, size_t& at, bool english, std::vector<TextUnit>& out, unsigned depth);

bool math_sequence(std::u32string_view text, size_t& at, bool english, std::vector<TextUnit>& out,
                   bool& explicit_math, unsigned depth) {
    const auto start = skip_space(text, at);
    if (!math_operand(text, at, english, out, depth)) return false;
    if (text[start] == U'|') explicit_math = true;
    for (unsigned terms = 0; terms < 64; ++terms) {
        const size_t pos = skip_space(text, at);
        const auto* op = spoken_symbol(text.substr(pos), true);
        if (!op) break;
        size_t end = pos + op->text.size();
        const auto question = skip_space(text, end);
        if (!depth && op->text == U"=" && question < text.size() && text[question] == U'?') {
            emit(out, english, english ? "equals what" : "等于多少");
            explicit_math = true;
            at = question;
            return true;
        }
        std::vector<TextUnit> term;
        if (!math_operand(text, end, english, term, depth)) break;
        // Match the spoken form already used for Unicode superscripts.
        if (english && op->text == U"^" && end == pos + 2 &&
            (text[pos + 1] == U'2' || text[pos + 1] == U'3')) {
            emit(out, true, text[pos + 1] == U'2' ? "squared" : "cubed");
            at = end;
            explicit_math = true;
            continue;
        }
        emit(out, english, english ? op->en : op->zh);
        for (auto& unit : term) {
            if (unit.kind == TextKind::punctuation) out.push_back(std::move(unit));
            else emit(out, unit.kind == TextKind::english, std::move(unit.text));
        }
        if (!english && op->text == U"^") emit(out, false, "次方");
        explicit_math |= op->text != U"-" && op->text != U"/";
        at = end;
    }
    return true;
}

bool math_operand(std::u32string_view text, size_t& at, bool english, std::vector<TextUnit>& out, unsigned depth) {
    size_t pos = skip_space(text, at);
    if (pos == text.size() || depth >= 6) return false;
    const char32_t sign = text[pos];
    if (sign == U'+' || sign == U'-' || sign == U'−' || sign == U'±') {
        pos = skip_space(text, pos + 1);
        if (pos == text.size()) return false;
        emit(out, english, english ? (sign == U'+' ? "plus" : sign == U'±' ? "plus or minus" : "negative")
                                   : (sign == U'+' ? "正" : sign == U'±' ? "正负" : "负"));
    }
    if (text[pos] == U'|') {
        const auto rest = text.substr(pos + 1, 96);
        const auto close = rest.find_first_of(U"|\r\n");
        if (!close || close == rest.npos || rest[close] != U'|') return false;
        const auto body = rest.substr(0, close);
        const auto next = skip_space(text, pos + close + 2);
        if (next < text.size() && (digit(text[next]) || text[next] == U'|')) return false;
        const auto end = pos + close + 2;
        if (end < text.size() && letter(text[end])) return false;
        const bool comparison = next < text.size() && std::u32string_view(U"=<>≤≥≠").find(text[next]) != text.npos;
        if (!mathematical_bars(text, pos, std::any_of(body.begin(), body.end(), letter), comparison)) return false;
        size_t cursor = 0;
        bool inner_math = false;
        std::vector<TextUnit> inner;
        if (!math_sequence(body, cursor, english, inner, inner_math, depth + 1) ||
            skip_space(body, cursor) != body.size()) return false;
        const bool group = inner_math || body.find_first_of(U"+-−/", skip_space(body, 0) + 1) != body.npos;
        if (english) emit(out, true, "absolute value of");
        if (group)
            emit(out, english, english ? "open parenthesis" : "左括号");
        for (auto& unit : inner) emit(out, unit.kind == TextKind::english, std::move(unit.text));
        if (group)
            emit(out, english, english ? "close parenthesis" : "右括号");
        if (!english) emit(out, false, "的绝对值");
        pos = end;
    } else if (text[pos] == U'(') {
        emit(out, english, english ? "open parenthesis" : "左括号");
        ++pos;
        bool ignored = false;
        if (!math_sequence(text, pos, english, out, ignored, depth + 1)) return false;
        pos = skip_space(text, pos);
        if (pos >= text.size() || text[pos++] != U')') return false;
        emit(out, english, english ? "close parenthesis" : "右括号");
    } else if (text[pos] == U'√' || text[pos] == U'∛') {
        const bool cube = text[pos++] == U'∛';
        emit(out, english, english ? (cube ? "cube root of" : "square root of") : (cube ? "立方根" : "根号"));
        if (!math_operand(text, pos, english, out, depth + 1)) return false;
    } else if (text[pos] == U'π' || text[pos] == U'∞' || text[pos] == U'∅') {
        const auto* symbol = spoken_symbol(text.substr(pos++), false);
        emit(out, english, english ? symbol->en : symbol->zh);
    } else if (letter(text[pos]) && (pos + 1 == text.size() || (!letter(text[pos + 1]) && !digit(text[pos + 1])))) {
        emit(out, true, utf8(text[pos++]));
    } else {
        auto whole = scan_whole(text, pos);
        std::string decimal;
        if (pos + 1 < text.size() && text[pos] == U'.' && digit(text[pos + 1])) {
            ++pos;
            decimal = scan_digits(text, pos);
        }
        if (whole.empty() && decimal.empty()) return false;
        auto first = whole.find_first_not_of('0');
        whole = first == whole.npos ? "0" : whole.substr(first);
        auto value = scalar_reading(whole, decimal, english);
        const auto suffix = skip_space(text, pos);
        if (const auto* unit = measurement_unit(text, pos, suffix)) {
            value = with_unit(value, *unit, english, whole == "1" && decimal.empty());
            pos = suffix + unit->suffix.size();
        }
        emit(out, english, std::move(value));
    }
    const auto power = read_exponent(text, pos, true);
    if (!power.digits.empty()) emit(out, english, exponent_reading(power, english));
    at = pos;
    return true;
}

bool normalize_math(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    size_t end = at;
    bool explicit_math = false;
    std::vector<TextUnit> units;
    if (!math_sequence(text, end, false, units, explicit_math, 0)) return false;
    if (!explicit_math) {
        const auto tail = skip_space(text, end);
        if (text.substr(at, end - at).find(U'-') == text.npos ||
            (tail < text.size() && !stop(text[tail]) && text[tail] != U')')) return false;
        auto before = at;
        while (before && blank(text[before - 1])) --before;
        if (before && (text[before - 1] == U':' || text[before - 1] == U'：')) {
            --before;
            while (before && blank(text[before - 1])) --before;
        }
        constexpr std::u32string_view verbs[]{U"compute", U"calculate", U"evaluate", U"simplify", U"计算", U"求值"};
        if (!std::any_of(std::begin(verbs), std::end(verbs), [&](std::u32string_view verb) {
                return ends_with_word(text, before, verb);
            })) return false;
    }
    if (end < text.size() && letter(text[end])) return false;
    if (number_english(text, at, end, locale)) {
        end = at;
        units.clear();
        if (!math_sequence(text, end, true, units, explicit_math, 0)) return false;
    }
    for (auto& unit : units) emit(out, unit.kind == TextKind::english, std::move(unit.text));
    at = end;
    return true;
}

constexpr std::u32string_view month_names[]{
    U"january", U"february", U"march", U"april", U"may", U"june", U"july", U"august",
    U"september", U"october", U"november", U"december",
};

std::string ascii(std::u32string_view value) {
    return {value.begin(), value.end()};
}

struct DateMonth {
    unsigned value = 0;
    size_t end = 0;
};

DateMonth date_month(std::u32string_view text, size_t pos) {
    auto end = pos;
    while (end < text.size() && letter(text[end]) && end - pos <= 10) ++end;
    const auto key = text.substr(pos, end - pos);
    if (key.size() < 3) return {};
    for (unsigned i = 0; i < std::size(month_names); ++i) {
        const auto token = month_names[i];
        if (key.size() != token.size() && key.size() != 3 && !(i == 8 && key.size() == 4)) continue;
        if (!matches(text, pos, token.substr(0, key.size()))) continue;
        if (key.size() < token.size() && end < text.size() && text[end] == U'.') ++end;
        return {i + 1, end};
    }
    return {};
}

size_t date_join(std::u32string_view text, size_t at) {
    const auto next = skip_space(text, at);
    if (next < text.size() && (text[next] == U'-' || text[next] == U',')) return skip_space(text, next + 1);
    return next;
}

bool ordinal_suffix(std::u32string_view text, size_t at) {
    if (at + 2 < text.size() && letter(text[at + 2])) return false;
    for (const std::u32string_view suffix : {U"st", U"nd", U"rd", U"th"})
        if (matches(text, at, suffix)) return true;
    return false;
}

bool valid_ordinal_suffix(std::u32string_view text, size_t at, std::string_view digits) {
    if (at + 2 < text.size() && (letter(text[at + 2]) || digit(text[at + 2]))) return false;
    const auto last = digits.back();
    if (digits.size() >= 2 && digits[digits.size() - 2] == '1') return matches(text, at, U"th");
    return matches(text, at, last == '1' ? U"st" : last == '2' ? U"nd" : last == '3' ? U"rd" : U"th");
}

std::string english_year(std::string_view digits) {
    const auto year = number(digits);
    if (digits.size() == 2) return year < 10 ? digit_words(digits, true) : en_cardinal(year);
    if (year < 100 || year % 1000 < 10) return en_cardinal(year);
    const auto first = en_cardinal(year / 100);
    const auto last = year % 100;
    if (!last) return first + " hundred";
    return first + (last < 10 ? " oh " : " ") + en_cardinal(last);
}

std::string english_date_words(unsigned month, unsigned day, std::string_view year, bool day_first,
                               bool leading_article = false) {
    const auto label = ascii(month_names[month - 1]);
    auto reading = !day ? label : day_first ? (leading_article ? "" : "the ") + en_ordinal(day) + " of " + label
                                           : label + " " + en_ordinal(day);
    if (!year.empty()) reading += " " + english_year(year);
    return reading;
}

bool year_shape(std::u32string_view value) {
    return value.size() == 4 && (value.front() == U'1' || (value.front() == U'2' && value[1] == U'0'));
}

// In a coordinated phrase, read a leading age or operand as a cardinal.
// Score the year-shaped second operand before emitting either number.
bool english_short_pair(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (!at || !blank(text[at - 1]) || text[at] == U'0' || text.size() - at < 10) return false;
    auto end = at + 1;
    if (digit(text[end])) ++end;
    if (!blank(text[end])) return false;
    const auto link = skip_space(text, end);
    if (!matches(text, link, U"and ")) return false;
    const auto second = skip_space(text, link + 4);
    auto finish = second;
    const auto year = scan_digits(text, finish);
    if (!year_shape(text.substr(second, finish - second))) return false;
    const auto suffix = skip_space(text, finish);
    if (suffix < text.size() && !stop(text[suffix]) &&
        std::u32string_view(U"\"'`").find(text[suffix]) == text.npos &&
        !matches(text, suffix, U"was ") && !matches(text, suffix, U"is ") &&
        !matches(text, suffix, U"will ")) return false;
    if (suffix + 1 < text.size() && text[suffix] == U'.' && digit(text[suffix + 1])) return false;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    bool personal = false, calculation = false;
    for (auto cue : {U"he's", U"she's", U"i'm", U"he is", U"she is", U"i am", U"he was", U"she was",
                     U"i was", U"turned", U"will turn", U"son was", U"daughter was", U"brother was",
                     U"sister was", U"father was", U"mother was", U"niece was", U"nephew was"})
        personal |= ends_with_word(text, before, cue);
    for (auto cue : {U"add", U"added", U"multiply", U"multiplied", U"sum", U"compare", U"compared"})
        calculation |= ends_with_word(text, before, cue);
    if ((!personal && !calculation) || english_identifier_context(text, before)) return false;
    const auto margin = year_pair_margin(text, second, finish);
    if (personal ? margin < 32 || number(year) < 1500 : margin > -32) return false;
    emit(out, true, en_cardinal(number(ascii(text.substr(at, end - at)))) + " and " +
                    (personal ? english_year(year) : en_cardinal(number(year))));
    at = finish;
    return true;
}

bool season_of(std::u32string_view text, size_t before) {
    for (const auto season : {U"winter of", U"spring of", U"summer of", U"autumn of", U"fall of"})
        if (ends_with_word(text, before, season)) return true;
    return false;
}

bool titled_name(std::u32string_view text, size_t at) {
    for (const std::u32string_view title : {U"Dr.", U"Prof.", U"Mr.", U"Mrs.", U"Ms.", U"Rev.", U"Messrs.", U"Sir", U"Lord", U"Lady"}) {
        if (!matches(text, at, title)) continue;
        const auto name = skip_space(text, at + title.size());
        if (name > at + title.size() && name < text.size() && upper_letter(text[name])) return true;
    }
    return false;
}

bool english_sports_age_group(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (text.size() - at < 3 || text[at] == U'0' || !digit(text[at + 1]) || lower(text[at + 2]) != U's' ||
        (text.size() > at + 3 && (letter(text[at + 3]) || digit(text[at + 3])))) return false;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    if (before && text[before - 1] == U'-') --before;
    if (!ends_with_word(text, before, U"under")) return false;
    const auto age = number(ascii(text.substr(at, 2)));
    if (age <= 23 && infer_suffix_role(text, at, at + 3, SuffixRole::sport)) {
        emit(out, true, age == 20 ? "twenties" : en_cardinal(age) + "s");
        at += 3;
        return true;
    }
    const auto category = before - 5;
    auto team_end = category;
    while (team_end && blank(text[team_end - 1])) --team_end;
    auto team_word = team_end;
    while (team_word && letter(text[team_word - 1])) --team_word;
    if (team_word == team_end || !upper_letter(text[team_word])) return false;
    const auto floor = before > 60 ? before - 60 : 0;
    for (auto end = team_word; end > floor && !language_boundary(text, end - 1, true); --end) {
        if (!blank(text[end])) continue;
        if (ends_with_word(text, end, U"caps for") || ends_with_word(text, end, U"played for") ||
            ends_with_word(text, end, U"scored for") || ends_with_word(text, end, U"coached the")) {
            auto reading = en_cardinal(number(ascii(text.substr(at, 2))));
            if (reading.back() == 'y') {
                reading.pop_back();
                reading += "ies";
            } else {
                reading += "s";
            }
            emit(out, true, std::move(reading));
            at += 3;
            return true;
        }
    }
    return false;
}

// A streaming frontend may join two complete utterances with a space.
bool starts_utterance(std::u32string_view text, size_t at) {
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    return !before || text[before - 1] == U'\n' || (before < at && stop(text[before - 1]));
}

bool timeline_heading_year(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (text.size() - at < 7 || !year_shape(text.substr(at, 4)) ||
        !digit(text[at + 1]) || !digit(text[at + 2]) || !digit(text[at + 3])) return false;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    const auto colon = at + 4;
    if ((!before || stop(text[before - 1])) && text[colon] == U':' && blank(text[colon + 1])) {
        const auto body = skip_space(text, colon + 1);
        if (body < text.size() && letter(text[body])) {
            emit(out, true, english_year(ascii(text.substr(at, 4))));
            at = colon;
            return true;
        }
    }
    if (!starts_utterance(text, at)) return false;
    auto end = at + 4;
    auto sep = skip_space(text, end);
    std::string last;
    // Dated catalogue entries often start with a year and platform
    // ("1989 for the Amiga CDTV"). Require a proper name and acronym to
    // avoid treating prices or counts as years.
    if (sep > end && matches(text, sep, U"for the ") && text.size() > sep + 10 &&
        upper_letter(text[sep + 8]) && number(ascii(text.substr(at, 4))) >= 1800) {
        auto name = sep + 9;
        while (name < text.size() && letter(text[name])) ++name;
        const auto acronym = skip_space(text, name);
        if (acronym > name && acronym + 1 < text.size() &&
            upper_letter(text[acronym]) && upper_letter(text[acronym + 1])) {
            emit(out, true, english_year(ascii(text.substr(at, 4))));
            at = end;
            return true;
        }
    }
    if (sep > end && matches(text, sep, U"to ")) {
        const auto start = skip_space(text, sep + 3);
        end = start;
        last = scan_digits(text, end);
        if (!year_shape(text.substr(start, end - start)) || number(last) <= number(ascii(text.substr(at, 4)))) return false;
        sep = skip_space(text, end);
    }
    if (!matches(text, sep, U"--") && !matches(text, sep, U"—")) return false;
    const auto next = skip_space(text, sep + (text[sep] == U'-' ? 2 : 1));
    if (next >= text.size() || !upper_letter(text[next])) return false;
    auto reading = english_year(ascii(text.substr(at, 4)));
    if (!last.empty()) {
        bool career_entry = false;
        for (const auto verb : {U"reelected ", U"re-elected ", U"elected ", U"served ", U"appointed ", U"worked ", U"lived "})
            career_entry |= matches(text, next, verb);
        if (!career_entry) return false;
        reading += " to " + english_year(last);
    }
    emit(out, true, std::move(reading));
    at = end;
    return true;
}

bool career_date(std::u32string_view text, size_t before) {
    if (!before || text[before - 1] != U'.') return false;
    auto end = before - 1;
    while (end && blank(text[end - 1])) --end;
    if (ends_with_word(text, end, U"born") || ends_with_word(text, end, U"died")) return true;
    auto begin = end;
    while (begin && end - begin < 128) {
        const auto c = text[begin - 1];
        const bool initial = c == U'.' && begin >= 2 && upper_letter(text[begin - 2]) &&
            (begin == 2 || !letter(text[begin - 3]));
        if (stop(c) && !initial) break;
        --begin;
    }
    begin = skip_space(text, begin);
    for (const std::u32string_view action : {U"entered", U"joined", U"appointed", U"promoted", U"commissioned", U"elected",
                                            U"graduated", U"created an earl", U"created a baron", U"created a peer", U"general",
                                            U"lieutenant-general", U"major-general", U"inspector-general",
                                            U"lieutenant-colonel", U"commander-in-chief", U"brigadier"}) {
        const auto next = begin + action.size();
        if (next <= end && (next == end || !letter(text[next])) && matches(text, begin, action)) return true;
    }
    for (auto word = begin; word < end; ++word) {
        if (word && letter(text[word - 1])) continue;
        for (const std::u32string_view cue : {U"staff officer", U"field marshal", U"commander-in-chief", U"military academy",
                                             U"military tactics", U"cavalry", U"expeditionary force", U"quartermaster-general",
                                             U"second-lieutenant", U"artillery", U"victoria cross"}) {
            const auto next = word + cue.size();
            if (next <= end && (next == end || !letter(text[next])) && matches(text, word, cue)) return true;
        }
    }
    for (const std::u32string_view action : {U"married ", U"recalled from "}) {
        const auto subject = begin + action.size();
        if (subject < end && upper_letter(text[subject]) && matches(text, begin, action)) return true;
    }
    if ((matches(text, begin, U"lost his ") || matches(text, begin, U"lost her ")) &&
        (matches(text, begin + 9, U"wife") || matches(text, begin + 9, U"husband") ||
         matches(text, begin + 9, U"child"))) return true;
    if (matches(text, begin, U"appointment of general ") || matches(text, begin, U"appointment of colonel ")) return true;
    if (matches(text, begin, U"took part in ") && ends_with_word(text, end, U"war")) return true;
    for (const auto action : {U"headed expedition to ", U"headed an expedition to ", U"led an expedition to ", U"volunteered in the army ",
                              U"volunteered in army ", U"decorated, legion of honor", U"professor in military school"}) {
        if (matches(text, begin, action)) return true;
    }
    if (ends_with_word(text, end, U"chief of general staff") || ends_with_word(text, end, U"chief of the general staff"))
        return true;
    if (matches(text, begin, U"sent to ")) {
        auto destination = skip_space(text, begin + 8);
        for (unsigned words = 0; words < 4 && destination < end && upper_letter(text[destination]); ++words) {
            while (destination < end && letter(text[destination])) ++destination;
            destination = skip_space(text, destination);
            for (const auto action : {U"to construct barracks", U"to command the regiment",
                                      U"to govern the province", U"to organize a regiment"}) {
                if (matches(text, destination, action)) return true;
            }
        }
    }
    if (begin < end && upper_letter(text[begin]) && ends_with_word(text, end, U"campaign")) {
        auto place = begin;
        while (place < end && letter(text[place])) ++place;
        place = skip_space(text, place);
        if (place < end && upper_letter(text[place])) return true;
    }
    if (matches(text, begin, U"returned to ") && ends_with_word(text, end, U"on leave")) return true;
    if (matches(text, begin, U"sent back to ") && ends_with_word(text, end, U"major")) return true;
    return false;
}

bool news_dateline_year(std::u32string_view text, size_t before) {
    if (!before || (text[before - 1] != U',' && text[before - 1] != U'.')) return false;
    const auto end = before - 1;
    if (text[end] == U'.') {
        // A period can end a state abbreviation within an uppercase dateline.
        auto region = end;
        while (region && end - region < 5 && upper_letter(text[region - 1])) --region;
        const auto length = end - region;
        if (length < 2 || length > 4) return false;
        while (region && blank(text[region - 1])) --region;
        if (!region || text[region - 1] != U',') return false;
    }
    auto start = end;
    while (start && end - start < 96 && text[start - 1] != U'\n') --start;
    if (start && text[start - 1] != U'\n') return false;
    start = skip_space(text, start);
    for (const std::u32string_view heading : {U"ARRIVAL FROM ", U"ARRIVAL AT ", U"DEPARTURE FROM ",
                                             U"DISPATCH FROM ", U"DESPATCH FROM "}) {
        if (text.substr(start, heading.size()) != heading) continue;
        auto place = skip_space(text, start + heading.size());
        if (place >= end || !upper_letter(text[place])) return false;
        for (; place < end; ++place) {
            if (upper_letter(text[place]) || blank(text[place]) ||
                std::u32string_view(U".,'-").find(text[place]) != std::u32string_view::npos) continue;
            if (text.substr(place, 4) != U"etc." ||
                (place && letter(text[place - 1]))) return false;
            place += 3;
        }
        return true;
    }
    return false;
}

bool marginal_year(std::u32string_view text, size_t before, size_t after) {
    if (!before || text[before - 1] != U'{' || !matches(text, after, U".}")) return false;
    const auto continuation = skip_space(text, after + 2);
    return matches(text, continuation, U"no sooner had ") || matches(text, continuation, U"scarcely had ") ||
        matches(text, continuation, U"hardly had ");
}

bool graduation_years(std::u32string_view text, size_t before) {
    for (unsigned previous = 0; previous < 6; ++previous) {
        if (ends_with_word(text, before, U"classes of") || ends_with_word(text, before, U"class of")) return true;
        const auto trim = [&] { while (before && blank(text[before - 1])) --before; };
        if (ends_with_word(text, before, U"and")) {
            before -= 3;
            trim();
        } else if (!before || text[before - 1] != U',') {
            return false;
        }
        if (before && text[before - 1] == U',') {
            --before;
            trim();
        }
        if (before < 4 || !year_shape(text.substr(before - 4, 4)) ||
            !digit(text[before - 3]) || !digit(text[before - 2]) || !digit(text[before - 1]) ||
            (before > 4 && !blank(text[before - 5]))) return false;
        before -= 4;
        trim();
    }
    return false;
}

bool approximate_provenance_year(std::u32string_view text, size_t before) {
    for (const std::u32string_view qualifier : {U"about", U"around", U"circa"}) {
        if (!ends_with_word(text, before, qualifier)) continue;
        auto boundary = before - qualifier.size();
        while (boundary && blank(text[boundary - 1])) --boundary;
        if (qualifier == U"circa") return true;
        if (ends_with_word(text, boundary, U"until")) return true;
        // Provenance may present the place and approximate year as separate comma-delimited phrases.
        for (auto end = boundary; end && boundary - end < 72 && !language_boundary(text, end - 1, false); --end) {
            if (end < text.size() && letter(text[end])) continue;
            for (const auto cue : {U"made in", U"built in", U"founded in", U"published in", U"printed in",
                                   U"constructed in", U"manufactured in", U"foundry mark", U"maker's mark",
                                   U"founded by", U"first appeared", U"printed with", U"printed by",
                                   U"first proposed", U"first suggested"})
                if (ends_with_word(text, end, cue)) return true;
        }
    }
    return false;
}

bool event_year_reference(std::u32string_view text, size_t before) {
    const auto label = ends_with_word(text, before, U"those of") ? 8 :
        ends_with_word(text, before, U"that of") ? 7 : 0;
    if (!label) return false;
    // An earlier event can govern a later reference even with an intervening descriptive clause.
    const auto floor = before > 384 ? before - 384 : 0;
    for (auto pos = before - label; pos > floor && !language_boundary(text, pos - 1, false); --pos) {
        if (letter(text[pos])) continue;
        for (const auto noun : {U"measurements", U"readings", U"counts", U"totals", U"sales", U"samples",
                                U"prices", U"models", U"devices", U"identifiers", U"numbers", U"batches"})
            if (ends_with_word(text, pos, noun)) return false;
        for (const auto event : {U"eruptions", U"eruption", U"explosions", U"explosion", U"earthquakes", U"earthquake",
                                 U"elections", U"election", U"battles", U"battle", U"sieges", U"siege", U"wars", U"war",
                                 U"epidemics", U"epidemic", U"crises", U"crisis", U"rebellions", U"uprisings",
                                 U"famines", U"floods", U"invasions", U"treaties"})
            if (ends_with_word(text, pos, event)) return true;
    }
    return false;
}

bool recurring_year_aside(std::u32string_view text, size_t before) {
    if (!ends_with_word(text, before, U"in")) return false;
    auto dash = before - 2;
    while (dash && blank(text[dash - 1])) --dash;
    if (dash && text[dash - 1] == U'—') --dash;
    else if (dash >= 2 && text.substr(dash - 2, 2) == U"--") dash -= 2;
    else return false;
    const auto floor = dash > 48 ? dash - 48 : 0;
    for (auto pos = dash; pos > floor && !language_boundary(text, pos - 1, false); --pos) {
        if (!letter(text[pos]) && (ends_with_word(text, pos, U"times") || ends_with_word(text, pos, U"occasions")))
            return true;
    }
    return false;
}

bool english_year_list(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (text.size() - at < 9) return false;
    const auto first_separator = skip_space(text, at + 4);
    if (first_separator >= text.size() || (text[first_separator] != U',' &&
        (first_separator == at + 4 || (!matches(text, first_separator, U"and ") &&
                                       !matches(text, first_separator, U"or "))))) return false;
    const auto is_year = [&](size_t start) {
        if (!year_shape(text.substr(start, 4)) || !digit(text[start + 1]) ||
            !digit(text[start + 2]) || !digit(text[start + 3])) return false;
        const auto end = start + 4;
        return end == text.size() || (!letter(text[end]) && !digit(text[end]) &&
            !(text[end] == U'.' && end + 1 < text.size() && digit(text[end + 1])));
    };
    if (!is_year(at)) return false;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    // Classify the shared context of both endpoints. A plural count noun
    // after the second endpoint can govern both numbers.
    const bool article = ends_with_word(text, before, U"the") || ends_with_word(text, before, U"his") ||
                         ends_with_word(text, before, U"her") || ends_with_word(text, before, U"their") ||
                         ends_with_word(text, before, U"our") || ends_with_word(text, before, U"its") ||
                         ends_with_word(text, before, U"your") || ends_with_word(text, before, U"my");
    if (text[first_separator] != U',' && (article || ends_with_word(text, before, U"in"))) {
        const bool alternative = matches(text, first_separator, U"or ");
        const auto second = skip_space(text, first_separator + (alternative ? 3 : 4));
        if (is_year(second)) {
            const auto end = second + 4;
            const auto tail = skip_space(text, end);
            const auto role = classify_edition_year(text, at, end);
            if (article && role != EditionReading::year) return false;
            if (article || role == EditionReading::count || tail == text.size() || stop(text[tail]) || text[tail] == U';' ||
                 matches(text, tail, U"and then ") || matches(text, tail, U"before ") ||
                 matches(text, tail, U"after ") || matches(text, tail, U"while ") ||
                 matches(text, tail, U"when ")) {
                const bool code = role == EditionReading::digits;
                if (!article && !code && role != EditionReading::count && !narrative_year_pair(text, at, end)) return false;
                const auto read = [&](size_t offset) {
                    const auto field = ascii(text.substr(offset, 4));
                    if (role == EditionReading::count) return en_cardinal(number(field));
                    return code ? digit_words(field, true) : english_year(field);
                };
                emit(out, true, read(at));
                emit(out, true, alternative ? "or" : "and");
                emit(out, true, read(second));
                at = end;
                return true;
            }
        }
    }
    if (matches(text, first_separator, U"or ")) return false;
    const bool labelled = ends_with_word(text, before, U"the years") ||
        ((ends_with_word(text, before, U"years were") || ends_with_word(text, before, U"years are")) &&
         year_pair_margin(text, at, text.size()) >= 32) ||
        ends_with_word(text, before, U"in the year") || ends_with_word(text, before, U"calendar years") ||
        ends_with_word(text, before, U"years include") ||
        ends_with_word(text, before, U"dated") || ends_with_word(text, before, U"dated to");
    const bool event_reference = !labelled && (event_year_reference(text, before) ||
        ends_with_word(text, before, U"eclipses of") || ends_with_word(text, before, U"exhibitions of"));
    const bool aside = !labelled && !event_reference && recurring_year_aside(text, before);
    bool historical_period = false;
    if (!labelled && !event_reference && !aside && ends_with_word(text, before, U"during")) {
        auto predicate = before - 6;
        while (predicate && blank(text[predicate - 1])) --predicate;
        for (const auto event : {U"were burned", U"were executed", U"were exiled", U"were persecuted",
                                U"were annexed", U"were occupied", U"was besieged"}) {
            if (ends_with_word(text, predicate, event)) {
                historical_period = true;
                break;
            }
        }
    }
    bool needs_repeated_in = false;
    if (!labelled && !event_reference && !aside && !historical_period) {
        if (!ends_with_word(text, before, U"in")) return false;
        needs_repeated_in = !ends_with_word(text, before, U"occurred in") && !ends_with_word(text, before, U"notably in");
        bool chronological_context = false;
        const auto floor = before > 128 ? before - 128 : 0;
        for (auto left = before; left > floor && !language_boundary(text, left - 1, false); --left) {
            if (left < before && letter(text[left])) continue;
            for (const auto cue : {U"years", U"century", U"centuries", U"crisis", U"crises", U"war", U"wars",
                                   U"reign", U"elections", U"campaigns", U"quadrennially", U"biennially", U"annually"}) {
                if (ends_with_word(text, left, cue)) chronological_context = true;
            }
            if (chronological_context) break;
        }
        if (!chronological_context || english_identifier_context(text, before)) return false;
    }
    struct Item {
        size_t start;
        bool comma;
        bool conjunction;
        bool in;
        bool aside;
    };
    std::vector<Item> years{{at, false, false, false, false}};
    unsigned repeated_in = 0;
    auto end = at + 4;
    for (;;) {
        const auto separator = skip_space(text, end);
        const bool comma = separator < text.size() && text[separator] == U',';
        auto next = comma ? skip_space(text, separator + 1) : separator;
        const bool conjunction = (comma || separator > end) && matches(text, next, U"and ");
        if (conjunction) next = skip_space(text, next + 4);
        const bool remark = conjunction && matches(text, next, U"we might add,");
        if (remark) next = skip_space(text, next + 13);
        const bool repeated_preposition = (comma || conjunction) && matches(text, next, U"in ") &&
            ends_with_word(text, before, U"in");
        if (repeated_preposition) next = skip_space(text, next + 3);
        if ((!comma && !conjunction) || !is_year(next)) {
            if ((comma || conjunction) && next < text.size() && digit(text[next])) return false;
            break;
        }
        if (!labelled && text.substr(next, 4) <= text.substr(years.back().start, 4)) return false;
        years.push_back({next, comma, conjunction, repeated_preposition, remark});
        repeated_in += repeated_preposition;
        end = next + 4;
    }
    const auto after = skip_space(text, end);
    if (aside && (years.size() < 3 || (!matches(text, after, U"--") && !matches(text, after, U"—")) ||
        std::none_of(years.begin(), years.end(), [&](const Item& item) { return text[item.start + 2] >= U'6'; })))
        return false;
    const bool event_continues = event_reference &&
        (matches(text, after, U"when ") || matches(text, after, U"while ") || matches(text, after, U"which "));
    const bool dash = matches(text, after, U"--") || matches(text, after, U"—");
    const auto continuation = dash ? skip_space(text, after + (text[after] == U'-' ? 2 : 1)) : after;
    const bool dash_aside = dash && continuation < text.size() && letter(text[continuation]);
    if (years.size() < 2 || (needs_repeated_in && repeated_in < 2) ||
        (historical_period && ((text[at] == U'1' && text[at + 1] < U'4') || english_identifier_context(text, before))) ||
        (!aside && !event_continues && !dash_aside && after < text.size() && !stop(text[after]) &&
        std::u32string_view(U",;)]\"").find(text[after]) == std::u32string_view::npos &&
        !(labelled && (matches(text, after, U"were ") || matches(text, after, U"are "))))) return false;
    for (const auto& item : years) {
        if (item.comma) out.push_back({TextKind::punctuation, ",", true});
        if (item.conjunction) emit(out, true, "and");
        if (item.aside) {
            emit(out, true, "we might add");
            out.push_back({TextKind::punctuation, ",", true});
        }
        if (item.in) emit(out, true, "in");
        emit(out, true, english_year(ascii(text.substr(item.start, 4))));
    }
    at = end;
    return true;
}

bool family_year_pair(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (text.size() - at < 4 || !year_shape(text.substr(at, 4)) ||
        !digit(text[at + 1]) || !digit(text[at + 2]) || !digit(text[at + 3])) return false;
    const auto relation = skip_space(text, at + 4);
    if (relation == at + 4 || !matches(text, relation, U"was the ")) return false;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    if (!ends_with_word(text, before, U"of")) return false;
    auto name_end = before - 2;
    while (name_end && blank(text[name_end - 1])) --name_end;
    auto name_start = name_end;
    while (name_start && letter(text[name_start - 1])) --name_start;
    if (name_end - name_start < 2 || !upper_letter(text[name_start])) return false;
    const auto name = text.substr(name_start, name_end - name_start);
    auto article = name_start;
    while (article && blank(text[article - 1])) --article;
    if (!ends_with_word(text, article, U"the")) return false;

    for (std::u32string_view kin : {U"father", U"mother", U"son", U"daughter", U"brother", U"sister", U"uncle", U"aunt"}) {
        const auto link = relation + 8 + kin.size();
        if (!matches(text, relation + 8, kin) || !matches(text, link, U" of the ")) continue;
        const auto other = link + 8;
        if (!matches(text, other, name) || !matches(text, other + name.size(), U" of ")) return false;
        const auto second = skip_space(text, other + name.size() + 4);
        const auto end = second + 4;
        if (!year_shape(text.substr(second, 4)) ||
            !digit(text[second + 1]) || !digit(text[second + 2]) || !digit(text[second + 3])) return false;
        const auto tail = skip_space(text, end);
        if (tail < text.size() && !stop(text[tail]) && text[tail] != U',' && text[tail] != U';' && text[tail] != U')')
            return false;
        if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) return false;
        const auto first_year = ascii(text.substr(at, 4));
        const auto second_year = ascii(text.substr(second, 4));
        if (first_year == second_year || std::max(number(first_year), number(second_year)) -
            std::min(number(first_year), number(second_year)) > 125) return false;
        emit(out, true, english_year(first_year) + " " + ascii(text.substr(relation, second - relation)) +
            english_year(second_year));
        at = end;
        return true;
    }
    return false;
}

bool publication_year_context(std::u32string_view text, size_t before) {
    if (!before) return false;
    auto title_end = before;
    const bool comma = text[title_end - 1] == U',';
    if (comma) {
        --title_end;
        while (title_end && blank(text[title_end - 1])) --title_end;
    }
    if (title_end && (text[title_end - 1] == U'"' || text[title_end - 1] == U'\'' || text[title_end - 1] == U'”')) {
        const auto quote = text[--title_end];
        const auto opener = quote == U'”' ? U'“' : quote;
        if (!comma && (!title_end || text[title_end - 1] != U',')) return false;
        const auto floor = title_end > 72 ? title_end - 72 : 0;
        for (auto pos = title_end; pos > floor && !stop(text[pos - 1]); --pos) {
            if (text[pos - 1] != opener) continue;
            auto label_end = pos - 1;
            while (label_end && blank(text[label_end - 1])) --label_end;
            if (ends_with_word(text, label_end, U"author of") || ends_with_word(text, label_end, U"published as") ||
                ends_with_word(text, label_end, U"published in")) return true;
        }
        return false;
    }
    if (!comma) return false;
    auto place = title_end;
    for (unsigned words = 0; words < 4; ++words) {
        auto start = place;
        while (start && letter(text[start - 1])) --start;
        if (start == place || !upper_letter(text[start])) break;
        place = start;
        while (place && blank(text[place - 1])) --place;
        for (const auto imprint : {U"published at", U"printed at", U"printed in", U"published in",
                                    U"first published at", U"issued at"}) {
            if (ends_with_word(text, place, imprint)) return true;
        }
    }
    for (const auto publication : {U"report", U"bulletin", U"journal", U"review", U"gazette"}) {
        if (!ends_with_word(text, title_end, publication)) continue;
        const auto floor = title_end > 72 ? title_end - 72 : 0;
        for (auto pos = title_end; pos > floor && !language_boundary(text, pos - 1, true); --pos) {
            if (matches(text, pos - 1, U"(see ")) return true;
        }
    }
    return false;
}

bool edition_year_tail(std::u32string_view text, size_t end) {
    if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) return false;
    const auto after = skip_space(text, end);
    if (after == text.size() || stop(text[after]) || text[after] == U',' ||
        text[after] == U';' || text[after] == U')') return true;
    for (const auto verb : {U"is ", U"was ", U"were ", U"had ", U"appeared ", U"differs "})
        if (matches(text, after, verb)) return true;
    return false;
}

bool edition_year_context(std::u32string_view text, size_t before) {
    if (ends_with_word(text, before, U"edition of") || ends_with_word(text, before, U"printing of")) return true;
    if (!ends_with_word(text, before, U"that of")) return false;
    const auto limit = before > 96 ? before - 96 : 0;
    for (auto pos = before - 7; pos > limit && !language_boundary(text, pos - 1, false); --pos) {
        if (!letter(text[pos]) &&
            (ends_with_word(text, pos, U"years back") || ends_with_word(text, pos, U"years ago"))) return true;
        if (!blank(text[pos])) continue;
        if (!ends_with_word(text, pos, U"edition of") && !ends_with_word(text, pos, U"printing of")) continue;
        const auto start = skip_space(text, pos);
        if (start + 4 <= before && year_shape(text.substr(start, 4)) && digit(text[start + 1]) &&
            digit(text[start + 2]) && digit(text[start + 3]) && edition_year_tail(text, start + 4)) return true;
    }
    return false;
}

bool negative_person_subject(std::u32string_view text, size_t at) {
    if (!matches(text, at, U"not a single ")) return false;
    const auto noun = skip_space(text, at + 13);
    for (const std::u32string_view person : {U"person ", U"worker ", U"resident ", U"citizen ",
                                            U"member ", U"prisoner ", U"passenger ", U"officer "}) {
        if (!matches(text, noun, person)) continue;
        const auto predicate = skip_space(text, noun + person.size());
        return matches(text, predicate, U"had ") || matches(text, predicate, U"has ") ||
            matches(text, predicate, U"was ") || matches(text, predicate, U"could ");
    }
    return false;
}

bool chronological_clause_subject(std::u32string_view text, size_t at) {
    const auto predicate = [&](size_t pos) {
        for (const std::u32string_view adverb : {U"first ", U"then ", U"later ", U"again ", U"finally ",
                                               U"subsequently ", U"thereupon "}) {
            if (!matches(text, pos, adverb)) continue;
            pos = skip_space(text, pos + adverb.size());
            break;
        }
        for (const auto verb : {U"was ", U"were ", U"had ", U"has ", U"took ", U"came ", U"made ", U"wrote ",
                                U"sent ", U"went ", U"began ", U"became ", U"won ", U"found ", U"met ", U"fled ",
                                U"saw ", U"bought ", U"knew ", U"read ", U"said ", U"put ", U"left ", U"gave ",
                                U"built ", U"lost ", U"felt ", U"kept ", U"brought ", U"swept ", U"rose ", U"held "}) {
            if (matches(text, pos, verb)) return true;
        }
        auto end = pos;
        while (end < text.size() && letter(text[end])) ++end;
        return end - pos >= 4 && !upper_letter(text[pos]) && matches(text, end - 2, U"ed");
    };
    for (const std::u32string_view pronoun : {U"he ", U"she ", U"they ", U"we ", U"it ", U"this ", U"that ",
                                             U"you and I ", U"another ", U"one "}) {
        if (matches(text, at, pronoun) && predicate(skip_space(text, at + pronoun.size()))) return true;
    }
    for (const std::u32string_view possessive : {U"his ", U"her ", U"their ", U"its ", U"my ", U"our ", U"your "}) {
        if (!matches(text, at, possessive)) continue;
        auto word = skip_space(text, at + possessive.size());
        for (unsigned count = 0; count < 3; ++count) {
            auto end = word;
            while (end < text.size() && letter(text[end])) ++end;
            if (end == word) break;
            word = skip_space(text, end);
            if (predicate(word)) return true;
        }
    }
    if (matches(text, at, U"the ")) at = skip_space(text, at + 4);
    if (at >= text.size() || !upper_letter(text[at])) return false;
    for (unsigned words = 0; words < 5 && at < text.size() && upper_letter(text[at]); ++words) {
        auto end = at;
        while (end < text.size() && letter(text[end])) ++end;
        const auto word = text.substr(at, end - at);
        for (const std::u32string_view street : {U"road", U"street", U"avenue", U"drive", U"lane", U"boulevard",
                                               U"court", U"place", U"way", U"highway"}) {
            if (word.size() == street.size() && matches(word, 0, street)) return false;
        }
        if (end < text.size() && text[end] == U',') {
            const auto parenthesis = skip_space(text, end + 1);
            return matches(text, parenthesis, U"feeling ") || matches(text, parenthesis, U"fearing ") ||
                matches(text, parenthesis, U"seeing ") || matches(text, parenthesis, U"having ") ||
                matches(text, parenthesis, U"a brother of ") || matches(text, parenthesis, U"a sister of ") ||
                matches(text, parenthesis, U"a son of ") || matches(text, parenthesis, U"a daughter of ");
        }
        at = skip_space(text, end);
        if (matches(text, at, U"of ")) at = skip_space(text, at + 3);
        if (matches(text, at, U"and ")) {
            const auto coordinated = skip_space(text, at + 4);
            if (coordinated < text.size() && upper_letter(text[coordinated])) at = coordinated;
        }
    }
    return predicate(at);
}

bool event_noun_year(std::u32string_view text, size_t before, size_t after, bool date_end) {
    constexpr std::u32string_view events[]{U"accident", U"battle", U"conflict", U"crisis", U"earthquake", U"election", U"epidemic",
        U"eruption", U"explosion", U"famine", U"flood", U"hurricane", U"invasion", U"revolt", U"riots", U"siege"};
    const auto determiner = [&](size_t pos) {
        while (pos && blank(text[pos - 1])) --pos;
        return ends_with_word(text, pos, U"the") || ends_with_word(text, pos, U"this") ||
            ends_with_word(text, pos, U"that");
    };
    const auto noun_after = [&](std::u32string_view noun) {
        const auto end = after + noun.size();
        if (!matches(text, after, noun) || (end < text.size() && (letter(text[end]) || digit(text[end])))) return false;
        const auto suffix = skip_space(text, end);
        for (const std::u32string_view head : {U"claims", U"victims", U"cases", U"reports", U"survivors", U"deaths",
                                              U"records", U"drills", U"simulations"}) {
            const auto past = suffix + head.size();
            if (matches(text, suffix, head) && (past == text.size() || !letter(text[past]))) return false;
        }
        return true;
    };
    if (determiner(before) && std::any_of(std::begin(events), std::end(events), noun_after)) return true;
    if (!ends_with_word(text, before, U"of")) return false;
    auto noun_end = before - 2;
    while (noun_end && blank(text[noun_end - 1])) --noun_end;
    for (const auto noun : events) {
        if (!ends_with_word(text, noun_end, noun)) continue;
        if (date_end || matches(text, after, U"which ") || matches(text, after, U"that ")) return true;
        for (const auto action : {U"took ", U"takes ", U"struck ", U"destroyed ", U"caused ", U"broke ", U"started ", U"ended ",
                                  U"spread ", U"injured ", U"changed ", U"forced ", U"left ", U"was ", U"were "}) {
            if (matches(text, after, action)) return true;
        }
    }
    if (matches(text, after, U"was ") && ends_with_word(text, noun_end, U"fort") && determiner(noun_end - 4))
        return true;
    return false;
}

bool calendar_frame(std::u32string_view text, size_t before) {
    const auto floor = before > 240 ? before - 240 : 0;
    for (auto end = before; end > floor && !stop(text[end - 1]); --end) {
        if (end < text.size() && letter(text[end])) continue;
        for (const auto period : {U"century", U"his reign", U"her reign",
                                  U"the previous decade", U"the previous year", U"the following year"}) {
            if (ends_with_word(text, end, period)) return true;
        }
    }
    return false;
}

bool chronological_count_subject(std::u32string_view text, size_t year, size_t subject) {
    if (!english_count_noun(text, year, subject)) return false;
    auto next = subject;
    while (next < text.size() && letter(text[next])) ++next;
    next = skip_space(text, next);
    const auto finite_verb = [&](size_t at) {
        return matches(text, at, U"were ") || matches(text, at, U"had ") || matches(text, at, U"passed ") ||
            matches(text, at, U"arrived ") || matches(text, at, U"returned ");
    };
    if (finite_verb(next)) return true;
    // A participial modifier can separate the subject from its finite verb.
    const auto modifier = next;
    while (next < text.size() && letter(text[next])) ++next;
    if (next - modifier < 6 || !matches(text, next - 3, U"ing")) return false;
    const auto limit = std::min(text.size(), next + 56);
    for (; next < limit && !stop(text[next]) && text[next] != U';'; ++next) {
        if (text[next] == U',') return finite_verb(skip_space(text, next + 1));
        if (blank(text[next]) && finite_verb(skip_space(text, next))) return true;
    }
    return false;
}

bool biographical_year_after_place(std::u32string_view text, size_t before, bool allow_pair = true) {
    auto word_end = before - 2;
    while (word_end && blank(text[word_end - 1])) --word_end;
    for (unsigned words = 0; words < 4; ++words) {
        auto word_start = word_end;
        while (word_start && letter(text[word_start - 1])) --word_start;
        if (word_start == word_end || !upper_letter(text[word_start])) return false;
        word_end = word_start;
        while (word_end && blank(text[word_end - 1])) --word_end;
        for (const auto event : {U"born in", U"died in", U"crowned at", U"buried at", U"discovered at",
                                 U"analysis made at", U"published at", U"printed at", U"studied law at",
                                 U"studied medicine at", U"studied at", U"taught at", U"enrolled at"}) {
            if (ends_with_word(text, word_end, event)) return true;
        }
        if (allow_pair && ends_with_word(text, word_end, U"and in")) {
            auto prior = word_end - 6;
            while (prior && blank(text[prior - 1])) --prior;
            if (prior && text[prior - 1] == U',') --prior;
            while (prior && blank(text[prior - 1])) --prior;
            if (prior < 4 || !year_shape(text.substr(prior - 4, 4)) || !digit(text[prior - 3]) ||
                !digit(text[prior - 2]) || !digit(text[prior - 1])) return false;
            prior -= 4;
            while (prior && blank(text[prior - 1])) --prior;
            return ends_with_word(text, prior, U"in") && biographical_year_after_place(text, prior, false);
        }
    }
    return false;
}

bool english_number_alternative(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (text[at] == U'0' || (at && (letter(text[at - 1]) || digit(text[at - 1]) ||
                                   text[at - 1] == U'.' || text[at - 1] == U'_'))) return false;
    auto end = at + 1;
    while (end < text.size() && end - at <= 6 && digit(text[end])) ++end;
    if (end - at > 6 || end == text.size() || !blank(text[end])) return false;
    const auto connector = skip_space(text, end);
    const std::u32string_view conjunction = matches(text, connector, U"or ") ? U"or" :
        matches(text, connector, U"to ") ? U"to" : matches(text, connector, U"and ") ? U"and" : U"";
    if (conjunction.empty()) return false;
    const auto second_start = skip_space(text, connector + conjunction.size());
    if (second_start == text.size() || !digit(text[second_start]) || text[second_start] == U'0') return false;
    const auto first = text.substr(at, end - at);
    end = second_start + 1;
    while (end < text.size() && end - second_start <= 6 && digit(text[end])) ++end;
    if (end - second_start > 6 || end == text.size() || !blank(text[end])) return false;
    const auto second = text.substr(second_start, end - second_start);
    const auto subject = skip_space(text, end);
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    const bool clock_alternative = conjunction == U"or" && first.size() <= 2 && second.size() <= 2 &&
        ends_with_word(text, before, U"at") && (matches(text, subject, U"he ") || matches(text, subject, U"she ") ||
        matches(text, subject, U"they ") || matches(text, subject, U"we ") || matches(text, subject, U"it ")) &&
        chronological_clause_subject(text, subject);
    if (!clock_alternative) {
        const auto counts_per_group = [&](std::u32string_view phrase) {
            const auto past = subject + phrase.size();
            return matches(text, subject, phrase) && (past == text.size() || (!letter(text[past]) && !digit(text[past])));
        };
        constexpr std::u32string_view distribution[]{
            U"on each side", U"on either side", U"at each end", U"per side",
            U"in each row", U"per row", U"in each group",
        };
        if (!std::any_of(std::begin(distribution), std::end(distribution), counts_per_group)) return false;
        auto label = before;
        while (label && (blank(text[label - 1]) || text[label - 1] == U':' || text[label - 1] == U'=')) --label;
        for (auto link : {std::u32string_view(U"is"), std::u32string_view(U"are")}) {
            if (!ends_with_word(text, label, link)) continue;
            label -= link.size();
            while (label && blank(text[label - 1])) --label;
            break;
        }
        for (auto word : {U"extension", U"extensions", U"channel", U"channels", U"room", U"rooms", U"model",
                          U"models", U"code", U"codes", U"serial", U"version", U"part number", U"id", U"ids"})
            if (ends_with_word(text, label, word)) return false;
        if (english_identifier_context(text, at) ||
            number_use(text, at, end, false, NumberUse::quantity, 0.f, true) != NumberUse::quantity) return false;
    }
    const auto first_value = number(ascii(first)), second_value = number(ascii(second));
    if (clock_alternative && (first_value > 23 || second_value > 23)) return false;
    emit(out, true, en_cardinal(first_value) + " " + ascii(conjunction) + " " + en_cardinal(second_value));
    at = end;
    return true;
}

bool paired_life_dates(std::u32string_view text, size_t before, size_t start, size_t end, bool birth_first) {
    const auto valid_pair = [](std::u32string_view born, std::u32string_view died) {
        if (!year_shape(born) || !year_shape(died) || !std::all_of(born.begin(), born.end(), digit) ||
            !std::all_of(died.begin(), died.end(), digit)) return false;
        const auto first = number(ascii(born)), second = number(ascii(died));
        return first <= second && second - first <= 125;
    };
    const auto at_end = [&](size_t pos) {
        pos = skip_space(text, pos);
        return pos == text.size() || stop(text[pos]) || text[pos] == U')' || text[pos] == U']' || text[pos] == U',';
    };
    const auto current = text.substr(start, end - start);
    if (birth_first) {
        auto next = skip_space(text, end);
        if (next < text.size() && (text[next] == U',' || text[next] == U';')) next = skip_space(text, next + 1);
        if (!matches(text, next, U"died ") && !matches(text, next, U"died:")) return false;
        const auto death = skip_space(text, next + 5);
        return death + 4 <= text.size() && at_end(death + 4) && valid_pair(current, text.substr(death, 4));
    }
    if (!at_end(end)) return false;
    auto prior = before - 4;
    while (prior && blank(text[prior - 1])) --prior;
    if (prior && (text[prior - 1] == U',' || text[prior - 1] == U';')) --prior;
    while (prior && blank(text[prior - 1])) --prior;
    if (prior < 4) return false;
    auto label_end = prior - 4;
    while (label_end && blank(text[label_end - 1])) --label_end;
    if (label_end && text[label_end - 1] == U':') --label_end;
    while (label_end && blank(text[label_end - 1])) --label_end;
    return ends_with_word(text, label_end, U"born") && valid_pair(text.substr(prior - 4, 4), current);
}

bool travel_destination_year(std::u32string_view text, size_t before) {
    auto place = before - 2;  // The caller matched "in".
    while (place && blank(text[place - 1])) --place;
    const auto travel_verb = [&](size_t end) {
        while (end && blank(text[end - 1])) --end;
        if (ends_with_word(text, end, U"the")) {
            end -= 3;
            while (end && blank(text[end - 1])) --end;
        }
        for (const auto event : {U"visited", U"returned to", U"traveled to", U"travelled to",
                                 U"moved to", U"arrived in", U"arrived at", U"sailed to", U"landed in"}) {
            if (ends_with_word(text, end, event)) return true;
        }
        return false;
    };
    for (std::u32string_view destination : {U"this country", U"that country", U"the country", U"this city",
                                           U"the city", U"the capital", U"the island", U"the region"}) {
        if (ends_with_word(text, place, destination)) return travel_verb(place - destination.size());
    }
    if (ends_with_word(text, place, U"returned home")) return true;
    for (unsigned words = 0; place && words < 4; ++words) {
        const auto end = place;
        while (place && letter(text[place - 1])) --place;
        if (place == end || !upper_letter(text[place])) return false;
        if (travel_verb(place)) return true;
        while (place && blank(text[place - 1])) --place;
    }
    return false;
}

size_t saint_day_start(std::u32string_view text, size_t end) {
    if (!ends_with_word(text, end, U"Day")) return text.npos;
    auto name_end = end - 3;
    while (name_end && blank(text[name_end - 1])) --name_end;
    if (name_end == end - 3 || !ends_with_word(text, name_end, U"'s")) return text.npos;
    auto name = name_end - 2;
    while (name && letter(text[name - 1])) --name;
    if (name == name_end - 2 || !upper_letter(text[name])) return text.npos;
    auto prefix_end = name;
    while (prefix_end && blank(text[prefix_end - 1])) --prefix_end;
    if (prefix_end == name) return text.npos;
    if (ends_with_word(text, prefix_end, U"St.")) return prefix_end - 3;
    if (ends_with_word(text, prefix_end, U"Saint")) return prefix_end - 5;
    return text.npos;
}

bool correspondence_year(std::u32string_view text, size_t before, size_t after) {
    if (!ends_with_word(text, before, U"in")) return false;
    constexpr std::u32string_view predicates[]{U"contained ", U"stated ", U"reported ", U"described ",
        U"mentioned ", U"confirmed ", U"noted ", U"explained ", U"recorded ", U"said "};
    if (!std::any_of(std::begin(predicates), std::end(predicates),
            [&](std::u32string_view verb) { return matches(text, after, verb); })) return false;

    auto name = before - 2;
    while (name && blank(text[name - 1])) --name;
    for (unsigned words = 0; name && words < 4; ++words) {
        const auto end = name;
        if (text[name - 1] == U'.') --name;
        const auto word_end = name;
        while (name && letter(text[name - 1])) --name;
        if (name == word_end || !upper_letter(text[name])) return false;
        if (end != word_end && word_end - name > 1 && !titled_name(text, name)) return false;
        auto label = name;
        while (label && blank(text[label - 1])) --label;
        for (const auto cue : {U"letter from", U"dispatch from", U"report from", U"letter to",
                               U"diary entry by", U"letter by"}) {
            if (ends_with_word(text, label, cue)) return true;
        }
        name = label;
    }
    return false;
}

bool located_event_year(std::u32string_view text, size_t before, size_t after) {
    const bool meeting_predicate = matches(text, after, U"was ") || matches(text, after, U"that ") ||
        matches(text, after, U"resolved ") || matches(text, after, U"adopted ");
    bool historical_predicate = false;
    for (const std::u32string_view predicate : {U"began", U"ended", U"broke out", U"spread",
                                              U"started", U"took place", U"occurred"}) {
        const auto end = after + predicate.size();
        if (matches(text, after, predicate) && (end == text.size() || (!letter(text[end]) && !digit(text[end])))) {
            historical_predicate = true;
            break;
        }
    }
    if (!meeting_predicate && !historical_predicate) return false;
    const auto named_event = [&](size_t at) {
        for (std::u32string_view event : {U"meeting", U"congress", U"conference", U"convention", U"assembly"}) {
            if (!ends_with_word(text, at, event)) continue;
            auto end = at - event.size();
            while (end && blank(text[end - 1])) --end;
            auto name = end;
            while (name && letter(text[name - 1])) --name;
            return end - name > 1 && upper_letter(text[name]) &&
                !ends_with_word(text, end, U"the");
        }
        return false;
    };
    if (meeting_predicate && named_event(before)) return true;
    for (unsigned words = 0; before && words < 4; ++words) {
        const auto end = before;
        while (before && letter(text[before - 1])) --before;
        if (before == end || !upper_letter(text[before])) return false;
        while (before && blank(text[before - 1])) --before;
        const bool at_place = ends_with_word(text, before, U"at");
        if (at_place || ends_with_word(text, before, U"in")) {
            before -= 2;
            while (before && blank(text[before - 1])) --before;
            if (at_place && meeting_predicate && named_event(before)) return true;
            if (historical_predicate) {
                for (const auto event : {U"revolution", U"rebellion", U"uprising", U"war", U"campaign", U"epidemic", U"census"})
                    if (ends_with_word(text, before, event)) return true;
            }
            return false;
        }
    }
    return false;
}

bool caption_year(std::u32string_view text, size_t before, size_t after) {
    if (!before || text[before - 1] != U',' ||
        (after < text.size() && text[after] != U'.' && text[after] != U')' && text[after] != U']')) return false;
    const auto line_start = text.rfind(U'\n', before - 1);
    const auto start = skip_space(text, line_start == text.npos ? 0 : line_start + 1);
    if (before - start > 96) return false;
    size_t fields = 0;
    auto field = start;
    while (field < before) {
        const auto separator = text.find(U',', field);
        if (separator == text.npos || separator >= before || !upper_letter(text[field])) return false;
        for (auto pos = field; pos < separator; ++pos) {
            if (!letter(text[pos]) && !blank(text[pos]) && text[pos] != U'-' && text[pos] != U'\'') return false;
        }
        ++fields;
        auto end = separator;
        while (end > field && blank(text[end - 1])) --end;
        for (std::u32string_view field_name : {U"model", U"code", U"sample", U"batch", U"order",
                                               U"total", U"quantity", U"serial", U"sku"}) {
            if (end - field == field_name.size() && matches(text, field, field_name)) return false;
        }
        if (separator == before - 1) {
            for (std::u32string_view region : {U"South America", U"North America", U"Europe", U"Asia",
                    U"Africa", U"Australia", U"France", U"England", U"Italy", U"Spain", U"Germany",
                    U"China", U"Japan", U"Canada", U"Ireland", U"Scotland", U"Chile", U"Mexico"}) {
                if (fields >= 2 && matches(text, field, region) && end - field == region.size()) return true;
            }
            return false;
        }
        field = skip_space(text, separator + 1);
    }
    return false;
}

bool quoted_work_year(std::u32string_view text, size_t before, size_t after) {
    if (ends_with_word(text, before, U"for")) {
        auto title = before - 3;
        while (title && blank(text[title - 1])) --title;
        if (title && (text[title - 1] == U'"' || text[title - 1] == U'”' || text[title - 1] == U'\'')) --title;
        for (const auto work : {U"prize essay", U"prize lecture", U"prize address"})
            if (ends_with_word(text, title, work)) return true;
    }
    if (!before || text[before - 1] != U',') return false;
    if (after < text.size() && text[after] == U'.') ++after;
    if (after == text.size() || (text[after] != U'"' && text[after] != U'”' && text[after] != U'\'')) return false;
    const auto close = text[after];
    const auto open = close == U'”' ? U'“' : close;
    const auto floor = before > 72 ? before - 72 : 0;
    for (auto pos = before - 1; pos > floor && !stop(text[pos - 1]); --pos) {
        if (text[pos - 1] != open) continue;
        const auto title = skip_space(text, pos);
        if (title >= before - 1 || !upper_letter(text[title])) return false;
        auto cue = pos - 1;
        while (cue && blank(text[cue - 1])) --cue;
        for (const auto label : {U"excerpt from", U"passage from", U"sample of", U"sample or two of",
                                 U"quoted from", U"reprinted from", U"from the book"})
            if (ends_with_word(text, cue, label)) return true;
        break;
    }
    return false;
}

enum class RegionalNumber { unknown, year, quantity };

// In parallel comparisons, the same places can follow one set of years and introduce the next.
RegionalNumber mirrored_regional_number(std::u32string_view text, size_t start, size_t end) {
    constexpr std::u32string_view regions[]{
        U"England", U"France", U"Scotland", U"Ireland", U"Wales", U"Spain", U"Portugal", U"Italy", U"Germany",
        U"Russia", U"Prussia", U"Austria", U"Hungary", U"Poland", U"Greece", U"Turkey", U"Sweden", U"Norway",
        U"Denmark", U"Finland", U"Switzerland", U"Belgium", U"Holland", U"India", U"China", U"Japan",
        U"Canada", U"Mexico", U"Brazil", U"Chile", U"Peru", U"Egypt", U"Persia", U"Europe", U"Africa",
        U"the United States", U"the Netherlands",
    };
    const auto starts_region = [&](size_t pos, std::u32string_view region) {
        return region.size() <= text.size() - pos && text.substr(pos, region.size()) == region;
    };
    const auto compatible_tail = [&](size_t pos) {
        const auto next = skip_space(text, pos);
        return next == text.size() || stop(text[next]) || text[next] == U',' || text[next] == U';' ||
            matches(text, next, U"and ");
    };
    const auto region_after = [&](size_t pos) -> uint64_t {
        const auto connector = skip_space(text, pos);
        if (connector == pos || !matches(text, connector, U"in ")) return 0;
        const auto name = skip_space(text, connector + 3);
        for (size_t i = 0; i < std::size(regions); ++i) {
            const auto region = regions[i];
            if (starts_region(name, region) && compatible_tail(name + region.size())) return uint64_t{1} << i;
        }
        return 0;
    };
    const auto region_before = [&](size_t pos) -> uint64_t {
        auto name_end = pos;
        while (name_end && blank(text[name_end - 1])) --name_end;
        if (name_end == pos) return 0;
        auto word = name_end;
        while (word && letter(text[word - 1])) --word;
        if (word == name_end || !upper_letter(text[word])) return 0;
        for (size_t i = 0; i < std::size(regions); ++i) {
            const auto region = regions[i];
            if (name_end < region.size()) continue;
            auto name = name_end - region.size();
            if (!starts_region(name, region)) continue;
            while (name && blank(text[name - 1])) --name;
            if (ends_with_word(text, name, U"in")) return uint64_t{1} << i;
        }
        return 0;
    };
    const auto target = region_after(end) | (compatible_tail(end) ? region_before(start) : 0);
    if (!target) return RegionalNumber::unknown;
    auto left = start;
    while (left && start - left < 192 && !stop(text[left - 1])) --left;
    auto right = end;
    while (right < text.size() && right - end < 192 && !stop(text[right])) ++right;

    uint64_t place_after_year = 0;
    uint64_t place_before_year = 0;
    bool quantity_context = false;
    bool inventory_context = false;
    for (auto pos = left; pos < right; ++pos) {
        if (letter(text[pos]) && (!pos || !letter(text[pos - 1]))) {
            auto stop_at = pos;
            while (stop_at < right && letter(text[stop_at])) ++stop_at;
            const auto word = text.substr(pos, stop_at - pos);
            for (const std::u32string_view label : {U"count", U"counts", U"sales", U"units", U"items", U"orders",
                     U"copies", U"tickets", U"shipments", U"cases", U"inventory", U"stocks", U"models", U"batches",
                     U"total", U"population", U"percent", U"dollars", U"devices", U"megawatts"}) {
                if (word.size() == label.size() && matches(word, 0, label)) inventory_context = true;
            }
        }
        if ((text[pos] != U'1' && text[pos] != U'2') || pos + 4 > right ||
            (pos && (digit(text[pos - 1]) || letter(text[pos - 1])))) continue;
        const auto year = text.substr(pos, 4);
        if (!year_shape(year) || !std::all_of(year.begin(), year.end(), digit) ||
            (pos + 4 < text.size() && (digit(text[pos + 4]) || letter(text[pos + 4])))) continue;
        const auto forward = region_after(pos + 4);
        if (forward && !place_after_year) {
            auto phrase = pos;
            while (phrase && blank(text[phrase - 1])) --phrase;
            for (const auto label : {U"sales were", U"sales reached", U"the totals were", U"counts were", U"shipments reached"})
                if (ends_with_word(text, phrase, label)) quantity_context = true;
        }
        place_after_year |= forward;
        if (compatible_tail(pos + 4)) place_before_year |= region_before(pos);
    }
    const auto mirrored = place_after_year & place_before_year;
    if (!(mirrored & target) || !(mirrored & (mirrored - 1))) return RegionalNumber::unknown;
    if (quantity_context) return RegionalNumber::quantity;
    return inventory_context ? RegionalNumber::unknown : RegionalNumber::year;
}

bool contextual_event_year(std::u32string_view text, size_t clause, size_t after, bool early_date) {
    if (!clause) return false;
    if (matches(text, after, U"offered ") || matches(text, after, U"signed ") ||
        matches(text, after, U"negotiated ") || matches(text, after, U"presented ") ||
        matches(text, after, U"announced ")) {
        for (const std::u32string_view role : {U"minister", U"ambassador", U"consul", U"envoy"}) {
            if (!ends_with_word(text, clause, role)) continue;
            auto end = clause - role.size();
            while (end && blank(text[end - 1])) --end;
            auto name = end;
            while (name && letter(text[name - 1])) --name;
            if (end - name < 3 || !upper_letter(text[name])) continue;
            while (name && blank(text[name - 1])) --name;
            if (ends_with_word(text, name, U"the")) return true;
        }
    }
    const bool consequence = matches(text, after, U"only to ");
    const bool caption = matches(text, after, U"showing ") || matches(text, after, U"depicting ");
    if (!early_date && !consequence && !caption) return false;
    const auto floor = clause > 100 ? clause - 100 : 0;
    for (auto pos = clause; pos > floor && !language_boundary(text, pos - 1, true); --pos) {
        if (!blank(text[pos])) continue;
        if (caption && (ends_with_word(text, pos, U"historical map of") ||
            ends_with_word(text, pos, U"historic map of"))) return true;
        if (consequence) {
            for (const auto event : {U"fell upon", U"set sail", U"set out", U"marched on", U"took refuge", U"invaded"})
                if (ends_with_word(text, pos, event)) return true;
        }
        if (early_date) {
            for (const auto event : {U"been wrested by", U"been seized by", U"been conquered by", U"been captured by"})
                if (ends_with_word(text, pos, event)) return true;
        }
    }
    return false;
}

bool year_before_absolute_clause(std::u32string_view text, size_t at) {
    for (const std::u32string_view modifier : {U"considerable ", U"much ", U"great ", U"widespread "}) {
        if (!matches(text, at, modifier)) continue;
        const auto subject = skip_space(text, at + modifier.size());
        for (const std::u32string_view noun : {U"disaffection ", U"unrest ", U"opposition ", U"unemployment ",
                                             U"dissent ", U"resistance ", U"damage "}) {
            if (!matches(text, subject, noun)) continue;
            const auto predicate = skip_space(text, subject + noun.size());
            for (const std::u32string_view event : {U"having arisen", U"having developed", U"having spread", U"having occurred"}) {
                const auto end = predicate + event.size();
                if (matches(text, predicate, event) && (end == text.size() || !letter(text[end]))) return true;
            }
        }
    }
    return false;
}

bool calendar_prose_link(std::u32string_view text, size_t before, size_t after, bool date_end) {
    if (ends_with_word(text, before, U"in")) {
        auto prefix = before - 2;
        while (prefix && blank(text[prefix - 1])) --prefix;
        if ((matches(text, after, U"and holds ") || matches(text, after, U"and can hold ") ||
             matches(text, after, U"and now holds ")) &&
            (ends_with_word(text, prefix, U"opened") || ends_with_word(text, prefix, U"was built") ||
             ends_with_word(text, prefix, U"was completed"))) return true;
        if ((ends_with_word(text, prefix, U"who") || ends_with_word(text, prefix, U"which")) &&
            (matches(text, after, U"was ") || matches(text, after, U"were ") || matches(text, after, U"had "))) return true;
        if (matches(text, after, U"and the following years") || matches(text, after, U"and subsequent years")) return true;
        if (matches(text, after, U"that ")) {
            for (const auto event : {U"was pointed out", U"was decided", U"was agreed", U"was learned",
                                      U"was reported", U"was admitted", U"compelled to admit", U"became apparent"})
                if (ends_with_word(text, prefix, event)) return true;
        }
        if (matches(text, after, U"by ")) {
            for (const auto event : {U"was effected", U"was published", U"was founded", U"was organized",
                                      U"was established", U"was rebuilt", U"was written"})
                if (ends_with_word(text, prefix, event)) return true;
        }
        if (matches(text, after, U"who ") &&
            (ends_with_word(text, prefix, U"still living") || ends_with_word(text, prefix, U"were living"))) return true;
        if (matches(text, after, U"under the heading ") || matches(text, after, U"during a trip ") ||
            matches(text, after, U"during his visit ") || matches(text, after, U"during her visit ")) {
            const auto floor = prefix > 72 ? prefix - 72 : 0;
            for (auto pos = prefix; pos > floor && !language_boundary(text, pos - 1, true); --pos) {
                if (!blank(text[pos])) continue;
                for (const auto event : {U"first appeared", U"first published", U"issued", U"recorded", U"made",
                                          U"followed", U"approved", U"observed", U"printed"})
                    if (ends_with_word(text, pos, event)) return true;
            }
        }
    }
    for (const std::u32string_view cue : {U"in the beginning of", U"year ending Michaelmas", U"year ending Christmas"})
        if (ends_with_word(text, before, cue)) return true;
    for (const std::u32string_view cue : {U"the last week of", U"the first week of", U"the closing months of"}) {
        if (ends_with_word(text, before, cue) &&
            (date_end || matches(text, after, U"was ") || matches(text, after, U"were ") ||
             chronological_clause_subject(text, after))) return true;
    }

    for (const std::u32string_view cue : {U"about", U"around", U"after"}) {
        if (!ends_with_word(text, before, cue)) continue;
        auto prior = before - cue.size();
        while (prior && blank(text[prior - 1])) --prior;
        const bool clause_open = !prior || language_boundary(text, prior - 1, true) ||
            ends_with_word(text, prior, U"that") || ends_with_word(text, prior, U"but") || ends_with_word(text, prior, U"and");
        if (clause_open && (titled_name(text, after) || chronological_clause_subject(text, after) ||
                            matches(text, after, U"application was made "))) return true;
        if (prior && text[prior - 1] == U',' && after < text.size() && text[after] == U',') {
            const auto resume = skip_space(text, after + 1);
            if (matches(text, resume, U"that ") || matches(text, resume, U"when ") ||
                matches(text, resume, U"and other ") || chronological_clause_subject(text, resume)) return true;
        }
        if (cue == U"after" && ends_with_word(text, prior, U"soon") &&
            (date_end || matches(text, after, U"around ") || matches(text, after, U"near "))) return true;
        if (cue == U"after" && date_end) {
            for (const auto event : {U"was modified", U"was abolished", U"was repealed", U"was changed", U"was extended"})
                if (ends_with_word(text, prior, event)) return true;
        }
    }
    return false;
}

bool historical_year(std::u32string_view text, size_t start, size_t end) {
    const auto value = text.substr(start, end - start);
    if (value.size() != 4 || !digit(value.front()) || value.front() == U'0') return false;
    auto before = start;
    while (before && blank(text[before - 1])) --before;
    const auto after = skip_space(text, end);
    const bool comma_after = after < text.size() && text[after] == U',';
    if (ends_with_word(text, before, U"the year") || ends_with_word(text, before, U"that year") ||
        ends_with_word(text, before, U"calendar year") || ends_with_word(text, before, U"fiscal year") ||
        ends_with_word(text, before, U"financial year") || ends_with_word(text, before, U"tax year") ||
        ends_with_word(text, before, U"school year") ||
        ends_with_word(text, before, U"the year of our Lord") || ends_with_word(text, before, U"year of grace") ||
        ends_with_word(text, before, U"year ending in") || ends_with_word(text, before, U"years ending in") ||
        ends_with_word(text, before, U"anno domini")) return true;
    if (comma_after && before && text[before - 1] == U',') {
        auto label_end = before - 1;
        while (label_end && blank(text[label_end - 1])) --label_end;
        if (ends_with_word(text, label_end, U"year")) return true;
    }
    if (!year_shape(value)) return false;
    if (comma_after && before == 0 && text[start] == U'1' && text[start + 1] >= U'5' &&
        chronological_clause_subject(text, skip_space(text, after + 1))) return true;
    if (ends_with_word(text, before, U"the") && text.substr(after, 3) == U"Act" &&
        (after + 3 == text.size() || (!letter(text[after + 3]) && !digit(text[after + 3])))) return true;
    auto life_label = before;
    const bool colon_label = life_label && text[life_label - 1] == U':';
    if (colon_label) {
        --life_label;
        while (life_label && blank(text[life_label - 1])) --life_label;
    }
    const bool born = life_label && lower(text[life_label - 1]) == U'n' && ends_with_word(text, life_label, U"born");
    if (born || (life_label && lower(text[life_label - 1]) == U'd' && ends_with_word(text, life_label, U"died"))) {
        if (colon_label && (after == text.size() || stop(text[after]) || comma_after || text[after] == U';')) return true;
        if (paired_life_dates(text, life_label, start, end, born)) return true;
    }
    for (const auto event : {U"born in", U"died in", U"founded in", U"established in"})
        if (ends_with_word(text, before, event)) return true;
    if (matches(text, after, U"for ") || matches(text, after, U"of ")) {
        for (const auto event : {U"executed in", U"convicted in", U"sentenced in"})
            if (ends_with_word(text, before, event)) return true;
    }
    if (matches(text, after, U"has been ") && ends_with_word(text, before, U"since")) return true;
    const bool event_date = after == text.size() || stop(text[after]) || comma_after || text[after] == U';' ||
        matches(text, after, U"had ") || matches(text, after, U"was ") || matches(text, after, U"were ") || matches(text, after, U"to ");
    if (event_date) {
        const auto continuation = comma_after ? skip_space(text, after + 1) : after;
        if (ends_with_word(text, before, U"dated") && (continuation == text.size() || !digit(text[continuation]))) return true;
        for (const auto event : {U"eruption of", U"eclipse of", U"exhibition of", U"peace of",
                                 U"elected in", U"appointed in", U"resigned in", U"under date",
                                 U"dating back to", U"the date"})
            if (ends_with_word(text, before, event)) return true;
    }
    for (const auto event : {U"ended in", U"began in", U"started in"}) {
        if (!ends_with_word(text, before, event)) continue;
        auto context = before - std::u32string_view(event).size();
        while (context && blank(text[context - 1])) --context;
        for (const auto label : {U"code", U"number", U"password", U"pin", U"serial", U"identifier"})
            if (ends_with_word(text, context, label)) return false;
        while (context && before - context < 48 && !language_boundary(text, context - 1, true)) {
            for (const auto noun : {U"war", U"era", U"reign", U"conflict", U"century"}) {
                if (ends_with_word(text, context, noun) && !letter(text[context])) return true;
            }
            --context;
        }
    }
    if (before && text[before - 1] == U'(' && after < text.size() && text[after] == U')') {
        auto title_end = before - 1;
        while (title_end && blank(text[title_end - 1])) --title_end;
        auto continuation = skip_space(text, after + 1);
        if (continuation < text.size() && text[continuation] == U',')
            continuation = skip_space(text, continuation + 1);
        for (const auto date_cue : {U"the following year", U"the previous year", U"the preceding year",
                                   U"the next year", U"the same year", U"the year", U"at this date", U"at that date"}) {
            if (ends_with_word(text, title_end, date_cue)) return true;
        }
        if (matches(text, continuation, U"the year after ") || matches(text, continuation, U"the year before ")) return true;
        if (ends_with_word(text, title_end, U"followed")) {
            const auto floor = title_end > 60 ? title_end - 60 : 0;
            for (auto end = title_end - 8; end > floor && !language_boundary(text, end - 1, true); --end) {
                if (letter(text[end])) continue;
                for (const auto event : {U"the fall of", U"the capture of", U"the siege of", U"the treaty of"})
                    if (ends_with_word(text, end, event)) return true;
            }
        }
        auto title_start = title_end;
        while (title_start && letter(text[title_start - 1])) --title_start;
        if (title_end - title_start > 1 && upper_letter(text[title_start]) && !upper_letter(text[title_start + 1]))
            return true;
    }
    const bool date_end = after == text.size() || stop(text[after]) || text[after] == U',' ||
                          text[after] == U';' || text[after] == U')';
    if (event_noun_year(text, before, after, date_end) || correspondence_year(text, before, after)) return true;
    if (calendar_prose_link(text, before, after, date_end) &&
        !spelled_english_unit(text, after) && !english_count_noun(text, start, after)) return true;
    if (date_end && before && text[before - 1] == U',') {
        auto label = before - 1;
        while (label && blank(text[label - 1])) --label;
        for (const std::u32string_view milestone : {U"BUILT", U"FOUNDED", U"ENLARGED", U"RESTORED",
                                                    U"OPENED", U"ERECTED", U"DEDICATED"}) {
            if (ends_with_word(text, label, milestone) && text.substr(label - milestone.size(), milestone.size()) == milestone)
                return true;
        }
    }
    if (date_end && (ends_with_word(text, before, U"lived in") ||
                     ends_with_word(text, before, U"graduated in") ||
                     ends_with_word(text, before, U"graduated therefrom in"))) return true;
    if (date_end && ends_with_word(text, before, U"born")) return true;
    if (date_end && ends_with_word(text, before, U"died")) {
        auto label = before - 4;
        while (label && blank(text[label - 1])) --label;
        if (!label || text[label - 1] == U'[' || text[label - 1] == U'(' || stop(text[label - 1])) return true;
    }
    if (season_of(text, before)) {
        if (date_end || chronological_clause_subject(text, after) || matches(text, after, U"--") || matches(text, after, U"—") ||
            (after < text.size() && upper_letter(text[after]))) return true;
        for (const std::u32string_view subject : {U"one ", U"two ", U"three ", U"several "}) {
            if (matches(text, after, subject) && !spelled_english_unit(text, skip_space(text, after + subject.size())))
                return true;
        }
        auto predicate = after;
        for (const std::u32string_view adverb : {U"thus ", U"then ", U"later "}) {
            if (!matches(text, predicate, adverb)) continue;
            predicate = skip_space(text, predicate + adverb.size());
            break;
        }
        for (const auto action : {U"wore on", U"began ", U"ended ", U"opened ", U"started ", U"sent ", U"wrote ", U"returned ", U"arrived ",
                                  U"aroused ", U"attracted ",
                                  U"sailed ", U"married ", U"died ", U"left ", U"moved ", U"had ", U"was ", U"were ", U"will ", U"saw ", U"marked "})
            if (matches(text, predicate, action)) return true;
    }
    if (date_end || matches(text, after, U"when ") || matches(text, after, U"until ")) {
        auto holiday_end = before;
        if (ends_with_word(text, holiday_end, U"of")) {
            holiday_end -= 2;
            while (holiday_end && blank(text[holiday_end - 1])) --holiday_end;
        }
        if (holiday_end && text[holiday_end - 1] == U',') {
            --holiday_end;
            while (holiday_end && blank(text[holiday_end - 1])) --holiday_end;
        }
        auto holiday_start = saint_day_start(text, holiday_end);
        for (const std::u32string_view holiday : {U"Christmas", U"Christmas Eve", U"Christmas week", U"Easter",
                                                 U"Thanksgiving", U"New Year's Day", U"Boxing Day"}) {
            if (ends_with_word(text, holiday_end, holiday)) {
                holiday_start = holiday_end - holiday.size();
                break;
            }
        }
        if (holiday_start != text.npos) {
            auto label = holiday_start;
            while (label && blank(text[label - 1])) --label;
            if (ends_with_word(text, label, U"model") || ends_with_word(text, label, U"code") ||
                ends_with_word(text, label, U"device") || ends_with_word(text, label, U"version") ||
                ends_with_word(text, label, U"build") || ends_with_word(text, label, U"sample")) return false;
            return true;
        }
    }
    if ((date_end && (publication_year_context(text, before) || caption_year(text, before, after) ||
                      quoted_work_year(text, before, after))) ||
        (after < text.size() && (text[after] == U'"' || text[after] == U'”') &&
         quoted_work_year(text, before, after))) return true;
    if (edition_year_tail(text, end) && edition_year_context(text, before)) return true;
    if ((date_end || matches(text, after, U"when ") || matches(text, after, U"while ")) &&
        event_year_reference(text, before)) {
        auto next = comma_after ? skip_space(text, after + 1) : after;
        if (matches(text, next, U"and ")) next = skip_space(text, next + 4);
        if (next == text.size() || !digit(text[next])) return true;
    }
    if (ends_with_word(text, before, U"by")) {
        auto prior = before - 2;
        while (prior && blank(text[prior - 1])) --prior;
        const bool clause = !prior || language_boundary(text, prior - 1, true) ||
            ends_with_word(text, prior, U"but") || ends_with_word(text, prior, U"and") || ends_with_word(text, prior, U"yet") ||
            ends_with_word(text, prior, U"that");
        if (clause) {
            for (const auto perfect : {U"it had ", U"he had ", U"she had ", U"they had ", U"we had ",
                                       U"we were ", U"they were ", U"had again ", U"had risen ", U"had fallen "})
                if (matches(text, after, perfect)) return true;
        }
        if (chronological_clause_subject(text, after) && calendar_frame(text, prior)) return true;
    }
    if (date_end && ends_with_word(text, before, U"dates back to")) return true;
    if (date_end && (ends_with_word(text, before, U"soon after") || ends_with_word(text, before, U"soon before") ||
                     ends_with_word(text, before, U"lived since") || ends_with_word(text, before, U"slept since") ||
                     ends_with_word(text, before, U"president in"))) return true;
    if ((date_end || (after < text.size() && text[after] == U':')) &&
        ends_with_word(text, before, U"announced it in")) return true;
    if (matches(text, after, U"that ") &&
        (ends_with_word(text, before, U"it was not until") || ends_with_word(text, before, U"it wasn't until") ||
         ends_with_word(text, before, U"it was not till") || ends_with_word(text, before, U"it wasn't till"))) return true;
    if (matches(text, after, U"no longer ") && ends_with_word(text, before, U"after")) return true;
    if (matches(text, after, U"for the ") && (ends_with_word(text, before, U"bill in") ||
                                            ends_with_word(text, before, U"legislation in"))) return true;
    if ((date_end || matches(text, after, U"for ")) && (ends_with_word(text, before, U"as long ago as") ||
                                                       ends_with_word(text, before, U"so long ago as"))) return true;
    if (matches(text, after, U"campaign ") || matches(text, after, U"campaign,") ||
        matches(text, after, U"campaign.") || matches(text, after, U"Presidential campaign") ||
        matches(text, after, U"election campaign") || matches(text, after, U"riots") ||
        matches(text, after, U"debate")) {
        for (const auto cue : {U"during the", U"since the", U"in the"})
            if (ends_with_word(text, before, cue)) return true;
    }
    if (date_end && (ends_with_word(text, before, U"conquered by") || ends_with_word(text, before, U"founded by"))) return true;
    if ((date_end || matches(text, after, U"was ") || matches(text, after, U"were ") ||
         matches(text, after, U"has ") || matches(text, after, U"have ") || matches(text, after, U"had ") ||
         matches(text, after, U"fully endorsed ")) &&
        ((ends_with_word(text, before, U"committee of") && !ends_with_word(text, before, U"a committee of")) ||
         ends_with_word(text, before, U"acts of") ||
         ends_with_word(text, before, U"prisons bill of") || ends_with_word(text, before, U"at this early date (") ||
         ends_with_word(text, before, U"last days of"))) return true;
    if (ends_with_word(text, before, U"was then from") || ends_with_word(text, before, U"was from") ||
        ends_with_word(text, before, U"served from")) {
        for (const auto office : {U"ambassador to ", U"envoy to ", U"consul in ", U"governor of ",
                                  U"president of ", U"minister to "}) {
            if (matches(text, after, office)) return true;
        }
    }
    if ((ends_with_word(text, before, U"had become since") || ends_with_word(text, before, U"has become since") ||
        ends_with_word(text, before, U"had remained since") || ends_with_word(text, before, U"has remained since")) &&
        (matches(text, after, U"a ") || matches(text, after, U"an ") || matches(text, after, U"the "))) return true;
    if ((ends_with_word(text, before, U"investigations of") || ends_with_word(text, before, U"hearings of") ||
        ends_with_word(text, before, U"inquiries of")) && (matches(text, after, U"had ") ||
        matches(text, after, U"were ") || matches(text, after, U"showed ") || matches(text, after, U"found "))) return true;
    const bool in_year = ends_with_word(text, before, U"in");
    auto clause_start = in_year ? before - 2 : before;
    while (clause_start && blank(text[clause_start - 1])) --clause_start;
    auto introductory_start = clause_start;
    if (in_year) {
        const bool early_date = date_end && text[start] == U'1' && text[start + 1] < U'4';
        if (located_event_year(text, clause_start, after) ||
            contextual_event_year(text, clause_start, after, early_date)) return true;
        const auto dash = matches(text, after, U"--") ? 2 : matches(text, after, U"—") ? 1 : 0;
        if (dash && chronological_clause_subject(text, skip_space(text, after + dash))) return true;
        if (ends_with_word(text, clause_start, U"having")) {
            for (const auto action : {U"obtained ", U"returned ", U"married ", U"arrived ", U"departed "})
                if (matches(text, after, action)) return true;
        }
        if (matches(text, after, U"was ")) {
            const auto name = skip_space(text, after + 4);
            const bool titled = titled_name(text, name) || matches(text, name, U"Commodore ") ||
                matches(text, name, U"Captain ") || matches(text, name, U"Colonel ") || matches(text, name, U"General ");
            if (titled && (ends_with_word(text, clause_start, U"owner") || ends_with_word(text, clause_start, U"mayor") ||
                ends_with_word(text, clause_start, U"governor") || ends_with_word(text, clause_start, U"president"))) return true;
        }
        const auto and_next = matches(text, after, U"and ") ? skip_space(text, after + 4) : after;
        if ((date_end || (and_next > after && and_next < text.size() && letter(text[and_next])) ||
            matches(text, after, U"then ") || matches(text, after, U"but ")) &&
            travel_destination_year(text, before)) return true;
        if (matches(text, after, U"or thereabouts") ||
            (biographical_year_after_place(text, before) && !spelled_english_unit(text, after) &&
             !english_count_noun(text, start, after))) return true;
        if (ends_with_word(text, clause_start, U"that") && matches(text, after, U"the ") &&
            chronological_clause_subject(text, skip_space(text, after + 4))) return true;
        for (const std::u32string_view conjunction : {U"and", U"but", U"yet", U"that", U"then", U"later", U"earlier"}) {
            if (!ends_with_word(text, introductory_start, conjunction)) continue;
            introductory_start -= conjunction.size();
            while (introductory_start && blank(text[introductory_start - 1])) --introductory_start;
            break;
        }
    }
    const bool introductory_year = in_year &&
        (!introductory_start || stop(text[introductory_start - 1]) || text[introductory_start - 1] == U';' ||
         (introductory_start < clause_start && text[introductory_start - 1] == U','));
    if (introductory_year) {
        if (comma_after || titled_name(text, after) || chronological_clause_subject(text, after) ||
            chronological_count_subject(text, start, after) || year_before_absolute_clause(text, after)) return true;
        for (const std::u32string_view next : {U"came ", U"began ", U"occurred ", U"fell ", U"appeared ", U"had to "})
            if (matches(text, after, next)) return true;
        for (const auto passive : {U"was signed ", U"was founded ", U"was established ", U"was concluded "})
            if (matches(text, after, passive)) return true;
        for (const std::u32string_view article : {U"a ", U"an ", U"the "}) {
            if (!matches(text, after, article)) continue;
            const auto subject = skip_space(text, after + article.size());
            for (const std::u32string_view event : {U"treaty ", U"truce ", U"charter ", U"battle ", U"war ",
                                                   U"rebellion ", U"coronation ", U"siege ", U"parliament ", U"council "}) {
                if (!matches(text, subject, event)) continue;
                const auto predicate = skip_space(text, subject + event.size());
                for (const auto action : {U"was ", U"had ", U"took place", U"began ", U"ended ", U"met ", U"broke out",
                                           U"convened ", U"passed "})
                    if (matches(text, predicate, action)) return true;
            }
        }
    }
    if (in_year && (ends_with_word(text, clause_start, U"but") || ends_with_word(text, clause_start, U"yet"))) {
        if (matches(text, after, U"was requested ") || matches(text, after, U"was ordered ") ||
            matches(text, after, U"was appointed ") || matches(text, after, U"was elected ")) return true;
    }
    if (in_year && (matches(text, after, U"that ") || matches(text, after, U"that,")) &&
        (ends_with_word(text, clause_start, U"it was") || ends_with_word(text, clause_start, U"it had been"))) return true;
    if (in_year && (matches(text, after, U"ordered for ") || matches(text, after, U"ordered to ") ||
                    matches(text, after, U"appointed ") || matches(text, after, U"recalled ")) &&
        (ends_with_word(text, clause_start, U"was") || ends_with_word(text, clause_start, U"were"))) return true;
    if (comma_after && ends_with_word(text, before, U"before")) {
        auto clause = before - 6;
        while (clause && blank(text[clause - 1])) --clause;
        if (!clause || language_boundary(text, clause - 1, true)) return true;
    }
    if (comma_after && (ends_with_word(text, before, U"as early as") || ends_with_word(text, before, U"so early as") ||
                        ends_with_word(text, before, U"as late as") || ends_with_word(text, before, U"so late as") ||
                        ends_with_word(text, before, U"as long ago as") ||
                        ends_with_word(text, before, U"as recently as") || ends_with_word(text, before, U"towards"))) return true;
    if (text[start] == U'1' && text[start + 1] < U'4') return false;
    if ((date_end || matches(text, after, U"or '")) && approximate_provenance_year(text, before)) return true;
    if (date_end && (ends_with_word(text, before, U"celebrated about") ||
                     ends_with_word(text, before, U"commemorated about"))) return true;
    if (ends_with_word(text, before, U"was previous to") &&
        (matches(text, after, U"covered ") || matches(text, after, U"inhabited ") ||
         matches(text, after, U"owned ") || matches(text, after, U"unknown "))) return true;
    if (date_end && (ends_with_word(text, before, U"months of") || ends_with_word(text, before, U"the month of") ||
        ends_with_word(text, before, U"first quarter of") || ends_with_word(text, before, U"second quarter of") ||
        ends_with_word(text, before, U"third quarter of") || ends_with_word(text, before, U"fourth quarter of") ||
        ends_with_word(text, before, U"before the end of") || ends_with_word(text, before, U"at the beginning of") ||
        ends_with_word(text, before, U"by the middle of")))
        return true;
    for (const auto temporal : {U"during the latter part of", U"in the latter part of",
                                U"during the early part of", U"in the early part of",
                                U"during the earlier part of", U"in the earlier part of"}) {
        if (ends_with_word(text, before, temporal) && !spelled_english_unit(text, after)) return true;
    }
    if (date_end && (ends_with_word(text, before, U"voyage of") || ends_with_word(text, before, U"carnival of") ||
                     ends_with_word(text, before, U"eruption in") ||
                     ends_with_word(text, before, U"and the earlier part of") ||
                     ends_with_word(text, before, U"and the latter part of"))) return true;
    for (const std::u32string_view item : {U"letter", U"document", U"manuscript", U"dispatch"}) {
        if (!ends_with_word(text, before, item)) continue;
        auto end = before - item.size();
        const auto limit = end > 32 ? end - 32 : 0;
        while (end > limit && !language_boundary(text, end - 1, true)) {
            if (blank(text[end]) && ends_with_word(text, end, U"the date of")) return true;
            --end;
        }
    }
    if ((matches(text, after, U"edition ") || matches(text, after, U"edition.") ||
         matches(text, after, U"edition,") || text.substr(after) == U"edition") &&
        (ends_with_word(text, before, U"the") || ends_with_word(text, before, U"its"))) return true;
    const auto institution = matches(text, after, U"of the ") ? skip_space(text, after + 7) :
        matches(text, after, U"at ") ? skip_space(text, after + 3) : text.size();
    if ((date_end || matches(text, after, U"and ") || matches(text, after, U"are ") || matches(text, after, U"were ") ||
         matches(text, after, U"have ") || matches(text, after, U"had ") ||
         (institution < text.size() && upper_letter(text[institution]))) && graduation_years(text, before)) return true;
    if ((date_end || matches(text, after, U"have ") || matches(text, after, U"had ") ||
         matches(text, after, U"were ")) &&
        (ends_with_word(text, before, U"Pilgrim Fathers of") || ends_with_word(text, before, U"Founding Fathers of")))
        return true;
    if (matches(text, after, U"of ") && (ends_with_word(text, before, U"so late as") ||
        ends_with_word(text, before, U"as late as"))) return true;
    for (const auto event : {U"act of", U"law of", U"treaty of", U"war of", U"election of", U"elections of",
                             U"revolution of", U"census of", U"panic of", U"recession of"})
        if (ends_with_word(text, before, event)) return true;
    if (ends_with_word(text, before, U"lived in") && !english_count_noun(text, start, after) &&
        !english_quantity_noun(text, after)) return true;
    if (ends_with_word(text, before, U"campaign of") || ends_with_word(text, before, U"crisis of")) {
        if (event_date) return true;
        for (const auto predicate : {U"which ", U"that ", U"followed ", U"marked ", U"led ", U"spread ",
                                     U"started ", U"began ", U"ended "})
            if (matches(text, after, predicate)) return true;
    }
    const bool repeated_year = after < text.size() && matches(text, after, U"and again in ");
    if (after < text.size() && (matches(text, after, U"and ") || matches(text, after, U"but "))) {
        for (const auto event : {U"published in", U"released in", U"printed in", U"completed in",
                                  U"installed in", U"delivered in", U"occurred in", U"built in", U"fair in"})
            if (ends_with_word(text, before, event)) return true;
    }
    // Both cardinal and split-year readings are natural for recent years.
    if (text[start] == U'2') return false;
    if (date_end && (ends_with_word(text, before, U"prior to") ||
        ends_with_word(text, before, U"until about") || ends_with_word(text, before, U"till about"))) return true;
    if (ends_with_word(text, before, U"as early as") || ends_with_word(text, before, U"as late as")) {
        if (date_end || matches(text, after, U"by ") || matches(text, after, U"when ")) return true;
    }
    if (date_end && ends_with_word(text, before, U"down to")) {
        for (auto pos = before; pos && before - pos < 68 && !stop(text[pos - 1]); --pos)
            if (ends_with_word(text, pos, U"section") || ends_with_word(text, pos, U"chapter") ||
                ends_with_word(text, pos, U"history")) return true;
    }
    // A four-digit title in a literary context can stand for a year. Quoted
    // confirmation codes and other quoted quantities keep their own reading.
    if (before && (text[before - 1] == U'"' || text[before - 1] == U'“')) {
        auto close = after;
        if (close < text.size() && (text[close] == U',' || text[close] == U'.')) ++close;
        if (close < text.size() && (text[close] == U'"' || text[close] == U'”')) {
            auto label = before - 1;
            while (label && blank(text[label - 1])) --label;
            for (const auto cue : {U"book", U"novel", U"film", U"titled", U"entitled", U"title", U"reading",
                                   U"adaptation of", U"context of", U"review of", U"author of", U"discussed"})
                if (ends_with_word(text, label, cue)) return true;
            if (ends_with_word(text, label, U"called") || ends_with_word(text, label, U"about")) {
                for (auto pos = label; pos && label - pos < 40 && !stop(text[pos - 1]); --pos) {
                    for (const auto cue : {U"book", U"novel", U"film", U"talked", U"spoke", U"wrote"})
                        if (ends_with_word(text, pos, cue)) return true;
                }
            }
        }
    }
    if (in_year) {
        if (matches(text, after, U"was that of ") &&
            (ends_with_word(text, before, U"army in") || ends_with_word(text, before, U"regiment in") ||
             ends_with_word(text, before, U"garrison in"))) return true;
        if ((date_end || matches(text, after, U"and ") || matches(text, after, U"but ")) &&
            (ends_with_word(text, before, U"blown down in") || ends_with_word(text, before, U"swept away in"))) return true;
        if (matches(text, after, U"contained ") || matches(text, after, U"included ") ||
            matches(text, after, U"featured ") || matches(text, after, U"was held ")) {
            const auto floor = before > 88 ? before - 88 : 0;
            for (auto pos = before - 2; pos > floor && !language_boundary(text, pos - 1, true); --pos) {
                if (!blank(text[pos])) continue;
                for (const auto event : {U"exhibition", U"conference", U"congress", U"festival", U"world's fair"}) {
                    if (ends_with_word(text, pos, event)) return true;
                }
            }
        }
        if (ends_with_word(text, before, U"revolution in") || ends_with_word(text, before, U"rebellion in")) return true;
        if (matches(text, after, U"in defence of ") || matches(text, after, U"in defense of ") ||
            matches(text, after, U"in support of ") || matches(text, after, U"at the call of ")) return true;
        if (matches(text, after, U"there was ") || matches(text, after, U"there were ")) return true;
        if (introductory_year && (matches(text, after, U"a ") || matches(text, after, U"an ") ||
                                  matches(text, after, U"the "))) return true;
        for (const std::u32string_view subject : {U"he", U"she", U"they", U"we", U"it"}) {
            const auto next = after + subject.size();
            if (next < text.size() && blank(text[next]) && matches(text, after, subject)) return true;
        }
        if (matches(text, after, U"one") && after + 3 < text.size() && blank(text[after + 3])) {
            const auto verb_at = skip_space(text, after + 3);
            for (const std::u32string_view verb : {U"was", U"had", U"became", U"began", U"could", U"would",
                                                   U"must", U"did", U"made", U"went", U"came", U"found"}) {
                const auto next = verb_at + verb.size();
                if (matches(text, verb_at, verb) && (next == text.size() || !letter(text[next]))) return true;
            }
        }
    }
    return (date_end || repeated_year) && (ends_with_word(text, before, U"in") ||
           ends_with_word(text, before, U"since") || ends_with_word(text, before, U"until") ||
           ends_with_word(text, before, U"till"));
}

bool biographical_dates(std::u32string_view text, size_t parenthesis) {
    constexpr std::u32string_view fields[]{U"part", U"model", U"serial", U"code", U"asset", U"project", U"lot",
        U"product", U"edition", U"version", U"column", U"figure", U"section", U"device", U"batch", U"ticket",
        U"firmware", U"sample", U"entry", U"stock", U"register", U"sku"};
    const auto field = [&](size_t end) {
        return std::any_of(std::begin(fields), std::end(fields),
                           [&](std::u32string_view word) { return ends_with_word(text, end, word); });
    };
    auto end = parenthesis;
    while (end && blank(text[end - 1])) --end;
    if (end && text[end - 1] == U',') {
        --end;
        while (end && blank(text[end - 1])) --end;
    }
    for (const auto cue : {U"lifespan", U"life span", U"life dates", U"he lived", U"she lived", U"the years"})
        if (ends_with_word(text, end, cue)) return true;
    for (unsigned names = 0; names < 2;) {
        auto start = end;
        while (start && letter(text[start - 1])) {
            --start;
            if (start >= 2 && letter(text[start - 2]) &&
                (text[start - 1] == U'\'' || text[start - 1] == U'’' || text[start - 1] == U'-')) --start;
        }
        const auto word = text.substr(start, end - start);
        if (word.empty()) return false;
        if (upper_letter(word.front())) {
            if (field(end) ||
                std::none_of(word.begin() + 1, word.end(), [](char32_t c) { return letter(c) && !upper_letter(c); }))
                return false;
            ++names;
        } else if (names != 1 || (word != U"van" && word != U"von" && word != U"de" && word != U"da" &&
                                  word != U"del" && word != U"der" && word != U"den" && word != U"di")) {
            return false;
        }
        end = start;
        while (end && blank(text[end - 1])) --end;
    }
    if (number_use(text, end, end, false, NumberUse::quantity, 0.f, true) == NumberUse::digits) return false;
    for (const std::u32string_view filler : {U"is", U"for"}) {
        if (!ends_with_word(text, end, filler)) continue;
        end -= filler.size();
        while (end && blank(text[end - 1])) --end;
        break;
    }
    return !field(end);
}

bool adjoining_temporal_span(std::u32string_view text, size_t from, size_t continuation,
                             unsigned first, unsigned second) {
    const auto adjacent = [&](size_t begin, size_t limit, bool earlier) {
        begin = skip_space(text, begin);
        if (!matches(text, begin, U"from ")) return false;
        auto end = skip_space(text, begin + 5);
        const auto left = scan_digits(text, end);
        const auto connector = skip_space(text, end);
        if (left.size() != 4 || connector == end || !matches(text, connector, U"to ")) return false;
        end = skip_space(text, connector + 3);
        const auto right = scan_digits(text, end);
        const auto tail = skip_space(text, end);
        if (right.size() != 4 || tail >= limit || text[tail] != U',') return false;
        const auto a = number(left), b = number(right);
        return a >= 1400 && a % 100 < 60 && a < b && b < 2000 && b % 100 < 60 &&
            (earlier ? b == first : a == second) && chronological_clause_subject(text, skip_space(text, tail + 1));
    };
    const auto limit = std::min(text.size(), continuation + 160);
    for (auto edge = continuation; edge < limit && !stop(text[edge]); ++edge) {
        if (text[edge] == U';') {
            if (adjacent(edge + 1, text.size(), false)) return true;
            break;
        }
    }
    auto edge = from;
    while (edge && blank(text[edge - 1])) --edge;
    if (!edge || text[edge - 1] != U';') return false;
    const auto separator = --edge;
    const auto floor = edge > 160 ? edge - 160 : 0;
    while (edge > floor && !stop(text[edge - 1]) && text[edge - 1] != U';') --edge;
    return !(floor && edge == floor) && adjacent(edge, separator, true);
}

bool archival_year_span(std::u32string_view text, size_t before, size_t suffix) {
    for (const auto source : {U"archival documents", U"historical records", U"chronological records",
                              U"parish registers", U"census records", U"newspaper issues", U"tax rolls",
                              U"court registers", U"original manuscripts"}) {
        if (ends_with_word(text, before, source)) return true;
    }
    if (suffix == text.size() || text[suffix] != U',') return false;
    for (std::u32string_view kind : {U"as samples", U"as specimens"}) {
        if (!ends_with_word(text, before, kind)) continue;
        auto location = before - kind.size();
        while (location && blank(text[location - 1])) --location;
        for (std::u32string_view place : {U"his post", U"her post", U"their post", U"the post",
                                          U"the museum", U"the archive", U"the collection", U"the library"}) {
            if (!ends_with_word(text, location, place)) continue;
            auto action = location - place.size();
            while (action && blank(text[action - 1])) --action;
            for (const auto transfer : {U"brought to", U"sent to", U"taken to", U"preserved in", U"kept at"})
                if (ends_with_word(text, action, transfer)) return true;
        }
    }
    return false;
}

bool contextual_year_span(std::u32string_view text, size_t from, size_t suffix, unsigned first, unsigned second) {
    if (first < 1400 || first >= second || english_identifier_context(text, from)) return false;
    auto before = from;
    while (before && blank(text[before - 1])) --before;
    const bool clause_edge = suffix == text.size() || stop(text[suffix]) ||
        std::u32string_view(U",;)").find(text[suffix]) != std::u32string_view::npos;
    if (clause_edge && second - first <= 125 &&
        ((!before && suffix < text.size() && text[suffix] == U',' &&
          chronological_clause_subject(text, skip_space(text, suffix + 1))) ||
         ends_with_word(text, before, U"runs") || ends_with_word(text, before, U"ran") ||
         ends_with_word(text, before, U"lasted") || ends_with_word(text, before, U"tour") ||
         ends_with_word(text, before, U"played") || ends_with_word(text, before, U"taught"))) {
        // Whole hours and half hours may describe a daily schedule.
        if (first % 100 >= 60 || second % 100 >= 60 || (first % 10 && second % 10)) return true;
    }
    if (clause_edge || matches(text, suffix, U"and ") || matches(text, suffix, U"when ") || matches(text, suffix, U"while ")) {
        if (archival_year_span(text, before, suffix)) return true;
        for (const auto cue : {U"reelection", U"reelections", U"re-election", U"re-elections", U"elections",
                               U"his reign", U"her reign", U"term of office", U"seasons", U"olympics",
                               U"championships", U"held the job", U"was president", U"was governor"})
            if (ends_with_word(text, before, cue)) return true;
        const bool extended = ends_with_word(text, before, U"extended");
        const bool term = ends_with_word(text, before, U"was");
        if (extended || term) {
            auto context = before - (extended ? std::u32string_view(U"extended").size() : 3);
            const auto floor = context > 112 ? context - 112 : 0;
            while (context > floor && !language_boundary(text, context - 1, false)) {
                if (!letter(text[context])) {
                    if (extended && (ends_with_word(text, context, U"the period") ||
                        ends_with_word(text, context, U"this period") || ends_with_word(text, context, U"that period") ||
                        ends_with_word(text, context, U"reign") || ends_with_word(text, context, U"era") ||
                        ends_with_word(text, context, U"decade"))) return true;
                    if (term && (ends_with_word(text, context, U"term of service") ||
                                 ends_with_word(text, context, U"term of office"))) return true;
                }
                --context;
            }
        }
    }

    const bool clock_shaped = first % 100 < 60 && second % 100 < 60;
    if (before && text[before - 1] == U',' && suffix < text.size() && text[suffix] == U',') {
        // A date in one geographic subdivision can establish a frame for another subdivision.
        auto location = before - 1;
        const auto location_floor = location > 48 ? location - 48 : 0;
        while (location > location_floor && !stop(text[location - 1]) &&
               text[location - 1] != U',' && text[location - 1] != U';') --location;
        location = skip_space(text, location);
        if (matches(text, location, U"and ")) location = skip_space(text, location + 4);
        if (matches(text, location, U"in ")) {
            const auto place = skip_space(text, location + 3);
            const bool geographic = place < before - 1 && (upper_letter(text[place]) ||
                matches(text, place, U"the whole of ") || ends_with_word(text, before - 1, U"district") ||
                ends_with_word(text, before - 1, U"region") || ends_with_word(text, before - 1, U"province"));
            const auto floor = before > 160 ? before - 160 : 0;
            for (auto pos = location; geographic && pos > floor && !stop(text[pos - 1]); --pos) {
                if (pos + 4 >= location || !year_shape(text.substr(pos, 4)) ||
                    !digit(text[pos + 1]) || !digit(text[pos + 2]) || !digit(text[pos + 3]) ||
                    text[pos + 4] != U',') continue;
                auto prefix = pos;
                while (prefix && blank(text[prefix - 1])) --prefix;
                if (prefix <= floor || prefix == pos) continue;
                if (ends_with_word(text, prefix, U"the year")) return true;
                if ((ends_with_word(text, prefix, U"before") || ends_with_word(text, prefix, U"since")) &&
                    (!clock_shaped || text[pos + 2] >= U'6' || calendar_frame(text, prefix))) return true;
            }
        }
    }
    if (clause_edge && !clock_shaped) {
        // A geographic comparison can qualify the years of a historical event.
        auto place = before;
        for (const auto region : {U"states", U"kingdom", U"republic", U"empire", U"islands"}) {
            if (!ends_with_word(text, place, region) || !upper_letter(text[place - std::u32string_view(region).size()])) continue;
            for (unsigned words = 0; words < 4; ++words) {
                while (place && letter(text[place - 1])) --place;
                while (place && blank(text[place - 1])) --place;
                if (ends_with_word(text, place, U"as in") || ends_with_word(text, place, U"as in the")) return true;
                auto word = place;
                while (word && letter(text[word - 1])) --word;
                if (word == place || !upper_letter(text[word])) break;
            }
            break;
        }
    }
    if (before && !stop(text[before - 1]) && text[before - 1] != U';') return false;
    auto continuation = suffix;
    const bool comma = continuation < text.size() && text[continuation] == U',';
    if (comma) continuation = skip_space(text, continuation + 1);
    // Contiguous windows in parallel clauses can use the same spoken form as compact clock times.
    if (clock_shaped) return second < 2000 && (negative_person_subject(text, continuation) ||
        (comma && chronological_clause_subject(text, continuation) &&
            adjoining_temporal_span(text, from, continuation, first, second)));
    for (const auto cue : {U"while ", U"when ", U"he ", U"she ", U"they ", U"we ", U"it "})
        if (matches(text, continuation, cue)) return true;
    return false;
}

bool abbreviated_year_span(std::u32string_view text, size_t& at, size_t before, size_t dash,
                           std::vector<TextUnit>& out, bool era_prefix) {
    const auto next = dash + 1;
    const auto end = next + 2;
    if (dash != at + 4 || end > text.size() || !digit(text[next]) || !digit(text[next + 1]) ||
        (end < text.size() && (digit(text[end]) || letter(text[end])))) return false;
    const auto suffix = skip_space(text, end);
    if (suffix + 1 < text.size() && text[suffix] == U'.' && digit(text[suffix + 1]))
        return false;
    const bool season = matches(text, suffix, U"season ") || matches(text, suffix, U"season.") ||
        matches(text, suffix, U"season,") || text.substr(suffix) == U"season";
    const bool event_period = ends_with_word(text, before, U"war of") || ends_with_word(text, before, U"campaign of");
    const bool labelled = era_prefix || ends_with_word(text, before, U"the years") || season_of(text, before) || event_period;
    auto clause_start = ends_with_word(text, before, U"in") ? before - 2 : before;
    while (clause_start && blank(text[clause_start - 1])) --clause_start;
    const bool introductory = clause_start < before &&
        (!clause_start || stop(text[clause_start - 1]) || text[clause_start - 1] == U';') &&
        (matches(text, suffix, U"came ") || matches(text, suffix, U"began ") || matches(text, suffix, U"occurred "));
    bool past_perfect = false;
    if (ends_with_word(text, before, U"had in") && (text[at + 2] >= U'6' || text[next] >= U'6')) {
        for (const auto participle : {U"taken ", U"seen ", U"been ", U"made ", U"lost ", U"left ",
                                      U"travelled ", U"traveled ", U"visited ", U"written ", U"sailed "}) {
            if (matches(text, suffix, participle)) {
                past_perfect = true;
                break;
            }
        }
    }
    const bool contextual = ends_with_word(text, before, U"all around") || ends_with_word(text, before, U"during");
    if (!labelled && !contextual && !introductory && !past_perfect && !(season && ends_with_word(text, before, U"the"))) return false;
    if (!season && !introductory && !past_perfect && suffix < text.size() && !stop(text[suffix]) &&
        std::u32string_view(U",;)").find(text[suffix]) == std::u32string_view::npos) return false;
    const auto first_text = ascii(text.substr(at, 4));
    const auto first = number(first_text);
    auto second = first - first % 100 + number(ascii(text.substr(next, 2)));
    // A range can cross centuries, as in the 1999-00 season.
    if (second < first) second += 100;
    if ((!era_prefix && first < 1400) || second >= 2100 || second == first || second - first > (labelled ? 30 : 12) ||
        english_identifier_context(text, before)) return false;
    const bool short_reading = (era_prefix || event_period || introductory || past_perfect) &&
        first / 100 == second / 100 && second % 100 >= 10;
    emit(out, true, english_year(first_text) + " to " +
        english_year(std::to_string(short_reading ? second % 100 : second)));
    at = end;
    return true;
}

bool heading_uses_years(std::u32string_view text, size_t before) {
    if (!before || std::u32string_view(U":,.").find(text[before - 1]) == std::u32string_view::npos) return false;
    const auto end = before - 1;
    const bool separate_date = text[end] == U'.';
    if (separate_date && !ends_with_word(text, end, U"early life") && !ends_with_word(text, end, U"childhood") &&
        !ends_with_word(text, end, U"education") && !ends_with_word(text, end, U"reign") &&
        !ends_with_word(text, end, U"presidency")) return false;
    auto start = end;
    while (start && end - start < 96 && !stop(text[start - 1]) && text[start - 1] != U';') --start;
    if (start && !stop(text[start - 1])) return false;
    unsigned capitalized = 0;
    for (auto pos = start; pos < end;) {
        if (blank(text[pos]) || text[pos] == U'-' || text[pos] == U'—') {
            ++pos;
            continue;
        }
        const auto word = pos;
        while (pos < end && (letter(text[pos]) || text[pos] == U'\'')) ++pos;
        if (word == pos) return false;
        const auto token = text.substr(word, pos - word);
        if (separate_date && !std::all_of(token.begin(), token.end(), [](char32_t c) {
            return c == U'\'' || upper_letter(c);
        })) return false;
        for (const std::u32string_view label : {U"model", U"device", U"serial", U"part", U"version", U"firmware",
                                               U"code", U"sample", U"stock", U"inventory", U"batch", U"reference",
                                               U"score", U"equation", U"formula", U"difference", U"example",
                                               U"exercise", U"voltage", U"measurement", U"result", U"ticket",
                                               U"answer", U"quantity", U"number", U"pin", U"sku", U"street",
                                               U"id", U"identifier", U"calculate", U"subtract", U"subtraction",
                                               U"arithmetic", U"math", U"range", U"value", U"temperature",
                                               U"pressure", U"frequency", U"duration", U"speed"}) {
            const bool same_size = token.size() == label.size();
            const bool plural = token.size() == label.size() + 1 && lower(token.back()) == U's';
            if ((same_size || plural) && matches(token, 0, label)) return false;
        }
        if (upper_letter(token.front())) {
            ++capitalized;
            continue;
        }
        constexpr std::u32string_view connectors[]{
            U"a", U"an", U"the", U"and", U"or", U"for", U"in", U"on", U"of", U"from", U"to", U"with", U"by", U"at"};
        if (std::find(std::begin(connectors), std::end(connectors), token) == std::end(connectors)) return false;
    }
    return capitalized >= 2;
}

bool parenthetical_year_alternatives(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (!at || text[at - 1] != U'(' || text.size() - at < 13 || !year_shape(text.substr(at, 4))) return false;
    auto end = at;
    const auto first = scan_digits(text, end);
    const auto connector = skip_space(text, end);
    if (first.size() != 4 || connector == end || !matches(text, connector, U"or ")) return false;
    const auto next = skip_space(text, connector + 3);
    end = next;
    const auto second = scan_digits(text, end);
    const auto close = skip_space(text, end);
    if (!year_shape(text.substr(next, end - next)) || close == text.size() || text[close] != U')' ||
        number(second) <= number(first) || number(second) - number(first) > 2) return false;
    const auto suffix = skip_space(text, close + 1);
    if (suffix < text.size() && std::u32string_view(U"+-−=*/^<>×÷").find(text[suffix]) != std::u32string_view::npos)
        return false;
    auto before = at - 1;
    while (before && blank(text[before - 1])) --before;
    for (const auto cue : {U"went overland", U"sailed", U"emigrated", U"was born", U"died",
                           U"was founded", U"was established", U"was published"}) {
        if (!ends_with_word(text, before, cue)) continue;
        emit(out, true, english_year(first) + " or " + english_year(second));
        at = end;
        return true;
    }
    return false;
}

bool repeats_calendar_year(std::u32string_view text, size_t before, std::u32string_view year) {
    const auto floor = before > 160 ? before - 160 : 0;
    for (auto at = before; at > floor;) {
        --at;
        if (text[at] == U'\n') return false;
        if (text[at] != year.front() || !matches(text, at, year) || at + year.size() >= before) continue;
        const auto end = at + year.size();
        if (!blank(text[end]) && text[end] != U',' &&
            (text[end] != U'.' || digit(text[end + 1]))) continue;
        auto prefix = at;
        while (prefix && blank(text[prefix - 1])) --prefix;
        if (prefix == at) continue;
        if (ends_with_word(text, prefix, U"the year") || ends_with_word(text, prefix, U"born in") ||
            ends_with_word(text, prefix, U"died in") || ends_with_word(text, prefix, U"dated")) return true;
        if (year[2] >= U'6' && ends_with_word(text, prefix, U"in")) {
            auto clause = prefix - 2;
            while (clause && blank(text[clause - 1])) --clause;
            if (!clause || stop(text[clause - 1]) || text[clause - 1] == U',' || text[clause - 1] == U';')
                return true;
        }
    }
    return false;
}

bool life_date_range_label(std::u32string_view text, size_t before) {
    if (before && text[before - 1] == U'(') --before;
    const auto trim = [&] {
        while (before && (blank(text[before - 1]) || text[before - 1] == U'\n')) --before;
    };
    trim();
    if (before && (text[before - 1] == U':' || text[before - 1] == U'.')) --before;
    trim();
    for (const auto label : {U"life dates", U"birth and death dates", U"dates of his life", U"dates of her life",
                             U"years of his life", U"years of her life", U"lifespan", U"life span"}) {
        if (ends_with_word(text, before, label)) return true;
    }
    return false;
}

bool dated_destination_interval(std::u32string_view text, size_t end) {
    // A passive motion verb and its named destination establish the interval.
    auto place = end;
    while (place && letter(text[place - 1])) --place;
    if (place < end && upper_letter(text[place])) {
        while (place && blank(text[place - 1])) --place;
        if (ends_with_word(text, place, U"to")) {
            const auto bound = place > 42 ? place - 42 : 0;
            for (auto pos = place - 2; pos > bound && !language_boundary(text, pos - 1, true); --pos) {
                if (!blank(text[pos])) continue;
                for (const auto event : {U"were committed", U"was committed", U"were transferred", U"was transferred",
                                          U"were deported", U"was deported", U"were transported"})
                    if (ends_with_word(text, pos, event)) return true;
            }
        }
    }
    return false;
}

bool chronological_between(std::u32string_view text, size_t end) {
    for (const auto phrase : {U"brought to light", U"was published", U"were published", U"was in office",
                              U"took place", U"was in power"}) {
        if (ends_with_word(text, end, phrase)) return true;
    }
    // "Reduced the price of horses between A and B" modifies the action, while
    // "the price of horses was between A and B" gives the values themselves.
    const auto floor = end > 48 ? end - 48 : 0;
    for (auto left = end; left > floor; --left) {
        const auto c = text[left - 1];
        if (letter(c) || c == U'-') continue;
        if (!blank(c)) break;
        if (left == end) continue;
        auto prefix = left;
        while (prefix > floor && blank(text[prefix - 1])) --prefix;
        for (const auto phrase : {U"reduced the price of", U"raised the price of", U"lowered the price of"}) {
            if (ends_with_word(text, prefix, phrase)) return true;
        }
    }
    return false;
}

bool shortened_year_range(std::u32string_view text, size_t& at, size_t before, size_t separator,
                          std::vector<TextUnit>& out) {
    const auto next = skip_space(text, separator + 3);
    if (next == text.size() || !digit(text[next]) ||
        (next + 2 < text.size() && digit(text[next + 1]) && digit(text[next + 2]))) return false;
    auto end = next;
    const auto last = scan_digits(text, end);
    if (end < text.size() && letter(text[end])) return false;
    const auto suffix = skip_space(text, end);
    if (suffix < text.size() && text[suffix] == U'.' && suffix + 1 < text.size() && digit(text[suffix + 1]))
        return false;
    const auto first = ascii(text.substr(at, 4));
    const auto first_year = number(first);
    if (first_year < 1400) return false;

    const bool budget = suffix > end && (matches(text, suffix, U"budget ") || matches(text, suffix, U"budget.") ||
        matches(text, suffix, U"fiscal year") || matches(text, suffix, U"appropriation ")) &&
        (ends_with_word(text, before, U"the") || ends_with_word(text, before, U"fiscal year"));
    if (!budget && suffix < text.size() && !stop(text[suffix]) && text[suffix] != U',' &&
        text[suffix] != U';' && text[suffix] != U')' && !matches(text, suffix, U"when ") &&
        !matches(text, suffix, U"while ")) return false;
    if (!budget && !ends_with_word(text, before, U"years") && !ends_with_word(text, before, U"fiscal year")) {
        bool historical = false;
        if (ends_with_word(text, before, U"in")) {
            auto prefix = before - 2;
            while (prefix && blank(text[prefix - 1])) --prefix;
            for (const auto cue : {U"became law", U"was enacted", U"was repealed", U"was founded", U"first met",
                                   U"prisons found them", U"was published", U"was ratified"})
                historical |= ends_with_word(text, prefix, cue);
        } else if (ends_with_word(text, before, U"about") || ends_with_word(text, before, U"around")) {
            const auto floor = before > 80 ? before - 80 : 0;
            for (auto pos = before; pos > floor && !stop(text[pos - 1]); --pos) {
                if (!blank(text[pos])) continue;
                if (ends_with_word(text, pos, U"epidemic") || ends_with_word(text, pos, U"outbreak") ||
                    ends_with_word(text, pos, U"was founded")) {
                    historical = true;
                    break;
                }
            }
        }
        if (!historical) return false;
    }
    if (english_identifier_context(text, before)) return false;
    const unsigned span = last.size() == 1 ? 10 : 100;
    auto last_year = first_year - first_year % span + number(last);
    if (last_year < first_year) last_year += span;
    if (last_year <= first_year || last_year >= 2100 || last_year - first_year > 20) return false;
    const bool expand = last_year / span != first_year / span || last.front() == '0';
    emit(out, true, english_year(first) + " to " + english_year(expand ? std::to_string(last_year) : last));
    at = end;
    return true;
}

// Coordinated periods, e.g. "1850–1860 and (1920–1925)". Parse both
// spans together. Quantities, IDs, time-of-day ranges and math retain
// their existing parsers.
bool paired_year_ranges(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (text.size() - at < 23 || text[at + 4] != U'-') return false;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    if (before && !ends_with_word(text, before, U"in") && !ends_with_word(text, before, U"during") &&
        !ends_with_word(text, before, U"years") && !ends_with_word(text, before, U"periods")) return false;
    const auto span = [&](size_t pos) {
        if (text.size() - pos < 9 || text[pos + 4] != U'-') return false;
        const auto a = text.substr(pos, 4), b = text.substr(pos + 5, 4);
        if (!year_shape(a) || !year_shape(b) || !std::all_of(a.begin(), a.end(), digit) ||
            !std::all_of(b.begin(), b.end(), digit)) return false;
        const auto x = number(ascii(a)), y = number(ascii(b));
        return x >= 1400 && y > x && y - x <= 125;
    };
    if (!span(at)) return false;
    const auto link = skip_space(text, at + 9);
    if (!matches(text, link, U"and ") || link == at + 9) return false;
    auto next = skip_space(text, link + 4);
    const bool wrapped = next < text.size() && text[next] == U'(';
    if (wrapped) next = skip_space(text, next + 1);
    if (!span(next)) return false;
    auto end = next + 9;
    if (wrapped) {
        end = skip_space(text, end);
        if (end == text.size() || text[end++] != U')') return false;
    }
    const auto tail = skip_space(text, end);
    if (tail < text.size() && !stop(text[tail]) && text[tail] != U',' && text[tail] != U';') return false;
    const auto say = [&](size_t pos) {
        return english_year(ascii(text.substr(pos, 4))) + " to " + english_year(ascii(text.substr(pos + 5, 4)));
    };
    emit(out, true, say(at) + " and " + say(next));
    at = end;
    return true;
}

// A letter alone is not a name. Require a capitalized surname or a
// preceding dotted initial, allowing a comma between surname and initials.
bool follows_author_name(std::u32string_view text, size_t first) {
    auto end = first;
    while (end && blank(text[end - 1])) --end;
    if (end && text[end - 1] == U',') {
        --end;
        while (end && blank(text[end - 1])) --end;
    }
    const bool initial = end && text[end - 1] == U'.';
    if (initial) {
        --end;
        while (end && blank(text[end - 1])) --end;
    }
    auto start = end;
    while (start && letter(text[start - 1])) --start;
    return start < end && upper_letter(text[start]) && (initial ? end - start == 1 : end - start > 1);
}

bool archive_boundary(std::u32string_view text, size_t after) {
    const auto tail = skip_space(text, after);
    return tail == text.size() || text[tail] == U'"' || text[tail] == U';' ||
        (stop(text[tail]) && (tail + 1 == text.size() || !digit(text[tail + 1])));
}

// Consume "Surname, J. R. 1987" together so initials like A. D. cannot
// become an era, or add a sentence break when replayed on older boards.
bool archive_citation(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    auto end = at;
    while (end && blank(text[end - 1])) --end;
    if (!end || text[end - 1] != U',') return false;
    --end;
    while (end && blank(text[end - 1])) --end;
    auto name = end;
    while (name && letter(text[name - 1])) --name;
    if (end - name < 2 || !upper_letter(text[name]) || short_identifier_label(text, end)) return false;
    char initials[6];
    size_t count = 0, cursor = at;
    while (cursor < text.size() && upper_letter(text[cursor]) && count < std::size(initials)) {
        initials[count++] = static_cast<char>(text[cursor]);
        const auto dot = skip_space(text, cursor + 1);
        if (dot == text.size() || text[dot] != U'.') return false;
        cursor = skip_space(text, dot + 1);
        if (cursor == dot + 1 && cursor < text.size() && digit(text[cursor])) return false;
    }
    const auto field = text.substr(cursor, 4);
    if (!count || !year_shape(field) || (field[0] == U'1' && field[1] < U'5') ||
        !digit(field[1]) || !digit(field[2]) || !digit(field[3]) ||
        !archive_boundary(text, cursor + 4) || classify_calendar_mark(U"@", true, false) != CalendarMark::year)
        return false;
    for (size_t i = 0; i < count; ++i) emit(out, true, std::string(1, initials[i]));
    emit(out, true, english_year(ascii(field)));
    at = cursor + 4;
    return true;
}

// Only headings for publications or recurring events can introduce a
// calendar field. Do not generalize a modifier such as "annual" to an
// unrelated noun (annual revenue, annual mileage, etc.).
CalendarMark archive_heading(std::u32string_view text, size_t before) {
    --before;
    while (before && blank(text[before - 1])) --before;
    auto first = before;
    while (first && letter(text[first - 1])) --first;
    if (first == before) return CalendarMark::unknown;
    for (std::u32string_view noun : {U"report", U"summary", U"review", U"highlights", U"results",
                                    U"overview", U"recap", U"edition"}) {
        if (before - first != noun.size() || !matches(text, first, noun)) continue;
        auto end = first;
        while (end && blank(text[end - 1])) --end;
        auto start = end;
        while (start && letter(text[start - 1])) --start;
        if (start == end || end - start > 20) return CalendarMark::unknown;
        std::u32string label(text.substr(start, end - start));
        label += U' ';
        label += noun;
        return classify_calendar_heading(label);
    }
    for (std::u32string_view noun : {U"champion", U"champions", U"winner", U"winners", U"finalist",
                                    U"finalists", U"championship", U"championships", U"season", U"graduation",
                                    U"birth", U"death", U"inauguration", U"publication", U"published", U"founded"})
        if (before - first == noun.size() && matches(text, first, noun))
            return classify_calendar_heading(noun);
    return CalendarMark::unknown;
}

// An English parenthetical can date a publication, count a quantity or
// contain an identifier. Only resolve high confidence calendar and count
// readings here. Keep explicit identifiers separate from expressions.
bool marked_calendar_field(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (!at || (text[at] == U'1' && text[at + 1] < U'4') || digit(text[at - 1]) || letter(text[at - 1]))
        return false;
    auto open = at;
    while (open && blank(text[open - 1])) --open;
    const bool wrapped = open && text[open - 1] == U'(';
    auto end = skip_space(text, at + 4);
    const bool span = end < text.size() && (text[end] == U'-' || text[end] == U'—');
    if (!span && !wrapped) return false;
    size_t last = at;
    if (span) {
        last = skip_space(text, end + 1);
        if (!year_shape(text.substr(last, 4)) || !digit(text[last + 1]) ||
            !digit(text[last + 2]) || !digit(text[last + 3])) return false;
        const auto start_year = number(ascii(text.substr(at, 4)));
        const auto finish = number(ascii(text.substr(last, 4)));
        if (finish <= start_year || finish - start_year > 125) return false;
        end = skip_space(text, last + 4);
    }
    if (wrapped) {
        if (end == text.size() || text[end] != U')') return false;
        end = skip_space(text, end + 1);
        --open;
    } else if (end < text.size() && !stop(text[end]) && text[end] != U'"' && text[end] != U',') {
        return false;
    }
    if (end < text.size() && (std::u32string_view(U"+-−=/*^<>×÷%").find(text[end]) != text.npos ||
        (text[end] == U'.' && end + 1 < text.size() && digit(text[end + 1])))) return false;
    const bool unit = end < text.size() && (has_quantity_suffix(text, end) || spelled_english_unit(text, end));
    while (open && blank(text[open - 1])) --open;
    if (!open) return false;
    if (short_identifier_label(text, open)) {
        if (span || unit) return false;
        emit(out, true, digit_words(ascii(text.substr(at, 4)), true));
        at += 4;
        return true;
    }
    if (english_identifier_context(text, open)) return false;
    const bool dotted = text[open - 1] == U'.';
    if (dotted) {
        if (!wrapped) return false;
        --open;
        while (open && blank(text[open - 1])) --open;
    }
    auto first = open;
    while (first && letter(text[first - 1])) --first;
    const auto head = text.substr(first, open - first);
    if (head.empty() || (first && digit(text[first - 1]))) return false;
    const bool capital = upper_letter(head.front());
    if (dotted && (head.size() != 1 || !capital || !follows_author_name(text, first))) return false;
    const auto reading = classify_calendar_mark(dotted ? U"@" : head, capital, span);
    if (reading == CalendarMark::year && !unit) {
        auto value = english_year(ascii(text.substr(at, 4)));
        if (span) value += " to " + english_year(ascii(text.substr(last, 4)));
        emit(out, true, std::move(value));
    } else if (reading == CalendarMark::quantity && !capital && wrapped) {
        // Require a noun phrase for quantities. Bare nouns, temporal
        // adverbs and citation titles retain the original year decision.
        auto prefix = first;
        while (prefix && blank(text[prefix - 1])) --prefix;
        bool determiner = false;
        for (const auto word : {U"the", U"a", U"an", U"our", U"my", U"your", U"their", U"his",
                                U"her", U"its", U"final", U"current", U"combined", U"reported", U"annual"})
            if (ends_with_word(text, prefix, word)) determiner = true;
        if (!determiner) return false;
        auto value = cardinal(ascii(text.substr(at, 4)), true);
        if (span) value += " to " + cardinal(ascii(text.substr(last, 4)), true);
        emit(out, true, std::move(value));
    } else return false;
    at = last + 4;
    return true;
}

// Prefer a cardinal interval over a date or subtraction only when
// the local context supplies a quantity and both endpoints are complete.
bool contextual_dash_amount(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (!at || !blank(text[at - 1]) || text[at] == U'0') return false;
    auto pos = at;
    while (pos < text.size() && digit(text[pos])) ++pos;
    if (pos - at > 7) return false;
    const auto dash = skip_space(text, pos);
    if (dash == text.size() || (text[dash] != U'-' && text[dash] != U'—')) return false;
    const auto next = skip_space(text, dash + 1);
    if (next == text.size() || !digit(text[next]) || text[next] == U'0') return false;
    auto end = next;
    while (end < text.size() && digit(text[end])) ++end;
    if (end - next > 7 || end - next < pos - at) return false;
    const auto tail = skip_space(text, end);
    if (tail < text.size() && !stop(text[tail]) && text[tail] != U',' && text[tail] != U';' &&
        text[tail] != U')') return false;
    if (tail + 1 < text.size() && (text[tail] == U'.' || text[tail] == U',') && digit(text[tail + 1])) return false;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    if (!before || (!letter(text[before - 1]) && text[before - 1] != U':' && text[before - 1] != U',') ||
        dash_amount_margin(text, at, end) < 24) return false;
    const auto a = number(ascii(text.substr(at, pos - at)));
    const auto b = number(ascii(text.substr(next, end - next)));
    if (b <= a) return false;
    const auto link = ends_with_word(text, before, U"between") ? " and " : " to ";
    emit(out, true, en_cardinal(a) + link + en_cardinal(b));
    at = end;
    return true;
}

// Fallback after the explicit date grammars. A short second year must
// advance the first and must not be part of a longer date or serial.
bool contextual_dash_years(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (!at || at + 7 > text.size() || !blank(text[at - 1])) return false;
    const auto dash = skip_space(text, at + 4);
    if (dash == text.size() || (text[dash] != U'-' && text[dash] != U'—')) return false;
    const auto next = skip_space(text, dash + 1);
    auto end = next;
    while (end < text.size() && digit(text[end])) ++end;
    if (end - next != 2 && end - next != 4) return false;
    const auto tail = skip_space(text, end);
    if ((tail < text.size() && std::u32string_view(U"+-—−=*/^<>×÷%$£€#").find(text[tail]) != text.npos) ||
        (end < text.size() && letter(text[end])) ||
        (end + 1 < text.size() && (text[end] == U'.' || text[end] == U',') && digit(text[end + 1])) ||
        has_quantity_suffix(text, tail) || spelled_english_unit(text, tail)) return false;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    if (!before || english_identifier_context(text, before) ||
        std::u32string_view(U"+-—−=*/^<>×÷%$£€#").find(text[before - 1]) != text.npos) return false;
    const auto first = ascii(text.substr(at, 4));
    const auto second = ascii(text.substr(next, end - next));
    const auto a = number(first);
    auto b = number(second);
    if (second.size() == 2) {
        b += a - a % 100;
        if (b < a) b += 100;
        if (b - a > 30) return false;
    }
    // A single academic cycle is conventionally read as a paired label
    // ("school year twenty fifteen sixteen"), without an intervening "to".
    if (b == a + 1 && (ends_with_word(text, before, U"school year") ||
        matches(text, tail, U"school year") ||
        (second.size() == 2 && text[before - 1] == U','))) return false;
    if (a < 1400 || b <= a || b >= 2100 || b - a > 450 ||
        dash_year_margin(text, at, end) < 18) return false;
    const auto last = second.size() == 2 && a / 100 != b / 100 ? std::to_string(b) : second;
    const auto link = ends_with_word(text, before, U"between") ? " and " : " to ";
    emit(out, true, english_year(first) + link + english_year(last));
    at = end;
    return true;
}

bool english_year_range(std::u32string_view text, size_t& at, std::vector<TextUnit>& out, bool era_prefix = false) {
    if (text.size() - at < 6 || !year_shape(text.substr(at, 4)) ||
        !digit(text[at + 1]) || !digit(text[at + 2]) || !digit(text[at + 3]) || digit(text[at + 4])) return false;
    const auto separator = skip_space(text, at + 4);
    auto sep = separator;
    if (sep < text.size() && text[sep] == U',') sep = skip_space(text, sep + 1);
    if (sep == text.size()) return false;
    const bool dash = text[sep] == U'-' || text[sep] == U'—';
    const bool wave = text[sep] == U'~';
    const bool and_range = sep > at + 4 && matches(text, sep, U"and ");
    const bool to_range = sep > at + 4 && matches(text, sep, U"to ");
    const bool up_to_range = sep > at + 4 && matches(text, sep, U"up to ");
    if (!dash && !wave && !and_range && !to_range && !up_to_range) return false;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    bool duration_dates = false;
    if (to_range && ends_with_word(text, before, U"from")) {
        auto duration = before - 4;
        while (duration && blank(text[duration - 1])) --duration;
        if (duration && text[duration - 1] == U',') {
            --duration;
            while (duration && blank(text[duration - 1])) --duration;
            duration_dates = ends_with_word(text, duration, U"years") || ends_with_word(text, duration, U"year");
        }
    }
    if (sep != separator && !duration_dates) return false;
    auto span_end = text.size() - (text.back() == U'.' ? 1 : 0);
    const bool wrapped = at == 1 && text.front() == U'(' && text[span_end - 1] == U')';
    if (wrapped) --span_end;
    if (dash && (!before || wrapped) && sep == at + 4 && (span_end == sep + 3 || span_end == sep + 5)) {
        // Compact year spans as standalone headings. Exclude dates such as
        // 2024-05, expressions, quantities and abbreviated years across centuries.
        const auto final = text.substr(sep + 1, span_end - sep - 1);
        if (std::all_of(final.begin(), final.end(), digit)) {
            const auto first = ascii(text.substr(at, 4));
            const auto last = ascii(final);
            const auto begin = number(first);
            const auto finish = last.size() == 2 ? begin / 100 * 100 + number(last) : number(last);
            if (begin >= 1400 && finish > begin && finish <= begin + 125 && finish < 2100 &&
                (last.size() == 4 || number(last) > 12)) {
                emit(out, true, english_year(first) + " to " + english_year(last));
                at = span_end;
                return true;
            }
        }
    }
    if (dash && abbreviated_year_span(text, at, before, sep, out, era_prefix)) return true;
    const bool labelled_between = ends_with_word(text, before, U"between the years") ||
        ends_with_word(text, before, U"between years") ||
        ends_with_word(text, before, U"years between");
    const bool contextual_between = !labelled_between && and_range && ends_with_word(text, before, U"between");
    const bool between = labelled_between || contextual_between;
    const bool seasonal = and_range && season_of(text, before);
    const bool campaign = and_range && ends_with_word(text, before, U"campaign of");
    const bool in_pair = and_range && ends_with_word(text, before, U"in");
    const bool qualified_pair = and_range && (ends_with_word(text, before, U"as early as") ||
        ends_with_word(text, before, U"as late as") || ends_with_word(text, before, U"as far back as"));
    bool record_span = false;
    if (to_range && (ends_with_word(text, before, U"from about") || ends_with_word(text, before, U"from around"))) {
        auto left = before - (ends_with_word(text, before, U"from about") ? 10 : 11);
        const auto floor = left > 112 ? left - 112 : 0;
        for (; left > floor && !stop(text[left - 1]) && text[left - 1] != U';'; --left) {
            if (!blank(text[left])) continue;
            if (ends_with_word(text, left, U"brought down the records") ||
                ends_with_word(text, left, U"historical records") || ends_with_word(text, left, U"chronological records")) {
                record_span = true;
                break;
            }
        }
    }
    const bool era = era_prefix || ends_with_word(text, before, U"from a.d.") || ends_with_word(text, before, U"from ad") ||
        ends_with_word(text, before, U"from ce");
    const bool from = duration_dates || record_span || ends_with_word(text, before, U"years from") || ends_with_word(text, before, U"year from") ||
        ends_with_word(text, before, U"lived from") || ends_with_word(text, before, U"served from") ||
        ends_with_word(text, before, U"dates from about") || ends_with_word(text, before, U"dates from around") ||
        ends_with_word(text, before, U"dating from about") || ends_with_word(text, before, U"dating from around") || era;
    const bool dated_from = dash && ends_with_word(text, before, U"from") && sep == at + 4;
    const bool contextual_from = to_range && ends_with_word(text, before, U"from");
    const bool spent = ends_with_word(text, before, U"spent from") || ends_with_word(text, before, U"worked from") ||
        ends_with_word(text, before, U"reigned from");
    const bool time_from = ends_with_word(text, before, U"time from") || ends_with_word(text, before, U"period from");
    const bool parenthetical = before && text[before - 1] == U'(';
    const bool calendar_in = dash && (ends_with_word(text, before, U"in") || ends_with_word(text, before, U"the period"));
    const bool explicit_life_dates = life_date_range_label(text, before);
    const bool labelled_period = ends_with_word(text, before, U"the years") || explicit_life_dates;
    const bool period = ends_with_word(text, before, U"during") || ends_with_word(text, before, U"in the period");
    const bool heading = dash && heading_uses_years(text, before);
    const bool year_pair = seasonal || campaign || in_pair || qualified_pair;
    if (to_range && shortened_year_range(text, at, before, sep, out)) return true;
    if (!between && !year_pair && !from && !contextual_from && !dated_from && !spent && !time_from &&
        !parenthetical && !labelled_period && !period && !heading && !calendar_in) return false;
    auto after_first = at;
    const auto first = scan_digits(text, after_first);
    size_t next = sep;
    const char* conjunction = between || year_pair ? " and " : " to ";
    if (dash || (!parenthetical && wave)) ++next;
    else {
        if (!between && !year_pair && !from && !contextual_from && !spent && !time_from &&
            !((labelled_period || parenthetical) && to_range)) return false;
        if ((between || year_pair) && and_range) next += 4;
        else if (!between && to_range) next += 3;
        else if (!between && era && up_to_range) {
            conjunction = " up to ";
            next += 6;
        } else return false;
    }
    next = skip_space(text, next);
    const bool abbreviated_parenthesis = parenthetical && dash && next < text.size() && text[next] == U'\'';
    if (abbreviated_parenthesis) ++next;
    auto end = next;
    auto second = scan_digits(text, end);
    if (parenthetical) {
        auto close = skip_space(text, end);
        if (abbreviated_parenthesis) {
            const auto initial_year = number(first);
            auto final_year = initial_year - initial_year % 100 + number(second);
            if (final_year < initial_year) final_year += 100;
            if (second.size() != 2 || final_year <= initial_year || final_year >= 2100 ||
                final_year - initial_year > 30) return false;
            if (initial_year / 100 != final_year / 100 || final_year % 100 < 10)
                second = std::to_string(final_year);
        } else if (second.empty()) {
            // A biography can leave the death year blank with a dash or a row of dashes.
            while (close < text.size() && close - sep <= 8 && (text[close] == U'-' || text[close] == U'—'))
                close = skip_space(text, close + 1);
        } else if (!year_shape(text.substr(next, end - next)) || first >= second ||
                   number(second) - number(first) > 125) {
            return false;
        }
        if (close == text.size() || text[close] != U')' ||
            (!abbreviated_parenthesis && !explicit_life_dates && !biographical_dates(text, before - 1))) return false;
        const auto suffix = skip_space(text, close + 1);
        const bool month_after = matches(text, suffix, U"in ") && date_month(text, skip_space(text, suffix + 3)).value;
        if (!month_after && suffix < text.size() && (std::u32string_view(U"+-−=*/^<>×÷").find(text[suffix]) != std::u32string_view::npos ||
                                     has_quantity_suffix(text, suffix) || spelled_english_unit(text, suffix))) return false;
        emit(out, true, second.empty() ? english_year(first) : english_year(first) + " to " + english_year(second));
        at = second.empty() ? close : end;
        return true;
    }
    const auto suffix = skip_space(text, end);
    if (!year_shape(text.substr(next, end - next)) || (first > second && !in_pair) ||
        (end < text.size() && (letter(text[end]) || (text[end] == U'.' && end + 1 < text.size() && digit(text[end + 1]))))) return false;
    if (era_prefix && suffix < text.size() &&
        std::u32string_view(U"+-—−=*/^<>×÷").find(text[suffix]) != std::u32string_view::npos) return false;
    if (calendar_in) {
        const bool clock = first[2] < '6' && second[2] < '6' && first[3] == '0' && second[3] == '0';
        if (number(first) < 1400 || first >= second || number(second) - number(first) > 125 ||
            english_identifier_context(text, before) || clock || english_quantity_noun(text, suffix) ||
            (suffix < text.size() && std::u32string_view(U"+-−=*/^<>×÷%").find(text[suffix]) != text.npos)) return false;
    }
    if (dated_from && !from && (number(first) < 1400 || number(second) <= number(first) ||
        number(second) - number(first) > 125 || (suffix < text.size() &&
        std::u32string_view(U"+-−=*/^<>×÷%").find(text[suffix]) != text.npos))) return false;
    if (seasonal && number(second) - number(first) > 1) return false;
    if (explicit_life_dates && (first >= second || number(second) - number(first) > 125 ||
        (suffix < text.size() && std::u32string_view(U"+-−=*/^<>×÷").find(text[suffix]) != std::u32string_view::npos)))
        return false;
    if (heading && !explicit_life_dates) {
        const auto line_end = suffix < text.size() && text[suffix] == U'.' ? skip_space(text, suffix + 1) : suffix;
        if (number(first) < 1400 || number(second) <= number(first) || number(second) - number(first) > 125 ||
            (line_end < text.size() && text[line_end] != U'\n')) return false;
    }
    if ((contextual_between || contextual_from) && first < second && number(first) >= 1400 &&
        suffix < text.size() && !native_unit_suffix(text, suffix) && !spelled_english_unit(text, suffix) &&
        !measurement_unit(text, end, suffix)) {
        auto opening = before - (contextual_between ? 7 : 4);
        while (opening && blank(text[opening - 1])) --opening;
        const bool comma = text[suffix] == U',';
        const auto clause = comma ? skip_space(text, suffix + 1) : suffix;
        if ((!opening || stop(text[opening - 1]) || text[opening - 1] == U'\n') &&
            clause < text.size() && letter(text[clause]) && !matches(text, clause, U"and ") &&
            number(second) - number(first) <= (comma ? 500u : 125u)) {
            const auto score = opening_span_margin(text, clause);
            // A following counted noun should not trigger independent ID
            // readings for the two bounds. Leave uncertain spans to the
            // existing range, schedule and quantity parsers.
            if (!comma && score <= -28) {
                emit(out, true, en_cardinal(number(first)) + conjunction + en_cardinal(number(second)));
                at = end;
                return true;
            }
            if (score >= 30) {
                emit(out, true, english_year(first) + conjunction + english_year(second));
                at = end;
                return true;
            }
        }
    }
    if (contextual_between) {
        const bool annual_counts = ends_with_word(text, before, U"annually between") && matches(text, suffix, U"from ");
        const bool narrative_continues = suffix < text.size() && text[suffix] == U',' &&
            (first[2] >= '6' || second[2] >= '6') && chronological_clause_subject(text, skip_space(text, suffix + 1));
        const bool repeats_year = suffix < text.size() && text[suffix] == U',' &&
            repeats_calendar_year(text, before, text.substr(at, 4));
        auto subject_end = before - 7;
        while (subject_end && blank(text[subject_end - 1])) --subject_end;
        const bool documented_event = (suffix == text.size() || stop(text[suffix]) || text[suffix] == U',' ||
            text[suffix] == U';') && (dated_destination_interval(text, subject_end) ||
            ((first[2] >= '6' || second[2] >= '6' || calendar_frame(text, subject_end)) &&
             chronological_between(text, subject_end)));
        // A time interval and a quantity range can share the same digits.
        // Only accept a bounded interval with a clause boundary or continuation.
        const bool boundary = suffix == text.size() || stop(text[suffix]) || text[suffix] == U',' ||
            text[suffix] == U';' || text[suffix] == U')' || matches(text, suffix, U"at ") ||
            matches(text, suffix, U"in ") || matches(text, suffix, U"and ") || matches(text, suffix, U"for ") ||
            matches(text, suffix, U"before ") || matches(text, suffix, U"as ") || matches(text, suffix, U"with ");
        const bool clock = first[2] < '6' && second[2] < '6' &&
            (ends_with_word(text, subject_end, U"shift") || ends_with_word(text, subject_end, U"shift was") ||
             ends_with_word(text, subject_end, U"on duty") || ends_with_word(text, subject_end, U"meeting ran"));
        // An object after both bounds (manufactured between ... and ... cars)
        // can supply the same quantity evidence as in a sentence-initial range.
        if (subject_end && !boundary && !clock && first < second && number(first) >= 1400 &&
            number(second) - number(first) <= 125 && letter(text[suffix]) &&
            !short_identifier_label(text, subject_end) && !english_identifier_context(text, before) &&
            !native_unit_suffix(text, suffix) && !spelled_english_unit(text, suffix) &&
            !measurement_unit(text, end, suffix) && opening_span_margin(text, suffix) <= -28) {
            emit(out, true, en_cardinal(number(first)) + conjunction + en_cardinal(number(second)));
            at = end;
            return true;
        }
        const auto margin = subject_end && boundary && !clock ? year_pair_margin(text, at, end) : 0;
        const bool predicted = margin >= 32 && first < second && number(second) - number(first) <= 125;
        if (margin <= -32 && !short_identifier_label(text, subject_end) && !documented_event && !repeats_year && !narrative_continues &&
            (suffix == text.size() || stop(text[suffix])) && !english_identifier_context(text, before)) {
            emit(out, true, en_cardinal(number(first)) + " and " + en_cardinal(number(second)));
            at = end;
            return true;
        }
        if ((!titled_name(text, suffix) && !annual_counts && !narrative_continues && !repeats_year &&
             !documented_event && !predicted) ||
            number(first) < 1400 || english_identifier_context(text, before)) return false;
    }
    bool paired_purpose = false;
    if (in_pair && matches(text, suffix, U"to ")) {
        auto label = before - 2;
        while (label && blank(text[label - 1])) --label;
        const auto purpose = skip_space(text, suffix + 3);
        if (ends_with_word(text, label, U"made") || ends_with_word(text, label, U"conducted")) {
            for (const auto action : {U"introduce ", U"establish ", U"reform ", U"negotiate ", U"settle "})
                paired_purpose |= matches(text, purpose, action);
        }
    }
    if ((campaign || in_pair || qualified_pair) &&
        ((!paired_purpose && suffix < text.size() && !stop(text[suffix]) && text[suffix] != U',' &&
          text[suffix] != U';' && text[suffix] != U')') ||
         number(first) < 1400 || number(second) < 1400)) return false;
    const auto following = matches(text, suffix, U"in") ? skip_space(text, suffix + 2) : suffix;
    const bool prepositional_in = suffix > end && following > suffix + 2 && following < text.size() &&
        letter(text[following]) && !matches(text, following, U"long") && !matches(text, following, U"wide") &&
        !matches(text, following, U"tall") && !matches(text, following, U"deep");
    if (native_unit_suffix(text, suffix) || (!prepositional_in && measurement_unit(text, end, suffix)) ||
        spelled_english_unit(text, suffix)) return false;
    if (contextual_from && !from && !spent && !time_from &&
        !contextual_year_span(text, before - 4, suffix, number(first), number(second))) {
        // Reuse the paired-year classifier for prose such as "lived in
        // Paris from ... to ...". Preserve schedules and labelled codes.
        if (number(first) < 1400 || first >= second || number(second) - number(first) > 125 ||
            english_identifier_context(text, before - 4) ||
            (suffix < text.size() && !stop(text[suffix]) && text[suffix] != U',' && text[suffix] != U';')) return false;
        auto subject = before - 4;
        while (subject && blank(text[subject - 1])) --subject;
        if (!subject) return false;
        auto label = subject;
        for (std::u32string_view verb : {U"changed", U"changes", U"switched", U"moved", U"went", U"updated"}) {
            if (!ends_with_word(text, subject, verb)) continue;
            label -= verb.size();
            break;
        }
        while (label && blank(text[label - 1])) --label;
        if (short_identifier_label(text, label) || ends_with_word(text, label, U"model number") ||
            ends_with_word(text, label, U"serial") || ends_with_word(text, label, U"sku")) {
            emit(out, true, digit_words(first, true) + " to " + digit_words(second, true));
            at = end;
            return true;
        }
        const auto margin = year_pair_margin(text, at, end);
        if (margin <= -48 && (suffix == text.size() || stop(text[suffix]))) {
            // Read both amounts consistently instead of inferring a serial
            // number independently at the second endpoint.
            emit(out, true, en_cardinal(number(first)) + " to " + en_cardinal(number(second)));
            at = end;
            return true;
        }
        if (margin < 48) return false;
    }
    // An unlabelled range such as "during 1800-1930" can be a 24-hour schedule.
    if (((period && !labelled_period) || time_from) && first[2] < '6' && second[2] < '6') return false;
    if (spent && first[2] < '6' && second[2] < '6' && !prepositional_in && !matches(text, suffix, U"as ")) return false;
    emit(out, true, english_year(first) + conjunction + english_year(second));
    at = end;
    return true;
}

unsigned spelled_day(std::u32string_view text, size_t& at) {
    constexpr std::u32string_view ordinals[]{
        U"first", U"second", U"third", U"fourth", U"fifth", U"sixth", U"seventh", U"eighth", U"ninth",
        U"tenth", U"eleventh", U"twelfth", U"thirteenth", U"fourteenth", U"fifteenth", U"sixteenth",
        U"seventeenth", U"eighteenth", U"nineteenth", U"twentieth"};
    auto start = at;
    if (matches(text, start, U"the ")) start = skip_space(text, start + 4);
    if (matches(text, start, U"thirtieth") && (start + 9 == text.size() || !letter(text[start + 9]))) {
        at = start + 9;
        return 30;
    }
    unsigned tens = 0;
    for (const std::u32string_view prefix : {U"twenty", U"thirty"}) {
        const auto sep = start + prefix.size();
        if (!matches(text, start, prefix) || sep >= text.size() || (!blank(text[sep]) && text[sep] != U'-')) continue;
        tens = prefix == U"twenty" ? 20 : 30;
        start = skip_space(text, sep + 1);
        break;
    }
    const auto limit = tens == 30 ? 1 : tens == 20 ? 9 : std::size(ordinals);
    for (unsigned i = 0; i < limit; ++i) {
        const auto next = start + ordinals[i].size();
        if (matches(text, start, ordinals[i]) && (next == text.size() || !letter(text[next]))) {
            at = next;
            return tens + i + 1;
        }
    }
    return 0;
}

bool legacy_day_suffix(std::u32string_view text, size_t end, std::string_view digits) {
    if (digits.empty() || digits.size() > 2 || end >= text.size() || text[end] != U'd' ||
        (end + 1 < text.size() && (letter(text[end + 1]) || digit(text[end + 1])))) return false;
    if (digits.size() == 2 && digits.front() == '1') return false;
    return digits.back() == '2' || digits.back() == '3';
}

bool valid_date_parts(unsigned year, unsigned month, unsigned day);

struct CalendarDay {
    unsigned value;
    size_t end;
};

CalendarDay calendar_day(std::u32string_view text, size_t start) {
    auto end = start;
    const auto digits = scan_digits(text, end);
    if (digits.empty()) {
        const auto value = spelled_day(text, end);
        return {value, end};
    }
    if (digits.size() > 2 || number(digits) > 31) return {0, start};
    if (valid_ordinal_suffix(text, end, digits)) end += 2;
    else if (legacy_day_suffix(text, end, digits)) ++end;
    if (end < text.size() && (letter(text[end]) || digit(text[end]) ||
        (end + 1 < text.size() && (text[end] == U'.' || text[end] == U'/') && digit(text[end + 1])))) return {0, start};
    return {static_cast<unsigned>(number(digits)), end};
}

std::string calendar_sequence_year(std::u32string_view text, size_t& end) {
    auto next = skip_space(text, end);
    if (next < text.size() && text[next] == U',') next = skip_space(text, next + 1);
    const auto start = next;
    auto year = scan_digits(text, next);
    if (!year_shape(text.substr(start, next - start)) || (next < text.size() &&
        (letter(text[next]) || (text[next] == U'.' && next + 1 < text.size() && digit(text[next + 1]))))) return {};
    const auto suffix = skip_space(text, next);
    if (native_unit_suffix(text, suffix) || spelled_english_unit(text, suffix) ||
        (suffix < text.size() && std::u32string_view(U"=+−*/^<>×÷").find(text[suffix]) != std::u32string_view::npos))
        return {};
    if (const auto* unit = measurement_unit(text, next, suffix); unit && unit->suffix != U"in") return {};
    end = next;
    return year;
}

std::string_view calendar_day_range_connector(std::u32string_view text, size_t& next) {
    if (next == text.size()) return {};
    if (text[next] == U'-' || text[next] == U'—') { ++next; return "to"; }
    if (matches(text, next, U"through ")) { next += 8; return "through"; }
    if (matches(text, next, U"to ")) { next += 3; return "to"; }
    return {};
}

bool named_date_sequence(std::u32string_view text, size_t start, unsigned month, unsigned first,
                         size_t& end, std::vector<TextUnit>& out) {
    struct Item { unsigned day; bool comma; std::string_view connector; };
    std::array<Item, 7> following{};
    size_t count = 0, last = end;
    auto previous = first;
    for (; count < following.size();) {
        auto next = skip_space(text, last);
        const bool comma = next < text.size() && text[next] == U',';
        if (comma) next = skip_space(text, next + 1);
        auto connector = calendar_day_range_connector(text, next);
        if (connector.empty() && matches(text, next, U"and ")) { connector = "and"; next += 4; }
        if (connector.empty() && !comma) break;
        const auto day = calendar_day(text, skip_space(text, next));
        if (day.value <= previous) break;
        following[count++] = {day.value, comma, connector};
        previous = day.value;
        last = day.end;
        if (connector == "to" || connector == "through") break;
    }
    if (!count) return false;
    const auto year = calendar_sequence_year(text, last);
    if (year.empty()) {
        auto before = start;
        while (before && blank(text[before - 1])) --before;
        const auto tail = skip_space(text, last);
        const bool anchored = ends_with_word(text, before, U"on") || ends_with_word(text, before, U"from") ||
            ends_with_word(text, before, U"during");
        if (!anchored || (tail < text.size() && !stop(text[tail]) && text[tail] != U')' && text[tail] != U';'))
            return false;
    }
    if (!valid_date_parts(year.empty() ? 0 : number(year), month, previous)) return false;
    emit(out, true, english_date_words(month, first, {}, false));
    for (size_t i = 0; i < count; ++i) {
        const auto& item = following[i];
        if (item.comma) out.push_back({TextKind::punctuation, ",", true});
        if (!item.connector.empty()) emit(out, true, std::string(item.connector));
        emit(out, true, en_ordinal(item.day));
    }
    if (!year.empty()) emit(out, true, english_year(year));
    end = last;
    return true;
}

bool day_first_date_range(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) ||
        std::u32string_view(U"./+-−").find(text[at - 1]) != std::u32string_view::npos)) return false;
    auto probe = at + 1;
    if (probe < text.size() && digit(text[probe])) ++probe;
    if (probe < text.size() && digit(text[probe])) return false;
    for (unsigned letters = 0; letters < 2 && probe < text.size() && letter(text[probe]); ++letters) ++probe;
    probe = skip_space(text, probe);
    if (calendar_day_range_connector(text, probe).empty()) return false;
    const auto first = calendar_day(text, at);
    if (!first.value) return false;
    auto next = skip_space(text, first.end);
    const auto connector = calendar_day_range_connector(text, next);
    if (connector.empty()) return false;
    const auto last = calendar_day(text, skip_space(text, next));
    if (last.value <= first.value) return false;
    next = skip_space(text, last.end);
    if (next == last.end) return false;
    if (matches(text, next, U"of ")) next = skip_space(text, next + 3);
    const auto month = date_month(text, next);
    if (!month.value) return false;
    auto end = month.end;
    const auto year = calendar_sequence_year(text, end);
    if (year.empty() || !valid_date_parts(number(year), month.value, last.value)) return false;
    const bool article = !out.empty() && out.back().kind == TextKind::english &&
        (out.back().text == "the" || out.back().text == "The");
    emit(out, true, (article ? "" : "the ") + en_ordinal(first.value) + " " + std::string(connector) +
        " the " + en_ordinal(last.value) + " of " + ascii(month_names[month.value - 1]) + " " + english_year(year));
    at = end;
    return true;
}

bool named_date(std::u32string_view text, size_t& at, std::vector<TextUnit>& out, bool english_layout = false) {
    const bool day_first = digit(text[at]);
    auto end = at;
    DateMonth month;
    unsigned written_day = 0;
    bool legacy_ordinal = false;
    std::string day_or_year;
    if (day_first) {
        day_or_year = scan_digits(text, end);
        if (day_or_year.size() > 2) return false;
        const bool ordinal = ordinal_suffix(text, end);
        legacy_ordinal = !ordinal && legacy_day_suffix(text, end, day_or_year);
        end += ordinal ? 2 : legacy_ordinal ? 1 : 0;
        auto next = date_join(text, end);
        if (next == end) return false;
        if ((ordinal || legacy_ordinal) && matches(text, next, U"of") && next + 2 < text.size() && blank(text[next + 2]))
            next = skip_space(text, next + 2);
        month = date_month(text, next);
        if (!month.value) return false;
        // Lowercase "may" and "march" also occur as verbs after a number.
        if (!ordinal && !legacy_ordinal && (text.substr(next, month.end - next) == U"may" ||
            text.substr(next, month.end - next) == U"march")) {
            auto after = skip_space(text, month.end);
            if (scan_digits(text, after).size() != 4) return false;
        }
        // A comma can separate an issue or version from its release date.
        // An explicit ordinal still belongs to the date.
        const auto comma = skip_space(text, end);
        if (!ordinal && !legacy_ordinal && comma < next && text[comma] == U',') {
            auto past = at;
            while (past && blank(text[past - 1])) --past;
            auto first = past;
            while (first && letter(text[first - 1])) --first;
            if (numbered_month_field(text.substr(first, past - first))) return false;
        }
        end = month.end;
    } else {
        month = date_month(text, at);
        if (!month.value) return false;
        end = date_join(text, month.end);
        if (end == month.end) return false;
        day_or_year = scan_digits(text, end);
        if (day_or_year.empty()) {
            if (matches(text, end, U"of ")) {
                auto last = skip_space(text, end + 3);
                const auto start = last;
                const auto year = scan_digits(text, last);
                const auto suffix = skip_space(text, last);
                if (year_shape(text.substr(start, last - start)) &&
                    (last == text.size() || (!letter(text[last]) &&
                        !(text[last] == U'.' && last + 1 < text.size() && digit(text[last + 1])))) &&
                    !native_unit_suffix(text, suffix) && !spelled_english_unit(text, suffix)) {
                    const auto* unit = measurement_unit(text, last, suffix);
                    if (unit && unit->suffix != U"in") return false;
                    emit(out, true, english_date_words(month.value, 0, {}, false) + " of " + english_year(year));
                    at = last;
                    return true;
                }
            }
            written_day = spelled_day(text, end);
            if (!written_day) return false;
        } else if (ordinal_suffix(text, end)) end += 2;
        else if (legacy_day_suffix(text, end, day_or_year)) {
            legacy_ordinal = true;
            ++end;
        }
    }
    const auto day = written_day ? written_day : number(day_or_year);
    if (!day_first && day_or_year.size() == 4) {
        emit(out, true, english_date_words(month.value, 0, day_or_year, false));
        at = end;
        return true;
    }
    if (day_or_year.size() > 2 || day < 1 || day > 31) return false;
    if (!day_first && named_date_sequence(text, at, month.value, day, end, out)) {
        at = end;
        return true;
    }
    auto year_end = date_join(text, end);
    std::string year;
    bool editorial_period = false;
    const bool editorial_year = year_end < text.size() && text[year_end] == U'[';
    if (editorial_year) {
        auto closing = skip_space(text, year_end + 1);
        const auto start = closing;
        auto supplied = scan_digits(text, closing);
        closing = skip_space(text, closing);
        const bool period = closing < text.size() && text[closing] == U'.';
        if (period) closing = skip_space(text, closing + 1);
        if (year_shape(text.substr(start, supplied.size())) && closing < text.size() && text[closing] == U']') {
            year = std::move(supplied);
            year_end = closing + 1;
            editorial_period = period;
        }
    } else {
        year = scan_digits(text, year_end);
    }
    const bool year_present = year.size() == 4 && (editorial_year || year_end == text.size() || !letter(text[year_end]));
    if ((written_day || legacy_ordinal) && !year_present) return false;
    if (legacy_ordinal) {
        const auto year_value = number(year);
        const auto next = skip_space(text, year_end);
        if (year_value < 1000 || year_value >= 2100 || spelled_english_unit(text, next)) return false;
        if (const auto* unit = measurement_unit(text, year_end, next); unit && unit->suffix != U"in") return false;
    }
    if (!day_first && !written_day && !year.empty() && !year_present && year_end < text.size() && text[year_end] == U'/') {
        auto fraction_end = year_end + 1;
        const auto denominator = scan_digits(text, fraction_end);
        const auto unit = skip_space(text, fraction_end);
        if (!denominator.empty() && number(year) < number(denominator) &&
            (measurement_unit(text, fraction_end, unit) || spelled_english_unit(text, unit))) return false;
    }
    const bool article = day_first && !out.empty() && out.back().kind == TextKind::english &&
                         (out.back().text == "the" || out.back().text == "The");
    const auto delimiter = skip_space(text, end);
    if (english_layout && year_present && delimiter < text.size() && text[delimiter] == U',') {
        emit(out, true, english_date_words(month.value, day, {}, day_first, article));
        out.push_back({TextKind::silent_punctuation, ",", true});
        emit(out, true, english_year(year));
    } else {
        emit(out, true, english_date_words(month.value, day, year_present ? year : std::string{}, day_first, article));
    }
    if (editorial_period) out.push_back({TextKind::punctuation, ".", true});
    at = year_present ? year_end : end;
    return true;
}

bool journal_name_before(std::u32string_view text, size_t year) {
    auto end = year;
    const auto floor = year > 80 ? year - 80 : 0;
    for (unsigned words = 0; words < 8; ++words) {
        while (end > floor && (blank(text[end - 1]) || text[end - 1] == U'.')) --end;
        auto start = end;
        while (start > floor && letter(text[start - 1])) --start;
        if (start == end || (start == floor && start && letter(text[start - 1]))) return false;
        const auto word = text.substr(start, end - start);
        for (const auto journal : {U"Journal", U"Lancet", U"Nature", U"Proceedings", U"Transactions", U"Annals", U"Bulletin"}) {
            if (word == journal) return true;
        }
        if (word == U"J" && words) return true;
        if (!upper_letter(word.front()) && word != U"of" && word != U"the" && word != U"and" && word != U"in")
            return false;
        end = start;
    }
    return false;
}

bool plain_boundary(std::u32string_view text, size_t at);

// Tokenized references can separate every punctuation mark from its numbers.
// Accept an explicit page label or a complete volume, issue and page range.
bool english_citation_pages(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (!at || (!blank(text[at - 1]) && text[at - 1] != U'.') || text.size() - at < 3) return false;
    auto label = at;
    while (label && blank(text[label - 1])) --label;
    const bool dotted = label && text[label - 1] == U'.';
    if (dotted) {
        --label;
        while (label && blank(text[label - 1])) --label;
    }
    auto end = at;
    const auto take = [&](char32_t c) {
        auto pos = skip_space(text, end);
        if (pos >= text.size() || text[pos] != c) return false;
        end = skip_space(text, pos + 1);
        return true;
    };
    std::string volume, issue, bracket, final_issue;
    auto prefix = label ? label - 1 : 0;
    while (prefix && blank(text[prefix - 1])) --prefix;
    const bool single = label && text[label - 1] == U'p' && ends_with_word(text, label, U"p") &&
        (dotted || (prefix && text[prefix - 1] == U','));
    bool journal = false;
    if (!single && !ends_with_word(text, label, U"pp") && !ends_with_word(text, label, U"pages")) {
        if (text.size() - at < 8 || !blank(text[at - 1])) return false;
        volume = scan_digits(text, end);
        if (volume.empty() || volume.size() > 4 || volume.front() == '0') return false;
        if (take(U'.')) {
            issue = scan_digits(text, end);
            if (issue.empty() || issue.size() > 3) return false;
        }
        if (take(U'(')) {
            bracket = scan_digits(text, end);
            if (bracket.empty() || bracket.size() > 4 || bracket.front() == '0' ||
                (bracket.size() == 4 && (number(bracket) < 1400 || number(bracket) > 2099))) return false;
            if (take(U'-') || take(U'—')) {
                final_issue = scan_digits(text, end);
                if (final_issue.empty() || final_issue.size() > 3 || final_issue.front() == '0' ||
                    number(final_issue) <= number(bracket)) return false;
            }
            if (!take(U')')) return false;
            if (!take(U':')) {
                if (!take(U',')) return false;
                journal = true;
            }
        } else {
            if (!issue.empty() || volume.size() > 3 || !take(U',')) return false;
            journal = true;
        }
    }
    const auto first = scan_digits(text, end);
    if (first.empty() || first.size() > 6 || first.front() == '0' || (!take(U'-') && !take(U'—'))) return false;
    const auto last = scan_digits(text, end);
    if (last.empty() || last.size() > 6 || last.front() == '0' || number(last) <= number(first) ||
        !plain_boundary(text, end) || (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1]))) return false;
    // A comma can also introduce a list of serials or measurements.
    // Only the publication title is used for the learned journal score.
    if (journal || (single && !dotted)) {
        const auto tail = skip_space(text, end);
        if (has_quantity_suffix(text, tail) || spelled_english_unit(text, tail) ||
            (tail < text.size() && std::u32string_view(U"=+-*/%").find(text[tail]) != text.npos)) return false;
        if (journal) {
            // A parenthesized issue supplies strong layout evidence even
            // for unseen titles. A plain comma list needs a positive title.
            const bool dated_issue = bracket.size() == 4 && ends_with_word(text, label, U"number");
            if (!dated_issue && journal_margin(text, at, end) < (bracket.empty() ? 15 : -20)) return false;
            if (bracket.empty() && first.size() == 4 && number(first) >= 1400 && number(first) <= 2099)
                return false;
        }
    }
    if (!volume.empty()) {
        emit(out, true, scalar_reading(volume, issue, true));
        if (!bracket.empty()) {
            auto value = bracket.size() == 4 ? english_year(bracket) : en_cardinal(number(bracket));
            if (!final_issue.empty()) value += " to " + en_cardinal(number(final_issue));
            emit(out, true, value);
        }
        out.push_back({TextKind::punctuation, ",", true});
    }
    emit(out, true, en_cardinal(number(first)) + " to " + en_cardinal(number(last)));
    at = end;
    return true;
}

bool english_journal_citation(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (text.size() - at < 8 || !year_shape(text.substr(at, 4)) ||
        !digit(text[at + 1]) || !digit(text[at + 2]) || !digit(text[at + 3]) || digit(text[at + 4]) ||
        !at || !blank(text[at - 1])) return false;
    auto separator = skip_space(text, at + 4);
    DateMonth month;
    unsigned day = 0;
    if (separator > at + 4 && separator < text.size() && letter(text[separator])) {
        month = date_month(text, separator);
        if (!month.value) return false;
        separator = skip_space(text, month.end);
        if (separator > month.end && separator < text.size() && digit(text[separator])) {
            const auto raw_day = scan_digits(text, separator);
            day = number(raw_day);
            if (raw_day.size() > 2 || day < 1 || day > 31) return false;
            separator = skip_space(text, separator);
        }
    }
    if (separator >= text.size() || text[separator] != U';' || !journal_name_before(text, at)) return false;
    auto end = skip_space(text, separator + 1);
    const auto volume = scan_digits(text, end);
    if (volume.empty() || volume.size() > 4 || volume.front() == '0') return false;
    auto colon = skip_space(text, end);
    std::string issue;
    if (colon < text.size() && text[colon] == U'(') {
        end = skip_space(text, colon + 1);
        issue = scan_digits(text, end);
        const auto close = skip_space(text, end);
        if (issue.empty() || issue.size() > 3 || issue.front() == '0' || close >= text.size() || text[close] != U')')
            return false;
        colon = skip_space(text, close + 1);
    }
    if (colon >= text.size() || text[colon] != U':') return false;
    end = skip_space(text, colon + 1);
    const auto page = scan_digits(text, end);
    if (page.empty() || page.size() > 6 || page.front() == '0') return false;
    const auto dash = skip_space(text, end);
    unsigned final_page = 0;
    if (dash < text.size() && (text[dash] == U'-' || text[dash] == U'—')) {
        auto last_end = skip_space(text, dash + 1);
        const auto last = scan_digits(text, last_end);
        if (last.empty() || last.size() > 6) return false;
        const auto first_page = number(page);
        final_page = number(last);
        if (last.size() < page.size()) {
            unsigned radix = 1;
            for (size_t place = 0; place < last.size(); ++place) radix *= 10;
            final_page += first_page - first_page % radix;
            if (final_page < first_page) final_page += radix;
        }
        if (final_page <= first_page) return false;
        end = last_end;
    }
    const auto suffix = skip_space(text, end);
    if (suffix + 1 < text.size() && text[suffix] == U'.' && digit(text[suffix + 1])) return false;
    if (suffix < text.size() && !stop(text[suffix]) &&
        std::u32string_view(U",;)]").find(text[suffix]) == std::u32string_view::npos &&
        !matches(text, suffix, U"doi:") && !matches(text, suffix, U"PMID:")) return false;

    const auto year = ascii(text.substr(at, 4));
    emit(out, true, month.value ? english_date_words(month.value, day, year, false) : english_year(year));
    out.push_back({TextKind::punctuation, ",", true});
    emit(out, true, "volume " + en_cardinal(number(volume)));
    if (!issue.empty()) {
        out.push_back({TextKind::punctuation, ",", true});
        emit(out, true, "issue " + en_cardinal(number(issue)));
    }
    out.push_back({TextKind::punctuation, ",", true});
    const auto pages = en_cardinal(number(page));
    emit(out, true, final_page ? "pages " + pages + " to " + en_cardinal(final_page) : "page " + pages);
    at = end;
    return true;
}

constexpr std::u32string_view weekday_names[]{
    U"Monday", U"Tuesday", U"Wednesday", U"Thursday", U"Friday", U"Saturday", U"Sunday"};

bool short_calendar_name(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at + 3 >= text.size() || (at && !blank(text[at - 1]) && text[at - 1] != U'(')) return false;
    auto dot = at + 3;
    if (matches(text, at, U"Sept.") || matches(text, at, U"Tues.") || matches(text, at, U"Thur.")) ++dot;
    else if (matches(text, at, U"Thurs.")) dot += 2;
    if (text[dot] != U'.' || (dot + 1 < text.size() && !blank(text[dot + 1]) &&
        text[dot + 1] != U',' && text[dot + 1] != U')' && !stop(text[dot + 1]))) return false;
    for (auto i = at + 1; i < dot; ++i)
        if (!letter(text[i]) || upper_letter(text[i])) return false;
    const auto next = skip_space(text, dot + 1);
    if (next < text.size() && digit(text[next])) return false;
    const auto month = date_month(text, at);
    std::u32string_view name;
    if (month.value) {
        name = month_names[month.value - 1];
        if (name.size() == dot - at) return false;
    } else {
        for (const auto day : weekday_names)
            if (matches(text, at, day.substr(0, dot - at))) { name = day; break; }
        if (name.empty()) return false;
    }
    // A weekday and an explicit calendar date form a single phrase.
    const auto after = next < text.size() && text[next] == U',' ? skip_space(text, next + 1) : next;
    const auto following = date_month(text, after);
    const auto day = skip_space(text, following.end);
    const bool dated = !month.value && following.value && day < text.size() && digit(text[day]);
    // A conjunction inherits the role only from a date that has already
    // been resolved. "Alex and Jan." must not inherit a month reading.
    bool coordinated = false;
    if (out.size() >= 2 && out.back().kind == TextKind::english &&
        (out.back().text == "and" || out.back().text == "or" || out.back().text == "to")) {
        const auto& previous = out[out.size() - 2];
        const auto same = [&](std::u32string_view full) {
            return full.size() == previous.text.size() &&
                std::equal(full.begin(), full.end(), previous.text.begin(),
                    [](char32_t c, char x) { return lower(c) == lower(x); });
        };
        coordinated = previous.kind == TextKind::english && (month.value
            ? std::any_of(std::begin(month_names), std::end(month_names), same)
            : std::any_of(std::begin(weekday_names), std::end(weekday_names), same));
    }
    if (!dated && !coordinated && !calendar_abbreviation(text, at, dot + 1, !month.value)) return false;
    emit(out, true, ascii(name));
    // A terminal dot still ends a sentence, but not a date or a list item.
    if (dated) at = after;
    else at = next == text.size() || upper_letter(text[next]) ? dot : dot + 1;
    return true;
}

bool english_weekday_range(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && letter(text[at - 1])) return false;
    const auto parse_day = [&](size_t& pos) -> std::u32string_view {
        auto end = pos;
        while (end < text.size() && letter(text[end]) && end - pos < 10) ++end;
        const auto length = end - pos;
        if (end < text.size() && letter(text[end])) return {};
        for (const auto day : weekday_names) {
            if (length != day.size() && length != 3) continue;
            if (!matches(text, pos, day.substr(0, length))) continue;
            pos = end;
            return day;
        }
        return {};
    };
    auto end = at;
    const auto first = parse_day(end);
    if (first.empty()) return false;
    if (end < text.size() && text[end] == U'.') ++end;
    const auto sep = skip_space(text, end);
    if (sep == text.size() || text[sep] != U'-') return false;
    end = skip_space(text, sep + 1);
    const auto second_start = end;
    const auto second = parse_day(end);
    if (second.empty()) return false;
    emit(out, true, ascii(first) + " to " + ascii(second));
    // A final abbreviation period can also close the sentence.
    if (end - second_start == 3 && end + 1 < text.size() && text[end] == U'.') {
        const auto following = skip_space(text, end + 1);
        if (following < text.size() && letter(text[following]) && !upper_letter(text[following])) ++end;
    }
    at = end;
    return true;
}

std::string decade_words(std::string_view digits) {
    if (digits == "00") return "aughts";
    auto value = english_year(digits);
    if (value.back() == 'y') { value.pop_back(); value += "ies"; }
    else value += 's';
    return value;
}

bool english_decade_span(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at + 4 >= text.size() || text[at + 3] != U'0' ||
        (text[at + 4] != U's' && text[at + 4] != U'\'') ||
        (at && (letter(text[at - 1]) || digit(text[at - 1])))) return false;
    const auto read = [&](size_t& end) {
        auto year = scan_digits(text, end);
        if (end < text.size() && text[end] == U'\'') ++end;
        if ((year.size() != 2 && year.size() != 4) || year.back() != '0' ||
            end == text.size() || text[end] != U's') return std::string{};
        ++end;
        return year;
    };
    auto end = at;
    const auto first = read(end);
    if (first.size() != 4 || number(first) < 1500 || number(first) >= 2100) return false;
    end = skip_space(text, end);
    if (end == text.size() || (text[end] != U'-' && text[end] != U'—')) return false;
    end = skip_space(text, end + 1);
    if (end < text.size() && text[end] == U'\'') ++end;
    const auto second = read(end);
    if (second.empty() || (end < text.size() && (letter(text[end]) || digit(text[end])))) return false;
    const auto tail = skip_space(text, end);
    if (tail < text.size() && std::u32string_view(U"+-−=*/^<>×÷").find(text[tail]) != std::u32string_view::npos)
        return false;
    const auto start = number(first);
    auto finish = number(second);
    if (second.size() == 2) {
        finish += start - start % 100;
        if (finish < start) finish += 100;
    }
    if (finish <= start || finish >= 2100 || finish - start > 100) return false;
    const auto last = start / 100 != finish / 100 ? std::to_string(finish) : second;
    emit(out, true, decade_words(first) + " to " + decade_words(last));
    at = end;
    return true;
}

SecondsIntent seconds_context(std::u32string_view text, size_t at, size_t end) {
    // In "spent the 1980s" or "spent his 20s" the verb modifies the
    // whole noun phrase. Do not let it override the closer time cue.
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    for (std::u32string_view det : {U"the", U"his", U"her", U"our", U"my", U"your", U"their"}) {
        if (ends_with_word(text, before, det)) {
            const auto first = before - det.size();
            auto modifier = first;
            while (modifier && blank(text[modifier - 1])) --modifier;
            // A preposition following "in the ...s" can start a new
            // phrase. Keep the established decade reading in that case.
            if (det == U"the") {
                const auto tail = skip_space(text, end);
                for (std::u32string_view next : {U"of ", U"to ", U"until ", U"for ", U"before ", U"after "})
                    if (matches(text, tail, next)) return SecondsIntent::unknown;
                for (std::u32string_view link : {U"from", U"during", U"since"}) {
                    if (!ends_with_word(text, modifier, link)) continue;
                    const auto start = modifier - link.size();
                    return classify_seconds(text.substr(start), at - start, end - start);
                }
            }
            return classify_seconds(text.substr(first), at - first, end - first);
        }
    }
    // Share a left context in coordinated phrases such as "in their
    // 20s and 30s". Do not walk backwards across more than one field.
    if (ends_with_word(text, before, U"and") || ends_with_word(text, before, U"or")) {
        before -= lower(text[before - 1]) == U'd' ? 3 : 2;
        while (before && blank(text[before - 1])) --before;
        if (before && text[before - 1] == U's') {
            --before;
            while (before && blank(text[before - 1])) --before;
            if (before >= 2 && text[before - 1] == U'0' && digit(text[before - 2]) &&
                (before == 2 || blank(text[before - 3])))
                return classify_seconds(text, before - 2, end);
            // Share a full decade anchor with an abbreviated second field.
            if (before >= 4 && text[before - 1] == U'0' && digit(text[before - 2]) &&
                (text.substr(before - 4, 2) == U"19" || text.substr(before - 4, 2) == U"20") &&
                (before == 4 || blank(text[before - 5]))) {
                const auto anchor = classify_seconds(text, before - 4, end);
                if (anchor != SecondsIntent::unknown) return anchor;
                if (ends_with_word(text, before - 4, U"the ")) return SecondsIntent::decade;
            }
        }
    }
    return classify_seconds(text, at, end);
}

bool english_decade(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]))) return false;
    const bool apostrophe = text[at] == U'\'';
    // Only two digits ending in zero can be abbreviated decades.
    // Don't materialize every number in ordinary prose as a string.
    const auto start = at + apostrophe;
    const auto end = start + 2;
    if (end >= text.size() || !digit(text[start]) || text[start + 1] != U'0') return false;
    auto suffix = skip_space(text, end);
    if (suffix < text.size() && text[suffix] == U'\'') ++suffix;
    if (suffix == text.size() || lower(text[suffix]) != U's' ||
        (suffix + 1 < text.size() && (letter(text[suffix + 1]) || digit(text[suffix + 1])))) return false;
    const auto year = ascii(text.substr(start, 2));
    if (!apostrophe && text[suffix] == U's' && text[suffix - 1] != U'\'' && year != "00") {
        // A quoted work can start with a decade. Require an opening
        // quote and a title continuation, not a quoted duration alone.
        auto head = at;
        while (head && blank(text[head - 1])) --head;
        const auto tail = skip_space(text, suffix + 1);
        const bool title = head && (text[head - 1] == U'"' || text[head - 1] == U'“') &&
            tail < text.size() && letter(text[tail]) &&
            classify_era(text, at, suffix + 1) == SecondsIntent::decade;
        const auto prediction = title ? SecondsIntent::decade : seconds_context(text, at, suffix + 1);
        if (prediction == SecondsIntent::seconds) return false;
        if (prediction == SecondsIntent::decade) {
            emit(out, true, decade_words(year));
            at = suffix + 1;
            return true;
        }
    }
    if (!apostrophe) {
        auto before = at;
        while (before && (blank(text[before - 1]) || text[before - 1] == U'-')) --before;
        bool joined_modifier = false;
        for (const std::u32string_view modifier : {U"early", U"mid", U"late"}) {
            if (!ends_with_word(text, before, modifier)) continue;
            joined_modifier = before + 1 == at && text[before] == U'-';
            before -= modifier.size();
            while (before && blank(text[before - 1])) --before;
            break;
        }
        bool age = false;
        for (const auto cue : {U"in my", U"in your", U"in his", U"in her", U"in their", U"in our"})
            if (ends_with_word(text, before, cue)) { age = true; break; }
        if (!age && !joined_modifier) {
            if (blank(text[end])) return false;
            if (!ends_with_word(text, before, U"the")) return false;
            const auto tail = skip_space(text, suffix + 1);
            const bool boundary = tail == text.size() || stop(text[tail]) || text[tail] == U',' || text[tail] == U';';
            if (!boundary && !chronological_clause_subject(text, tail) && !matches(text, tail, U"were ") &&
                !matches(text, tail, U"was ") && !matches(text, tail, U"saw ") && !matches(text, tail, U"marked ") &&
                !matches(text, tail, U"began ") && !matches(text, tail, U"ended ")) return false;
        }
    }
    emit(out, true, decade_words(year));
    at = suffix + 1;
    return true;
}

size_t field_label_end(std::u32string_view text, size_t at);

template<class Labels>
bool has_left_label(std::u32string_view text, size_t at, const Labels& labels) {
    const auto end = field_label_end(text,at);
    return std::any_of(std::begin(labels), std::end(labels),
        [&](const auto label) { return ends_with_word(text,end,label); });
}

bool english_fiscal_period(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    const bool period_first = text[at] == U'Q' || text[at] == U'H';
    const auto from = at + period_first;
    if (from >= text.size() || text[from] < U'1' || text[from] > U'4') return false;
    auto next = from + 1;
    if (!period_first && next == text.size()) return false;
    const auto period = period_first ? text[at] : text[next++];
    if (period != U'Q' && (period != U'H' || text[from] > U'2')) return false;
    const auto year_start = period_first ? next : skip_space(text, next);
    next = year_start;
    const auto year = scan_digits(text, next);
    if ((year.size() != 2 && year.size() != 4) || (next < text.size() && letter(text[next])) ||
        (at && (letter(text[at - 1]) || digit(text[at - 1])))) return false;
    if (year.size() == 4 && (number(year) < 1900 || number(year) > 2199)) return false;
    if ((at && (text[at - 1] == U'-' || text[at - 1] == U'_' || text[at - 1] == U'/')) ||
        (next < text.size() && (text[next] == U'-' || text[next] == U'_' || text[next] == U'/'))) return false;
    const auto label_end = field_label_end(text, at);
    for (const auto label : {U"serial", U"serial number", U"model number", U"part number", U"product code", U"device ID",
                             U"SKU", U"firmware version", U"version", U"code"})
        if (ends_with_word(text, label_end, label)) return false;
    bool financial = false;
    const auto lo = at > 48 ? at - 48 : 0;
    const auto hi = std::min(text.size(), next + 32);
    for (const auto cue : {U"growth", U"fiscal", U"quarter", U"earnings", U"yoy", U"revenue",
                           U"guidance", U"profit", U"net sales", U"budget", U"forecasts", U"outlook"}) {
        const std::u32string_view label(cue);
        for (auto pos = lo + label.size(); pos <= hi; ++pos) {
            if (ends_with_word(text, pos, label) && (pos == text.size() || !letter(text[pos]))) {
                financial = true;
                break;
            }
        }
        if (financial) break;
    }
    const bool joined = year_start == from + (period_first ? 1 : 2);
    const bool standalone_period = joined && at == skip_space(text, 0) &&
        (skip_space(text, next) == text.size() || (next + 1 == text.size() && stop(text[next])));
    if (!financial && !standalone_period) return false;
    const std::string article = ends_with_word(text, label_end, U"the") ? "" : "the ";
    emit(out, true, article + en_ordinal(text[from] - U'0') +
        (period == U'Q' ? " quarter of " : " half of ") + english_year(year));
    at = next;
    return true;
}

bool english_retirement_plan(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) || text[at - 1] == U'-')) return false;
    if (!matches(text, at, U"401(k)") || !plain_boundary(text, at + 6)) return false;
    const auto before = field_label_end(text, at);
    if (ends_with_word(text, before, U"section") || ends_with_word(text, before, U"clause") ||
        ends_with_word(text, before, U"paragraph")) return false;
    emit(out, true, "four oh one K");
    at += 6;
    return true;
}

bool english_numeric_date(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    auto end = at;
    const auto first = scan_digits(text, end);
    if (first.empty() || first.size() > 4) return false;
    if (end < text.size()) {
        const auto separator = text[end];
        if (separator == U'/' || separator == U'-' || separator == U'.') {
            auto pos = end + 1;
            const auto second = scan_digits(text, pos);
            if (!second.empty() && second.size() <= 2 && pos < text.size() && text[pos] == separator) {
                ++pos;
                const auto third = scan_digits(text, pos);
                const auto a = number(first), b = number(second), c = number(third);
                const bool iso = first.size() == 4;
                const bool day_first = !iso && (a > 12 || (b <= 12 && separator == U'-' && third.size() == 4));
                const auto month = iso || day_first ? b : a;
                const auto day = iso ? c : day_first ? a : b;
                const auto year = iso ? first : third;
                const bool more_fields = pos + 1 < text.size() && text[pos] == separator && digit(text[pos + 1]);
                if (!more_fields && month >= 1 && month <= 12 && day >= 1 && day <= 31 &&
                    ((iso && third.size() >= 1 && third.size() <= 2) || (!iso && (third.size() == 2 || third.size() == 4))) &&
                    (pos == text.size() || !letter(text[pos]))) {
                    emit(out, true, english_date_words(month, day, year, day_first));
                    at = pos;
                    return true;
                }
            } else if (separator == U'/' && first.size() <= 2 && second.size() <= 2 && !second.empty() &&
                       plain_boundary(text, pos)) {
                auto before = at;
                while (before && blank(text[before - 1])) --before;
                for (const auto cue : {U"expires on", U"scheduled for", U"starts on", U"ends on", U"booked for",
                                       U"takes place on", U"due on", U"dated", U"deadline is", U"date is"}) {
                    if (!ends_with_word(text, before, cue)) continue;
                    const auto a = number(first), b = number(second);
                    if (!valid_date_parts(0, a > 12 ? b : a, a > 12 ? a : b)) return false;
                    const auto after = skip_space(text, pos);
                    if (after < text.size() && std::u32string_view(U"+-−=*/^<>×÷%").find(text[after]) != std::u32string_view::npos)
                        return false;
                    emit(out, true, english_date_words(a > 12 ? b : a, a > 12 ? a : b, {}, a > 12));
                    at = pos;
                    return true;
                }
            }
        }
    }
    if (first.size() == 4 && number(first) >= 1000 && number(first) < 2100) {
        auto suffix = skip_space(text, end);
        auto decade_suffix = suffix;
        if (decade_suffix == end && decade_suffix < text.size() && text[decade_suffix] == U'\'') ++decade_suffix;
        if (decade_suffix < text.size() && lower(text[decade_suffix]) == U's' &&
            (decade_suffix + 1 == text.size() || (!letter(text[decade_suffix + 1]) &&
             (decade_suffix == suffix || !digit(text[decade_suffix + 1])))) && number(first) % 10 == 0) {
            constexpr std::u32string_view durations[]{U"timer", U"timeout", U"duration", U"delay", U"wait",
                U"took", U"lasted", U"after", U"for", U"every", U"expires in", U"set to", U"reset in",
                U"delay was", U"timeout was", U"duration was", U"timer was"};
            const auto prediction = decade_suffix == suffix && text[suffix] == U's'
                ? seconds_context(text, at, suffix + 1) : SecondsIntent::unknown;
            if (prediction == SecondsIntent::seconds ||
                (prediction == SecondsIntent::unknown && has_left_label(text, at, durations))) return false;
            emit(out, true, decade_words(first));
            at = decade_suffix + 1;
            return true;
        }
        // Keep standalone English headings consistent with or without
        // a final period or paired brackets. Decimal amounts have a tail.
        const bool wrapped = at == 1 && (text.front() == U'(' || text.front() == U'[');
        auto tail = suffix;
        if (tail < text.size() && text[tail] == U'.') tail = skip_space(text, tail + 1);
        if (wrapped && tail < text.size() && text[tail] == (text.front() == U'(' ? U')' : U']')) ++tail;
        if ((at == 0 || wrapped) && tail == text.size()) {
            emit(out, true, english_year(first));
            at = end;
            return true;
        }
    }
    return false;
}

struct TimeSuffix {
    const char* spoken = nullptr;
    size_t end = 0;
};

TimeSuffix time_suffix(std::u32string_view text, size_t start, bool zone) {
    constexpr std::pair<std::u32string_view, const char*> shifts[]{{U"am", "AM"}, {U"pm", "PM"}};
    constexpr std::pair<std::u32string_view, const char*> zones[]{
        {U"est", "EST"}, {U"edt", "EDT"}, {U"cst", "CST"}, {U"cdt", "CDT"},
        {U"mst", "MST"}, {U"mdt", "MDT"}, {U"pst", "PST"}, {U"pdt", "PDT"},
        {U"utc", "UTC"}, {U"gmt", "GMT"},
    };
    const auto match = [&](auto& entries) -> TimeSuffix {
        for (const auto& [key, spoken] : entries) {
            auto end = skip_space(text, start);
            size_t i = 0;
            for (; i < key.size(); ++i) {
                if (end == text.size() || lower(text[end]) != key[i]) break;
                ++end;
                if (i + 1 < key.size() && end < text.size() && text[end] == U'.')
                    end = skip_space(text, end + 1);
            }
            if (i != key.size() || (end < text.size() && letter(text[end]))) continue;
            // Leave a terminal period to the normal punctuation path.
            if (end < text.size() && text[end] == U'.' && skip_space(text, end + 1) < text.size()) ++end;
            return {spoken,end};
        }
        return {};
    };
    return zone ? match(zones) : match(shifts);
}

struct MeridiemClock {
    unsigned hour = 0, minute = 0, second = 0;
    bool has_seconds = false;
    TimeSuffix shift;
};

MeridiemClock scan_meridiem_clock(std::u32string_view text, size_t at) {
    auto pos = at;
    const auto hour = scan_digits(text, pos);
    if (hour.empty() || hour.size() > 2 || !number(hour) || number(hour) > 12) return {};
    MeridiemClock clock;
    clock.hour = number(hour);
    auto separator = skip_space(text, pos);
    if (separator < text.size() && (text[separator] == U':' || text[separator] == U'.')) {
        const auto minute_start = skip_space(text, separator + 1);
        if (minute_start < text.size() && digit(text[minute_start])) {
            pos = minute_start;
            const auto minute = scan_digits(text, pos);
            if (minute.size() != 2 || number(minute) >= 60) return {};
            clock.minute = number(minute);
            separator = skip_space(text, pos);
            if (separator < text.size() && text[separator] == U':') {
                pos = skip_space(text, separator + 1);
                const auto second = scan_digits(text, pos);
                if (second.size() != 2 || number(second) >= 60) return {};
                clock.second = number(second);
                clock.has_seconds = true;
            }
        }
    }
    clock.shift = time_suffix(text, pos, false);
    if (!clock.shift.spoken || (clock.shift.end < text.size() && digit(text[clock.shift.end]))) return {};
    return clock;
}

std::string english_shift_time(std::u32string_view text, size_t& at) {
    const auto clock = scan_meridiem_clock(text, at);
    if (!clock.shift.spoken) return {};
    const auto zone = time_suffix(text, clock.shift.end, true);
    const bool isolated = starts_utterance(text, at);
    at = zone.spoken ? zone.end : clock.shift.end;
    auto value = en_cardinal(clock.hour);
    // Retain the declared precision of a standalone timestamp, including
    // zero-valued components. Keep the conversational form in prose.
    if (isolated && clock.has_seconds && (at == text.size() ||
        (at + 1 == text.size() && stop(text[at])))) {
        value += clock.hour == 1 ? " hour " : " hours ";
        value += en_cardinal(clock.minute) + (clock.minute == 1 ? " minute and " : " minutes and ");
        value += en_cardinal(clock.second) + (clock.second == 1 ? " second " : " seconds ");
        value += clock.shift.spoken;
        if (zone.spoken) value += std::string(" ") + zone.spoken;
        return value;
    }
    if (clock.minute) value += (clock.minute < 10 ? " oh " : " ") + en_cardinal(clock.minute);
    value += std::string(" ") + clock.shift.spoken;
    if (clock.has_seconds && clock.second)
        value += " and " + en_cardinal(clock.second) + (clock.second == 1 ? " second" : " seconds");
    if (zone.spoken) value += std::string(" ") + zone.spoken;
    return value;
}

bool english_vanity_number(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    auto begin = at;
    const bool plus = text[begin] == U'+';
    if (plus) ++begin;
    auto end = begin;
    std::string country = scan_digits(text, end);
    if (country == "1" && end < text.size() && text[end] == U'-') begin = ++end;
    else { country.clear(); end = begin; }
    const auto prefix = scan_digits(text, end);
    constexpr std::string_view toll_free[]{"800", "833", "844", "855", "866", "877", "888"};
    if (std::find(std::begin(toll_free), std::end(toll_free), prefix) == std::end(toll_free) ||
        (plus && country.empty()) || end == text.size() || text[end] != U'-') return false;
    const auto start = end + 1;
    bool letters = false;
    size_t keys = 0;
    for (end = start; end < text.size(); ++end) {
        if (letter(text[end]) || digit(text[end])) {
            letters |= letter(text[end]);
            if (++keys > 16) return false;
        } else if (text[end] != U'-' || end + 1 == text.size() ||
                   !(letter(text[end + 1]) || digit(text[end + 1]))) break;
    }
    if (!letters || keys < 7) return false;
    if (!country.empty()) {
        emit(out, true, plus ? "plus one" : "one");
        out.push_back({TextKind::punctuation, ",", true});
    }
    emit(out, true, prefix == "800" ? "eight hundred" : digit_words(prefix, true));
    out.push_back({TextKind::punctuation, ",", true});
    for (auto pos = start; pos < end;) {
        if (text[pos] == U'-') { ++pos; continue; }
        if (digit(text[pos])) {
            emit(out, true, digit_words(scan_digits(text, pos), true));
            continue;
        }
        const auto from = pos;
        while (pos < end && letter(text[pos])) ++pos;
        emit(out, true, ascii(text.substr(from, pos - from)));
    }
    at = end;
    return true;
}

bool english_telephone(std::u32string_view text, size_t& at, bool audible_groups,
                       std::vector<TextUnit>& out, bool standalone = false, bool written_groups = false) {
    auto end = at;
    const bool plus = text[end] == U'+';
    if (plus) ++end;
    std::vector<std::string> groups;
    for (unsigned i = 0; i < 5; ++i) {
        auto pos = i ? skip_space(text, end) : end;
        if (i && pos < text.size() && (text[pos] == U'-' || text[pos] == U'.')) pos = skip_space(text, pos + 1);
        const bool bracket = pos < text.size() && text[pos] == U'(';
        if (bracket) ++pos;
        if (pos >= text.size() || (i && pos == end && text[end - 1] != U')')) break;
        auto digits = scan_digits(text, pos);
        if (digits.empty() || digits.size() > 4) break;
        if (bracket && (pos == text.size() || text[pos++] != U')')) break;
        groups.push_back(std::move(digits));
        end = pos;
    }
    const bool country = groups.size() >= 4 && groups.front() == "1";
    const size_t area = country ? 1 : 0;
    const bool ssn = !country && groups.size() == 3 && groups[0].size() == 3 && groups[1].size() == 2 && groups[2].size() == 4;
    const bool telephone = groups.size() >= area + 3 && groups[area].size() == 3 &&
                           groups[area + 1].size() == 3 && groups[area + 2].size() == 4;
    if (!(telephone || ssn) || (plus && !country) || (end < text.size() && letter(text[end]))) return false;
    if (standalone) {
        const auto tail = skip_space(text, end);
        const auto value = text.substr(at, end - at);
        if (!telephone || value.find_first_of(U"-.(+") == value.npos ||
            (tail != text.size() && (tail + 1 != text.size() || !stop(text[tail])))) return false;
    }
    if (number_use(text, at, end, false, NumberUse::quantity, 1.25f) == NumberUse::digits && !ssn) return false;
    if (plus) emit(out, true, "plus");
    for (size_t i = 0; i < groups.size(); ++i) {
        if (i && (audible_groups || written_groups))
            out.push_back({audible_groups ? TextKind::punctuation : TextKind::silent_punctuation, ",", true});
        emit(out, true, digit_words(groups[i], true));
    }
    at = end;
    return true;
}

std::string english_fraction_reading(uint64_t numerator, uint64_t denominator, std::string_view whole) {
    const bool singular = numerator == 1;
    const auto name = denominator == 2 ? (singular ? "half" : "halves") :
                      denominator == 4 ? (singular ? "quarter" : "quarters") :
                      en_ordinal(denominator) + (singular ? "" : "s");
    const auto article = name.front() == 'e' ? "an" : "a";
    auto reading = (singular && !whole.empty() ? std::string(article) : en_cardinal(numerator)) + " " + name;
    if (!whole.empty()) reading = cardinal(whole, true) + " and " + reading;
    return reading;
}

bool is_vulgar_fraction(char32_t c) {
    return c == U'¼' || c == U'½' || c == U'¾' || (c >= U'⅐' && c <= U'⅞') || c == U'↉';
}

struct FractionAmount {
    std::string whole;
    uint64_t numerator = 0;
    uint64_t denominator = 0;
    size_t end = 0;
};

FractionAmount read_vulgar_fraction(std::u32string_view text, size_t at) {
    struct Glyph { char32_t glyph; unsigned numerator, denominator; };
    constexpr Glyph fractions[]{
        {U'¼', 1, 4}, {U'½', 1, 2}, {U'¾', 3, 4}, {U'⅐', 1, 7}, {U'⅑', 1, 9}, {U'⅒', 1, 10},
        {U'⅓', 1, 3}, {U'⅔', 2, 3}, {U'⅕', 1, 5}, {U'⅖', 2, 5}, {U'⅗', 3, 5}, {U'⅘', 4, 5},
        {U'⅙', 1, 6}, {U'⅚', 5, 6}, {U'⅛', 1, 8}, {U'⅜', 3, 8}, {U'⅝', 5, 8}, {U'⅞', 7, 8},
        {U'↉', 0, 3},
    };
    auto end = at;
    while (end < text.size() && digit(text[end])) ++end;
    if (end == text.size() || !is_vulgar_fraction(text[end])) return {};
    const auto fraction = std::find_if(std::begin(fractions), std::end(fractions),
                                      [&](const auto& entry) { return entry.glyph == text[end]; });
    if (fraction == std::end(fractions)) return {};
    return {ascii(text.substr(at, end - at)), fraction->numerator, fraction->denominator, end + 1};
}

std::string speak_fraction(const FractionAmount& fraction, bool english) {
    if (english) return english_fraction_reading(fraction.numerator, fraction.denominator, fraction.whole);
    auto reading = zh_cardinal(fraction.denominator) + "分之" + zh_cardinal(fraction.numerator);
    if (!fraction.whole.empty()) reading = cardinal(fraction.whole, false) + "又" + reading;
    return reading;
}

const UnitName* fraction_unit(std::u32string_view text, size_t start, size_t end, size_t suffix) {
    const auto scale = scale_alias(text, suffix) ? classify_scale(text, start, suffix + 1) : ScaleIntent::unknown;
    return measurement_unit(text, end, suffix, start, scale);
}

bool emit_fraction(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out,
                   const FractionAmount& fraction, char32_t sign, const UnitName* unit, size_t end) {
    const auto language = number_language(text, at, end, locale);
    // A plural English spelling supplies a cue even without surrounding prose.
    const bool english = language == TextLanguage::english ||
        (language == TextLanguage::unknown && unit &&
         (unit->suffix == U"lbs" || unit->suffix == U"cups" || unit->suffix == U"inches"));
    auto reading = speak_fraction(fraction, english);
    if (sign) reading = join(english, english ? (sign == U'+' ? "plus" : "minus") : (sign == U'+' ? "正" : "负"), reading);
    if (unit) {
        if (english && fraction.whole.empty() && fraction.numerator > 1 && fraction.numerator < fraction.denominator) {
            const std::string_view name(unit->singular);
            const bool vowel = std::string_view("aeiou").find(name.front()) != name.npos || name == "hour";
            reading += vowel ? " of an" : " of a";
        }
        reading = with_unit(reading, *unit, english, fraction.whole.empty() && fraction.numerator < fraction.denominator);
    }
    emit(out, english, std::move(reading));
    at = end;
    return true;
}

bool normalize_vulgar_fraction(std::u32string_view text, size_t& at, std::vector<TextUnit>& out, TextLocale locale) {
    const auto sign = text[at] == U'+' || text[at] == U'-' || text[at] == U'−' || text[at] == U'负' ? text[at] : U'\0';
    const auto fraction = read_vulgar_fraction(text, at + bool(sign));
    if (!fraction.denominator) return false;
    const auto unit_start = skip_space(text, fraction.end);
    const auto* unit = fraction_unit(text, at, fraction.end, unit_start);
    return emit_fraction(text, at, locale, out, fraction, sign, unit,
                         unit ? unit_start + unit->suffix.size() : fraction.end);
}

FractionAmount read_slash_fraction(std::u32string_view text, size_t at, bool interval = false) {
    auto end = at;
    const auto first = scan_digits(text, end);
    if (first.empty() || first.size() > 8) return {};
    std::string whole, numerator = first;
    if (end < text.size() && blank(text[end])) {
        auto n_end = skip_space(text, end);
        auto candidate = scan_digits(text, n_end);
        if (interval) n_end = skip_space(text, n_end);
        if (!candidate.empty() && candidate.size() <= 8 && n_end < text.size() && text[n_end] == U'/') {
            whole = first;
            numerator = std::move(candidate);
            end = n_end;
        }
    }
    if (interval) end = skip_space(text, end);
    if (end >= text.size() || text[end] != U'/') return {};
    ++end;
    if (interval) end = skip_space(text, end);
    const auto denominator = scan_digits(text, end);
    // In standalone mixed numbers the fractional part can be improper.
    // Keep dates and long numeric fields out of this interpretation.
    const bool mixed = !interval && !at && end == text.size() && !whole.empty() && whole.size() <= 2 &&
        whole.front() != '0' && numerator.front() != '0' && !denominator.empty() && denominator.front() != '0';
    if (denominator.empty() || denominator.size() > 8 || number(denominator) < (mixed ? 1u : 2u)) return {};
    if (end < text.size() && (text[end] == U'/' || (text[end] == U'.' &&
        end + 1 < text.size() && digit(text[end + 1])))) return {};
    if (ordinal_suffix(text, end)) end += 2;
    const auto n = number(numerator), d = number(denominator);
    if (end < text.size() && letter(text[end]) && !measurement_unit(text, end, end)) return {};
    if (!whole.empty() && n >= d && !mixed) return {};
    return {whole.empty() ? whole : std::to_string(number(whole)), n, d, end};
}

// The next quoted field must not bias a number at the end of this
// field. Match an explicit coordinating word between the two titles.
bool adjacent_titles(std::u32string_view text, size_t mark) {
    if (mark >= text.size() || text[mark] != U'"') return false;
    const auto link = skip_space(text, mark + 1);
    for (const std::u32string_view word : {U"and", U"or", U"then", U"vs"}) {
        if (!matches(text, link, word)) continue;
        const auto next = skip_space(text, link + word.size());
        return next < text.size() && text[next] == U'"';
    }
    return false;
}

// Keep a closing quote literal unless a second closing mark can finish
// the same sentence. Never borrow an opening mark from the next title.
bool quoted_inch(std::u32string_view text, size_t open, size_t start, size_t mark) {
    for (size_t i = mark + 1; i < text.size() && i - mark <= 128; ++i) {
        const auto c = text[i];
        if (c == U'\n') break;
        if (stop(c) && (i + 1 == text.size() || text[i + 1] != U'"')) break;
        if (c != U'"') continue;
        if (i + 1 < text.size() && (blank(text[i - 1]) || han(text[i - 1])) &&
            (letter(text[i + 1]) || digit(text[i + 1]) || han(text[i + 1]))) return false;
        return infer_quoted_inches(text.substr(open, i - open + 1), start - open, mark + 1 - open);
    }
    return false;
}

bool inch_mark(std::u32string_view text, size_t start, size_t mark, bool dimension = false) {
    if (mark >= text.size() || (text[mark] != U'"' && text[mark] != U'″')) return false;
    if (text[mark] == U'"') {
        if (start && han(text[start - 1]) &&
            number_use(text, start, mark, false, NumberUse::quantity, 0.f, true) == NumberUse::digits)
            return false;
        size_t previous = 0;
        const auto floor = start > 128 ? start - 128 : 0;
        for (auto i = start; i > floor;) {
            const auto c = text[--i];
            if (c == U'\n') break;
            if (c != U'"') continue;
            if (!i || blank(text[i - 1]) || text[i - 1] == U'(' || text[i - 1] == U':' ||
                text[i - 1] == U'[' || han(text[i - 1])) return quoted_inch(text, i, start, mark);
            if (digit(text[i - 1])) previous = i + 1;
            break;
        }
        if (dimension || infer_inches(text, start, mark + 1)) return true;
        // A preceding measurement or a long owner name can dominate a
        // short predicate. Retry on the local clause with the same model.
        if (previous && previous < start)
            return infer_inches(text.substr(previous), start - previous, mark + 1 - previous);
        if (start > 4 && (text[start - 1] == U'是' || text[start - 1] == U'为')) {
            for (const std::u32string_view noun : {U"屏幕", U"显示器", U"电视", U"尺寸", U"直径", U"宽度",
                                                   U"高度", U"长度", U"厚度", U"间距", U"深度", U"腰围"}) {
                if (!ends_with_word(text, start - 1, noun)) continue;
                const auto width = noun.size() + 1;
                return infer_inches(text.substr(start - width), width, mark + 1 - start + width);
            }
        }
        return false;
    }
    return dimension || infer_inches(text, start, mark + 1);
}

// Unit modifiers are singular ("a ten inch screen", "ten inches wide").
// Ask the same model about the immediate head alone, excluding adjectives.
bool inch_modifier(std::u32string_view text, size_t mark, size_t amount = std::u32string_view::npos) {
    auto begin = skip_space(text, mark + 1);
    auto end = begin;
    while (end < text.size() && letter(text[end]) && end - begin <= 16) ++end;
    if (end == begin || end - begin > 16) return false;
    for (std::u32string_view adj : {U"long", U"tall", U"thick", U"wide", U"high", U"deep", U"across",
                                    U"apart", U"shorter", U"longer", U"above", U"below", U"square",
                                    U"is", U"are", U"was", U"were", U"and", U"or", U"but", U"by", U"to",
                                    U"at", U"of", U"from", U"for", U"on", U"with", U"in", U"exactly",
                                    U"here", U"there", U"now", U"today", U"overall", U"carefully"}) {
        if (end - begin == adj.size() && matches(text, begin, adj)) return false;
    }
    if (amount != text.npos) {
        // Extent labels take the plural, unlike physical objects.
        for (std::u32string_view extent : {U"width", U"height", U"depth", U"length", U"thickness", U"diameter"}) {
            if (end - begin == extent.size() && matches(text, begin, extent)) return false;
        }
        while (amount && blank(text[amount - 1])) --amount;
        if (ends_with_word(text, amount, U"a") || ends_with_word(text, amount, U"an") ||
            ends_with_word(text, amount, U"the") || ends_with_word(text, amount, U"new")) return true;
    }
    const auto head = begin > mark + 1 ? begin - 1 : begin;
    return infer_inches(text.substr(head, end - head), 0, 0);
}

bool english_fraction(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    const auto parsed = read_slash_fraction(text, at);
    if (!parsed.denominator) return false;
    auto end = parsed.end;
    auto fraction = parsed.denominator == 1 ?
        cardinal(parsed.whole, true) + " and " + en_cardinal(parsed.numerator) + " over one" :
        speak_fraction(parsed, true);
    const auto unit_begin = skip_space(text, end);
    if (inch_mark(text, at, end)) {
        if (inch_modifier(text, end)) {
            if (parsed.denominator > 2 && parsed.numerator != 1 && fraction.back() == 's') fraction.pop_back();
            fraction += " inch";
        } else {
            fraction += parsed.whole.empty() && parsed.numerator < parsed.denominator ? " of an inch" : " inches";
        }
        ++end;
    } else if (const auto* unit = measurement_unit(text, end, unit_begin)) {
        fraction = with_unit(fraction, *unit, true, parsed.whole.empty() && parsed.numerator == 1);
        end = unit_begin + unit->suffix.size();
    }
    emit(out, true, std::move(fraction));
    at = end;
    return true;
}

// A dotted identifier (including phone groups) is spoken digit by digit
// like an address. Version fields with an explicit label keep "point".
bool english_dotted_groups(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    auto pos = at;
    bool ip = true;
    std::array<std::string,4> groups;
    for (size_t i = 0; i < groups.size(); ++i) {
        if (i && (pos == text.size() || text[pos++] != U'.')) return false;
        groups[i] = scan_digits(text, pos);
        if (groups[i].empty() || groups[i].size() > 3) return false;
        ip &= number(groups[i]) <= 255;
    }
    if (!ip) {
        constexpr std::u32string_view calls[]{U"call", U"dial", U"phone", U"phone number", U"telephone", U"fax"};
        if (groups[0].size() != 3 || groups[1].size() != 3 ||
            (at != 0 && !has_left_label(text, at, calls))) return false;
    }
    if (pos < text.size() && (letter(text[pos]) || text[pos] == U'/')) return false;
    if (pos + 1 < text.size() && text[pos] == U'.' && digit(text[pos + 1])) return false;
    std::string raw;
    for (const auto& group : groups) {
        if (!raw.empty()) raw += " dot ";
        raw += digit_words(group,true);
    }
    emit(out,true,std::move(raw));
    at = pos;
    return true;
}

struct NetworkHost { size_t end; std::u32string_view tld; bool dotted = false; };

bool han_suffix(std::u32string_view label) {
    return label == U"中国" || label == U"中國" || label == U"公司" || label == U"网络" ||
           label == U"香港" || label == U"台湾" || label == U"台灣";
}

bool relative_path(std::u32string_view text, size_t start, size_t slash) {
    if (slash >= text.size() || text[slash] != U'/' || !letter(text[start])) return false;
    size_t dot = slash + 1;
    while (dot < text.size() && dot - slash <= 64 && (letter(text[dot]) || digit(text[dot]) ||
           text[dot] == U'_' || text[dot] == U'-')) ++dot;
    if (dot == slash + 1 || dot >= text.size() || text[dot] != U'.') return false;
    ++dot;
    size_t end = dot;
    while (end < text.size() && letter(text[end])) ++end;
    const auto ext = text.substr(dot, end - dot);
    if (ext.size() < 2 || ext.size() > 5 || (end < text.size() && digit(text[end]))) return false;
    return relative_link(text.substr(start, slash - start), ext);
}

NetworkHost network_host(std::u32string_view text, size_t start, bool scheme) {
    constexpr std::u32string_view hex = U"0123456789ABCDEFabcdef";
    if (scheme && start < text.size() && text[start] == U'[') {
        auto pos = start + 1;
        unsigned colons = 0;
        while (pos < text.size() && pos - start <= 45 &&
            (hex.find(text[pos]) != hex.npos || text[pos] == U':' || text[pos] == U'.')) colons += text[pos++] == U':';
        if (colons >= 2 && pos < text.size() && text[pos] == U']') return {pos + 1, {}, false};
        return {start, {}, false};
    }
    size_t pos = start;
    size_t label = start;
    unsigned labels = 0;
    while (pos < text.size()) {
        if (pos - start >= 253) return {start, {}, false};
        label = pos;
        if (!letter(text[pos]) && !digit(text[pos]) && !han(text[pos])) break;
        while (pos < text.size() && pos - label <= 63 &&
               (letter(text[pos]) || digit(text[pos]) || text[pos] == U'-' || han(text[pos]))) {
            // A Latin suffix can run straight into surrounding Chinese prose.
            if (labels && han(text[pos]) && letter(text[label]) && pos - label >= 2 &&
                letter(text[pos - 1])) {
                auto next = pos;
                while (next < text.size() && next - label <= 63 && han(text[next])) ++next;
                if (next == text.size() || text[next] != U'.' || next + 1 == text.size() ||
                    !letter(text[next + 1])) break;
            }
            ++pos;
        }
        if (pos - label > 63 || pos - start > 253 || text[pos - 1] == U'-') return {start, {}, false};
        ++labels;
        if (pos + 1 >= text.size() || text[pos] != U'.' || (!letter(text[pos + 1]) && !digit(text[pos + 1]) && !han(text[pos + 1]))) break;
        ++pos;
    }
    return {pos, text.substr(label, pos - label), labels > 1};
}

// Only segment complete role aliases in the local part. An unknown name
// remains a single token, even if it happens to contain a common substring.
bool mailbox_words(std::u32string_view word, std::vector<TextUnit>& out) {
    if (word.size() < 6 || word.size() > 48) return false;
    constexpr std::u32string_view roles[]{
        U"enterprise", U"customer", U"client", U"business", U"account", U"billing", U"tech", U"technical",
        U"product", U"software", U"system", U"cloud", U"web", U"online", U"partner", U"member", U"public",
        U"media", U"press", U"data", U"sales", U"store", U"developer", U"global", U"security", U"admin",
        U"service", U"services", U"support", U"help", U"desk", U"team", U"care", U"contact", U"center",
        U"mail", U"info", U"request", U"requests", U"relations", U"office", U"feedback", U"pro", U"no", U"reply"};
    std::array<unsigned char, 49> cuts{};
    for (size_t i = word.size(); i-- > 0;) {
        for (const auto role : roles) {
            const auto end = i + role.size();
            if (end > word.size() || (end < word.size() && !cuts[end])) continue;
            if (matches(word, i, role) && end > cuts[i]) cuts[i] = static_cast<unsigned char>(end);
        }
    }
    size_t start = 0;
    // A short product initialism followed by a complete multi-word alias.
    if (!cuts[0]) {
        start = 3;
        if (!cuts[start] || cuts[start] == word.size()) return false;
        for (const auto c : word.substr(0, start))
            if (std::u32string_view(U"aeiou").find(lower(c)) != word.npos) return false;
        std::string prefix;
        for (const auto c : word.substr(0, start)) prefix.push_back(static_cast<char>(lower(c) - U'a' + U'A'));
        emit(out, true, std::move(prefix));
    } else if (cuts[0] == word.size()) return false;
    for (size_t pos = start; pos < word.size(); pos = cuts[pos])
        emit(out, true, ascii(word.substr(pos, cuts[pos] - pos)));
    return true;
}

bool normalize_electronic(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (han(text[at])) {
        if (at && han(text[at - 1])) return false;
        auto tail = at;
        while (tail < text.size() && han(text[tail]) && tail - at < 64) ++tail;
        if (tail == text.size() || (text[tail] != U'.' && text[tail] != U'@' && text[tail] != U'-')) return false;
    }
    const bool after_stop = at && text[at - 1] == U'.' && (at == 1 || blank(text[at - 2]));
    if (at && !after_stop && (letter(text[at - 1]) || digit(text[at - 1]) || text[at - 1] == U'@' ||
               text[at - 1] == U'.' || text[at - 1] == U'/' || text[at - 1] == U'-')) return false;
    constexpr std::u32string_view schemes[]{U"https://", U"http://", U"ftp://", U"ftps://", U"wss://", U"ws://", U"file://"};
    constexpr std::u32string_view domains[]{U"com", U"org", U"net", U"edu", U"gov", U"mil", U"io", U"dev", U"app",
        U"co", U"cn", U"uk", U"jp", U"hk", U"tw", U"au", U"de", U"fr", U"ly", U"me", U"info", U"biz", U"shop",
        U"test", U"example", U"invalid", U"abc", U"ai", U"xyz", U"cloud", U"tech", U"online", U"site"};
    auto host_start = at;
    for (const auto scheme : schemes) {
        if (matches(text, at, scheme)) { host_start += scheme.size(); break; }
    }
    const bool scheme = host_start != at;
    bool email = false;
    if (!scheme) {
        auto local_end = at;
        constexpr std::u32string_view local_punctuation = U"._+-'&!#$%*=~";
        while (local_end < text.size() && local_end - at <= 64 &&
            (letter(text[local_end]) || digit(text[local_end]) || han(text[local_end]) || local_punctuation.find(text[local_end]) != local_punctuation.npos)) ++local_end;
        if (local_end > at && local_end - at <= 64 && local_end < text.size() && text[local_end] == U'@' &&
            (!at || after_stop || local_punctuation.find(text[at - 1]) == local_punctuation.npos) &&
            text[at] != U'.' && text[local_end - 1] != U'.' && text.substr(at, local_end - at).find(U"..") == text.npos) {
            email = true;
            host_start = local_end + 1;
        }
    }
    const bool file_url = scheme && matches(text, at, U"file://");
    const bool local_file = file_url && host_start < text.size() && text[host_start] == U'/';
    const auto host = local_file ? NetworkHost{host_start, {}} : network_host(text, host_start, scheme);
    if ((!local_file && host.end == host_start) || (host.end < text.size() && text[host.end] == U'@')) return false;
    const bool path = !scheme && !email && !host.dotted && relative_path(text, at, host.end);
    if (!scheme && !path) {
        const bool alphabetic = han_suffix(host.tld) ||
            (host.tld.size() >= 2 && std::all_of(host.tld.begin(), host.tld.end(), letter));
        if (!host.dotted || !alphabetic) return false;
        // Bare Chinese sentence breaks and numbered headings are not enough
        // evidence for a Chinese domain. Require a cue or a mixed-script name.
        if (!email && han_suffix(host.tld)) {
            const auto name = text.substr(at, host.end - at - host.tld.size() - 1);
            if (std::all_of(name.begin(), name.end(), digit)) return false;
            if (std::all_of(name.begin(), name.end(), han) &&
                !matches(name, 0, U"访问") && !matches(name, 0, U"打开") &&
                !(at && (text[at - 1] == U':' || text[at - 1] == U'：'))) return false;
        }
        if (!email && !matches(text, host_start, U"www.")) {
            const bool has_name = std::any_of(text.begin() + host_start, text.begin() + host.end - host.tld.size(),
                [](char32_t c) { return letter(c) || han(c); });
            const bool tld_lower = std::any_of(host.tld.begin(), host.tld.end(), [](char32_t c) { return !upper_letter(c); });
            const bool regular = han_suffix(host.tld) || std::any_of(std::begin(domains), std::end(domains), [&](std::u32string_view tld) {
                return tld.size() == host.tld.size() && matches(host.tld, 0, tld);
            });
            if (!regular || (!has_name && !tld_lower) || (!tld_lower && host.end - host_start < 9)) return false;
        }
    }

    auto end = host.end;
    if (!file_url && !email && end + 1 < text.size() && text[end] == U':' && digit(text[end + 1])) {
        auto tail = end + 1;
        const auto port = scan_digits(text, tail);
        if (port.size() <= 5 && number(port) <= 65535) end = tail;
    }
    if (end < text.size() && (text[end] == U'/' || (!email && (text[end] == U'?' || text[end] == U'#')))) {
        constexpr std::u32string_view path_chars = U"/?:@-._~!$&'()*+=%#";
        unsigned parentheses = 0;
        while (end < text.size() && end - at < 384 &&
            (letter(text[end]) || digit(text[end]) || path_chars.find(text[end]) != path_chars.npos)) {
            if (text[end] == U')' && !parentheses) break;
            if (text[end] == U'(') ++parentheses;
            if (text[end] == U')') --parentheses;
            ++end;
        }
        while (end > host.end && std::u32string_view(U".?!#").find(text[end - 1]) != std::u32string_view::npos) --end;
    }

    const auto before = language_before(text, at, true);
    const auto nearby = before == TextLanguage::unknown ? language_after(text, end, true) : before;
    const bool english = locale == TextLocale::automatic ?
        nearby != TextLanguage::mandarin && !std::any_of(text.begin() + at, text.begin() + host.end, han) : locale == TextLocale::english;
    struct Mark { char32_t c; const char* en; const char* zh; };
    constexpr Mark marks[]{
        {U'@', "at", ""}, {U'.', "dot", "点"}, {U'_', "underscore", "下划线"}, {U'-', "dash", "短横线"},
        {U'+', "plus", "加号"}, {U'/', "slash", "斜杠"}, {U':', "colon", "冒号"}, {U'?', "question mark", "问号"},
        {U'=', "equals", "等号"}, {U'&', "ampersand", "和号"}, {U'#', "hash", "井号"}, {U'%', "percent", "百分号"},
        {U'~', "tilde", "波浪号"}, {U'!', "exclamation mark", "叹号"}, {U'$', "dollar sign", "美元符号"},
        {U'*', "asterisk", "星号"}, {U'\'', "apostrophe", "撇号"},
        {U'(', "open parenthesis", "左括号"}, {U')', "close parenthesis", "右括号"},
        {U'[', "open bracket", "左方括号"}, {U']', "close bracket", "右方括号"},
    };
    constexpr std::u32string_view acronyms[]{U"http", U"https", U"ftp", U"ftps", U"ws", U"wss", U"www", U"api", U"bbc", U"html"};
    for (auto pos = at; pos < end;) {
        if (han(text[pos])) {
            emit(out, false, utf8(text[pos++]));
        } else if (letter(text[pos])) {
            const auto begin = pos;
            while (pos < end && letter(text[pos])) ++pos;
            const auto word = text.substr(begin, pos - begin);
            if (email && begin < host_start && mailbox_words(word, out)) continue;
            const bool acronym = std::any_of(std::begin(acronyms), std::end(acronyms), [&](std::u32string_view key) {
                return key.size() == word.size() && matches(word, 0, key);
            });
            const bool terminal = word.size() == 2 && pos == host.end && host.tld.size() == word.size();
            const bool ipv6 = text[host_start] == U'[' && begin < host.end && begin > host_start;
            const bool extension = file_url && begin > host.end && text[begin - 1] == U'.' && pos == end;
            if (extension && word.size() == 3 && matches(word, 0, U"jpg")) {
                emit(out, true, "JPEG");
            } else if (acronym || terminal || ipv6) {
                for (const auto c : word) emit(out, true, utf8(lower(c) - (U'a' - U'A')));
            } else {
                std::string raw;
                for (const auto c : word) raw += static_cast<char>(c);
                emit(out, true, std::move(raw));
            }
        } else if (digit(text[pos])) {
            const auto start = pos;
            const auto group = scan_digits(text, pos);
            // Product slugs such as /abc-3000 end in a round model number.
            // Preserve literal digits in hosts, ports, queries and padded IDs.
            bool model = false;
            if (english && !email && !file_url && pos == end && start > host.end + 2 &&
                group.size() >= 3 && group.size() <= 4 && group[0] != '0' &&
                group.compare(group.size() - 2, 2, "00") == 0 && text[start - 1] == U'-') {
                auto name = start - 1;
                while (name > host.end && letter(text[name - 1])) --name;
                model = name > host.end && text[name - 1] == U'/' && start - name >= 3 && start - name <= 6 &&
                    text.substr(host.end, name - host.end).find_first_of(U"?#") == text.npos;
            }
            emit(out, english, model ? cardinal(group, true) : digit_words(group, english));
        } else {
            const auto c = text[pos++];
            for (const auto& mark : marks) if (mark.c == c) {
                const bool use_english = english || !*mark.zh;
                emit(out, use_english, use_english ? mark.en : mark.zh);
                if (file_url && c == U':' && pos == at + 5 && end - host_start > 12)
                    out.push_back({TextKind::continuation, {}});
                break;
            }
        }
    }
    at = end;
    return true;
}

bool exchange_phone_number(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    if (!ends_with_word(text, before, U"ring up") && !ends_with_word(text, before, U"telephone") &&
        !ends_with_word(text, before, U"dial")) return false;
    auto end = at;
    const auto digits = scan_digits(text, end);
    if (digits.size() < 3 || digits.size() > 6 || end + 1 >= text.size() ||
        !upper_letter(text[end]) || !blank(text[end + 1])) return false;
    const auto exchange = skip_space(text, end + 1);
    if (exchange + 2 >= text.size() || !upper_letter(text[exchange]) ||
        !letter(text[exchange + 1]) || !letter(text[exchange + 2])) return false;
    for (const auto label : {U"Account", U"Register", U"Terminal", U"Desk", U"Device"}) {
        if (matches(text, exchange, label)) return false;
    }
    emit(out, true, digit_words(digits, true));
    emit(out, true, utf8(text[end]));
    at = end + 1;
    return true;
}

bool english_structured_number(std::u32string_view text, size_t& at, TextLocale locale,
                               std::vector<TextUnit>& out, bool english_layout) {
    auto end = at;
    auto shift = english_shift_time(text, end);
    if (!shift.empty()) {
        const auto separator = skip_space(text, end);
        if (separator < text.size() && text[separator] == U'-') {
            auto next = skip_space(text, separator + 1);
            auto other = english_shift_time(text, next);
            if (!other.empty()) { shift += " to " + other; end = next; }
        }
        emit(out, true, std::move(shift));
        at = end;
        return true;
    }
    return (english_layout && (english_vanity_number(text, at, out) || exchange_phone_number(text, at, out))) ||
           english_telephone(text, at, locale == TextLocale::english, out, false, english_layout) ||
           named_date(text, at, out, english_layout) || english_numeric_date(text, at, out) || english_dotted_groups(text, at, out);
}

void emit_identifier(std::vector<TextUnit>& out, std::u32string_view text, bool english, bool speak_colon = false) {
    for (const auto c : text) {
        if (digit(c)) emit(out, english, english ? en_small[c - U'0'] : zh_digits[c - U'0']);
        else if (letter(c)) emit(out, true, utf8(lower(c) - (U'a' - U'A')));
        else if (han(c)) emit(out, false, utf8(c));
        else if (c == U':' && speak_colon) emit(out, english, english ? "colon" : "冒号");
    }
}

bool normalize_compact_identifier(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]))) return false;
    auto end = at;
    unsigned digit_groups = 0, letter_groups = 0;
    while (end < text.size() && end - at < 32 && (upper_letter(text[end]) || digit(text[end]))) {
        if (digit(text[end])) {
            digit_groups += end == at || !digit(text[end - 1]);
        } else {
            letter_groups += end == at || !upper_letter(text[end - 1]);
        }
        ++end;
    }
    if (digit_groups < 2 || letter_groups < 2 ||
        (end < text.size() && (letter(text[end]) || digit(text[end]) ||
         (text[end] == U'.' && end + 1 < text.size() && digit(text[end + 1]))))) return false;
    for (auto pos = at; pos < end;) {
        if (digit(text[pos])) {
            emit(out, true, cardinal(scan_digits(text, pos), true));
        } else {
            const auto begin = pos++;
            while (pos < end && upper_letter(text[pos])) ++pos;
            emit_identifier(out, text.substr(begin, pos - begin), true);
        }
    }
    at = end;
    return true;
}

bool standalone_serial(std::u32string_view text, std::vector<TextUnit>& out) {
    // A compact, standalone series of three ID fields (e.g. 8/R-03b).
    // Do not interpret the final field as a negative duration. Labelled
    // identifiers already go through normalize_identifier below.
    if (text.size() >= 6 && text.size() <= 24 && letter(text.back())) {
        size_t slash = 0;
        while (slash < text.size() && digit(text[slash])) ++slash;
        if (slash && slash + 4 < text.size() && text[slash] == U'/' && letter(text[slash + 1]) &&
            text[slash + 2] == U'-' && std::all_of(text.begin() + slash + 3, text.end() - 1, digit)) {
            emit_identifier(out, text.substr(0, slash), true);
            emit(out, true, "slash");
            emit_identifier(out, text.substr(slash + 1), true);
            return true;
        }
    }
    // Two mixed fields with inconsistent units and a padded second number
    // are typical serials. Preserve compact durations like 3h05m.
    size_t pos = 0;
    const auto first = scan_digits(text, pos);
    if (first.empty() || first.front() == '0' || pos + 3 >= text.size() || !letter(text[pos]) || upper_letter(text[pos]) ||
        text[pos + 1] != U'0') return false;
    const auto field = text[pos++];
    const auto second = scan_digits(text, pos);
    if (second.size() < 2 || pos + 1 != text.size() || !upper_letter(text[pos])) return false;
    const auto suffix = lower(text[pos]);
    if ((field == U'h' && suffix == U'm') || (field == U'm' && suffix == U's') ||
        (field == U'd' && suffix == U'h')) return false;
    emit(out, true, cardinal(first, true));
    emit_identifier(out, text.substr(first.size()), true);
    return true;
}

// A compact Latin name in Mandarin can use the same ASCII hyphen as
// subtraction. Leave explicit code fields to normalize_identifier and
// require a complete local token before consulting the tuned symbol model.
bool mixed_name(std::u32string_view text, size_t& at, std::u32string_view& previous,
                std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) ||
               std::u32string_view(U"_@#./+-=^*").find(text[at - 1]) != text.npos)) return false;
    auto mark = at;
    unsigned capitals = 0;
    while (mark < text.size() && mark - at < 6 && letter(text[mark]))
        capitals += upper_letter(text[mark++]);
    if (mark + 1 >= text.size() || text[mark] != U'-' ||
        (capitals < 2 && mark - at != 1) || mark - at > capitals + 1) return false;
    // Some names have a short, mixed-case infix before the number.
    auto field = mark + 1;
    if (upper_letter(text[field]) && capitals >= 2) {
        auto mid = field + 1;
        while (mid < text.size() && mid - field < 4 && letter(text[mid])) ++mid;
        if (mid > field + 1 && mid + 1 < text.size() && text[mid] == U'-' && digit(text[mid + 1]))
            field = mid + 1;
    }
    auto end = field;
    const bool numeric = digit(text[field]);
    if (numeric) {
        while (end < text.size() && digit(text[end]) && end - field < 6) ++end;
    } else {
        if (!upper_letter(text[end])) return false;
        ++end;
    }
    const auto main_end = end;
    if (numeric && capitals >= 2) {
        // A lowercase edition suffix or a dotted version belongs to the
        // name. Avoid swallowing single-letter physical units.
        if (end < text.size() && text[end] == U'o') ++end;
        else if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) {
            ++end;
            while (end < text.size() && digit(text[end]) && end - main_end <= 4) ++end;
        }
    }
    if (end < text.size() && (letter(text[end]) || digit(text[end]) ||
        std::u32string_view(U"_@#/+-=^*×÷<>").find(text[end]) != text.npos ||
        (text[end] == U'.' && end + 1 < text.size() && (digit(text[end + 1]) || letter(text[end + 1]))))) return false;
    auto before = at;
    while (before && (blank(text[before - 1]) || text[before - 1] == U':')) --before;
    auto left = before;
    while (left && before - left < 6 && han(text[left - 1])) --left;
    const auto after = skip_space(text, end);
    if (after < text.size() && std::u32string_view(U"=<>×÷^").find(text[after]) != text.npos) return false;
    auto right = after;
    while (right < text.size() && right - after < 6 && han(text[right])) ++right;
    const auto lhs = text.substr(left, before - left);
    const auto rhs = text.substr(after, right - after);
    if (capitals == 1) {
        // Single letters are frequently variables. Require a name field.
        bool labelled = false;
        for (std::u32string_view label : {U"维生素", U"型号", U"机型", U"模型", U"航班", U"车次", U"线路", U"座位", U"教室"})
            if (ends_with_word(text, before, label) || matches(text, after, label)) labelled = true;
        if (!labelled) return false;
    }
    // Carry a name over a conjunction only for the same prefix in the
    // immediately preceding accepted field, e.g. USB-A 和 USB-C.
    const bool continued = !previous.empty() && previous.data() + previous.size() == text.data() + left &&
        (lhs == U"和" || lhs == U"或" || lhs == U"以及" || lhs == U"与") &&
        previous.substr(0, mark - at + 1) == text.substr(at, mark - at + 1);
    if (!continued && !mixed_name_hyphen(lhs, rhs, numeric)) return false;
    previous = text.substr(at, end - at);
    emit_identifier(out, text.substr(at, mark - at), true);
    if (field != mark + 1) emit_identifier(out, text.substr(mark + 1, field - mark - 2), true);
    const auto suffix = text.substr(field, main_end - field);
    if (numeric && suffix.size() <= 2 && suffix.front() != U'0')
        emit(out, false, zh_cardinal(number(ascii(suffix))));
    else
        emit_identifier(out, suffix, !numeric);
    if (main_end < end) {
        if (text[main_end] == U'.') emit(out, false, "点" + digit_words(ascii(text.substr(main_end + 1, end - main_end - 1)), false));
        else emit_identifier(out, text.substr(main_end, 1), true);
    }
    at = end;
    return true;
}

bool normalize_hyphenated_identifier(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) || text[at - 1] == U'-' || text[at - 1] == U'/')) return false;
    auto end = at;
    unsigned separators = 0, letter_fields = 0, digit_fields = 0;
    bool letters = false, digits = false;
    bool interleaved = false, slash = false, hyphen = false;
    while (end < text.size() && end - at < 48) {
        const auto c = text[end];
        if (letter(c)) {
            if (digits && end + 1 < text.size() && digit(text[end + 1])) interleaved = true;
            letters = true;
        } else if (digit(c)) digits = true;
        else if ((c == U'-' || c == U'/') && end + 1 < text.size() &&
                 (letter(text[end + 1]) || digit(text[end + 1]))) {
            slash |= c == U'/';
            hyphen |= c == U'-';
            letter_fields += letters;
            digit_fields += digits;
            letters = digits = false;
            ++separators;
        } else break;
        ++end;
    }
    // Mixed separators need stronger evidence than plain hyphens. A
    // capitalized prefix and a trailing label distinguish codes from math.
    if (slash && (!hyphen || separators < 3 || !upper_letter(text[at]) || !upper_letter(text[at + 1]) ||
                  !letters || (end < text.size() && text[end] == U'-'))) return false;
    if (separators < 2 || letter_fields + letters < 2 || (digit_fields + digits < 2 && !interleaved) ||
        (end < text.size() && (letter(text[end]) || digit(text[end]) || text[end] == U'/' ||
         (text[end] == U'.' && end + 1 < text.size() && digit(text[end + 1]))))) return false;
    for (auto pos = at; pos < end;) {
        if (digit(text[pos])) {
            const auto group = scan_digits(text, pos);
            const bool spell = group.front() == '0' || (slash && group.size() > 4);
            emit(out, true, spell ? digit_words(group, true) : cardinal(group, true));
        } else if (letter(text[pos])) {
            const auto begin = pos++;
            while (pos < end && letter(text[pos])) ++pos;
            emit(out, true, ascii(text.substr(begin, pos - begin)));
        } else {
            if (text[pos] == U'/') emit(out, true, "slash");
            ++pos;
        }
    }
    at = end;
    return true;
}

bool normalize_english_passcode(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (!at || (!blank(text[at - 1]) && text[at - 1] != U':' && text[at - 1] != U'=')) return false;
    // Skip an ordinary word or a bare number without testing both
    // character classes on every character. A code needs a transition.
    auto end = at + 1;
    const auto limit = std::min(text.size(), at + 33);
    if (letter(text[at])) {
        while (end < limit && letter(text[end])) ++end;
        if (end == limit || !digit(text[end])) return false;
    } else {
        while (end < limit && digit(text[end])) ++end;
        if (end == limit || !letter(text[end])) return false;
    }
    while (end < limit && (letter(text[end]) || digit(text[end]))) ++end;
    if (end - at > 32 || (end < text.size() && std::u32string_view(U"-/_").find(text[end]) != text.npos))
        return false;
    // Only mixed letter/digit fields need the identifier classifier.
    if (number_use(text, at, at, false, NumberUse::quantity, 0.f, true) != NumberUse::digits) return false;
    for (size_t pos = at; pos < end;) {
        if (digit(text[pos])) {
            emit(out, true, digit_words(scan_digits(text, pos), true));
        } else {
            emit(out, true, utf8(lower(text[pos++]) - (U'a' - U'A')));
        }
    }
    at = end;
    return true;
}

bool normalize_prefixed_serial(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]))) return false;
    const size_t width = text.substr(at, 3) == U"SN-" ? 2 :
                         text.substr(at, 4) == U"S/N-" ? 3 : 0;
    if (!width || at + width + 1 >= text.size() || !digit(text[at + width + 1])) return false;
    auto end = at + width + 1;
    while (end < text.size() && (digit(text[end]) || upper_letter(text[end]))) ++end;
    if (end - at - width - 1 < 3 || (end < text.size() && letter(text[end]))) return false;
    emit_identifier(out, text.substr(at, end - at), number_english(text, at, end, locale));
    at = end;
    return true;
}

bool chemical_element(std::u32string_view text, size_t& pos) {
    constexpr std::u32string_view seconds[]{
        U"cglmrstu", U".aehikr", U".adeflmnorsu", U"bsy", U"rsu", U".elmr", U"ade", U".efgos", U".nr",
        U"", U".r", U"airuv", U"cdgnot", U".abdehiop", U".gs", U".abdmortu", U"", U"abefghnu", U".bcegimnr",
        U"abcehilms", U".", U".", U".", U"e", U".b", U"nr",
    };
    if (pos == text.size() || !upper_letter(text[pos])) return false;
    const auto options = seconds[text[pos] - U'A'];
    const bool two = pos + 1 < text.size() && letter(text[pos + 1]) && !upper_letter(text[pos + 1]);
    if (options.find(two ? text[pos + 1] : U'.') == options.npos) return false;
    pos += two ? 2 : 1;
    return true;
}

char32_t superscript_digit(char32_t c) {
    if (c == U'¹') return U'1';
    if (c == U'²') return U'2';
    if (c == U'³') return U'3';
    return c == U'⁰' || (c >= U'⁴' && c <= U'⁹') ? U'0' + c - U'⁰' : U'\0';
}

bool normalize_formula(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) || text[at - 1] == U'-')) return false;
    constexpr std::u32string_view common[]{U"H2O", U"CO2", U"NaCl", U"NH3", U"CH4", U"HCl", U"O2", U"N2", U"CaCO3"};
    constexpr std::u32string_view labels[]{U"chemical formula", U"molecular formula", U"formula for", U"化学式", U"化學式",
        U"分子式", U"化学分子式", U"化學分子式"};
    auto left = at;
    while (left && at - left < 48 && !language_boundary(text, left - 1, false)) --left;
    std::u32string_view caption;
    for (auto i = left; i < at; ++i)
        for (const auto label : labels)
            if (i + label.size() <= at && ends_with_word(text, i + label.size(), label)) { caption = label; break; }

    auto end = at;
    std::array<char32_t, 4> closing{};
    std::array<bool, 5> seen{};
    size_t depth = 0;
    bool marked = false;
    const auto count = [&] {
        while (end < text.size()) {
            const auto c = text[end];
            const bool subscript = c >= U'₀' && c <= U'₉';
            if (!digit(c) && !subscript) break;
            marked |= subscript;
            ++end;
        }
    };
    while (end < text.size() && end - at < 80) {
        const auto c = text[end];
        if (chemical_element(text, end)) {
            seen[depth] = true;
            count();
        } else if (c == U'(' || c == U'[') {
            if (depth == closing.size()) return false;
            closing[depth++] = c == U'(' ? U')' : U']';
            seen[depth] = false;
            ++end;
        } else if (depth && c == closing[depth - 1]) {
            if (!seen[depth]) return false;
            seen[--depth] = true;
            ++end;
            count();
        } else if (!depth && seen[0] && (c == U'·' || c == U'⋅')) {
            auto after = end + 1;
            while (after < text.size() && digit(text[after])) ++after;
            auto check = after;
            if (!chemical_element(text, check)) break;
            end = after;
            marked = true;
            seen[0] = false;
        } else break;
    }
    if (depth || !seen[0] || end - at > 80) return false;
    const auto charge_start = end;
    auto charge = end;
    while (charge < text.size() && superscript_digit(text[charge])) ++charge;
    if (charge < text.size() && (text[charge] == U'⁺' || text[charge] == U'⁻')) {
        end = charge + 1;
        marked = true;
    }
    if (end < text.size() && (letter(text[end]) || digit(text[end]) || (text[end] >= U'₀' && text[end] <= U'₉'))) return false;
    const auto span = text.substr(at, end - at);
    if (caption.empty() && !marked && std::find(std::begin(common), std::end(common), span) == std::end(common)) return false;

    const bool caption_locale = locale == TextLocale::automatic && !caption.empty() &&
        language_before(text, at, true) == TextLanguage::unknown && language_after(text, end, true) == TextLanguage::unknown;
    const bool english = caption_locale ? !han(caption.front()) : number_english(text, at, end, locale);
    for (auto i = at; i < end;) {
        if (i == charge_start) emit(out, english, english ? "superscript" : "上标");
        const auto c = text[i];
        if (letter(c)) {
            emit_identifier(out, text.substr(i++, 1), english);
        } else if (digit(c) || (c >= U'₀' && c <= U'₉') || superscript_digit(c)) {
            std::string digits;
            const bool is_charge = superscript_digit(c) != U'\0';
            while (i < end && (superscript_digit(text[i]) != U'\0') == is_charge) {
                const auto d = text[i];
                if (digit(d)) digits.push_back(static_cast<char>(d));
                else if (d >= U'₀' && d <= U'₉') digits.push_back('0' + d - U'₀');
                else if (const auto super = superscript_digit(d)) digits.push_back(static_cast<char>(super));
                else break;
                ++i;
            }
            emit(out, english, cardinal(digits, english));
        } else {
            switch (c) {
                case U'(': emit(out, english, english ? "open parenthesis" : "左括号"); break;
                case U')': emit(out, english, english ? "close parenthesis" : "右括号"); break;
                case U'[': emit(out, english, english ? "open bracket" : "左方括号"); break;
                case U']': emit(out, english, english ? "close bracket" : "右方括号"); break;
                case U'⁺': emit(out, english, english ? "plus" : "正"); break;
                case U'⁻': emit(out, english, english ? "minus" : "负"); break;
                default: emit(out, english, english ? "dot" : "点"); break;
            }
            ++i;
        }
    }
    at = end;
    return true;
}

size_t field_start(std::u32string_view text, size_t at) {
    while (at < text.size() && (blank(text[at]) || text[at] == U':' || text[at] == U'=')) ++at;
    return at;
}

bool normalize_isbn(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (!matches(text, at, U"ISBN") || (at && letter(text[at - 1]))) return false;
    auto name_end = at + 4;
    if (name_end < text.size() && letter(text[name_end])) return false;
    size_t declared = 0;
    const auto type_at = name_end < text.size() && text[name_end] == U'-' ? name_end + 1 : name_end;
    for (const auto variant : {U"10", U"13"}) {
        if (matches(text, type_at, variant) && (type_at + 2 == text.size() || !digit(text[type_at + 2]))) {
            declared = text[type_at + 1] == U'0' ? 10 : 13;
            name_end = type_at + 2;
            break;
        }
    }
    auto start = field_start(text, name_end);
    if (matches(text, start, U"is") && start + 2 < text.size() && blank(text[start + 2])) {
        start = field_start(text, start + 2);
    } else if (matches(text, start, U"for ") || matches(text, start, U"of ")) {
        for (auto i = start + 3; i < text.size() && i - start < 40 && (letter(text[i]) || blank(text[i])); ++i) {
            if (blank(text[i]) && matches(text, i + 1, U"is ")) {
                start = field_start(text, i + 4);
                break;
            }
        }
    } else if (start < text.size() && (text[start] == U'是' || text[start] == U'为')) {
        start = field_start(text, start + 1);
    }
    if (start == text.size() || !digit(text[start])) return false;
    auto end = start;
    unsigned length = 0;
    bool x = false;
    const auto target = declared ? declared : 13;
    while (end < text.size() && length <= 13) {
        if (digit(text[end])) { ++end; ++length; continue; }
        if (length == 9 && lower(text[end]) == U'x') { ++end; ++length; x = true; break; }
        if (!blank(text[end]) && text[end] != U'-') break;
        if (length == target && blank(text[end])) break;
        const auto next = skip_space(text, end + 1);
        if (next == text.size() || (!digit(text[next]) && !(length == 9 && lower(text[next]) == U'x'))) break;
        end = next;
    }
    if ((length != 10 && length != 13) || (declared && length != declared) ||
        (end < text.size() && (letter(text[end]) || digit(text[end])))) return false;
    if (!x && length == 13 && !matches(text, start, U"978") && !matches(text, start, U"979")) return false;
    const bool english = number_english(text, at, end, locale);
    emit(out, true, "I S B N");
    if (declared) emit(out, english, english ? en_cardinal(declared) : (declared == 10 ? "一零" : "一三"));
    // Separators between ISBN groups carry no spoken text. A colon after
    // the label keeps the same prosodic break as other field labels.
    std::string connective;
    for (auto i = name_end; i < start; ++i) {
        if (text[i] == U':') out.push_back({TextKind::punctuation, ","});
        else if (letter(text[i]) || blank(text[i])) connective += utf8(text[i]);
        else if (han(text[i])) emit(out, false, utf8(text[i]));
    }
    emit(out, true, std::move(connective));
    emit_identifier(out, text.substr(start, end - start), english);
    at = end;
    return true;
}

size_t field_label_end(std::u32string_view text, size_t at) {
    while (at && (blank(text[at - 1]) || text[at - 1] == U':' || text[at - 1] == U'=')) --at;
    for (const auto word : {U"is", U"reads", U"是", U"为", U"為"}) {
        if (!ends_with_word(text, at, word)) continue;
        at -= std::u32string_view(word).size();
        while (at && blank(text[at - 1])) --at;
        break;
    }
    return at;
}

// ASCII m2/m3 can be an identifier suffix. Keep explicit exponents,
// superscripts and compound measures on the physical unit path.
bool normalize_dimension_id(std::u32string_view text, size_t& at, size_t first_end,
                            TextLocale locale, std::vector<TextUnit>& out) {
    auto suffix = skip_space(text, first_end);
    const bool plus = suffix < text.size() && text[suffix] == U'+';
    size_t second = suffix, second_end = suffix;
    if (plus) {
        second = skip_space(text, suffix + 1);
        second_end = second;
        while (second_end < text.size() && digit(text[second_end]) && second_end - second < 3) ++second_end;
        if (second_end == second) return false;
        suffix = skip_space(text, second_end);
    }
    const auto end = suffix + 2;
    if (end > text.size() || lower(text[suffix]) != U'm' ||
        (text[suffix + 1] != U'2' && text[suffix + 1] != U'3') || !plain_boundary(text, end)) return false;
    const auto next = skip_space(text, end);
    if (next < text.size() && std::u32string_view(U"*/^²³=+%#@").find(text[next]) != text.npos) return false;
    const auto left = field_label_end(text, at);
    if (!left || !infer_dimension_id(text, left, end)) return false;
    const bool en = number_english(text, at, end, locale);
    emit(out, en, digit_words(ascii(text.substr(at, first_end - at)), en));
    if (plus) {
        emit(out, en, en ? "plus" : "加");
        emit(out, en, digit_words(ascii(text.substr(second, second_end - second)), en));
    }
    emit(out, true, "M");
    emit(out, en, digit_words(ascii(text.substr(suffix + 1, 1)), en));
    at = end;
    return true;
}

// Mask a homogeneous list as one candidate. Leave its conjunctions and
// punctuation to the usual tokenizer, and never cross an intervening verb.
enum class SeriesKind { identifier, era, duration };

struct SuffixSeries {
    size_t end = 0;
    SeriesKind kind = SeriesKind::identifier;
};

SuffixSeries classify_series(std::u32string_view text, size_t start, bool english) {
    if (start && !blank(text[start - 1]) && !han(text[start - 1]) && text[start - 1] != U':') return {};
    bool seconds = english;
    bool decades = english;
    bool article = false;
    auto pos = start;
    size_t last = 0;
    unsigned count = 0;
    while (pos < text.size() && digit(text[pos])) {
        if (count == 8) return {};
        auto suffix = pos + 1;
        if (suffix < text.size() && digit(text[suffix])) ++suffix;
        if (suffix >= text.size() || lower(text[suffix]) != U's' || !plain_boundary(text, suffix + 1)) break;
        if (suffix + 1 < text.size() && std::u32string_view(U"/*#@+%=:").find(text[suffix + 1]) != text.npos) break;
        seconds = seconds && text[suffix] == U's' && text[pos] != U'0';
        decades = decades && suffix == pos + 2 && text[pos] != U'0' &&
            text[pos + 1] == U'0' && text[suffix] == U's';
        ++count;
        last = suffix + 1;
        pos = skip_space(text, last);
        const bool comma = pos < text.size() && (text[pos] == U',' || text[pos] == U'、');
        if (comma) pos = skip_space(text, pos + 1);
        if (matches(text, pos, U"and ")) pos += 4;
        else if (matches(text, pos, U"or ")) pos += 3;
        else if (pos < text.size() && (text[pos] == U'和' || text[pos] == U'或' || text[pos] == U'与')) ++pos;
        else if (!comma) break;
        pos = skip_space(text, pos);
        if (decades && matches(text, pos, U"the ")) {
            const auto next = skip_space(text, pos + 4);
            if (next + 2 >= text.size() || !digit(text[next]) || !matches(text, next + 1, U"0s") ||
                !plain_boundary(text, next + 3)) break;
            pos = next;
            article = true;
        }
    }
    if (count < 2) return {};
    if (!article && infer_series_id(text, field_label_end(text, start), last)) return {last, SeriesKind::identifier};
    if (seconds) {
        const auto role = classify_era(text, start, last);
        if (decades && role == SecondsIntent::decade) return {last, SeriesKind::era};
        if (role == SecondsIntent::seconds) return {last, SeriesKind::duration};
    }
    return {};
}

// Put names on either side of the value in the same canonical position.
// Limit postposed labels to direct assignments, excluding purchases such
// as "pay $12 for a password reset".
bool dollar_field(std::u32string_view text, size_t left, size_t end, bool compound) {
    const auto tail = skip_space(text, end);
    for (std::u32string_view link : {U"as ", U"is ", U"was ", U"into ", U"作为", U"用作", U"是", U"为"}) {
        if (!matches(text, tail, link)) continue;
        auto head = skip_space(text, tail + link.size());
        for (std::u32string_view article : {U"the ", U"your ", U"my ", U"our ", U"a ", U"an ",
                                            U"我的", U"你的", U"您的", U"我们的"}) {
            if (!matches(text, head, article)) continue;
            head = skip_space(text, head + article.size());
            break;
        }
        auto pos = head;
        while (pos < text.size() && pos - head < 32 &&
               (letter(text[pos]) || han(text[pos]) || blank(text[pos]))) {
            if (blank(text[pos]) && (matches(text, pos, U" for ") || matches(text, pos, U" to ") ||
                matches(text, pos, U" on ") || matches(text, pos, U" and ") || matches(text, pos, U" of "))) break;
            ++pos;
        }
        const auto label = text.substr(head, pos - head);
        return infer_dollar_label(label, label.size(), label.size(), compound);
    }
    if (matches(text, tail, U"per ") || ends_with_word(text, left, U"for") ||
        ends_with_word(text, left, U"of")) return false;
    // In "the price of the key" the syntactic head precedes the preposition.
    for (size_t i = left; i && left - i < 32; --i) {
        if (!letter(text[i-1]) && !blank(text[i-1])) break;
        if (matches(text, i - 1, U" of ") || matches(text, i - 1, U" for ")) {
            left = i - 1;
            break;
        }
    }
    return left && infer_dollar_label(text, left, end, compound);
}

// An answer can be a literal ID even if its spelling looks like a
// measurement, arithmetic expression or monetary amount. Only borrow the
// question for an immediate and self-contained field.
bool normalize_english_answer(std::u32string_view text, size_t& at, size_t& english_end,
                              std::vector<TextUnit>& out) {
    auto q = at;
    while (q && (blank(text[q-1]) || text[q-1] == U'\n')) --q;
    if (!q || text[q-1] != U'?') return false;
    const bool money = text[at] == U'$';
    const auto start = at + money;
    auto end = start;
    while (end < text.size() && digit(text[end]) && end - start < 8) ++end;
    if (start == end || end == text.size()) return false;
    const auto mark = end;
    // Keep the operand spans separate from layout whitespace. Never skip
    // a line break or accept a spaced unit as a compact credential suffix.
    if (!money) end = skip_space(text, end);
    if (end == text.size()) return false;
    const auto symbol = lower(text[end++]);
    const auto op = symbol == U'–' || symbol == U'−' ? U'-' :
                    symbol == U'×' ? U'*' : symbol == U'÷' ? U'/' : symbol;
    size_t right = end;
    const bool binary = op == U'+' || op == U'-' || op == U'*' || op == U'/';
    if (money ? op != U'@' : op != U's' && op != U'm' && !binary) return false;
    if (op == U's') {
        if (mark - start > 3 || end != mark + 1) return false;
    } else if (op == U'm') {
        // A single numeric field may have the same suffix as a pair.
        end = mark;
    } else {
        if (!money) end = skip_space(text, end);
        right = end;
        while (end < text.size() && digit(text[end]) && end - right < 8) ++end;
        if (end == right) return false;
        if (money && (end == text.size() || text[end++] != U'%')) return false;
    }
    const auto suffix = skip_space(text, end);
    const bool dimension = !money && (binary || op == U'm') && suffix + 1 < text.size() &&
                           lower(text[suffix]) == U'm' && (text[suffix+1] == U'2' || text[suffix+1] == U'3');
    if (op == U'm' && !dimension) return false;
    const auto field_end = dimension ? suffix + 2 : end;
    const auto tail = skip_space(text, field_end);
    if (tail != text.size() && (!stop(text[tail]) || !plain_boundary(text, tail))) return false;
    // The ordinary value parser should inherit English too, without changing
    // the locale of later sentences.
    const auto question = text.substr(0, q - 1);
    if (language_before(question, question.size(), false) != TextLanguage::english) return false;
    english_end = field_end;
    const auto role = classify_answer(question);
    // Leave physical quantities to the regular unit parser, including
    // singulars, ranges and division. Only identifiers spell out the M.
    if (dimension && role != AnswerRole::identifier) return false;
    const bool interval = role == AnswerRole::interval && op == U'-' && symbol != U'−';
    if ((interval || role == AnswerRole::arithmetic) && !money && op != U's' &&
        (mark == start + 1 || text[start] != U'0') &&
        (end == right + 1 || text[right] != U'0')) {
        emit(out, true, cardinal(ascii(text.substr(start, mark - start)), true));
        const char* word = interval ? "to" : op == U'*' ? "times" :
                           op == U'/' ? "divided by" : op == U'+' ? "plus" : "minus";
        emit(out, true, word);
        emit(out, true, cardinal(ascii(text.substr(right, end - right)), true));
        at = end;
        return true;
    }
    if (role != AnswerRole::identifier || symbol == U'×' || symbol == U'÷' || symbol == U'−')
        return false;
    if (money) emit(out, true, "dollar sign");
    emit(out, true, digit_words(ascii(text.substr(start, mark - start)), true));
    if (op == U's') emit(out, true, "S");
    else if (binary || money) {
        emit(out, true, money ? "at sign" : op == U'*' ? "asterisk" : op == U'/' ? "slash" : op == U'+' ? "plus" : "dash");
        emit(out, true, digit_words(ascii(text.substr(right, end - right - money)), true));
        if (money) emit(out, true, "percent sign");
    }
    if (dimension) emit(out, true, text[suffix+1] == U'2' ? "M two" : "M three");
    at = field_end;
    return true;
}

// Match complete short fields only. Mask the entire candidate, so neither
// the numeric value nor the suffix can serve as a learned label.
bool normalize_field_id(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    const bool money = text[at] == U'$';
    if (!at && !money) return false;
    if (at && !blank(text[at-1]) && !han(text[at-1]) && text[at-1] != U':' && text[at-1] != U'=') return false;
    const auto from = at + money;
    auto end = from;
    while (end < text.size() && digit(text[end]) && end - from < (money ? 8u : 3u)) ++end;
    if (end == from || (!money && end == text.size())) return false;
    if (!money && lower(text[end]) != U's') {
        if (lower(text[end]) != U'm' && text[end] != U'+' && !blank(text[end])) return false;
        return normalize_dimension_id(text, at, end, locale, out);
    }
    const bool compound = money && end < text.size() && text[end] == U'@';
    const auto mark = end;
    if (!money || compound) ++end;
    if (compound) {
        while (end < text.size() && digit(text[end]) && end - mark <= 8) ++end;
        if (end == mark + 1 || end == text.size() || text[end] != U'%') return false;
        ++end;
    }
    if (!plain_boundary(text, end) || (end < text.size() &&
        std::u32string_view(U"/*#@+%=:").find(text[end]) != text.npos)) return false;
    const auto left = field_label_end(text, at);
    if (money) {
        if (end < text.size() && text[end] == U',' && end + 1 < text.size() && digit(text[end+1])) return false;
        if (!dollar_field(text, left, end, compound)) return false;
    } else if (!left || !infer_field_id(text, left, end, FieldRole::seconds)) return false;
    const bool en = number_english(text, at, end, locale);
    if (money) emit(out, en, en ? "dollar sign" : "美元符号");
    emit(out, en, digit_words(ascii(text.substr(from, mark - from)), en));
    if (compound) {
        emit(out, en, en ? "at sign" : "艾特");
        emit(out, en, digit_words(ascii(text.substr(mark + 1, end - mark - 2)), en));
        emit(out, en, en ? "percent sign" : "百分号");
    } else if (!money) {
        emit(out, true, "S");
    }
    at = end;
    return true;
}

bool normalize_ticker(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) || text[at - 1] == U'.')) return false;
    const bool cashtag = text[at] == U'$';
    const auto start = at + cashtag;
    if (start == text.size() || (cashtag && !upper_letter(text[start]))) return false;
    const bool numeric = digit(text[start]);
    auto end = start;
    while (end < text.size() && (numeric ? digit(text[end]) : upper_letter(text[end]))) ++end;
    if (end == start || end - start > 6) return false;
    const auto root_end = end;
    std::u32string_view suffix;
    if (end + 1 < text.size() && (text[end] == U'.' || text[end] == U'-') && upper_letter(text[end + 1])) {
        ++end;
        const auto suffix_start = end;
        while (end < text.size() && upper_letter(text[end])) ++end;
        if (end - suffix_start > 2) return false;
        suffix = text.substr(suffix_start, end - suffix_start);
    }
    if (end < text.size() && (letter(text[end]) || digit(text[end]) || text[end] == U'%' ||
        (end + 1 < text.size() && text[end] == U'.' && (letter(text[end + 1]) || digit(text[end + 1]))))) return false;

    constexpr std::u32string_view labels[]{U"ticker", U"ticker symbol", U"stock symbol", U"stock ticker", U"security code",
        U"股票代码", U"股票代碼", U"证券代码", U"證券代碼", U"股票编号", U"股票編號", U"港股代码", U"港股代碼"};
    constexpr std::u32string_view venues[]{U"NASDAQ", U"NYSE", U"AMEX", U"HKEX", U"SEHK", U"SSE", U"SZSE", U"BSE", U"TSX", U"LSE"};
    const auto next = skip_space(text, end);
    if (!numeric && !cashtag && next < text.size() && text[next] == U':' &&
        std::find(std::begin(venues), std::end(venues), text.substr(start, end - start)) != std::end(venues)) return false;
    auto label_at = at;
    while (label_at && blank(text[label_at - 1])) --label_at;
    if (label_at && (text[label_at - 1] == U'(' || text[label_at - 1] == U'[' || text[label_at - 1] == U'\"')) --label_at;
    const auto label_end = field_label_end(text, label_at);
    auto context_start = at;
    for (const auto label : labels)
        if (ends_with_word(text, label_end, label)) context_start = std::min(context_start, label_end - label.size());
    const auto delimiter = text.substr(label_end, label_at - label_end);
    if (delimiter.find(U':') != delimiter.npos) {
        for (const auto venue : venues)
            if (ends_with_word(text, label_end, venue)) context_start = std::min(context_start, label_end - venue.size());
    }
    if (cashtag && suffix.empty() && next < text.size() &&
        (digit(text[next]) || text[next] == U'.' || text[next] == U'+' || text[next] == U'-')) {
        auto currency_at = at;
        if (currency_token(text, currency_at, true)) return false;
    }
    if (numeric) {
        const auto length = root_end - start;
        const bool hk = suffix == U"HK" && (length == 4 || length == 5);
        const bool mainland = (suffix == U"SH" || suffix == U"SZ" || suffix == U"BJ" || suffix == U"SS") && length == 6;
        if (!hk && !mainland && (!suffix.empty() || context_start == at || (length != 5 && length != 6))) return false;
        if (has_quantity_suffix(text, next) || (next < text.size() && text[next] == U':')) return false;
    } else if (context_start == at && !cashtag) {
        const bool weak = ends_with_word(text, label_end, U"stock") || ends_with_word(text, label_end, U"symbol");
        const bool isolated = label_end < label_at && (end == text.size() || language_boundary(text, end, true));
        const auto root = text.substr(start, root_end - start);
        const bool status_word = root == U"LOW" || root == U"HIGH" || root == U"OFF" || root == U"ON";
        const bool investment = !suffix.empty() && (matches(text, next, U"投资") || matches(text, next, U"投資"));
        if (!(weak && isolated && !status_word) && !investment) return false;
    }
    if (!numeric && suffix.empty() && next < text.size() && digit(text[next]) && iso_currency(text, start)) return false;

    const bool english = (locale != TextLocale::automatic || !han(text[context_start])) &&
        number_english(text, context_start, end, locale);
    emit_identifier(out, text.substr(start, root_end - start), english);
    if (!suffix.empty()) {
        const bool dot = text[root_end] == U'.';
        emit(out, english, dot ? (english ? "dot" : "点") : (english ? "dash" : "横线"));
        emit_identifier(out, suffix, english);
    }
    at = end;
    return true;
}

// "I entered the PIN 42 times" counts attempts. A code that "times out"
// is still a code.
bool repetition_suffix(std::u32string_view text, size_t end) {
    const auto at = skip_space(text, end);
    return at > end && matches(text, at, U"times") &&
           (at + 5 == text.size() || !letter(text[at + 5])) && !matches(text, at, U"times out");
}

bool normalize_identifier(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    constexpr std::u32string_view provinces = U"京津沪渝冀豫云辽黑湘皖鲁新苏浙赣鄂桂甘晋蒙陕吉闽贵粤青藏川宁琼使領领";
    const bool plate = provinces.find(text[at]) != provinces.npos && at + 2 < text.size() && upper_letter(text[at + 1]) &&
        (text[at + 2] == U'·' || text[at + 2] == U' ' || digit(text[at + 2]));
    if (!plate && (!at || han(text[at]))) return false;
    if (!plate && (letter(text[at - 1]) || digit(text[at - 1]))) return false;
    if (letter(text[at]) && !upper_letter(text[at])) {
        auto prefix_end = at + 1;
        while (prefix_end < text.size() && letter(text[prefix_end])) ++prefix_end;
        if (prefix_end < text.size() && (text[prefix_end] == U'-' || text[prefix_end] == U'_')) ++prefix_end;
        if (prefix_end == text.size() || !digit(text[prefix_end])) return false;
    }
    static constexpr std::u32string_view labels[]{
        U"serial number", U"serial no.", U"serial code", U"model", U"model number", U"product code", U"product number", U"part number",
        U"post office box", U"p.o. box", U"po box",
        U"engine number", U"chassis number", U"license plate", U"licence plate", U"plate number", U"asset tag",
        U"serial", U"registration", U"registration number", U"registration code", U"permit", U"permit number",
        U"license", U"tag", U"tag number", U"plate", U"ID", U"ID number", U"device ID", U"VIN", U"IMEI", U"SKU",
        U"code", U"OTP", U"passcode", U"verification code", U"activation code", U"security code", U"access code",
        U"激活码", U"验证码", U"校验码", U"配对码", U"设备编号", U"設備編號", U"产品编号", U"產品編號",
        U"batch code", U"lot number", U"order number", U"reference code", U"label", U"warranty code", U"tracking number",
        U"catalog number", U"flight number", U"flight", U"MAC address", U"MAC地址", U"SN", U"S/N", U"P/N",
        U"序列号", U"序列號", U"编号", U"編號", U"许可证号", U"设备ID", U"型號", U"型号", U"车牌", U"车牌号",
        U"车架号", U"VIN码", U"VIN碼", U"发动机号", U"货号", U"航班", U"产品代码", U"产品码", U"批次号",
        U"批号", U"单号", U"零件号", U"注册号", U"护照号", U"社保卡号",
    };
    const auto label_end = field_label_end(text, at);
    std::u32string_view label;
    if (!plate) {
        if (!label_end) return false;
        const auto last = lower(text[label_end - 1]);
        for (const auto candidate : labels) {
            if (candidate.size() > label.size() && lower(candidate.back()) == last &&
                ends_with_word(text, label_end, candidate)) label = candidate;
        }
        if (label.empty() && last == U'№') label = U"№";
        if (label.empty()) return false;
    }
    auto begin = at;
    auto end = at;
    if (plate) {
        end += 2;
        if (text[end] == U'·' || blank(text[end])) ++end;
        begin = end;
    } else if (text[end] == U'#') {
        begin = ++end;
    }
    const bool mac = label == U"MAC address" || label == U"MAC地址";
    const bool slash_only = label == U"code" || label == U"label" || label == U"model";
    const bool slash_model = (label == U"型号" || label == U"型號" || label == U"model number") &&
        digit(text[at]) && text.substr(at, 24).find(U'/') != text.npos;
    const bool explicit_code = label == U"编号" || label == U"編號" || label == U"serial number" || label == U"serial no." || label == U"serial code" ||
        label == U"product code" || label == U"part number" || label == U"device ID" || label == U"SKU" ||
        label == U"序列号" || label == U"序列號" || label == U"设备ID" || label == U"零件号" ||
        label == U"设备编号" || label == U"設備編號" || label == U"产品编号" || label == U"產品編號" ||
        label == U"OTP" || label == U"passcode" || label == U"verification code" || label == U"activation code" ||
        label == U"security code" || label == U"access code" || label == U"激活码" || label == U"验证码" ||
        label == U"校验码" || label == U"配对码" || label == U"batch code" || label == U"reference code" ||
        label == U"warranty code" || label == U"registration code" || slash_only || slash_model;
    // "code" alone can also introduce an ordinary integer or expression.
    if (slash_only && text.substr(at, 48).find(U'/') == text.npos) return false;
    if (letter(text[at]) && !upper_letter(text[at]) && !explicit_code && !mac) return false;
    const auto code_character = [=](char32_t ch) {
        return digit(ch) || upper_letter(ch) ||
            (letter(ch) && (explicit_code || (mac && lower(ch) <= U'f')));
    };
    unsigned digits = 0, groups = 0, group_size = 0;
    bool has_letter = false;
    while (end < text.size() && end - begin < 48) {
        const auto c = text[end];
        if (code_character(c)) {
            if (mac && letter(c) && lower(c) > U'f') return false;
            digits += digit(c);
            has_letter |= letter(c);
            ++group_size;
        } else if (!plate && group_size && end + 1 < text.size() &&
                   code_character(text[end + 1]) &&
                   (c == U'-' || (!mac && c == U'_') || (!mac && c == U'/' && (explicit_code || label == U"型号" || label == U"型號" ||
                      label == U"model number" || label == U"ID")) || (mac && c == U':'))) {
            if (mac && group_size != 2) return false;
            ++groups;
            group_size = 0;
        } else break;
        ++end;
    }
    if (end == begin || (end < text.size() && (letter(text[end]) || digit(text[end])))) return false;
    // Keep a spaced numeric SKU in one language, like its compact form.
    // Limit this to complete fields and leave arithmetic and units alone.
    if (label == U"SKU" && digits && !has_letter) {
        auto pos = end;
        while (pos < text.size() && pos - begin < 48) {
            const auto dash = skip_space(text, pos);
            if (dash == text.size() || text[dash] != U'-') break;
            const auto next = skip_space(text, dash + 1);
            if (next == text.size() || !digit(text[next])) break;
            pos = next;
            while (pos < text.size() && digit(text[pos]) && pos - begin < 48) ++pos;
        }
        const auto rest = skip_space(text, pos);
        if (pos > end && pos - begin <= 48 && (rest == text.size() || stop(text[rest]) ||
            text[rest] == U',' || text[rest] == U';' || han(text[rest]) ||
            (rest > pos && letter(text[rest])))) end = pos;
    }
    if (plate && (end - begin < 5 || end - begin > 6 || text.substr(begin, end - begin).find_first_of(U"0123456789") == text.npos)) return false;
    if (mac && (group_size != 2 || groups != 5)) return false;
    if (!plate && at == begin && digits == end - begin && digits >= 2 && digits <= 3 &&
        text[at] != U'0' && !han(label.front()) && repetition_suffix(text, end)) return false;
    if (!mac && !digits) return false;
    if (slash_only && (!has_letter || text.substr(begin, end - begin).find(U'/') == text.npos)) return false;
    if (!mac && !plate && end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) return false;
    const auto suffix = skip_space(text, end);
    if (!plate && (measurement_unit(text, end, suffix) || native_unit_suffix(text, suffix))) return false;
    // Ordinary model names and compact quantities keep their existing reading.
    if ((label == U"型号" || label == U"型號" || label == U"model number") && !groups && end - begin < 5) return false;
    const auto label_begin = label_end - label.size();
    bool english = !plate && number_english(text, label_begin, end, locale);
    if (!plate && locale == TextLocale::automatic && han(label.front())) english = false;
    if (!plate && locale == TextLocale::automatic && !han(label.front())) {
        const auto connector = skip_space(text, label_end);
        const bool english_label = letter(label.front()) && (slash_only || (label == U"SKU" && !has_letter) ||
            label.find(U' ') != label.npos || matches(text, connector, U"is ") ||
            matches(text, connector, U"reads "));
        if (english_label && language_before(text, label_begin, true) == TextLanguage::unknown &&
            language_after(text, end, true) == TextLanguage::unknown) english = true;
    }
    if (plate) {
        emit(out, false, utf8(text[at]));
        emit(out, true, utf8(text[at + 1]));
    }
    // Slashes distinguish subfields. Do not feed a trailing 4C or 2s
    // back to the quantity parser after consuming the ID prefix.
    for (size_t i = begin; i < end; ++i) {
        if (text[i] != U'/') continue;
        emit_identifier(out, text.substr(begin, i - begin), english);
        emit(out, english, english ? "slash" : "斜杠");
        begin = i + 1;
    }
    emit_identifier(out, text.substr(begin, end - begin), english, mac);
    at = end;
    return true;
}

// Read word boundaries inside social tags, without consuming ranks, colors,
// email addresses, URL fragments or the sharp in a chord.
bool normalize_social_tag(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && !blank(text[at - 1])) return false;
    const bool tag = text[at] == U'#';
    auto end = at + 1;
    bool has_letter = false, hex = true, compound = false;
    while (end < text.size() && (letter(text[end]) || digit(text[end]) || text[end] == U'_')) {
        if (end - at > 64) return false;
        const auto c = text[end];
        has_letter |= letter(c);
        hex &= digit(c) || (lower(c) >= U'a' && lower(c) <= U'f');
        compound |= c == U'_' || (end > at + 1 && upper_letter(c) && !upper_letter(text[end - 1]));
        ++end;
    }
    if (!has_letter || hex || !plain_boundary(text, end) || text[end - 1] == U'_') return false;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    bool social = false;
    for (const auto cue : {U"follow", U"tag", U"hashtag", U"mention", U"reply to", U"post", U"use", U"share"})
        if (ends_with_word(text, before, cue)) { social = true; break; }
    if (!social && !compound && (tag || !digit(text[end - 1]))) return false;
    emit(out, true, tag ? "hashtag" : "at");
    for (auto pos = at + 1; pos < end;) {
        if (text[pos] == U'_') { ++pos; continue; }
        if (digit(text[pos])) {
            const auto digits = scan_digits(text, pos);
            const auto value = tag && year_shape(text.substr(pos - digits.size(), digits.size())) ? english_year(digits) :
                tag && digits.size() < 3 ? cardinal(digits, true) : digit_words(digits, true);
            emit(out, true, value);
            continue;
        }
        const auto begin = pos++;
        while (pos < end && letter(text[pos])) {
            if (upper_letter(text[pos]) && (!upper_letter(text[pos - 1]) ||
                (pos + 1 < end && letter(text[pos + 1]) && !upper_letter(text[pos + 1])))) break;
            ++pos;
        }
        emit(out, true, ascii(text.substr(begin, pos - begin)));
    }
    at = end;
    return true;
}

bool normalize_version(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (lower(text[at]) != U'v' || at + 1 == text.size() || !digit(text[at + 1]) ||
        (at && (letter(text[at - 1]) || digit(text[at - 1])))) return false;
    auto end = at + 1;
    std::array<std::string, 6> parts;
    size_t count = 0;
    do {
        if (count) ++end;
        parts[count++] = scan_digits(text, end);
    } while (count < parts.size() && end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1]));
    if (count < 2 || (end < text.size() && (letter(text[end]) ||
        (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1]))))) return false;
    const auto label_end = field_label_end(text, at);
    const bool named = ends_with_word(text, label_end, U"version") || ends_with_word(text, label_end, U"版本");
    if (text[at] == U'V' && count < 3 && !named) return false;

    struct Suffix { size_t first; size_t last; };
    const auto suffix = [&](size_t first, char32_t separator) -> Suffix {
        if (first + 1 >= text.size() || text[first] != separator ||
            (!letter(text[first + 1]) && !digit(text[first + 1]))) return {first, first};
        auto last = first + 1;
        while (last < text.size() && last - first < 60) {
            if (letter(text[last]) || digit(text[last])) { ++last; continue; }
            if ((text[last] != U'.' && text[last] != U'-') || last + 1 == text.size() ||
                (!letter(text[last + 1]) && !digit(text[last + 1]))) break;
            ++last;
        }
        return {first + 1, last};
    };
    const auto pre = suffix(end, U'-');
    const auto build = suffix(pre.last, U'+');
    end = build.last;
    if (end < text.size() && (letter(text[end]) || digit(text[end]) || text[end] == U'=')) return false;

    const bool english = number_english(text, at, end, locale);
    if (!named) emit(out, english, english ? "version" : "版本");
    for (size_t i = 0; i < count; ++i) {
        if (i) emit(out, english, english ? "point" : "点");
        emit(out, english, cardinal(parts[i], english));
    }
    const auto read_suffix = [&](Suffix tag) {
        for (auto pos = tag.first; pos < tag.last;) {
            if (digit(text[pos])) {
                emit(out, english, cardinal(scan_digits(text, pos), english));
            } else if (letter(text[pos])) {
                const auto start = pos;
                std::string word;
                while (pos < tag.last && letter(text[pos])) word += utf8(text[pos++]);
                if (matches(text, start, U"rc") && pos - start == 2) emit(out, true, "R C");
                else emit(out, true, std::move(word));
            } else {
                const bool point = text[pos++] == U'.';
                emit(out, english, point ? (english ? "point" : "点") : (english ? "dash" : "横线"));
            }
        }
    };
    read_suffix(pre);
    if (build.first != build.last) {
        emit(out, english, english ? "build" : "构建");
        read_suffix(build);
    }
    at = end;
    return true;
}

unsigned roman_value(std::u32string_view text, size_t& at, bool& glyph) {
    constexpr std::u32string_view forms[]{U"I", U"II", U"III", U"IV", U"V", U"VI", U"VII", U"VIII",
        U"IX", U"X", U"XI", U"XII", U"L", U"C", U"D", U"M"};
    std::u32string roman;
    auto end = at;
    while (end < text.size() && roman.size() <= 15) {
        const auto c = text[end];
        if (c >= U'Ⅰ' && c <= U'ⅿ') {
            roman += forms[(c - U'Ⅰ') % 16];
            glyph = true;
        } else if (std::u32string_view(U"IVXLCDMivxlcdm").find(c) != std::u32string_view::npos) {
            roman += lower(c) - (U'a' - U'A');
        } else break;
        ++end;
    }
    if (roman.empty() || roman.size() > 15 || (end < text.size() && (letter(text[end]) || digit(text[end])))) return 0;
    constexpr std::u32string_view digits[][10]{
        {U"", U"MMM", U"MM", U"M"},
        {U"", U"CM", U"DCCC", U"DCC", U"DC", U"D", U"CD", U"CCC", U"CC", U"C"},
        {U"", U"XC", U"LXXX", U"LXX", U"LX", U"L", U"XL", U"XXX", U"XX", U"X"},
        {U"", U"IX", U"VIII", U"VII", U"VI", U"V", U"IV", U"III", U"II", U"I"},
    };
    constexpr unsigned places[]{1000, 100, 10, 1};
    unsigned value = 0;
    size_t pos = 0;
    for (size_t place = 0; place < 4; ++place) {
        const auto& options = digits[place];
        for (size_t i = 1; i < std::size(options) && !options[i].empty(); ++i) {
            if (roman.compare(pos, options[i].size(), options[i]) != 0) continue;
            const auto d = (place == 0 ? 4 : 10) - i;
            value += d * places[place];
            pos += options[i].size();
            break;
        }
    }
    if (pos != roman.size()) return 0;
    at = end;
    return value;
}

bool english_regnal_citation(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    // Regnal years and chapter numbers form a legal citation, e.g. 24 George III. c. 54, s. 4 (1784).
    if (at + 8 >= text.size() || digit(text[at + 2]) || text[at] == U'0') return false;
    auto end = at;
    const auto regnal_year = scan_digits(text, end);
    const auto name = skip_space(text, end);
    if (name == end || name == text.size() || !upper_letter(text[name])) return false;
    constexpr std::u32string_view monarchs[]{U"George", U"Henry", U"Charles", U"Edward", U"Elizabeth",
                                             U"James", U"William", U"Anne", U"Victoria"};
    const std::u32string_view* monarch = nullptr;
    for (const auto& entry : monarchs) {
        const auto tail = name + entry.size();
        if (tail < text.size() && blank(text[tail]) && text.substr(name, entry.size()) == entry) {
            monarch = &entry;
            break;
        }
    }
    if (!monarch) return false;
    end = skip_space(text, name + monarch->size());
    bool roman_glyph = false;
    const bool unnumbered = (*monarch == U"Anne" || *monarch == U"Victoria") &&
        (matches(text, end, U"c.") || matches(text, end, U"chap.") || matches(text, end, U"chapter "));
    const auto reign = unnumbered ? 0 : roman_value(text, end, roman_glyph);
    if (reign > 20 || (!unnumbered && !reign)) return false;
    if (reign && end < text.size() && text[end] == U'.') ++end;
    const auto field = [&](size_t& pos, std::initializer_list<std::u32string_view> labels) -> uint64_t {
        for (const auto label : labels) {
            if (!matches(text, pos, label)) continue;
            const auto after_label = pos + label.size();
            const auto number_start = skip_space(text, after_label);
            if (number_start == after_label && label.back() != U'.') continue;
            auto next = number_start;
            while (next < text.size() && next - number_start < 5 && digit(text[next])) ++next;
            if (next == number_start || next - number_start > 4 ||
                (next < text.size() && (letter(text[next]) || digit(text[next]) ||
                    (text[next] == U'.' && next + 1 < text.size() && digit(text[next + 1]))))) return 0u;
            const auto value = number(ascii(text.substr(number_start, next - number_start)));
            pos = next;
            return value;
        }
        return 0u;
    };
    end = skip_space(text, end);
    const auto chapter = field(end, {U"chapter", U"chap.", U"c."});
    if (!chapter) return false;
    auto next = skip_space(text, end);
    if (next < text.size() && text[next] == U',') next = skip_space(text, next + 1);
    const auto section = field(next, {U"section", U"sec.", U"s."});
    if (section) end = next;
    next = skip_space(text, end);
    std::string year;
    if (next < text.size() && text[next] == U'(') {
        auto close = skip_space(text, next + 1);
        const auto first = close;
        while (close < text.size() && close - first <= 4 && digit(text[close])) ++close;
        const auto candidate = text.substr(first, close - first);
        close = skip_space(text, close);
        if (year_shape(candidate) && close < text.size() && text[close] == U')') {
            year = ascii(candidate);
            end = close + 1;
        }
    }
    const auto boundary = skip_space(text, end);
    if (boundary < text.size() && std::u32string_view(U"+-−=*/^<>×÷").find(text[boundary]) != std::u32string_view::npos)
        return false;
    auto spoken = en_cardinal(number(regnal_year)) + " " + ascii(*monarch);
    if (reign) spoken += " the " + en_ordinal(reign);
    spoken += " chapter " + en_cardinal(chapter);
    if (section) spoken += " section " + en_cardinal(section);
    if (!year.empty()) spoken += " " + english_year(year);
    emit(out, true, std::move(spoken));
    at = end;
    return true;
}

bool normalize_roman(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    auto start = at;
    const bool bowl = matches(text, at, U"超级碗") || matches(text, at, U"超級碗");
    if (bowl) start = skip_space(text, at + 3);
    if (start == text.size() || (!bowl && at && (letter(text[at - 1]) || digit(text[at - 1])))) return false;
    auto end = start;
    bool glyph = false;
    const auto value = roman_value(text, end, glyph);
    if (!value) return false;
    if (locale == TextLocale::english && !at && end == text.size() && end >= 2 && value <= 39 &&
        std::all_of(text.begin(), text.end(), upper_letter)) {
        emit(out, true, en_cardinal(value));
        at = end;
        return true;
    }
    const auto before = field_label_end(text, at);
    const auto next = skip_space(text, end);
    const auto follows = [&](const auto& words) {
        return std::any_of(std::begin(words), std::end(words), [&](const auto word) { return ends_with_word(text, before, word); });
    };
    const auto precedes = [&](const auto& words) {
        return std::any_of(std::begin(words), std::end(words), [&](const std::u32string_view word) {
            return matches(text, next, word) && (!letter(word.back()) || next + word.size() == text.size() ||
                                                !letter(text[next + word.size()]));
        });
    };
    constexpr std::u32string_view sections[] = {U"chapter", U"volume", U"book", U"part", U"section", U"article", U"act", U"scene",
        U"super bowl", U"block", U"clock showed", U"numbered", U"phase", U"stage", U"level", U"war", U"世代"};
    constexpr std::u32string_view monarchs[] = {U"henry", U"louis", U"elizabeth", U"charles", U"edward", U"george", U"pius", U"benedict", U"john paul"};
    constexpr std::u32string_view years[] = {U"in", U"year", U"dated", U"scheduled for", U"from", U"circa"};
    constexpr std::u32string_view periods[] = {U"century", U"dynasty"};
    constexpr std::u32string_view native[] = {U"世纪", U"世紀", U"届", U"屆", U"年", U"卷", U"章", U"代", U"世"};
    constexpr std::u32string_view numeral_tail[] = {U"is", U"has", U"contains", U"covers", U"ends", U"begins", U"of"};
    const bool has_ordinal = before && text[before - 1] == U'第';
    const bool native_suffix = precedes(native);
    auto name_start = before;
    while (name_start && letter(text[name_start - 1])) --name_start;
    auto title_end = name_start;
    while (title_end && blank(text[title_end - 1])) --title_end;
    const bool named_pope = name_start < before && upper_letter(text[name_start]) &&
        (ends_with_word(text, title_end, U"pope") || ends_with_word(text, title_end, U"antipope"));
    constexpr std::u32string_view papal_names[]{U"clement", U"gregory", U"innocent", U"urban", U"boniface",
                                                U"alexander", U"celestine", U"sixtus"};
    const bool papal = upper_letter(text[start]) && (named_pope ||
        (value > 1 && name_start < before && upper_letter(text[name_start]) && follows(papal_names)));
    // Generational suffixes use an ordinal. Require a title or a known
    // given name, never a generic capitalized word such as "Model".
    const bool titled = ends_with_word(text, title_end, U"king") || ends_with_word(text, title_end, U"queen") ||
                        ends_with_word(text, title_end, U"emperor");
    constexpr std::u32string_view given_names[]{U"james", U"john", U"william", U"richard", U"philip", U"robert",
        U"thomas", U"david", U"peter", U"samuel", U"sam", U"michael", U"joseph", U"arthur", U"frederick"};
    // A middle initial in "Peter V. Smith" is not a suffix.
    const auto family = next < text.size() && text[next] == U'.' ? skip_space(text, next + 1) : next;
    const bool initial = !glyph && end == start + 1 && family < text.size() && upper_letter(text[family]);
    const bool suffix = value >= 2 && upper_letter(text[start]) && name_start < before &&
        upper_letter(text[name_start]) && (titled || (value <= 8 && follows(given_names)));
    const bool regnal = value <= 40 && !initial && (papal || suffix || follows(monarchs));
    const bool ordinal = regnal || precedes(periods);
    const bool year = value >= 1000 && follows(years) && (glyph || upper_letter(text[start]));
    if (!glyph && !bowl && !native_suffix && !has_ordinal && !ordinal && !year && !follows(sections)) return false;
    // A bare I in a phrase such as "the book I read" is usually a pronoun.
    if (value == 1 && !glyph && !bowl && !native_suffix && !has_ordinal && !ordinal &&
        next < text.size() && letter(text[next]) && !precedes(numeral_tail)) return false;
    const bool english = regnal || (!bowl && !has_ordinal && !native_suffix && number_english(text, start, end, locale));
    if (english && ordinal) emit(out, true, (regnal ? "the " : "") + en_ordinal(value));
    else if (english && year) emit(out, true, english_year(std::to_string(value)));
    else if (english) emit(out, true, en_cardinal(value));
    else if (matches(text, next, U"年") && value >= 1000) emit(out, false, digit_words(std::to_string(value), false));
    else {
        const bool event = bowl || (!has_ordinal && (matches(text, next, U"届") || matches(text, next, U"屆")));
        emit(out, false, (event ? "第" : "") + zh_cardinal(value));
        if (bowl) emit(out, false, "届超级碗");
    }
    at = end;
    return true;
}

bool basis_point_context(std::u32string_view text, size_t start, size_t end) {
    constexpr std::u32string_view finance[]{U"利率", U"收益率", U"利差", U"息差", U"加息", U"降息", U"债券", U"債券",
        U"基点", U"基點", U"interest rate", U"rate cut", U"rate hike", U"bond yield", U"yield spread", U"basis point"};
    constexpr std::u32string_view network[]{U"带宽", U"頻寬", U"网速", U"码率", U"bitrate", U"bit rate", U"bandwidth", U"throughput"};
    auto left = start, right = end;
    while (left && start - left < 40 && !language_boundary(text, left - 1, true)) --left;
    while (right < text.size() && right - end < 40 && !language_boundary(text, right, true)) ++right;
    const auto includes = [&](const auto& cues) {
        for (auto pos = left; pos < right; ++pos)
            for (const auto cue : cues)
                if (pos + cue.size() <= right && ends_with_word(text, pos + cue.size(), cue) &&
                    (!letter(cue.back()) || pos + cue.size() == text.size() || !letter(text[pos + cue.size()]))) return true;
        return false;
    };
    return includes(finance) && !includes(network);
}

bool plain_boundary(std::u32string_view text, size_t at) {
    return at == text.size() ||
           (!letter(text[at]) && !digit(text[at]) && text[at] != U'_' &&
            !((text[at] == U'.' || text[at] == U'/' || text[at] == U'-' || text[at] == U'·') &&
              at + 1 < text.size() && (digit(text[at + 1]) || letter(text[at + 1]))));
}

bool english_letter_grade(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (!at || (letter(text[at - 1]) || digit(text[at - 1])) || at + 2 >= text.size() ||
        text[at + 1] != U'-' || !digit(text[at + 2])) return false;
    auto end = at + 3;
    if (end < text.size() && digit(text[end])) ++end;
    if (!plain_boundary(text, end)) return false;
    const auto suffix = skip_space(text, end);
    if (suffix < text.size() && std::u32string_view(U"+-−=*/^<>×÷").find(text[suffix]) != text.npos)
        return false;
    const auto label = field_label_end(text, at);
    const bool adjective = text[at] == U'A' && text[at + 2] == U'1' && end == at + 3 &&
        suffix > end && suffix + 1 < text.size() && letter(text[suffix]) && letter(text[suffix + 1]) &&
        ends_with_word(text, label, U"an");
    if (!adjective && !ends_with_word(text, label, U"grade") && !ends_with_word(text, label, U"tier") &&
        !ends_with_word(text, label, U"class") && !ends_with_word(text, label, U"group")) return false;
    emit(out, true, utf8(text[at]));
    const auto digits = ascii(text.substr(at + 2, end - at - 2));
    emit(out, true, digits.front() == '0' ? digit_words(digits, true) : cardinal(digits, true));
    at = end;
    return true;
}

bool scripture_reference(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) || text[at - 1] == U'_')) return false;
    auto name = at;
    unsigned volume = 0;
    if (digit(text[name])) {
        if (text[name] < U'1' || text[name] > U'3' || name + 1 == text.size() || !blank(text[name + 1])) return false;
        volume = text[name] - U'0';
        name = skip_space(text, name + 1);
    }
    if (name == text.size() || !upper_letter(text[name])) return false;
    auto name_end = name;
    while (name_end < text.size() && name_end - name < 16 && letter(text[name_end])) ++name_end;
    if (name_end - name < 3 || name_end == text.size() || !blank(text[name_end])) return false;
    auto chapter_start = skip_space(text, name_end);
    if (chapter_start < text.size() && letter(text[chapter_start])) {
        for (const std::u32string_view full : {U"Song of Songs", U"Song of Solomon", U"Acts of the Apostles"}) {
            if (matches(text, name, full) && name + full.size() < text.size() && blank(text[name + full.size()])) {
                name_end = name + full.size();
                chapter_start = skip_space(text, name_end);
                break;
            }
        }
    }
    const auto field = [&](size_t& pos) {
        if (pos == text.size() || text[pos] == U'0') return 0u;
        const auto start = pos;
        unsigned value = 0;
        while (pos < text.size() && digit(text[pos]) && pos - start < 3) value = value * 10 + text[pos++] - U'0';
        return value;
    };
    auto end = chapter_start;
    const auto chapter = field(end);
    const auto colon = skip_space(text, end);
    if (!chapter || chapter > 150 || colon == text.size() || text[colon] != U':') return false;
    end = skip_space(text, colon + 1);
    const auto first = field(end);
    if (!first || first > 176) return false;
    constexpr std::u32string_view books[]{
        U"Genesis", U"Exodus", U"Leviticus", U"Numbers", U"Deuteronomy", U"Joshua", U"Judges", U"Ruth",
        U"Ezra", U"Nehemiah", U"Tobit", U"Judith", U"Esther", U"Job", U"Psalm", U"Psalms", U"Proverbs",
        U"Ecclesiastes", U"Song of Songs", U"Song of Solomon", U"Wisdom", U"Sirach", U"Isaiah", U"Jeremiah",
        U"Lamentations", U"Baruch", U"Ezekiel", U"Daniel", U"Hosea", U"Joel", U"Amos", U"Obadiah", U"Jonah",
        U"Micah", U"Nahum", U"Habakkuk", U"Zephaniah", U"Haggai", U"Zechariah", U"Malachi", U"Matthew",
        U"Mark", U"Luke", U"John", U"Acts", U"Acts of the Apostles", U"Romans", U"Galatians", U"Ephesians",
        U"Philippians", U"Colossians", U"Titus", U"Philemon", U"Hebrews", U"James", U"Jude", U"Revelation",
    };
    constexpr std::u32string_view numbered[]{
        U"Samuel", U"Kings", U"Chronicles", U"Maccabees", U"Corinthians", U"Thessalonians",
        U"Timothy", U"Peter", U"John",
    };
    const auto title = text.substr(name, name_end - name);
    if ((!volume && std::find(std::begin(books), std::end(books), title) == std::end(books)) ||
        (volume && std::find(std::begin(numbered), std::end(numbered), title) == std::end(numbered)) ||
        (volume == 3 && title != U"John")) return false;
    constexpr std::u32string_view labels[]{U"model", U"model number", U"device", U"serial", U"serial number",
        U"code", U"ratio", U"time for", U"timer", U"score", U"scheduled for", U"rack", U"unit", U"port", U"channel"};
    if (has_left_label(text, at, labels)) return false;
    const auto connector = skip_space(text, end);
    unsigned last = 0, last_chapter = chapter;
    if (connector < text.size() && (text[connector] == U'-' || text[connector] == U'—')) {
        end = skip_space(text, connector + 1);
        last = field(end);
        const auto next_colon = skip_space(text, end);
        if (next_colon < text.size() && text[next_colon] == U':' && last > chapter && last <= 150) {
            last_chapter = last;
            end = skip_space(text, next_colon + 1);
            last = field(end);
        }
        if (!last || last > 176 || (last_chapter == chapter && last < first)) return false;
    }
    const auto tail = skip_space(text, end);
    if (!plain_boundary(text, end) || (tail < text.size() &&
        std::u32string_view(U":/+=−×÷<>").find(text[tail]) != std::u32string_view::npos)) return false;
    for (const std::u32string_view clock : {U"am", U"pm", U"a.m.", U"p.m.", U"utc", U"gmt"}) {
        const auto past = tail + clock.size();
        if (matches(text, tail, clock) && (past == text.size() || !letter(text[past]))) return false;
    }
    auto reading = volume ? en_cardinal(volume) + " " : std::string{};
    reading += ascii(title) + " chapter " + en_cardinal(chapter) +
        (last && last_chapter == chapter ? " verses " : " verse ") + en_cardinal(first);
    if (last) {
        if (last_chapter == chapter) reading += " to " + en_cardinal(last);
        else reading += " to chapter " + en_cardinal(last_chapter) + " verse " + en_cardinal(last);
    }
    emit(out, true, std::move(reading));
    at = end;
    return true;
}

bool printed_number_range(std::u32string_view text, size_t& at, size_t separator, TextLocale locale,
                          std::vector<TextUnit>& out) {
    if (separator <= at || separator - at > 32 || (at && (letter(text[at - 1]) || digit(text[at - 1]) ||
        text[at - 1] == U'_' || text[at - 1] == U'/' || text[at - 1] == U'.'))) return false;
    const auto operand = [&](size_t& end) {
        auto whole = scan_whole(text, end);
        std::string decimal;
        if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) {
            ++end;
            decimal = scan_digits(text, end);
        }
        if (whole.empty() && !decimal.empty()) whole = "0";
        if (whole.size() > 15 || (whole.size() > 1 && whole.front() == '0')) whole.clear();
        return AmountNumber{std::move(whole), std::move(decimal), end};
    };
    auto end = at;
    const auto first_sign = amount_sign(text, end);
    const auto first = operand(end);
    if (first.whole.empty() || skip_space(text, end) != separator) return false;
    end = skip_space(text, separator + 1);
    const auto last_sign = amount_sign(text, end);
    const auto last = operand(end);
    if (last.whole.empty()) return false;
    const auto suffix = skip_space(text, end);
    const auto* unit = measurement_unit(text, end, suffix, at);
    if (!unit && !plain_boundary(text, end)) return false;
    const auto rate = suffix < text.size() ? text[suffix] : U'\0';
    const bool percent = rate == U'%' || rate == U'‰';
    const auto past = unit ? suffix + unit->suffix.size() : percent ? suffix + 1 : end;
    const auto tail = skip_space(text, past);
    if (tail < text.size() && std::u32string_view(U"+-−=*/^<>×÷:").find(text[tail]) != std::u32string_view::npos)
        return false;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    if (before && std::u32string_view(U"+-−=*/^<>×÷").find(text[before - 1]) != std::u32string_view::npos)
        return false;
    constexpr std::u32string_view labels[]{U"serial", U"serial number", U"model", U"model number", U"part number",
        U"code", U"sku", U"version", U"score", U"差值", U"编号", U"型号", U"比分", U"验证码",
        U"subtract", U"subtraction", U"difference", U"compute", U"calculate"};
    if (has_left_label(text, at, labels)) return false;
    const auto use = number_use(text, at, first.end, false, NumberUse::quantity, 0.f, true);
    if (use == NumberUse::digits || use == NumberUse::phone) return false;
    const bool english = number_english(text, at, past, locale);
    const auto reading = [&](const AmountNumber& amount, char32_t sign) {
        auto value = scalar_reading(amount.whole, amount.decimal, english);
        if (percent && !english) value = (rate == U'%' ? "百分之" : "千分之") + value;
        if (sign) value = join(english, english ? (sign == U'+' ? "plus" : "minus") :
                               (sign == U'+' ? "正" : "负"), value);
        return value;
    };
    auto right = reading(last, last_sign);
    if (unit) right = with_unit(right, *unit, english, last.whole == "1" && last.decimal.empty());
    if (percent && english) right += rate == U'%' ? " percent" : " per mille";
    emit(out, english, reading(first, first_sign) + (english ? " to " : "到") + right);
    at = past;
    return true;
}

bool fractional_interval(std::u32string_view text, size_t& at, size_t separator, TextLocale locale,
                         std::vector<TextUnit>& out) {
    if (separator - at > 32 || (at && (letter(text[at - 1]) || digit(text[at - 1]) ||
        std::u32string_view(U"_./+-−=").find(text[at - 1]) != std::u32string_view::npos))) return false;
    struct Endpoint {
        FractionAmount value;
        char32_t sign = 0;
        bool glyph = false;
    };
    const auto endpoint = [&](size_t start) {
        auto pos = start;
        auto sign = amount_sign(text, pos);
        if (!sign && pos < text.size() && text[pos] == U'负') {
            sign = U'-';
            pos = skip_space(text, pos + 1);
        }
        if (auto glyph = read_vulgar_fraction(text, pos); glyph.denominator) return Endpoint{std::move(glyph), sign, true};
        if (auto slash = read_slash_fraction(text, pos, true); slash.denominator) return Endpoint{std::move(slash), sign};
        auto whole = scan_digits(text, pos);
        if (whole.empty() || whole.size() > 15 || (whole.size() > 1 && whole.front() == '0')) return Endpoint{};
        return Endpoint{{std::move(whole), 0, 1, pos}, sign};
    };
    const auto first = endpoint(at);
    if (!first.value.denominator) return false;
    const auto left_suffix = skip_space(text, first.value.end);
    const auto* left_unit = left_suffix == separator ? nullptr : measurement_unit(text, first.value.end, left_suffix, at);
    if ((left_unit ? skip_space(text, left_suffix + left_unit->suffix.size()) : left_suffix) != separator) return false;
    const auto second = endpoint(skip_space(text, separator + 1));
    if (!second.value.denominator || (first.value.denominator == 1 && second.value.denominator == 1)) return false;
    const auto end = second.value.end;
    const auto suffix = skip_space(text, end);
    const auto* unit = measurement_unit(text, end, suffix, at);
    if (!unit && !plain_boundary(text, end)) return false;
    const auto past = unit ? suffix + unit->suffix.size() : end;
    const auto tail = skip_space(text, past);
    if (tail < text.size() && std::u32string_view(U"+-−=*/^<>×÷:%‰").find(text[tail]) != std::u32string_view::npos)
        return false;
    constexpr std::u32string_view excluded[]{U"date", U"dates", U"date range", U"schedule", U"model number",
        U"serial number", U"identifier", U"code", U"ratio code", U"subtract", U"compute", U"calculate", U"日期", U"日期范围",
        U"编号", U"型号", U"代码", U"验证码", U"计算"};
    if (has_left_label(text, at, excluded)) return false;
    constexpr std::u32string_view proportion[]{U"fraction", U"fractions", U"ratio", U"ratios", U"proportion", U"roughly",
        U"approximately", U"占", U"比例", U"比例为", U"比率", U"比率为", U"分数"};
    const auto article = matches(text, suffix, U"of an ") ? 6 : matches(text, suffix, U"of a ") ? 5 : 0;
    const bool of_unit = article && spelled_english_unit(text, skip_space(text, suffix + article));
    if (!unit && !left_unit && !first.glyph && !second.glyph && !first.sign && !second.sign &&
        !(first.value.denominator > 1 && !first.value.whole.empty()) &&
        !(second.value.denominator > 1 && !second.value.whole.empty()) && !native_unit_suffix(text, suffix) &&
        !spelled_english_unit(text, suffix) && !of_unit && !matches(text, suffix, U"of the ") &&
        !has_left_label(text, at, proportion)) return false;
    const bool english = number_english(text, at, past, locale);
    const auto reading = [&](const Endpoint& part) {
        auto result = part.value.denominator == 1 ? cardinal(part.value.whole, english) : speak_fraction(part.value, english);
        if (part.sign) result = join(english, part.sign == U'+' ? (english ? "plus" : "正") :
                                     (english ? "minus" : "负"), result);
        return result;
    };
    auto left = reading(first), right = reading(second);
    if (left_unit) left = with_unit(left, *left_unit, english, first.value.denominator == 1 && first.value.whole == "1");
    if (unit) right = with_unit(right, *unit, english, second.value.denominator == 1 && second.value.whole == "1");
    emit(out, english, left + (english ? " to " : "到") + right);
    at = past;
    return true;
}

bool date_in_english_clause(std::u32string_view text, size_t start, size_t end, TextLocale locale) {
    if (locale == TextLocale::english) return true;
    if (locale == TextLocale::mandarin) return false;
    auto left = start, right = end;
    while (left && start - left < 24 && !language_boundary(text,left - 1,true)) --left;
    while (right < text.size() && right - end < 24 && !language_boundary(text,right,true)) ++right;
    for (auto p = left; p < right; ++p)
        if ((p < start || p >= end) && letter(text[p])) return number_english(text,start,end,locale);
    return false;
}

bool valid_date_parts(unsigned year, unsigned month, unsigned day) {
    constexpr unsigned days[]{31,28,31,30,31,30,31,31,30,31,30,31};
    if (month < 1 || month > 12 || day < 1) return false;
    const bool leap = year == 0 || (year % 4 == 0 && (year % 100 || year % 400 == 0));
    return day <= days[month - 1] + (month == 2 && leap);
}

// A tiny independent head for terse labels. Sharing training examples with
// the generic sign classifier can disturb arithmetic and named characters.
bool scoreboard_label(std::u32string_view name) {
#include "scoreboard_model.inc"
    const auto weight = [&](uint32_t hash) {
        const auto packed = kScoreWeights[(hash / 2) % std::size(kScoreWeights)];
        return ((packed >> (4 * (hash & 1))) & 15) - 7;
    };
    int sum = 2 * weight(lower(name.back()) * 16777619u);
    for (size_t i = 0; i < name.size(); ++i) {
        uint32_t hash = 2166136261u;
        for (size_t j = i; j < name.size() && j < i + 2; ++j) {
            hash = (hash ^ lower(name[j])) * 16777619u;
            sum += weight(hash ^ (hash >> 16));
        }
    }
    return sum >= kScoreThreshold;
}

bool normalize_sports_score(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) ||
        std::u32string_view(U".-+/_").find(text[at - 1]) != std::u32string_view::npos)) return false;
    const auto score_number = [&](size_t& end) {
        unsigned value = 0;
        for (unsigned length = 0; length < 3 && end < text.size() && digit(text[end]); ++length)
            value = value * 10 + (text[end++] - U'0');
        return value;
    };
    auto end = at;
    const auto first = score_number(end);
    const auto first_end = end;
    const auto separator = skip_space(text, end);
    if (locale != TextLocale::english && separator < text.size() && text[separator] == U'分') {
        const auto before = field_label_end(text, at);
        const bool points = separator + 1 == text.size() ||
            std::u32string_view(U"钟鐘贝貝之").find(text[separator + 1]) == std::u32string_view::npos;
        if (points && (ends_with_word(text, before, U"总分") || ends_with_word(text, before, U"總分") ||
            ends_with_word(text, before, U"得分"))) {
            emit(out, false, zh_cardinal(first));
            at = end;
            return true;
        }
    }
    if (separator == text.size() || std::u32string_view(U"-—:/").find(text[separator]) == std::u32string_view::npos)
        return false;
    const auto second_start = skip_space(text, separator + 1);
    end = second_start;
    const auto second = score_number(end);
    if (end == second_start || !plain_boundary(text, end)) return false;
    const auto tail = skip_space(text, end);
    if (tail < text.size() && std::u32string_view(U":+−=*/^<>×÷%").find(text[tail]) != std::u32string_view::npos)
        return false;
    const auto before = field_label_end(text, at);

    if (locale != TextLocale::english) {
        constexpr std::u32string_view score_labels[]{U"比分", U"赛果", U"賽果", U"胜负比分", U"勝負比分"};
        bool chinese = has_left_label(text, at, score_labels);
        // Scoreboard headlines lack a verb. Only consult the classifier
        // for short, complete lines. Reject padded numbers, dates with a
        // suffix and longer fractions such as "主队2/3的球员".
        if (!chinese && before >= 2 && before <= 10 && first <= 9 && second <= 9 &&
            (text[separator] == U'-' || text[separator] == U'/') &&
            separator == skip_space(text, at + 1) && end == second_start + 1 &&
            (tail == text.size() || (tail + 1 == text.size() && stop(text[tail]))) &&
            han(text[before - 1]) && std::all_of(text.begin(), text.begin() + before,
                [](char32_t c) { return han(c) || upper_letter(c); })) {
            chinese = scoreboard_label(text.substr(0, before));
        }
        if (!chinese && text[separator] != U'/') {
            for (const auto cue : {U"比赛以", U"比賽以", U"决赛以", U"決賽以", U"全场比分", U"半场比分"})
                if (ends_with_word(text, before, cue)) { chinese = true; break; }
            for (const auto cue : {U"取胜", U"取勝", U"赢得", U"贏得", U"领先", U"領先", U"落后", U"落後", U"获胜", U"獲勝", U"战胜", U"戰勝", U"击败", U"擊敗"})
                if (matches(text, tail, cue)) { chinese = true; break; }
            if (!chinese && before >= 3 && (text[before - 1] == U'局' || text[before - 1] == U'盘' ||
                text[before - 1] == U'盤' || text[before - 1] == U'节' || text[before - 1] == U'節')) {
                auto round = before - 1;
                while (round && digit(text[round - 1])) --round;
                chinese = round < before - 1 && round && text[round - 1] == U'第';
            }
        }
        if (chinese) {
            emit(out, false, zh_cardinal(first) + "比" + zh_cardinal(second));
            at = end;
            return true;
        }
    }
    if (locale == TextLocale::mandarin || text[separator] == U'/') return false;
    constexpr std::u32string_view score_labels[]{U"score", U"score was", U"basketball game was",
        U"badminton game was", U"baseball game was", U"game ended", U"game ended at", U"match ended", U"team won",
        U"team lost", U"team leads", U"team trailed", U"team drew", U"side won", U"we won", U"they won",
        U"won in the final", U"lost in the final"};
    // Consecutive set scores inherit the sports cue across commas.
    bool series = false;
    if (text[separator] == U'-' && before && text[before - 1] == U',' && first < 10 && second < 10) {
        auto pos = before - 1;
        const auto floor = pos > 72 ? pos - 72 : 0;
        while (pos > floor && (digit(text[pos - 1]) || blank(text[pos - 1]) ||
               text[pos - 1] == U',' || text[pos - 1] == U'-')) --pos;
        if (before - pos >= 4 && text.substr(pos, before - pos).find(U'-') != text.npos)
            series = ends_with_word(text, pos, U"final") || ends_with_word(text, pos, U"won") ||
                     ends_with_word(text, pos, U"lost") || ends_with_word(text, pos, U"score");
    }
    const bool result = first < 100 && second < 100 &&
        (ends_with_word(text, before, U"won") || ends_with_word(text, before, U"lost") ||
         ends_with_word(text, before, U"drew"));
    const bool unit = measurement_unit(text, end, tail) || spelled_english_unit(text, tail);
    if (!series && !result && !has_left_label(text, at, score_labels)) {
        // A result may precede its cue ("a 23 - 17 away win"). Leave
        // padded identifiers, dates, units and arithmetic on their usual paths.
        // In a match report "in extra time" is a preposition and "cup win"
        // is an event. Let the model see these ambiguous measurement labels.
        const bool ambiguous = matches(text, tail, U"cup ") || matches(text, tail, U"in ");
        if ((unit && !ambiguous) || text[separator] != U'-' ||
            (first_end > at + 1 && text[at] == U'0') ||
            (end > second_start + 1 && text[second_start] == U'0') ||
            (tail < text.size() && (text[tail] == U'-' || text[tail] == U'/')) ||
            (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1]))) return false;
        const bool headline = first < 10 && second < 10 && separator > first_end &&
            second_start > separator + 1 && (tail == text.size() || stop(text[tail]) || text[tail] == U'"');
        if (!match_score(text, before, tail, headline, first < 100 && second < 100)) return false;
    } else if (unit) return false;
    const bool cricket = ends_with_word(text, before, U"cricket score") || ends_with_word(text, before, U"cricket score was");
    emit(out, true, en_cardinal(first) + (cricket && second <= 10 ? " for " : " to ") + en_cardinal(second));
    at = end;
    return true;
}

// A dot in a musical catalogue marker is not a decimal point. Keep
// the composer/title context distinct from product and document IDs.
bool mandarin_music_number(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    const bool opus = matches(text, at, U"op.");
    if (!opus && !matches(text, at, U"no.")) return false;
    auto title = at;
    while (title && blank(text[title - 1])) --title;
    if (title < 2) return false;
    const auto noun = text.substr(title - 2, 2);
    if (noun.back() != U'曲' && noun.back() != U'奏' && noun != U"作品" && noun != U"曲目" &&
        noun != U"乐章" && noun != U"赋格" && noun != U"歌剧" && noun != U"大调" && noun != U"小调")
        return false;
    auto end = skip_space(text, at + 3);
    const auto value = scan_digits(text, end);
    const auto valid = [&](const std::string& field, bool paired = false) {
        if (field.empty() || field.size() > 3 || field.front() == '0') return false;
        if (paired || end == text.size()) return true;
        if (text[end] == U'.' && end + 1 < text.size() && digit(text[end + 1])) return false;
        return blank(text[end]) || stop(text[end]) || han(text[end]) ||
               text[end] == U',' || text[end] == U';' || text[end] == U'》';
    };
    const auto next = skip_space(text, end);
    const bool paired = opus && matches(text, next, U"no.");
    if (!valid(value, paired)) return false;
    if (!infer_mandarin_count(text.substr(0, at + 2), title, at)) return false;
    std::string reading = opus && noun != U"作品" ? "作品" : "";
    if (paired) {
        end = skip_space(text, next + 3);
        const auto index = scan_digits(text, end);
        if (!valid(index)) return false;
        reading += cardinal(value, false) + "第" + cardinal(index, false) + "号";
    } else {
        reading += "第" + cardinal(value, false) + "号";
    }
    emit(out, false, reading);
    at = end;
    return true;
}

// Product and precision names can look like arithmetic or SI measurements.
// Accept only complete, bounded forms, leaving other part numbers untouched.
bool spoken_hardware(std::u32string_view text, size_t& at, bool en, std::vector<TextUnit>& out) {
    if (at && (letter(text[at-1]) || digit(text[at-1]))) return false;
    const auto boundary = [&](size_t pos) {
        return pos == text.size() || (!letter(text[pos]) && !digit(text[pos]));
    };
    const auto component = [&](std::string name, std::string value) {
        if (name == "ESP") emit(out, true, name);
        else for (char c : name) emit(out, true, std::string(1, c));
        emit(out, en, cardinal(value, en));
    };
    if (matches(text, at, U"esp32")) {
        size_t pos = at + 5;
        auto suffix = skip_space(text, pos);
        if (suffix < text.size() && text[suffix] == U'-') suffix = skip_space(text, suffix + 1);
        if (suffix + 2 <= text.size() && digit(text[suffix + 1]) &&
            std::u32string_view(U"scph").find(lower(text[suffix])) != text.npos && boundary(suffix + 2)) {
            component("ESP", "32");
            component(std::string(1, static_cast<char>(lower(text[suffix]) - U'a' + 'A')), utf8(text[suffix+1]));
            at = suffix + 2;
            return true;
        }
        if (!boundary(pos)) return false;
        component("ESP", "32");
        at = pos;
        return true;
    }
    if (matches(text, at, U"w8a8") && boundary(at + 4)) {
        component("W", "8");
        component("A", "8");
        at += 4;
        return true;
    }
    if (!matches(text, at, U"fp") && !matches(text, at, U"int") && !matches(text, at, U"bf16")) return false;
    const bool integer = lower(text[at]) == U'i';
    size_t pos = at + (integer ? 3 : 2);
    if (pos == text.size() || !digit(text[pos])) return false;
    const auto bits = scan_digits(text, pos);
    if ((bits != "4" && bits != "8" && bits != "16" && bits != "32" && bits != "64") || !boundary(pos)) return false;
    component(integer ? "INT" : (lower(text[at]) == U'b' ? "BF" : "FP"), bits);
    at = pos;
    return true;
}

// Railway service IDs name each digit. Terminal locations and numbered
// lines use cardinals. Require a nearby transit label, not just a shape
// shared with device models, physical units, seats and room numbers.
bool normalize_local_number(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (digit(text[at - 1]) || letter(text[at - 1]) || text[at - 1] == U'.')) return false;
    const bool alpha = letter(text[at]);
    auto pos = alpha ? skip_space(text, at + 1) : at;
    if (pos == text.size() || !digit(text[pos])) return false;
    const auto digits = scan_digits(text, pos);
    if (digits.size() > 4 || (pos < text.size() && text[pos] == U'.')) return false;
    const auto after = skip_space(text, pos);
    const auto follows = [&](size_t start, std::initializer_list<std::u32string_view> labels) {
        for (auto label : labels) if (matches(text, start, label)) return true;
        return false;
    };
    if (alpha) {
        constexpr std::u32string_view services[]{U"车次", U"車次", U"列车", U"列車", U"高铁", U"高鐵",
            U"动车", U"動車", U"动车组", U"城际", U"乘坐", U"改乘", U"换乘"};
        const char code = static_cast<char>(lower(text[at]) - U'a' + 'A');
        const auto suffix = after < text.size() && text[after] == U'次' ? skip_space(text, after + 1) : after;
        if (std::string_view("GDCTKZYS").find(code) != std::string_view::npos &&
            (pos == text.size() || !letter(text[pos])) &&
            (has_left_label(text, at, services) ||
             follows(suffix,{U"列车", U"列車", U"动车", U"動車", U"火车", U"高铁", U"高鐵", U"车次"}))) {
            emit(out, true, std::string(1, code));
            emit(out, false, digit_words(digits, false));
            at = pos;
            return true;
        }
    }
    if (!alpha && digits.size() >= 3 && matches(text, after, U"次")) {
        const auto label = field_label_end(text, at);
        constexpr std::u32string_view routes[]{U"车次", U"車次", U"乘坐", U"改乘", U"换乘"};
        constexpr std::u32string_view totals[]{U"总车次", U"运行车次", U"发车次数", U"累计车次", U"发车次"};
        if (follows(skip_space(text, after + 1), {U"列车", U"列車", U"火车", U"火車"}) ||
            (label && has_left_label(text, at, routes) && !has_left_label(text, at, totals))) {
            emit(out, false, digit_words(digits, false));
            at = pos;
            return true;
        }
    }
    // Addresses mix cardinals (building, floor, unit) and digit strings
    // (room, extension). The next label determines which field this is.
    if (!alpha && digits.size() >= 3 && follows(after, {U"室", U"号房", U"號房", U"房间", U"房間"}) &&
        !follows(after,{U"室外",U"室内",U"室內"})) {
        emit(out, false, digit_words(digits, false));
        at = pos;
        return true;
    }
    if (digits.size() > 3 || digits.front() == '0') return false;
    const bool marked = after < text.size() && (text[after] == U'号' || text[after] == U'號');
    const auto suffix = marked ? skip_space(text, after + 1) : after;
    constexpr std::u32string_view places[]{U"检票口",U"檢票口",U"站台",U"月台",U"登机口",U"登機口",U"闸口",
        U"登机口改",U"登机口已改",U"检票口变更",U"检票口改",U"检票口已改"};
    const auto label = field_label_end(text, at);
    const bool ordinal = label && text[label-1] == U'第' &&
        follows(after,{U"盏",U"盞",U"组",U"組",U"台",U"排",U"个",U"個",U"扇",U"辆",U"节"});
    const bool location = (!alpha && (ordinal || follows(after,{U"楼",U"樓",U"层",U"層",U"单元",U"單元"}) ||
        (marked && follows(suffix,{U"楼",U"樓",U"会议室",U"按键",U"開關",U"开关",U"插座",U"设备",
            U"插口",U"风扇",U"摄像头",U"房间",U"灯",U"门",U"车位",U"窗口",U"柜台",U"机位",
            U"取件柜",U"柜",U"排队口",U"座位",U"桌",U"包厢",U"更衣室",U"试衣间",U"球场",U"电梯",U"机柜",
            U"货架",U"会议厅",U"门店",U"车道",U"收银台",U"通道",U"工位",U"病床",U"诊室"})))) ||
        follows(suffix,{U"检票口",U"檢票口",U"站台",U"月台",U"登机口",U"登機口",U"闸口",
        U"候车室",U"候机室",U"航站楼"}) || (marked && follows(suffix,{U"线",U"線",U"出口",U"入口",U"车厢",U"車廂"})) ||
        follows(after,{U"路公交",U"路巴士"}) ||
        ((marked || after == text.size() || stop(text[after]) || text[after] == U',' ||
          follows(after,{U"等",U"集合",U"排队",U"检票"})) && has_left_label(text,at,places));
    if (!location) return false;
    if (alpha) emit(out,true,std::string(1,static_cast<char>(lower(text[at])-U'a'+'A')));
    emit(out, false, zh_cardinal(number(digits)));
    at = pos;
    return true;
}

bool normalize_mandarin_date(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (locale == TextLocale::english ||
        (at && (letter(text[at-1]) || digit(text[at-1]) || text[at-1] == U'.' || text[at-1] == U'/' || text[at-1] == U'¥'
         || text[at-1] == U'$'))) return false;
    auto end=at;
    const auto first=scan_digits(text,end);
    if (first.empty() || first.size() > 4 || end == text.size()) return false;
    const auto unit = skip_space(text, end);
    if (matches(text, unit, U"世纪") || matches(text, unit, U"世紀") ||
        matches(text, unit, U"多年") || matches(text, unit, U"余年") || matches(text, unit, U"餘年")) {
        emit(out, false, zh_cardinal(number(first)));
        at = end;
        return true;
    }
    // A clock written with Chinese unit markers uses 一, never the
    // identifier pronunciation 幺, even next to a long string of digits.
    if (first.size() <= 2 && number(first) <= 23) {
        const auto hour = skip_space(text, end);
        if (hour < text.size() && (text[hour] == U'点' || text[hour] == U'點' || text[hour] == U'时' || text[hour] == U'時')) {
            auto pos = skip_space(text, hour + 1);
            const auto minutes = scan_digits(text, pos);
            pos = skip_space(text, pos);
            const auto spoken = zh_cardinal(number(first)) + utf8(text[hour]);
            if (!minutes.empty() && minutes.size() <= 2 && number(minutes) < 60 && pos < text.size() && text[pos] == U'分') {
                emit(out, false, spoken + (minutes.size() == 2 && minutes[0] == '0' && minutes[1] != '0' ? "零" : "") +
                     zh_cardinal(number(minutes)) + "分");
                at = pos + 1;
                return true;
            }
            if (minutes.empty() && (text[hour] == U'点' || text[hour] == U'點')) {
                emit(out, false, spoken);
                at = hour + 1;
                return true;
            }
        }
    }
    // Spaces between a field and its calendar marker are typographical.
    // Keep all other boundaries intact (in particular IDs, prices and math).
    const auto mark = skip_space(text, end);
    if (mark < text.size() && std::u32string_view(U"年月日号號财財学學").find(text[mark]) != text.npos)
        end = mark;
    if (std::u32string_view(U"年月日号號财財学學-/.·~—").find(text[end]) == std::u32string_view::npos &&
        !(first.size() == 4 && blank(text[end]))) return false;

    constexpr std::u32string_view date_cues[]{U"日期",U"年份",U"年月日",U"出生于",U"出生於",U"成立于",U"成立於",U"登记日期",
        U"登記日期", U"纪元", U"紀元", U"公元", U"公元前", U"生于", U"生於", U"签到日期", U"簽到日期",
        U"预约日期", U"預約日期", U"到期日", U"生效日", U"截至", U"截止到"};
    constexpr std::u32string_view identifier_cues[]{U"版本",U"版号",U"编号",U"代码",U"校验码",U"型号",U"密码",U"订单",U"单号",
                                                   U"地址",U"接口",U"IP",U"IP 地址",U"version",U"passcode",U"serial"};
    // An explicit year suffix takes precedence over an earlier order label.
    if (text[end] != U'年' && has_left_label(text,at,identifier_cues)) return false;
    const bool explicit_date=has_left_label(text,at,date_cues);
    const auto year_text=[&](std::string_view raw){return digit_words(raw,false)+"年";};
    const auto month_text=[](unsigned m){return zh_cardinal(m)+"月";};
    const auto append_date=[&](std::string spoken,size_t next) {
        // A clock immediately following a complete date is part of that
        // timestamp. A generic colon classifier might prefer a sports score.
        if (spoken.find("月") != spoken.npos && (spoken.find("日") != spoken.npos ||
                spoken.find("号") != spoken.npos || spoken.find("號") != spoken.npos)) {
            auto time = skip_space(text, next);
            if (time < text.size() && text[time] == U'T') ++time;
            auto pos = time;
            const auto hour = scan_digits(text, pos);
            if (time > next && !hour.empty() && hour.size() <= 2 && number(hour) < 24 &&
                pos < text.size() && text[pos] == U':') {
                ++pos;
                const auto minute = scan_digits(text, pos);
                const bool secs = pos < text.size() && text[pos] == U':';
                std::string second;
                if (secs) { ++pos; second = scan_digits(text, pos); }
                if (minute.size() == 2 && number(minute) < 60 &&
                    (!secs || (second.size() == 2 && number(second) < 60)) && plain_boundary(text, pos)) {
                    spoken += zh_cardinal(number(hour)) + "点";
                    if (!secs && !number(minute)) spoken += "整";
                    else {
                        if (number(minute) < 10 && number(minute)) spoken += "零";
                        spoken += zh_cardinal(number(minute)) + "分";
                        if (secs) spoken += zh_cardinal(number(second)) + "秒";
                    }
                    next = pos;
                }
            }
        }
        if (date_in_english_clause(text,at,next,locale)) return false;
        emit(out,false,std::move(spoken));
        at=next;
        return true;
    };

    const auto append_month = [&](unsigned year, unsigned month, size_t after, std::string prefix) {
        prefix += month_text(month);
        auto pos = skip_space(text, after);
        const auto date = scan_digits(text, pos);
        pos = skip_space(text, pos);
        if (pos < text.size() && (text[pos] == U'日' || text[pos] == U'号' || text[pos] == U'號') &&
            !date.empty() && date.size() <= 2 && valid_date_parts(year, month, number(date)))
            return append_date(prefix + zh_cardinal(number(date)) + utf8(text[pos]), pos + 1);
        return append_date(prefix, after);
    };

    // A year interval has two four-digit endpoints. In prose require a
    // calendar label or suffix so arithmetic, product IDs and prices survive.
    if (first.size() == 4 && number(first) >= 1000) {
        const bool marked = text[end] == U'年';
        const auto dash = skip_space(text, end + marked);
        if (dash < text.size() && (text[dash] == U'-' || text[dash] == U'—' || text[dash] == U'~' ||
                                  text[dash] == U'至' || text[dash] == U'到')) {
            auto next = skip_space(text, dash + 1);
            const auto last = scan_digits(text, next);
            if (last.size() == 4 && number(last) > number(first)) {
                const auto tail = skip_space(text, next);
                const bool academic = matches(text, tail, U"学年") || matches(text, tail, U"學年") ||
                    matches(text, tail, U"财年") || matches(text, tail, U"財年");
                const bool years = tail < text.size() && text[tail] == U'年';
                const bool complete = tail == text.size() || (tail + 1 == text.size() && stop(text[tail]));
                constexpr std::u32string_view periods[]{U"时间", U"年份", U"年代", U"有效期", U"周期", U"时间段", U"任期"};
                const bool compact = !at && dash == end && next == dash + 5 && number(last) - number(first) <= 125;
                constexpr std::u32string_view spans[]{U"需要", U"耗时", U"延续", U"寿命", U"历经", U"历时",
                    U"持续", U"耗费", U"经过", U"长达", U"距今", U"存活", U"可达", U"寿命约", U"需要约"};
                if (years && !explicit_date && has_left_label(text, at, spans))
                    return append_date(cardinal(first, false) + (marked ? "年" : "") +
                        (text[dash] == U'至' ? "至" : "到") + cardinal(last, false) + "年", tail + 1);
                if ((number(first) < 1400 || number(last) >= 2100) && !(years || academic || explicit_date))
                    return false;
                if (academic || years || (complete && (marked || compact || explicit_date || has_left_label(text, at, periods)))) {
                    const auto reading = year_text(first) + (text[dash] == U'至' ? "至" : "到") + (academic ? digit_words(last, false) : year_text(last));
                    return append_date(reading, years ? tail + 1 : next);
                }
            }
        }
    }

    if (text[end]==U'年') {
        // Two digits alone also denote a duration. Only switch to calendar
        // digits with a month, a dated event or an explicit calendar cue.
        if (first.size() != 4 && !explicit_date && first.size() != 2) return false;
        auto pos = skip_space(text, end + 1);
        const auto month = scan_digits(text, pos);
        pos = skip_space(text, pos);
        const auto m = !month.empty() && month.size() <= 2 ? number(month) : 0;
        const bool has_month = m && m <= 12 && pos < text.size() && text[pos] == U'月';
        if (first.size() == 2 && matches(text, end, U"年代")) return false;
        if (first.size() == 2 && !explicit_date) {
            // Classify complete two-digit year fields. Leave ranges and
            // narrative continuations to the existing calendar models.
            const auto next_field = skip_space(text, end + 1);
            if (next_field == text.size() || context_boundary(text[next_field])) {
                const auto label = field_label_end(text, at);
                // Only an immediate, complete answer may borrow a question.
                auto q = label;
                if (ends_with_word(text, q, U"回答")) q -= 2;
                else if (q && text[q - 1] == U'答') --q;
                while (q && (blank(text[q - 1]) || text[q - 1] == U'\n')) --q;
                if (q && text[q - 1] == U'?') {
                    auto start = q - 1;
                    while (start && q - start <= 48 && !context_boundary(text[start - 1])) --start;
                    const auto role = classify_year_question(text.substr(start, q - 1 - start));
                    if (role == YearLabel::calendar) return append_date(year_text(first), end + 1);
                    if (role == YearLabel::duration) return false;
                }
                if (ends_with_word(text, label, U"日期") || ends_with_word(text, label, U"年份"))
                    return append_date(year_text(first), end + 1);
                if (ends_with_word(text, label, U"时间") || ends_with_word(text, label, U"時間")) {
                    const auto role = classify_year_label(text.substr(0, label - 2));
                    if (role == YearLabel::calendar) return append_date(year_text(first), end + 1);
                    if (role == YearLabel::duration) return false;
                }
            }
            constexpr std::u32string_view durations[]{U"过去", U"未来", U"最近", U"过了", U"已有", U"历时",
                U"耗时", U"耗费", U"用了", U"用时", U"用", U"花", U"花了", U"花费", U"花费了", U"经过",
                U"历经", U"为期", U"长达", U"连续", U"工作了", U"再过", U"任期", U"租期", U"第",
                U"等了", U"住了", U"干了", U"经历了", U"期限", U"有效期", U"寿命", U"时长", U"年限", U"保修", U"质保"};
            const auto prior = field_label_end(text, at);
            const bool repeated = prior && (text[prior - 1] == U'每' || ends_with_word(text, prior, U"每隔"));
            const bool recent = prior && text[prior-1] == U'近' && !ends_with_word(text, prior, U"临近") &&
                !ends_with_word(text, prior, U"靠近") && !ends_with_word(text, prior, U"逼近") && !has_month;
            // Comparatives specify elapsed years ("比…早/晚…N年").
            // Limit the search to the same clause. Avoid a distant 比 or
            // an unrelated 大/小 turning a subsequent date into a duration.
            auto clause = prior;
            while (clause && prior - clause < 14 && han(text[clause-1])) --clause;
            const auto left = text.substr(clause, prior-clause);
            const auto than = left.rfind(U'比');
            const auto degree = left.find_last_of(U"早晚大小长短久迟快慢");
            const bool compared = than != left.npos && degree != left.npos && degree > than + 1 &&
                left.size() - degree <= 4 && !has_month &&
                (degree + 1 == left.size() || std::u32string_view(U"早晚迟").find(left[degree]) != left.npos);
            constexpr std::u32string_view lengths[]{U"整", U"整整", U"足足", U"已满", U"满", U"长达", U"将近",
                U"将满", U"足有", U"长达近", U"最长", U"最短", U"最长达", U"至少有", U"约有"};
            const bool cites = ends_with_word(text, prior, U"引用") || ends_with_word(text, prior, U"沿用") ||
                ends_with_word(text, prior, U"采用") || ends_with_word(text, prior, U"选用");
            const bool duration = repeated || recent || compared || (!cites && has_left_label(text, at, durations)) ||
                (!has_month && has_left_label(text, at, lengths));
            // Resolve a complete pair together. Mask the second endpoint
            // so a change in its digits cannot flip the first decision.
            const auto link = skip_space(text, end + 1);
            if (link < text.size() && (text[link] == U'到' || text[link] == U'至')) {
                auto next = skip_space(text, link + 1);
                const auto last = scan_digits(text, next);
                next = skip_space(text, next);
                if (last.size() == 2 && next < text.size() && text[next] == U'年') {
                    const auto following = skip_space(text, next + 1);
                    auto begin = at;
                    while (begin && blank(text[begin - 1])) --begin;
                    const bool calendar = !duration && !matches(text, following, U"不等") &&
                        short_year_interval(text, begin, end, link, following);
                    const auto read = [&](const std::string& raw) {
                        return calendar ? year_text(raw) : cardinal(raw, false) + "年";
                    };
                    return append_date(read(first) + utf8(text[link]) + read(last), next + 1);
                }
            }
            if (duration) return false;
            bool event = false;
            for (const auto cue : {U"出生", U"生人", U"毕业", U"畢業", U"入学", U"入學", U"建成", U"成立",
                                   U"开业", U"開業", U"上映", U"出版", U"春节", U"春節", U"元旦"})
                if (matches(text, end + 1, cue)) event = true;
            if (!has_month) {
                // A bare "50年" remains a duration. Dates in narrative prose
                // need a locally informative context outside the year marker.
                auto begin = at;
                while (begin && blank(text[begin - 1])) --begin;
                const auto tail = skip_space(text, end + 1);
                // Temporal prepositions plus an onset or semester anchor
                // locate an event. Installments are lengths, not start dates.
                const bool since = prior && std::u32string_view(U"从自于在").find(text[prior-1]) != text.npos;
                if (since && (matches(text, tail, U"起") || matches(text, tail, U"就") ||
                    matches(text, tail, U"开始") || matches(text, tail, U"以来")))
                    return append_date(year_text(first), end+1);
                if (prior && text[prior-1] == U'分' && (matches(text, tail, U"还") || matches(text, tail, U"付") ||
                    matches(text, tail, U"缴") || matches(text, tail, U"偿"))) return false;
                if (matches(text, tail, U"交道") && ends_with_word(text, prior, U"打了")) return false;
                // Recurring events, holidays and dated editions. Avoid
                // overriding an explicit duration before the event.
                auto event_at = tail + matches(text, tail, U"的");
                if (!ends_with_word(text, prior, U"了") && !ends_with_word(text, prior, U"过")) {
                    for (const auto cue : {U"高考", U"中考", U"考研", U"春考", U"秋招", U"春招",
                                           U"上学期", U"下学期", U"暑假", U"寒假", U"上半年", U"下半年",
                                           U"除夕", U"春节", U"过年", U"元宵", U"端午", U"中秋", U"国庆",
                                           U"修订版", U"增订版", U"再版", U"初版", U"春耕", U"秋收"})
                        if (matches(text, event_at, cue)) return append_date(year_text(first), end+1);
                    for (const auto cue : {U"公布的", U"颁布的", U"发布的", U"出台的", U"印发的", U"修订的"})
                        if (matches(text, tail, cue)) return append_date(year_text(first), end+1);
                }
                // A demonstrative plus classifier refers to a dated event,
                // while a finished span followed by 了 is usually elapsed.
                if (tail + 1 < text.size() && (text[tail] == U'那' || text[tail] == U'这') &&
                    std::u32string_view(U"届批次期份场趟回笔张套部桩").find(text[tail+1]) != text.npos)
                    return append_date(year_text(first), end + 1);
                const bool until = prior && (text[prior-1] == U'到' || text[prior-1] == U'至');
                if (until && (matches(text, tail, U"才") || matches(text, tail, U"呢") ||
                    matches(text, tail, U"春季") || matches(text, tail, U"夏季") ||
                    matches(text, tail, U"秋季") || matches(text, tail, U"冬季")))
                    return append_date(year_text(first), end + 1);
                constexpr std::u32string_view rollovers[]{U"今年", U"现在", U"如今", U"已经", U"转眼",
                    U"迈进", U"步入", U"进入", U"跨入", U"跨进", U"来到", U"迎来", U"迎来了"};
                if (matches(text, tail, U"了") && prior && han(text[prior-1]) && !until &&
                    !has_left_label(text, at, rollovers)) return false;

                if ((ends_with_word(text, prior, U"记得") || ends_with_word(text, prior, U"还记得") ||
                     ends_with_word(text, prior, U"想起") || ends_with_word(text, prior, U"回忆起")) &&
                    (matches(text, tail, U"这儿") || matches(text, tail, U"那儿") || matches(text, tail, U"这里") ||
                     matches(text, tail, U"那里") || matches(text, tail, U"当时")))
                    return append_date(year_text(first), end+1);

                // A date on a printed item is distinct from its shelf life.
                if (matches(text, tail, U"的") &&
                    (ends_with_word(text, prior, U"贴着") || ends_with_word(text, prior, U"贴了") ||
                     ends_with_word(text, prior, U"印着") || ends_with_word(text, prior, U"盖着"))) {
                    for (const auto item : {U"标签", U"合格证", U"标识", U"印章", U"邮票", U"贴纸", U"年检标志",
                                            U"发票", U"海报", U"日历", U"挂历", U"照片", U"标志", U"封条"}) {
                        const auto label = text.substr(tail+1);
                        const auto offset = label.substr(0, 7).find(item);
                        if (offset <= 3 && std::all_of(label.begin(), label.begin()+offset, han))
                            return append_date(year_text(first), end+1);
                    }
                }
                // Reported date fields can contain a verb between the field
                // and the year. Keep lifespan and warranty labels separate.
                for (const auto verb : {U"写的", U"填的", U"记的", U"写着", U"记着", U"标着", U"标注", U"注明",
                                        U"填写", U"登记", U"记录", U"显示", U"标明"}) {
                    if (!ends_with_word(text, prior, verb)) continue;
                    const auto field = prior - std::u32string_view(verb).size();
                    if (ends_with_word(text, field, U"日期") || ends_with_word(text, field, U"年份") ||
                        (ends_with_word(text, field, U"时间") &&
                         (classify_year_label(text.substr(0, field-2)) == YearLabel::calendar ||
                          ends_with_word(text, field-2, U"完工") || ends_with_word(text, field-2, U"竣工") ||
                          ends_with_word(text, field-2, U"投产") || ends_with_word(text, field-2, U"签约"))))
                        return append_date(year_text(first), end+1);
                }
                if (matches(text, tail, U"相比") && prior &&
                    std::u32string_view(U"跟和与比").find(text[prior-1]) != text.npos)
                    return append_date(year_text(first), end+1);
                // 是 N 年 + verb + 的 is a dated event. Do not match
                // 是 N 年的… (possessive) or 是 N 年前/后的… (duration).
                if (begin && text[begin-1] == U'是' && tail < text.size() && han(text[tail]) &&
                    std::u32string_view(U"的前后内间来多期才以之").find(text[tail]) == text.npos) {
                    auto pos = tail;
                    while (pos < text.size() && pos - tail < 4 && han(text[pos]) && text[pos] != U'的') ++pos;
                    if (pos < text.size() && text[pos] == U'的' &&
                        (pos + 1 == text.size() || context_boundary(text[pos+1])))
                        return append_date(year_text(first), end+1);
                }
                bool adapted;
                const auto margin = short_year_margin(text, begin, end, adapted);
                // Learned interval and reporting cues also cover event verbs
                // after durations and non-Han quarter names after dates.
                if (event && !adapted) return append_date(year_text(first), end + 1);
                if (!adapted && (!begin || !han(text[begin - 1])) &&
                    (tail == text.size() || !han(text[tail]))) return false;
                for (const auto cue : {U"工龄", U"经验", U"历史", U"的历史", U"的时间", U"的经验", U"后", U"前",
                                       U"之久", U"期", U"内", U"时间", U"时长", U"保修", U"质保", U"寿命", U"年限",
                                       U"的保修", U"的工龄", U"的时长", U"的质保", U"的寿命", U"的工作经验"})
                    if (matches(text, tail, cue)) return false;
                if (margin < .75f) return false;
            }
        }
        if (!has_month) {
            // A duration still uses a cardinal, even when it spans millennia.
            if (first.size() == 4 && !explicit_date) {
                const auto tail = skip_space(text, end + 1);
                constexpr std::u32string_view elapsed[]{U"历时", U"持续了", U"已有", U"长达",
                    U"过去", U"过去的", U"近", U"用了", U"花了", U"住了", U"跨越了", U"经过了"};
                constexpr std::u32string_view periods[]{U"距今",U"距今约",U"相距",U"已有约",U"距今超过",U"距今已有",U"树龄有",U"树龄",U"已有超过",U"已超过",U"相隔",U"间隔",
                    U"延续了",U"传承了",U"流传了",U"过去了",U"经历了",U"存续了",U"有近",U"每隔",U"近",U"跨度为"};
                const auto label = field_label_end(text, at);
                const bool since = ends_with_word(text, label, U"已经") && number(first) < 1900;
                if (!matches(text, tail, U"代") && (since || has_left_label(text, at, elapsed) || has_left_label(text, at, periods) ||
                    matches(text, tail, U"历史") ||
                    matches(text, tail, U"的历史") || matches(text, tail, U"之久")))
                    return append_date(cardinal(first, false) + "年", end + 1);
            }
            return append_date(year_text(first), end + 1);
        }
        return append_month(number(first), m, pos + 1, year_text(first));
    }
    if (text[end] == U'月' && first.size() <= 2 && number(first) >= 1 && number(first) <= 12)
        return append_month(0, number(first), end + 1, "");
    if (first.size() == 4 && number(first) >= 1000 &&
        (matches(text, end, U"财年") || matches(text, end, U"財年") || matches(text, end, U"学年") ||
         matches(text, end, U"學年"))) return append_date(digit_words(first, false), end);
    if (number(first) >= 1 && number(first) <= 31 &&
        (text[end] == U'号' || text[end] == U'號' || text[end] == U'日')) {
        const auto before = field_label_end(text, at);
        if ((!before && end + 1 == text.size() && first.front() != '0') ||
            explicit_date || ends_with_word(text,before,U"次月") || ends_with_word(text,before,U"当月") ||
            (before && text[before-1] == U'月') ||
            (before && std::u32string_view(U"至到和及与、").find(text[before-1]) != text.npos &&
             text.substr(before > 12 ? before-12 : 0,std::min(before,size_t(12))).find_last_of(U"日号號") != text.npos) ||
            ends_with_word(text, before, U"今天") || ends_with_word(text, before, U"明天") ||
            ends_with_word(text, before, U"每月") || ends_with_word(text, before, U"本月") ||
            ends_with_word(text, before, U"上月") || ends_with_word(text, before, U"下月"))
            return append_date(zh_cardinal(number(first)) + utf8(text[end]), end + 1);
    }

    // Only accept spaced separators for a complete, valid date in a
    // calendar context. "2026 - 12 - 28" may also be a subtraction.
    if (first.size() == 4 && number(first) >= 1000 && mark < text.size() &&
        (text[mark] == U'-' || text[mark] == U'/' || text[mark] == U'.')) {
        constexpr std::u32string_view cues[]{U"今天", U"明天", U"昨天", U"日期", U"时间",
            U"出生日期", U"发货日", U"到期日", U"截止日期", U"日期为", U"日期為", U"时间为",U"结算日",U"开票日",U"下单日",U"入职日",U"签发日",U"生产日期",U"出生日期",
            U"请于",U"将于",U"改在",U"定在",U"定于",U"截至",U"截止",U"自",U"至",U"于",U"从",U"到",U"请在"};
        if (explicit_date || has_left_label(text, at, cues)) {
            auto p = skip_space(text, mark + 1);
            const auto month = scan_digits(text, p);
            p = skip_space(text, p);
            if (!month.empty() && month.size() <= 2 && p < text.size() && text[p] == text[mark]) {
                p = skip_space(text, p + 1);
                const auto day = scan_digits(text, p);
                if (!day.empty() && day.size() <= 2 && valid_date_parts(number(first), number(month), number(day))
                    && plain_boundary(text, p))
                    return append_date(year_text(first) + month_text(number(month)) + zh_cardinal(number(day)) + "日", p);
            }
        }
    }
    const auto separator=text[end];
    if (separator!=U'-' && separator!=U'/' && separator!=U'.' && separator!=U'·') return false;
    auto pos=end+1;
    const auto second=scan_digits(text,pos);
    if (second.empty() || second.size()>4) return false;
    const bool left_year=first.size()==4 && number(first)>=1000;
    // Mask the field and ask the reference classifier about the preceding
    // heading only. A following unit or another operand vetoes the override.
    const auto calendar_label = [&](size_t finish) {
        const auto next = skip_space(text, finish);
        if (!at || (next < text.size() && !stop(text[next]) && text[next] != U',' &&
            text[next] != U'，' && text[next] != U')')) return false;
        return infer_calendar_role(text, field_label_end(text, at), CalendarRole::date);
    };
    if (pos<text.size() && text[pos]==separator &&
        (separator != U'.' || (pos + 1 < text.size() && digit(text[pos + 1])))) {
        auto last=pos+1;
        const auto third=scan_digits(text,last);
        const bool timestamp = left_year && last + 5 < text.size() && text[last] == U'T' &&
            digit(text[last+1]) && digit(text[last+2]) && text[last+3] == U':' &&
            digit(text[last+4]) && digit(text[last+5]);
        if (third.empty() || third.size()>4 || !(timestamp || plain_boundary(text,last))) return false;
        const bool short_date = !at && last == text.size() && locale == TextLocale::mandarin &&
            first.size() == 2 && number(first) >= 10 && number(first) <= 99;
        if ((left_year || short_date || (first.size() == 2 && (explicit_date || calendar_label(last)))) && second.size()<=2 && third.size()<=2 &&
            valid_date_parts(left_year ? number(first) : 0,number(second),number(third)))
            return append_date(year_text(first)+month_text(number(second))+zh_cardinal(number(third))+"日",last);
        if (first.size()<=2 && second.size()<=2 && third.size()==4 && number(third)>=1000 &&
            valid_date_parts(number(third),number(first),number(second)))
            return append_date(year_text(third)+month_text(number(first))+zh_cardinal(number(second))+"日",last);
        return false;
    }
    if (!plain_boundary(text,pos)) return false;
    const bool bare=at==skip_space(text,0) && skip_space(text,pos)==text.size();
    const auto after = skip_space(text, pos);
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    if (before && text[before - 1] == U'(') {
        --before;
        while (before && blank(text[before - 1])) --before;
    }
    const bool holiday = (matches(text, after, U"是美国独立日") || matches(text, after, U"是美國獨立日") ||
        matches(text, after, U"是国际劳动节") || matches(text, after, U"是國際勞動節") ||
        ends_with_word(text, before, U"青年节") || ends_with_word(text, before, U"青年節") ||
        ends_with_word(text, before, U"黄金周") || ends_with_word(text, before, U"黃金週"));
    if (first == "3" && second == "15" && separator == U'.' &&
        (matches(text, after, U"消费者权益日") || matches(text, after, U"消費者權益日")))
        return append_date("三一五", pos);
    const bool dated = explicit_date || (!bare && !holiday && calendar_label(pos));
    if (!bare && !dated && !holiday) return false;
    // In Mandarin, padded month/day and month/year fields can stand alone.
    // Preserve unpadded fractions, decimals, IDs and quantities in prose.
    if (bare && locale == TextLocale::mandarin && first.size() == 2 && first.front() == '0' &&
        second.size() == 2 && second.front() == '0' && valid_date_parts(0, number(first), number(second)))
        return append_date(month_text(number(first)) + zh_cardinal(number(second)) + "日", pos);
    const bool calendar_field = bare && locale == TextLocale::mandarin &&
        ((first.size() == 4 && second.size() == 2 && second.front() == '0') ||
         (second.size() == 4 && first.size() == 2 && first.front() == '0'));
    if (left_year && second.size()<=2 && number(second)>=1 && number(second)<=12 &&
        (separator!=U'.' || dated || calendar_field))
        return append_date(year_text(first)+month_text(number(second)),pos);
    if (second.size()==4 && number(second)>=1000 && (dated || number(second)<3000) &&
        first.size()<=2 && number(first)>=1 && number(first)<=12 &&
        (separator!=U'.' || dated || calendar_field))
        return append_date(year_text(second)+month_text(number(first)),pos);
    if (first.size()<=2 && second.size()<=2 && (dated || holiday) &&
        valid_date_parts(0,number(first),number(second)))
        return append_date(month_text(number(first))+zh_cardinal(number(second))+"日",pos);
    return false;
}

bool normalize_era(std::u32string_view text,size_t& at,TextLocale locale,std::vector<TextUnit>& out) {
    if (at && (letter(text[at-1]) || digit(text[at-1]))) return false;
    auto end=at;
    const auto year=scan_digits(text,end);
    if (year.empty() || year.size()>4) return false;
    auto mark=skip_space(text,end);
    const bool native_year = mark < text.size() && text[mark] == U'年';
    unsigned month=0;
    if (native_year) {
        if (locale == TextLocale::english) return false;
        auto p=mark+1;
        const auto raw=scan_digits(text,p);
        if (!raw.empty() && raw.size()<=2 && number(raw)>0 && number(raw)<=12 &&
             p<text.size() && text[p]==U'月') {
            month=number(raw);
            mark=skip_space(text,p+1);
        } else mark=skip_space(text,mark+1);
    }
    struct Era { std::u32string_view tag; bool past; const char* letters; };
    constexpr Era eras[]{{U"b.c.e.", true, "B C E"}, {U"c.e.", false, "C E"},
                         {U"a.d.", false, "A D"}, {U"b.c.", true, "B C"},
                         {U"a.d", false, "AD"}, {U"b.c", true, "BC"},
                         {U"bce", true, "BCE"}, {U"ce", false, "CE"},
                         {U"ad", false, "AD"}, {U"bc", true, "BC"}};
    for (const auto& [tag,past,letters] : eras) {
        const auto next=mark+tag.size();
        if (!matches(text,mark,tag) || !plain_boundary(text,next)) continue;
        const bool dotted = tag.find(U'.') != tag.npos;
        const auto language = number_language(text, at, next, locale);
        const bool english = !native_year && mark > end && (language == TextLanguage::english ||
            (language == TextLanguage::unknown && dotted));
        if (english) {
            if (year.front() == '0' ||
                number_use(text, at, end, false, NumberUse::quantity, 0.f, true) != NumberUse::quantity) return false;
            auto before = at;
            while (before && blank(text[before - 1])) --before;
            for (const auto label : {U"model", U"part", U"device", U"code", U"version", U"series"})
                if (ends_with_word(text, before, label)) return false;
            if (tag == U"ce") {
                const auto following = skip_space(text, next);
                for (const auto suffix : {U"certif", U"compli", U"mark"})
                    if (matches(text, following, suffix)) return false;
            }
            emit(out, true, english_year(year) + " " + letters);
            at = next;
            if (tag.back() == U'.') {
                const auto following = skip_space(text, next);
                if (following == text.size() || upper_letter(text[following])) --at;
            }
            return true;
        }
        if (language == TextLanguage::english || (!dotted && (tag == U"ce" || tag == U"bce"))) return false;
        emit(out,false,std::string(past?"公元前":"公元")+digit_words(year,false)+"年"+
             (month ? zh_cardinal(month)+"月" : ""));
        at=next;
        return true;
    }
    return false;
}

bool normalize_prefixed_era(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (locale == TextLocale::mandarin || (at && (letter(text[at - 1]) || digit(text[at - 1])))) return false;
    struct Era { std::u32string_view mark; const char* reading; bool past; };
    constexpr Era eras[]{
        {U"a.d.", "AD", false}, {U"a. d.", "AD", false},
        {U"b.c.e.", "BCE", true}, {U"b. c. e.", "BCE", true},
        {U"b.c.", "BC", true}, {U"b. c.", "BC", true},
        {U"c.e.", "CE", false}, {U"c. e.", "CE", false},
    };
    for (const auto& [mark, reading, past] : eras) {
        if (!matches(text, at, mark)) continue;
        const auto year_start = skip_space(text, at + mark.size());
        auto end = year_start;
        const auto year = scan_digits(text, end);
        if (year_start == at + mark.size() || year.empty() || year.size() > 4 || year.front() == '0' ||
            (matches(text, end, U".") && end + 1 < text.size() && digit(text[end + 1])))
            continue;
        const auto suffix = skip_space(text, end);
        const bool dash_range = !past && suffix < text.size() && (text[suffix] == U'-' || text[suffix] == U'—');
        if (!dash_range && !plain_boundary(text, end)) continue;
        if (measurement_unit(text, end, suffix) || native_unit_suffix(text, suffix) ||
            spelled_english_unit(text, suffix)) return false;
        if (locale == TextLocale::automatic && language_before(text, at, true) == TextLanguage::mandarin) return false;
        auto before = at;
        while (before && blank(text[before - 1])) --before;
        for (const auto label : {U"model", U"device", U"code", U"part", U"version", U"series", U"route"})
            if (ends_with_word(text, before, label)) return false;
        emit(out, true, reading);
        auto range = year_start;
        if (!past && english_year_range(text, range, out, true)) {
            at = range;
            return true;
        }
        if (dash_range) {
            out.pop_back();
            return false;
        }
        emit(out, true, english_year(year));
        at = end;
        return true;
    }
    return false;
}

bool normalize_signed_fraction(std::u32string_view text,size_t& at,TextLocale locale,std::vector<TextUnit>& out) {
    const auto sign=text[at];
    if (locale==TextLocale::english || (sign!=U'-' && sign!=U'−' && sign!=U'负') ||
        (at && (digit(text[at-1]) || letter(text[at-1])))) return false;
    auto pos=skip_space(text,at+1);
    const auto front=scan_digits(text,pos);
    if (front.size()>12) return false;
    const auto connector=skip_space(text,pos);
    if (connector==text.size()) return false;
    auto end=connector;
    std::string normalized;
    if (front.empty() && matches(text,end,U"百分之")) {
        end=skip_space(text,end+3);
        const auto right=scan_digits(text,end);
        if (!right.empty() && right.size()<=12) normalized="百分之"+zh_cardinal(number(right));
    } else if (!front.empty() && matches(text,end,U"分之")) {
        end=skip_space(text,end+2);
        const auto right=scan_digits(text,end);
        if (!right.empty() && right.size()<=12) normalized=zh_cardinal(number(front))+"分之"+zh_cardinal(number(right));
    } else if (!front.empty() && text[end]==U'/') {
        end=skip_space(text,end+1);
        const auto right=scan_digits(text,end);
        if (!right.empty() && right.size()<=12 && number(right)) normalized=zh_cardinal(number(right))+"分之"+zh_cardinal(number(front));
    }
    if (normalized.empty() || !plain_boundary(text,end) || date_in_english_clause(text,at,end,locale)) return false;
    emit(out,false,"负"+normalized);
    at=end;
    return true;
}

bool normalize_rate_label(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    constexpr std::u32string_view labels[]{U"单位", U"單位", U"unit", U"units"};
    if (text.substr(at, 24).find(U'/') == std::u32string_view::npos || !has_left_label(text, at, labels)) return false;
    const auto* unit = measurement_unit(text, at, at);
    const auto native = unit ? std::u32string_view{} : mandarin_rate_unit(text, at);
    if (!unit && native.empty()) return false;
    const auto size = unit ? unit->suffix.size() : native.size();
    auto end = at + size;
    const bool english = number_english(text, at, end, locale);
    std::string value;
    if (unit) value = english ? unit->singular : unit->zh;
    else for (const auto ch : native) value += utf8(ch);
    if (!unit || unit->suffix.find(U'/') == std::u32string_view::npos) {
        if (!per_unit(text, end, value, english)) return false;
    }
    emit(out, english, std::move(value));
    at = end;
    return true;
}

bool numeric_serial_fields(std::u32string_view text, size_t& at, TextLocale locale,
                           std::vector<TextUnit>& out) {
    if (at || text.size() < 6 || text.size() > 40) return false;
    std::array<std::string, 3> fields;
    auto end = at;
    for (auto& field : fields) {
        if (end && (end == text.size() || text[end++] != U'/')) return false;
        field = scan_digits(text, end);
        if (field.empty() || field.size() > 16) return false;
    }
    if (end != text.size()) return false;
    // Calendar dates (including two-digit years) and compact arithmetic
    // stay in their original parsers.
    if (fields[1].size() <= 2 && (fields[2].size() < 3 || fields[2].size() == 4 || number(fields[1]) <= 12)) return false;
    const bool en = locale == TextLocale::english;
    for (size_t i = 0; i < fields.size(); ++i) {
        if (i) emit(out, en, en ? "slash" : "斜杠");
        const auto& f = fields[i];
        emit(out, en, f.size() > 4 || f.front() == '0' ? digit_words(f, en) : cardinal(f, en));
    }
    at = end;
    return true;
}

bool normalize_slash_identifier(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    constexpr std::u32string_view labels[]{U"编号", U"批次号", U"行号", U"型号", U"版本号", U"代码", U"校验码",
                                           U"验证码", U"口令", U"serial number", U"passcode", U"model number"};
    if (text.substr(at, 32).find(U'/') == std::u32string_view::npos || !has_left_label(text, at, labels)) return false;
    auto end = at;
    const auto lhs = scan_digits(text, end);
    const auto slash = skip_space(text, end);
    if (lhs.empty() || lhs.size() > 16 || slash == text.size() || text[slash] != U'/') return false;
    end = skip_space(text, slash + 1);
    const auto rhs = scan_digits(text, end);
    if (rhs.empty() || rhs.size() > 16 || !plain_boundary(text, end) ||
        (end < text.size() && text[end] == U'/')) return false;
    const bool english = number_english(text, at, end, locale);
    emit(out, english, digit_words(lhs, english) + (english ? " slash " : "斜杠") + digit_words(rhs, english));
    at = end;
    return true;
}

bool normalize_labelled_ratio(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (text.substr(at, 32).find_first_of(U"/:") == text.npos) return false;
    const auto use = number_use(text, at, at, true, NumberUse::quantity, 0, true);
    if (use != NumberUse::ratio && use != NumberUse::score) return false;

    const auto operand = [&](size_t& end) {
        const auto whole = scan_whole(text, end);
        if (whole.empty() || whole.size() > 12) return AmountNumber{{}, {}, end};
        std::string fraction;
        if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) {
            ++end;
            fraction = scan_digits(text, end);
        }
        return AmountNumber{whole, std::move(fraction), end};
    };
    auto end = at;
    const auto lhs = operand(end);
    const auto separator = skip_space(text, end);
    if (lhs.whole.empty() || separator == text.size() ||
        (text[separator] != U'/' && text[separator] != U':')) return false;
    end = skip_space(text, separator + 1);
    const auto rhs = operand(end);
    // Integer ratios, clocks and match scores are handled by colon_reading.
    if (text[separator] == U':' && (use != NumberUse::ratio ||
        (lhs.decimal.empty() && rhs.decimal.empty()) || (end < text.size() && text[end] == U':'))) return false;
    const auto following = skip_space(text, end);
    if (rhs.whole.empty() || !plain_boundary(text, end) ||
        (following < text.size() && std::u32string_view(U"=≈≠+−×÷").find(text[following]) != std::u32string_view::npos))
        return false;
    const bool english = number_english(text, at, end, locale);
    const auto spoken = [&](const AmountNumber& part) {
        return scalar_reading(std::to_string(number(part.whole)), part.decimal, english);
    };
    emit(out, english, spoken(lhs) + (english ? " to " : "比") + spoken(rhs));
    at = end;
    return true;
}

// A mixed amount belongs to one numeric field. Resolve its language outside
// the complete measurement so a Latin suffix cannot override Chinese prose.
bool measured_fraction(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    const char32_t sign = digit(text[at]) ? 0 : text[at];
    const auto start = sign ? skip_space(text, at + 1) : at;
    if (start >= text.size() || !digit(text[start]) || text[start] == U'0' ||
        (at && (digit(text[at - 1]) || letter(text[at - 1]) ||
                std::u32string_view(U"_./").find(text[at - 1]) != text.npos))) return false;
    const auto slash = text.substr(start, 24).find(U'/');
    if (slash == text.npos) return false;
    // Skip unmeasured scalar pairs before scanning the unit table.
    auto denominator = skip_space(text, start + slash + 1);
    if (denominator >= text.size() || !digit(text[denominator]) || text[denominator] == U'0') return false;
    auto limit = denominator;
    while (limit < text.size() && digit(text[limit]) && limit - denominator < 4) ++limit;
    if (limit - denominator > 3) return false;
    const auto following = skip_space(text, limit);
    if ((following == text.size() || stop(text[following])) &&
        text.substr(start, slash).find(U' ') == text.npos) return false;
    const auto part = read_slash_fraction(text, start, true);
    if (!part.denominator || !part.numerator || part.numerator >= part.denominator ||
        part.end <= start + slash || part.denominator > 999 || !digit(text[part.end - 1])) return false;
    const auto suffix = skip_space(text, part.end);
    const auto* unit = fraction_unit(text, at, part.end, suffix);
    const auto past = unit ? suffix + unit->suffix.size() : part.end;
    const auto tail = skip_space(text, past);
    const bool mixed = !part.whole.empty();
    if (!unit && (!mixed || (!native_unit_suffix(text, suffix) && !spelled_english_unit(text, suffix) &&
        tail != text.size() && !stop(text[tail])))) return false;
    if (tail < text.size() && std::u32string_view(U"/+-=−*×÷<>≈≠").find(text[tail]) != text.npos) return false;
    if (mixed && (part.whole.size() > 3 || text.substr(start, slash).find(U'\n') != text.npos)) return false;
    // Direct operator and metadata labels take precedence over the unit.
    // A second numeric token can still be visited after a separate field.
    constexpr std::u32string_view labels[]{U"date", U"code", U"serial", U"identifier", U"division",
        U"divide", U"quotient", U"remainder", U"日期", U"编号", U"序列号", U"求商", U"计算商",
        U"除法", U"整除", U"相除", U"余数"};
    if (at && has_left_label(text, at, labels)) return false;
    // A second ingredient or another fraction must not change the first unit.
    const auto scope = unit ? text.substr(0, past) : text;
    if (classify_fraction_slash(scope, start + slash) != SymbolIntent::fraction) return false;
    return emit_fraction(text, at, locale, out, part, sign, unit, past);
}

bool normalize_spaced_fraction(std::u32string_view text,size_t& at,TextLocale locale,std::vector<TextUnit>& out) {
    if (at && (digit(text[at-1]) || letter(text[at-1]))) return false;
    auto first_end=at;
    const auto first=scan_digits(text,first_end);
    const auto sep=skip_space(text,first_end);
    if (first.empty() || first.size()>8 || sep==text.size() || text[sep]!=U'/') return false;
    const auto second_start=skip_space(text,sep+1);
    auto next=second_start;
    constexpr std::u32string_view fraction_cues[]{U"有",U"约有",U"占",U"约占",U"不到",U"超过",U"比例为"};
    const auto second=scan_digits(text,next);
    const auto following=skip_space(text,next);
    // A space on either side of the slash should not turn a fraction
    // into two independent numbers. Keep dates, padding and chained
    // operators out of this path. Ratios, IDs and division take priority.
    if (locale != TextLocale::mandarin && !second.empty() && second.size() <= 8 &&
        (first_end != sep || second_start != sep + 1) && number_english(text, at, next, locale)) {
        if (first.front() == '0' || second.front() == '0' || number(second) < 2 ||
            !plain_boundary(text, next) || (following < text.size() &&
            std::u32string_view(U"/+-=−*×÷<>≈≠").find(text[following]) != text.npos)) return false;
        constexpr std::u32string_view labels[]{U"fraction", U"fractions", U"fraction of", U"fraction equals", U"read",
            U"proportion", U"share", U"probability", U"remaining", U"completed", U"using", U"add", U"use"};
        const bool standalone = !at && (following == text.size() ||
            (following + 1 == text.size() && stop(text[following])));
        const auto* unit = measurement_unit(text, next, following);
        if (!standalone && !unit && !matches(text, following, U"of ") && !has_left_label(text, at, labels))
            return false;
        auto reading = english_fraction_reading(number(first), number(second), {});
        if (unit) {
            reading = with_unit(reading, *unit, true, first == "1");
            next = following + unit->suffix.size();
        }
        emit(out, true, std::move(reading));
        at = next;
        return true;
    }
    if (locale == TextLocale::english) return false;
    if (first_end == sep && second_start == sep + 1 &&
        !has_left_label(text, at, fraction_cues)) {
        bool fractional = at && first.front() != '0' && !second.empty() && second.front() != '0' &&
            (following == text.size() || stop(text[following])) &&
            infer_calendar_role(text, field_label_end(text, at), CalendarRole::fraction);
        for (const auto cue : {U"的票数", U"的票數", U"的通过率", U"的通過率", U"的概率", U"的機率",
                               U"的精度", U"的比例", U"的人数", U"的人數", U"的误差", U"的誤差",
                               U"的球员", U"的球員", U"的队员", U"的隊員", U"的成员", U"的成員"}) {
            if (matches(text, following, cue)) { fractional = true; break; }
        }
        if (!fractional) return false;
    }
    if (following<text.size() && (text[following]==U'=' || text[following]==U'≈' || text[following]==U'≠'))
        return false;
    if (second.empty() || second.size()>8 || !number(second) ||
        !plain_boundary(text,next) || date_in_english_clause(text,at,next,locale)) return false;
    const auto denominator = second == "100" && matches(text, following, U"的精度") ? "百" : zh_cardinal(number(second));
    emit(out,false,denominator+"分之"+zh_cardinal(number(first)));
    at=next;
    return true;
}

// These short technology labels compete with the day and gram units.
bool normalize_technology(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    const auto pos = at + (text[at] == U'#');
    if (pos + 2 >= text.size() || !digit(text[pos]) || (at && (digit(text[at-1]) || letter(text[at-1])))) return false;
    // Network revisions use individual digits and letters. Keep quantities
    // such as 802.11g and 802.11GHz in the measurement path.
    if (pos == at && matches(text, pos, U"802.")) {
        auto end = pos + 4;
        const auto number = scan_digits(text, end);
        const size_t revision = end;
        while (end < text.size() && letter(text[end])) ++end;
        const auto suffix = text.substr(revision, end - revision);
        if (!number.empty() && number.size() <= 2 && suffix.size() <= 2 &&
            (end == text.size() || !digit(text[end])) && suffix != U"kg" && suffix != U"Hz") {
            constexpr std::u32string_view boundary = U"，,。;；!?！？\n";
            auto lo = pos, hi = end;
            while (lo && pos - lo < 20 && boundary.find(text[lo - 1]) == text.npos) --lo;
            while (hi < text.size() && hi - end < 20 && boundary.find(text[hi]) == text.npos) ++hi;
            const auto context = text.substr(lo, hi - lo);
            const bool network = context.find(U"IEEE") != text.npos || context.find(U"Wi-Fi") != text.npos ||
                context.find(U"无线") != text.npos || context.find(U"网络") != text.npos ||
                context.find(U"以太网") != text.npos || context.find(U"路由器") != text.npos;
            const bool revision_id = number == "11" && !suffix.empty() &&
                (context.find(U"速度") != text.npos || context.find(U"协议") != text.npos);
            if ((network || revision_id) && context.find(U"重") == text.npos) {
                emit(out, false, digit_words(ascii(text.substr(pos, 3)), false) + "点" + digit_words(number, false));
                for (auto c : suffix) emit(out, true, utf8(lower(c) - U'a' + U'A'));
                at = end;
                return true;
            }
        }
    }
    const auto suffix = text[pos+1];
    const auto next = skip_space(text, pos+2);
    if (suffix == U'D' && (text[pos] == U'2' || text[pos] == U'3')) {
        if (!matches(text, next, U"打印") && !matches(text, next, U"建模") &&
            !matches(text, next, U"模型") && !matches(text, next, U"动画") && !matches(text, next, U"游戏") &&
            !matches(text, next, U"渲染") && !matches(text, next, U"技术") && !matches(text, next, U"图形")) return false;
    } else if (suffix == U'G' && text[pos] >= U'2' && text[pos] <= U'6') {
        if (!matches(text, next, U"时代") && !matches(text, next, U"网络") && !matches(text, next, U"信号") &&
            !matches(text, next, U"技术") && !matches(text, next, U"基站") && !matches(text, next, U"通信") &&
            !matches(text, next, U"手机") && !matches(text, next, U"套餐")) return false;
    } else return false;
    if (pos != at) emit(out, false, "井号");
    emit(out, false, zh_cardinal(text[pos] - U'0'));
    emit(out, true, utf8(suffix));
    at = pos+2;
    return true;
}

bool normalize_chinese_identifiers(std::u32string_view text,size_t& at,TextLocale locale,std::vector<TextUnit>& out) {
    if (locale==TextLocale::english || (at && (letter(text[at-1]) || digit(text[at-1]) || text[at-1]==U'.'))) return false;
    auto end=at;
    const auto first=scan_digits(text,end);
    if (first.empty() || first.size()>11) return false;
    const auto next=skip_space(text,end);
    if (first.size() <= 3 && first.front() != '0' && next < text.size() &&
        (text[next] == U'岁' || text[next] == U'歲' ||
         (at && text[at - 1] == U'第' && (text[next] == U'届' || text[next] == U'屆')))) {
        emit(out, false, zh_cardinal(number(first)));
        at = end;
        return true;
    }
    constexpr std::u32string_view phones[]{U"打我手机",U"打我电话",U"手机",U"手機",U"拨打",U"撥打",U"拨号",U"打电话",U"有事打",U"报警",U"报火警"};
    constexpr std::u32string_view tail[]{U"尾号",U"卡号尾号",U"车牌尾号",U"编号尾号",U"尾號"};
    constexpr std::u32string_view service_numbers[]{U"请拨", U"拨打", U"请致电", U"致电", U"转接到",
        U"拨通", U"回拨", U"客服电话", U"服务电话", U"客服热线", U"服务热线", U"咨询热线", U"投诉电话"};
    if (first.size() >= 3 && first.size() <= 6 && has_left_label(text,at,service_numbers) &&
        plain_boundary(text,end) && !has_quantity_suffix(text,next) &&
        (next >= text.size() || (text[next] != U'-' && text[next] != U'次' &&
         !(text[next] == U'.' && next+1 < text.size() && digit(text[next+1]))))) {
        emit(out,false,digit_words(first,false,true));
        at=end;
        return true;
    }
    if ((first.size()==11 || first=="110" || first=="119" || first=="120" || first=="122" || first=="112") &&
        (has_left_label(text,at,phones) || matches(text,next,U"急救")) && plain_boundary(text,end)) {
        emit(out,false,digit_words(first,false,true));
        at=end;
        return true;
    }
    if (first.size()>=2 && first.size()<=6 && has_left_label(text,at,tail) &&
        plain_boundary(text,end) && !has_quantity_suffix(text,next)) {
        constexpr std::u32string_view phone_tails[]{U"手机尾号", U"手机号码尾号", U"电话尾号",
            U"手机号尾号", U"手機尾號", U"電話尾號"};
        const bool phone = has_left_label(text, at, phone_tails) ||
            (first.size() == 4 && (text.substr(0, at) == U"尾号" || text.substr(0, at) == U"尾號"));
        emit(out,false,digit_words(first,false,phone));
        at=end;
        return true;
    }
    if (first.size()==2 && next<text.size() && text[next]==U'后' && !has_left_label(text,at,phones) &&
        (at==0 || text[at-1]!=U'第') && (next+1==text.size() || text[next+1]==U'一' || text[next+1]==U'群') &&
        number(first)>=50) {
        emit(out,false,digit_words(first,false));
        at=end;
        return true;
    }
    if (first.size()>=2 && first.size()<=4 && first[0]=='0' && next<text.size() && text[next]==U'-') {
        auto final=skip_space(text,next+1);
        const auto line=scan_digits(text,final);
        const bool bare=at==skip_space(text,0) && skip_space(text,final)==text.size();
        constexpr std::u32string_view landline[]{U"来电号码",U"来电",U"电话",U"电话号码",U"联系电话",U"联系号码",
            U"客服热线",U"热线",U"座机",U"固话",U"传真",U"总机",U"回拨",U"拨通",U"接通",U"电话是"};
        if ((line.size()==7 || line.size()==8) && plain_boundary(text,final) &&
            (bare || has_left_label(text,at,phones) || has_left_label(text,at,landline))) {
            emit(out,false,digit_words(first+line,false));
            at=final;
            return true;
        }
    }
    if (first.size()>3 || end==text.size() || text[end]!=U'.' || number(first)>255) return false;
    constexpr std::u32string_view ip_cues[]{U"ip",U"ip地址",U"ipv4",U"地址",U"网关",U"網關",U"打开",U"访问",
        U"连接到",U"路由器",U"掩码",U"服务器",U"dns",U"主机",U"登录"};
    std::array<std::string,4> fields{first};
    auto last=end;
    for (size_t i=1;i<fields.size();++i) {
        if (last==text.size() || text[last++]!=U'.') return false;
        fields[i]=scan_digits(text,last);
        if (fields[i].empty() || fields[i].size()>3 || number(fields[i])>255) return false;
    }
    if (!plain_boundary(text,last) || !((at==skip_space(text,0) && skip_space(text,last)==text.size()) ||
        has_left_label(text,at,ip_cues))) return false;
    std::string spoken=digit_words(fields[0],false);
    for (size_t i=1;i<fields.size();++i) spoken+="点"+digit_words(fields[i],false);
    emit(out,false,std::move(spoken));
    at=last;
    return true;
}

bool normalize_trade_initialism(std::u32string_view text,size_t& at,std::vector<TextUnit>& out) {
    if (at+3>text.size() || (at && (letter(text[at-1]) || digit(text[at-1]))) || !plain_boundary(text,at+3)) return false;
    constexpr std::u32string_view names[]{U"B2B", U"B2C", U"C2B", U"C2C", U"O2O", U"D2C", U"G2B", U"B2G"};
    for (const auto name : names) {
        if (text.substr(at,3)!=name) continue;
        emit(out,true,utf8(name[0])+" to "+utf8(name[2]));
        at+=3;
        return true;
    }
    return false;
}

bool normalize_mandarin_meridiem(std::u32string_view text, size_t& at, TextLocale locale,
                                  std::vector<TextUnit>& out) {
    if (locale == TextLocale::english || (at && (letter(text[at - 1]) || digit(text[at - 1])))) return false;
    const auto clock = scan_meridiem_clock(text, at);
    if (!clock.shift.spoken) return false;
    if (locale == TextLocale::automatic) {
        auto left = at, right = clock.shift.end;
        while (left && at - left < 24 && !language_boundary(text, left - 1, true)) --left;
        while (right < text.size() && right - clock.shift.end < 24 && !language_boundary(text, right, true)) ++right;
        if (!std::any_of(text.begin() + left, text.begin() + right, han) ||
            number_english(text, at, clock.shift.end, locale)) return false;
    }
    const bool pm = clock.shift.spoken[0] == 'P';
    constexpr std::u32string_view morning[]{U"上午", U"早上", U"凌晨", U"清晨"};
    constexpr std::u32string_view afternoon[]{U"下午", U"晚上", U"傍晚"};
    const bool has_am = has_left_label(text, at, morning);
    const bool has_pm = has_left_label(text, at, afternoon);
    if ((has_am && pm) || (has_pm && !pm)) return false;
    const auto part = [](unsigned amount) {
        return std::string(amount && amount < 10 ? "零" : "") + zh_cardinal(amount);
    };
    std::string reading = has_am || has_pm ? "" : pm ? "下午" : "上午";
    reading += zh_cardinal(clock.hour) + "点";
    if (clock.minute || clock.has_seconds) reading += part(clock.minute) + "分";
    if (clock.has_seconds) reading += part(clock.second) + "秒";
    emit(out, false, std::move(reading));
    at = clock.shift.end;
    return true;
}

bool normalize_colloquial_count(std::u32string_view text,size_t& at,TextLocale locale,std::vector<TextUnit>& out) {
    if (locale==TextLocale::english || (at && (letter(text[at-1]) || digit(text[at-1])))) return false;
    auto end=at;
    const auto whole=scan_digits(text,end);
    if (whole.empty() || whole.size()>8) return false;
    std::string decimal;
    if (end+1<text.size() && text[end]==U'.' && digit(text[end+1])) {
        ++end;
        decimal=scan_digits(text,end);
    }
    if (end+1>=text.size() || text[end]!=U'w') return false;
    constexpr std::u32string_view counters=U"张件个人次份条笔家套单台";
    if (counters.find(text[end+1])==counters.npos) return false;
    emit(out,false,scalar_reading(whole,decimal,false)+"万");
    at=end+1;
    return true;
}

bool english_title(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && letter(text[at - 1])) return false;
    // Street names in prose often omit the house number.
    if (text.substr(at, 3) == U"St." || text.substr(at, 4) == U"Ave.") {
        const bool avenue = text[at] == U'A';
        const auto end = at + (avenue ? 4 : 3);
        auto name = at;
        while (name && blank(text[name - 1])) --name;
        while (name && (letter(text[name - 1]) || digit(text[name - 1]))) --name;
        auto preposition = name;
        while (preposition && blank(text[preposition - 1])) --preposition;
        if (name < at && (upper_letter(text[name]) || digit(text[name])) &&
            (ends_with_word(text, preposition, U"on") || ends_with_word(text, preposition, U"along") ||
             ends_with_word(text, preposition, U"near") || ends_with_word(text, preposition, U"down"))) {
            emit(out, true, avenue ? "Avenue" : "Street");
            const auto next = skip_space(text, end);
            at = next == text.size() || upper_letter(text[next]) ? end - 1 : end;
            return true;
        }
    }
    if (matches(text, at, U"mr. and mrs.") && at + 12 < text.size() && blank(text[at + 12])) {
        emit(out, true, "mister and misses");
        at += 12;
        return true;
    }
    // Only standalone mixed/lowercase forms are ambiguous here. Uppercase
    // initials, numeric suffixes and hyphenated identifiers keep their paths.
    const auto form = text.substr(at, 2);
    const bool street = form == U"st" || form == U"St";
    const bool suffix = form == U"jr" || form == U"Jr" || form == U"sr" || form == U"Sr";
    if ((street || suffix) && (!at || blank(text[at - 1]) || text[at - 1] == U'(' || text[at - 1] == U',')) {
        const auto dot = at + 2;
        const bool dotted = dot < text.size() && text[dot] == U'.';
        const auto end = dot + dotted;
        if (end == text.size() || blank(text[end]) || text[end] == U',' || text[end] == U')' || stop(text[end])) {
            const auto next = skip_space(text, end);
            auto prev = at;
            while (prev && blank(text[prev - 1])) --prev;
            if (prev && digit(text[prev - 1])) return false;
            const auto role = classify_title(text, at, end, suffix);
            if (role == TitleRole::literal) return false;
            const bool name = next < text.size() && upper_letter(text[next]);
            if (role == TitleRole::title && (suffix || name)) {
                // Jr. and Sr. are already pronounced in full by the lexicon.
                // A following comma supplies the break in a list of names.
                if (suffix && dotted && next < text.size() && text[next] == U',')
                    emit(out, true, ascii(form));
                else
                    emit(out, true, street ? "saint" : lower(form.front()) == U'j' ? "junior" : "senior");
                at = dotted && (next == text.size() || (suffix && name && !matches(text, next, U"High"))) ? dot : end;
                return true;
            }
            if (role == TitleRole::street && prev) {
                auto road = prev;
                while (road && letter(text[road - 1])) --road;
                // Keep dotted street forms for the lexicon. A following name
                // may belong to a person or place such as Evelyn St. John.
                if (road && road != prev && upper_letter(text[road]) && !name && !dotted) {
                    emit(out, true, "Street");
                    at = end;
                    return true;
                }
            }
        }
    }
    const auto saint_end = at + (text.substr(at, 3) == U"St." ? 3 : 2);
    if (matches(text, at, U"st") && saint_end < text.size() && blank(text[saint_end]) &&
        (!at || !digit(text[at - 1]))) {
        const auto name = skip_space(text, saint_end);
        if (name < text.size() && upper_letter(text[name])) {
            auto end = name + 1;
            while (end < text.size() && letter(text[end])) ++end;
            auto before = at;
            while (before && blank(text[before - 1])) --before;
            for (const auto street : {U"Main", U"High", U"Wall", U"Broad", U"First", U"Second"}) {
                if (ends_with_word(text, before, street)) return false;
            }
            const auto word = text.substr(name, end - name);
            const auto known_name = [&](std::u32string_view candidate) {
                return word.size() == candidate.size() && matches(word, 0, candidate);
            };
            static constexpr std::u32string_view names[]{
                U"Louis", U"Paul", U"John", U"Peter", U"Mary", U"George", U"Augustine",
                U"Andrew", U"Anne", U"Anthony", U"Brendan", U"Catherine", U"David", U"Francis",
                U"Helena", U"James", U"Joseph", U"Lawrence", U"Luke", U"Mark", U"Matthew",
                U"Michael", U"Nicholas", U"Patrick", U"Philip", U"Stephen", U"Teresa", U"Thomas",
                U"Valentine", U"Vincent",
            };
            bool saint = std::any_of(std::begin(names), std::end(names), known_name);
            for (const auto cue : {U"founded by", U"dedicated to", U"feast of", U"canonization of"}) {
                saint |= ends_with_word(text, before, cue);
            }
            // An abbreviated name after a location cue or a conjunction
            // starts a place name. A street suffix follows the street name.
            if (text[at] == U'S' && word.size() > 2 && !upper_letter(word[1])) {
                for (const auto cue : {U"and", U"near", U"in", U"at", U"from", U"to", U"toward",
                                       U"past", U"via", U"outside", U"between"})
                    if (ends_with_word(text, before, cue)) saint = true;
            }
            if (matches(text, end, U"'s")) {
                const auto tail = skip_space(text, end + 2);
                for (const std::u32string_view title : {U"Day", U"Eve", U"Cathedral", U"Church", U"Abbey", U"Basilica"}) {
                    if (tail > end + 2 && matches(text, tail, title) &&
                        (tail + title.size() == text.size() || !letter(text[tail + title.size()]))) saint = true;
                }
            }
            if (saint) {
                emit(out, true, "saint");
                at = saint_end;
                return true;
            }
        }
    }
    constexpr std::pair<std::u32string_view, const char*> titles[]{
        {U"Dr.", "doctor"}, {U"Mrs.", "misses"}, {U"Mr.", "mister"}, {U"Ms.", "miz"},
        {U"Prof.", "professor"}, {U"Rev.", "reverend"}, {U"Hon.", "honorable"}, {U"Maj.", "major"},
        {U"Mt.", "mount"},
    };
    for (const auto& [prefix, spoken] : titles) {
        if (lower(text[at]) != lower(prefix.front())) continue;
        const bool dotted = text.substr(at, prefix.size()) == prefix;
        const auto length = prefix.size() - !dotted;
        if (!dotted && at + 1 < text.size() && upper_letter(text[at + 1])) continue;
        if (!dotted && (!matches(text, at, prefix.substr(0, length)) ||
            (prefix != U"Mr." && prefix != U"Prof." && prefix != U"Dr."))) continue;
        const auto name = skip_space(text, at + length);
        const bool standalone = dotted && !at && name == text.size();
        if (!standalone && (name == text.size() || !upper_letter(text[name]) || name == at + length)) continue;
        emit(out, true, spoken);
        at += length;
        return true;
    }
    return false;
}

// Keep the language hint local to the locator, including comma-separated
// page numbers. A currency, decimal or unit starts a different field.
size_t page_locator(std::u32string_view text, size_t at) {
    if (at >= text.size() || text[at] != U'p') return text.npos;
    const auto dot = skip_space(text, at + (text.substr(at, 2) == U"pp" ? 2 : 1));
    if (dot >= text.size() || text[dot] != U'.') return text.npos;
    const auto first = skip_space(text, dot + 1);
    return first < text.size() && digit(text[first]) ? first : text.npos;
}

size_t page_list_end(std::u32string_view text, size_t first) {
    auto end = first;
    for (auto i = first; i < text.size() && digit(text[i]);) {
        while (i < text.size() && digit(text[i])) ++i;
        const auto sep = skip_space(text, i);
        if (sep == text.size() || text[sep] != U',') {
            if (sep == text.size() || text[sep] == U';' || text[sep] == U')' ||
                (text[sep] == U'.' && (sep + 1 == text.size() || !digit(text[sep + 1])))) return i;
            break;
        }
        end = i;
        i = skip_space(text, sep + 1);
    }
    return end;
}

bool english_abbreviation(std::u32string_view text, size_t& at, std::vector<TextUnit>& out, size_t& english_number, size_t& page_end) {
    if (at && letter(text[at - 1])) return false;
    // In bibliographies both "vol 4" and "vol. 4" introduce a
    // volume, while "vol %" is a unit. A tokenizer may separate the dot.
    if (matches(text, at, U"vol") && at + 3 < text.size() &&
        (blank(text[at + 3]) || text[at + 3] == U'.')) {
        auto next = skip_space(text, at + 3);
        if (next < text.size() && text[next] == U'.') next = skip_space(text, next + 1);
        if (next < text.size() && digit(text[next])) {
            emit(out, true, "volume");
            at = english_number = next;
            return true;
        }
    }
    // In a page locator the abbreviation dot belongs to "p", not
    // to the sentence. Tokenizers may put a space before it.
    if (const auto page = page_locator(text, at); page != text.npos) {
        emit(out, true, text[at + 1] == U'p' ? "P P" : "P");
        page_end = page_list_end(text, page);
        at = english_number = page;
        return true;
    }
    if (text.substr(at, 2) == U"pp" && at + 2 < text.size()) {
        const auto dot = skip_space(text, at + 2);
        if (dot < text.size() && text[dot] == U'.' && skip_space(text, dot + 1) == text.size()) {
            emit(out, true, "P P");
            at = dot;
            return true;
        }
    }
    if (matches(text, at, U"Rm.") && at + 3 < text.size() && blank(text[at + 3])) {
        auto next = skip_space(text, at + 3);
        auto end = next;
        const auto room = scan_digits(text, end);
        if (!room.empty() && room.size() <= 5 && plain_boundary(text, end)) {
            emit(out, true, "room " + digit_words(room, true));
            at = end;
            return true;
        }
    }
    if (matches(text, at, U"incl.") && at + 5 < text.size() && blank(text[at + 5])) {
        emit(out, true, "including");
        at += 5;
        return true;
    }
    if (matches(text, at, U"approx.") && at + 7 < text.size() && blank(text[at + 7])) {
        const auto next = skip_space(text, at + 7);
        if (next < text.size() && (letter(text[next]) || digit(text[next]))) {
            emit(out, true, "approximately");
            at += 7;
            return true;
        }
    }
    if (matches(text, at, U"no.")) {
        const auto end = at + 3;
        auto previous = at;
        while (previous && blank(text[previous - 1])) --previous;
        const auto next = skip_space(text, end);
        if (next < text.size() && digit(text[next]) &&
            (ends_with_word(text, previous, U"case") || ends_with_word(text, previous, U"docket") ||
             ends_with_word(text, previous, U"document") || ends_with_word(text, previous, U"filed under"))) {
            emit(out, true, "number");
            at = end;
            english_number = next;
            return true;
        }
        if (ends_with_word(text, previous, U"serial")) {
            auto code = next;
            while (code < text.size() && code - next < 4 && upper_letter(text[code])) ++code;
            if (code < text.size() && digit(text[code])) {
                emit(out, true, "number");
                at = end;
                return true;
            }
        }
    }
    enum class Placement { number, name, following_word };
    struct Abbreviation { std::u32string_view text; const char* reading; Placement placement; };
    constexpr Abbreviation abbreviations[]{
        {U"No.", "number", Placement::number}, {U"Nos.", "numbers", Placement::number},
        {U"Fig.", "figure", Placement::number}, {U"Figs.", "figures", Placement::number},
        {U"Vol.", "volume", Placement::number}, {U"Ch.", "chapter", Placement::number},
        {U"Jr.", "junior", Placement::name}, {U"Sr.", "senior", Placement::name},
        {U"Inc.", "incorporated", Placement::name}, {U"Ltd.", "limited", Placement::name},
        {U"vs.", "versus", Placement::following_word},
    };
    for (const auto& entry : abbreviations) {
        const bool dotted = text.substr(at, entry.text.size()) == entry.text;
        if (!dotted && ((entry.text != U"vs." && entry.text != U"Ltd.") ||
            !matches(text, at, entry.text.substr(0, entry.text.size() - 1)))) continue;
        const auto end = at + entry.text.size() - !dotted;
        if (!dotted && end < text.size() && !blank(text[end]) && !stop(text[end]) && text[end] != U',') continue;
        const auto next = skip_space(text, end);
        if (entry.placement == Placement::name) {
            auto word_end = at;
            while (word_end && blank(text[word_end - 1])) --word_end;
            auto word_start = word_end;
            while (word_start && letter(text[word_start - 1])) --word_start;
            if (word_start == word_end || !upper_letter(text[word_start])) continue;
            emit(out, true, entry.reading);
            at = end;
            // Retain the period when the abbreviation can also end a sentence.
            if (dotted && (next == text.size() || (next > end && upper_letter(text[next])))) --at;
            return true;
        }
        if (entry.text == U"vs." && at && blank(text[at - 1]) &&
            (next == text.size() || (next > end && digit(text[next])))) {
            emit(out, true, entry.reading);
            at = end - (dotted && next == text.size());
            return true;
        }
        if (next == end || next == text.size() ||
            !(entry.placement == Placement::number ? digit(text[next]) : letter(text[next]))) continue;
        emit(out, true, entry.reading);
        if (entry.placement == Placement::number) english_number = next;
        at = end;
        return true;
    }
    return false;
}

bool english_rank(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]))) return false;
    auto end = at + 1;
    while (end < text.size() && (text[end] == U' ' || text[end] == U'\t')) ++end;
    const bool spaced = end > at + 1;
    const auto rank = scan_digits(text, end);
    if (rank.empty() || rank.front() == '0' || (end < text.size() && !blank(text[end]) && !stop(text[end]))) return false;
    if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) return false;
    if (spaced) {
        const auto tail = skip_space(text, end);
        if (rank.size() > 3 || matches(text, tail, U"on the keypad") || matches(text, tail, U"on your keypad") ||
            matches(text, tail, U"on the keyboard") || matches(text, tail, U"on your keyboard"))
            return false;
        auto left = at;
        while (left && blank(text[left - 1])) --left;
        auto start = left;
        while (start && letter(text[start - 1])) --start;
        if (rank_cue(text.substr(start, left - start)) != SymbolIntent::code) return false;
        // A short linking word can hide a literal instruction ("password is # 2").
        if (ends_with_word(text, left, U"is") || ends_with_word(text, left, U"was") ||
            ends_with_word(text, left, U"the") || ends_with_word(text, left, U"a")) {
            while (start && blank(text[start - 1])) --start;
            auto before = start;
            while (before && letter(text[before - 1])) --before;
            if (rank_cue(text.substr(before, start - before)) == SymbolIntent::literal) return false;
        }
    }
    emit(out, true, "number " + cardinal(rank, true));
    at = end;
    return true;
}

bool numbered_title(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    auto line_start = at;
    while (line_start && blank(text[line_start - 1])) --line_start;
    if (line_start && text[line_start - 1] == U'[') {
        --line_start;
        while (line_start && blank(text[line_start - 1])) --line_start;
    }
    if (line_start && text[line_start - 1] != U'\n') return false;
    auto end = at;
    while (end < text.size() && digit(text[end]) && end - at <= 6) ++end;
    if (end - at > 6) return false;
    // The joined period and dash introduce the title, as in "24.--Russian Beet Soup".
    const auto separator_size = matches(text, end, U".]--") ? 4 :
        (matches(text, end, U".--") || matches(text, end, U".]—")) ? 3 : matches(text, end, U".—") ? 2 : 0;
    if (!separator_size) return false;
    const auto title = skip_space(text, end + separator_size);
    if (title == text.size() || (!letter(text[title]) && !han(text[title]))) return false;
    const bool english = locale == TextLocale::english || (locale == TextLocale::automatic && letter(text[title]));
    const auto label = ascii(text.substr(at, end - at));
    emit(out, english, cardinal(label, english));
    out.push_back({TextKind::punctuation, ".", true});
    at = title;
    return true;
}

bool title_article_after_number(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    if (before == at || !before || std::u32string_view(U"rket").find(lower(text[before - 1])) ==
        std::u32string_view::npos) return false;
    bool labelled = false;
    for (const auto label : {U"chapter", U"book", U"volume", U"part", U"act", U"scene"}) {
        if (ends_with_word(text, before, label)) {
            labelled = true;
            break;
        }
    }
    if (!labelled) return false;
    auto end = at;
    const auto number_text = scan_digits(text, end);
    if (number_text.empty() || number_text.size() > 3 || end == text.size() || !blank(text[end])) return false;
    const auto article = skip_space(text, end);
    if (!matches(text, article, U"a") || article + 1 >= text.size() || !blank(text[article + 1])) return false;
    const auto title = skip_space(text, article + 1);
    if (title == text.size() || !letter(text[title])) return false;
    emit(out, true, cardinal(number_text, true) + " a");
    at = article + 1;
    return true;
}

// The normal address path starts right after a parsed street. A standalone
// city and state has an additional shape check at the call site.
void english_address_locality(std::u32string_view text, size_t& field, std::vector<TextUnit>& out,
                              bool standalone = false) {
    auto comma_at = field;
    if (comma_at < text.size() && text[comma_at] == U'.') ++comma_at;
    const bool street_comma = comma_at < text.size() && text[comma_at] == U',';
    const bool joined_city = !street_comma && comma_at == field;
    if (!street_comma && !joined_city) return;
    constexpr std::pair<std::u32string_view, const char*> states[]{
        {U"AK", "Alaska"}, {U"AL", "Alabama"}, {U"AR", "Arkansas"}, {U"AZ", "Arizona"},
        {U"CA", "California"}, {U"CO", "Colorado"}, {U"CT", "Connecticut"}, {U"DC", "District of Columbia"},
        {U"DE", "Delaware"}, {U"FL", "Florida"}, {U"GA", "Georgia"}, {U"HI", "Hawaii"},
        {U"IA", "Iowa"}, {U"ID", "Idaho"}, {U"IL", "Illinois"}, {U"IN", "Indiana"},
        {U"KS", "Kansas"}, {U"KY", "Kentucky"}, {U"LA", "Louisiana"}, {U"MA", "Massachusetts"},
        {U"MD", "Maryland"}, {U"ME", "Maine"}, {U"MI", "Michigan"}, {U"MN", "Minnesota"},
        {U"MO", "Missouri"}, {U"MS", "Mississippi"}, {U"MT", "Montana"}, {U"NC", "North Carolina"},
        {U"ND", "North Dakota"}, {U"NE", "Nebraska"}, {U"NH", "New Hampshire"}, {U"NJ", "New Jersey"},
        {U"NM", "New Mexico"}, {U"NV", "Nevada"}, {U"NY", "New York"}, {U"OH", "Ohio"},
        {U"OK", "Oklahoma"}, {U"OR", "Oregon"}, {U"PA", "Pennsylvania"}, {U"RI", "Rhode Island"},
        {U"SC", "South Carolina"}, {U"SD", "South Dakota"}, {U"TN", "Tennessee"}, {U"TX", "Texas"},
        {U"UT", "Utah"}, {U"VA", "Virginia"}, {U"VT", "Vermont"}, {U"WA", "Washington"},
        {U"WI", "Wisconsin"}, {U"WV", "West Virginia"}, {U"WY", "Wyoming"},
    };
    const auto city_start = skip_space(text, comma_at + street_comma);
    if (!standalone && joined_city && city_start == field) return;
    auto pos = city_start;
    for (unsigned words = 0; words < 5 && pos < text.size() && upper_letter(text[pos]); ++words) {
        while (pos < text.size() && letter(text[pos])) ++pos;
        const auto city_end = pos;
        const bool comma = pos < text.size() && text[pos] == U',';
        const auto state_start = skip_space(text, pos + comma);
        if (state_start == pos || state_start + 2 > text.size()) return;
        pos = state_start;
        if (joined_city && !comma) continue;
        auto state_end = state_start + 2;
        char32_t code[]{text[state_start], text[state_start + 1]};
        const bool dotted = code[1] == U'.';
        if (dotted) {
            const auto last = skip_space(text, state_end);
            if (last + 1 >= text.size() || text[last + 1] != U'.') continue;
            code[1] = text[last];
            state_end = last + 2;
        }
        if (state_end < text.size() && (letter(text[state_end]) || digit(text[state_end]))) continue;
        const auto state = std::find_if(std::begin(states), std::end(states),
                                      [&](const auto& pair) { return pair.first == std::u32string_view(code, 2); });
        if (state == std::end(states)) continue;
        const bool zip_comma = state_end < text.size() && text[state_end] == U',';
        const auto zip_start = skip_space(text, state_end + zip_comma);
        auto zip_end = zip_start;
        const auto zip = scan_digits(text, zip_end);
        if (!zip.empty() && (zip.size() != 5 || (zip_end < text.size() && letter(text[zip_end])) ||
            (zip_end + 1 < text.size() && text[zip_end] == U'.' && digit(text[zip_end + 1])))) return;
        const bool next_sentence = dotted && !zip_comma && zip_start > state_end &&
            zip_start < text.size() && upper_letter(text[zip_start]);
        if (zip.empty() && (!comma || (!next_sentence && zip_start < text.size() && letter(text[zip_start])))) return;
        std::string extension;
        if (!zip.empty() && zip_end < text.size() && text[zip_end] == U'-') {
            auto extension_end = zip_end + 1;
            extension = scan_digits(text, extension_end);
            if (extension.size() != 4 || (extension_end < text.size() && letter(text[extension_end]))) return;
            zip_end = extension_end;
        }

        if (!standalone) out.push_back({TextKind::punctuation, ","});
        emit(out, true, ascii(text.substr(city_start, city_end - city_start)));
        if (comma) out.push_back({TextKind::punctuation, ","});
        emit(out, true, state->second);
        if (!zip.empty()) {
            if (zip_comma) out.push_back({TextKind::punctuation, ","});
            emit(out, true, digit_words(zip, true));
            if (!extension.empty()) emit(out, true, digit_words(extension, true));
        }
        field = zip.empty() ? state_end : zip_end;
        if (zip.empty() && dotted && !zip_comma) --field;
        return;
    }
}

bool english_address(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) || text[at - 1] == U'.')) return false;
    auto end = at;
    const auto house = scan_digits(text, end);
    if (house.empty() || house.size() > 5 || house.front() == '0' || end == text.size() ||
        (!blank(text[end]) && text[end] != U',')) return false;
    const bool comma = text[end] == U',';
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    if (comma && !ends_with_word(text, before, U"number")) return false;
    auto field = skip_space(text, end + (comma ? 1 : 0));
    const bool located_at = ends_with_word(text, before, U"at");
    const bool lettered_street = text.substr(field, 2) == U"A " &&
        (!before || text[before - 1] == U'\n' || ends_with_word(text, before, U"at") ||
         ends_with_word(text, before, U"in") || ends_with_word(text, before, U"to"));
    std::string street;
    constexpr std::pair<std::u32string_view, const char*> directions[]{
        {U"N", "North"}, {U"S", "South"}, {U"E", "East"}, {U"W", "West"},
        {U"NE", "Northeast"}, {U"NW", "Northwest"}, {U"SE", "Southeast"}, {U"SW", "Southwest"},
        {U"N.E", "Northeast"}, {U"N.W", "Northwest"}, {U"S.E", "Southeast"}, {U"S.W", "Southwest"},
        {U"North", "North"}, {U"South", "South"}, {U"East", "East"}, {U"West", "West"},
        {U"Northeast", "Northeast"}, {U"Northwest", "Northwest"},
        {U"Southeast", "Southeast"}, {U"Southwest", "Southwest"},
    };
    bool written_direction = false;
    if (field < text.size() && std::u32string_view(U"NSEW").find(text[field]) != text.npos) {
        for (const auto& [key, reading] : directions) {
            if (text.substr(field, key.size()) != key) continue;
            auto after = field + key.size();
            if (after < text.size() && text[after] == U'.') ++after;
            if (after < text.size() && blank(text[after])) {
                street = reading;
                written_direction = key.size() == street.size();
                field = skip_space(text, after);
                break;
            }
        }
    }
    auto append = [&](std::string_view word) { if (!street.empty()) street += ' '; street += word; };
    constexpr std::pair<std::u32string_view, const char*> suffixes[]{
        {U"st", "Street"}, {U"ave", "Avenue"}, {U"rd", "Road"}, {U"blvd", "Boulevard"}, {U"ct", "Court"},
        {U"ln", "Lane"}, {U"dr", "Drive"}, {U"pl", "Place"}, {U"expy", "Expressway"}, {U"hwy", "Highway"},
        {U"pkwy", "Parkway"}, {U"ter", "Terrace"}, {U"cir", "Circle"},
        {U"street", "Street"}, {U"avenue", "Avenue"}, {U"road", "Road"}, {U"drive", "Drive"},
        {U"court", "Court"}, {U"lane", "Lane"}, {U"boulevard", "Boulevard"}, {U"highway", "Highway"},
    };
    const bool expanded_direction = !street.empty();
    // In prose, an address can omit the street type after a numbered, directional street name.
    bool residential_location = false;
    if (expanded_direction && located_at) {
        auto prefix = before - 2;
        while (prefix && blank(text[prefix - 1])) --prefix;
        for (const auto cue : {U"live", U"lives", U"lived", U"resided", U"resides", U"room", U"roominghouse",
                               U"residence", U"house", U"apartment", U"home", U"address"})
            residential_location |= ends_with_word(text, prefix, cue);
    }
    bool found = false;
    bool prose_street = false;
    for (unsigned words = 0; words < 5 && field < text.size(); ++words) {
        auto word_end = field;
        if (digit(text[field])) {
            const auto ordinal = scan_digits(text, word_end);
            if (ordinal.size() > 3 || !ordinal_suffix(text, word_end)) return false;
            append(en_ordinal(number(ordinal)));
            field = skip_space(text, word_end + 2);
            continue;
        }
        while (word_end < text.size() && letter(text[word_end])) ++word_end;
        const auto word = text.substr(field, word_end - field);
        if (word.empty()) return false;
        const auto suffix = std::find_if(std::begin(suffixes), std::end(suffixes), [&](const auto& entry) {
            return entry.first.size() == word.size() && matches(word, 0, entry.first);
        });
        if (suffix != std::end(suffixes) && (words > 0 || written_direction)) {
            prose_street = !expanded_direction && !comma && !(lettered_street && words > 1) &&
                word.size() == std::string_view(suffix->second).size();
            if (prose_street && !located_at) return false;
            append(suffix->second);
            field = word_end;
            found = true;
            break;
        }
        if (!upper_letter(text[field])) return false;
        append(ascii(word));
        const auto next = skip_space(text, word_end);
        if (residential_location && words == 0 && word.size() >= 3 &&
            (next == text.size() || stop(text[next]) || text[next] == U',' ||
             matches(text, next, U"where ") || matches(text, next, U"in "))) {
            field = word_end;
            found = true;
            break;
        }
        field = next;
    }
    if (!found) return false;

    const auto value = number(house);
    auto building = en_cardinal(value);
    if (house.size() >= 3 && house.size() <= 4) {
        const auto remainder = value % 100;
        if (house.size() == 3 && ((remainder && remainder < 10) || prose_street))
            building = digit_words(house, true);
        else building = en_cardinal(value / 100) + (remainder < 10 && remainder ? " oh " : " ") +
                        (remainder ? en_cardinal(remainder) : "hundred");
    }
    if (comma) {
        emit(out, true, building);
        out.push_back({TextKind::punctuation, ",", true});
        emit(out, true, std::move(street));
    } else emit(out, true, building + " " + street);
    english_address_locality(text, field, out);
    at = field;
    return true;
}

bool normalize_document_code(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (!at || (digit(text[at - 1]) || text[at - 1] == U'.')) return false;
    const bool hash = text[at] == U'#';
    const auto start = hash ? skip_space(text, at + 1) : at;
    auto end = start;
    while (end < text.size() && digit(text[end]) && end - start < 5) ++end;
    if (end == text.size() || end == start) return false;
    const auto separator = text[end];
    if (separator != U'-' && separator != U':' && separator != U'/') return false;
    const auto first = text.substr(start, end - start);
    // A letter in a document reference is part of the identifier, even if it is also a unit symbol.
    if (locale != TextLocale::mandarin && separator == U'-' && end + 1 < text.size() &&
        upper_letter(text[end + 1]) && plain_boundary(text, end + 2)) {
        auto label_end = field_label_end(text, at);
        bool numbered = hash;
        for (const std::u32string_view marker : {U"no.", U"nos.", U"number", U"numbers", U"№"}) {
            if (!ends_with_word(text, label_end, marker)) continue;
            label_end = field_label_end(text, label_end - marker.size());
            numbered = true;
            break;
        }
        const bool exhibit = ends_with_word(text, label_end, U"exhibit");
        constexpr std::u32string_view labels[]{U"appendix", U"figure", U"fig.", U"table", U"section", U"schedule",
                                                U"tax form", U"docket", U"attachment"};
        const bool named_form = label_end >= 4 && text.substr(label_end - 4, 4) == U"Form" &&
            ends_with_word(text, label_end, U"form");
        const bool named_case = label_end >= 4 && text.substr(label_end - 4, 4) == U"Case" &&
            ends_with_word(text, label_end, U"case");
        const bool numbered_file = numbered &&
            (ends_with_word(text, label_end, U"case") || ends_with_word(text, label_end, U"document"));
        if (exhibit || named_form || named_case || numbered_file ||
            std::any_of(std::begin(labels), std::end(labels), [&](const auto label) {
            return ends_with_word(text, label_end, label);
        })) {
            const auto digits = ascii(first);
            if (exhibit && first.size() == 3 && first.front() != U'0' && first[1] != U'0')
                emit(out, true, en_cardinal(first.front() - U'0') + " " + cardinal(digits.substr(1), true));
            else
                emit(out, true, first.front() == U'0' ? digit_words(digits, true) : cardinal(digits, true));
            emit_identifier(out, text.substr(end + 1, 1), true);
            at = end + 2;
            return true;
        }
    }
    if (hash) return false;
    if (locale != TextLocale::english && text[at - 1] == U'第') {
        const bool year_first = year_shape(first);
        auto pos = end + 1;
        while (pos < text.size() && digit(text[pos]) && pos - at < 20) ++pos;
        if (pos == end + 1) return false;
        if (separator == U'-' && pos + 1 < text.size() && text[pos] == U'-' && digit(text[pos + 1])) {
            ++pos;
            while (pos < text.size() && digit(text[pos]) && pos - at < 20) ++pos;
        }
        const auto following = text.substr(pos);
        if (following.empty() || following.front() != U'号' ||
            (separator == U'-' && !year_first) || separator == U':' ||
            (separator == U'/' && !year_shape(text.substr(end + 1, pos - end - 1)))) return false;
        bool official = false;
        for (const auto label : {U"号文件", U"号令", U"号公告", U"号通知", U"号决定", U"号法律",
                                 U"号公报", U"号通告", U"号规定", U"号办法", U"号批复"}) {
            if (matches(text, pos, label)) { official = true; break; }
        }
        if (!official) return false;
        if (separator == U'/') {
            emit(out, false, cardinal(ascii(first), false) + "斜杠");
            emit_identifier(out, text.substr(end + 1, pos - end - 1), false);
        } else {
            for (auto i = at; i < pos; ++i)
                emit(out, false, text[i] == U'-' ? "杠" : zh_digits[text[i] - U'0']);
        }
        at = pos;
        return true;
    }
    if (locale == TextLocale::mandarin || separator == U'/') return false;
    const auto before = field_label_end(text, at);
    const bool public_law = ends_with_word(text, before, U"public law");
    const bool docket = ends_with_word(text, before, U"docket no.") || ends_with_word(text, before, U"docket number");
    const bool lawsuit = ends_with_word(text, before, U"case no.") || ends_with_word(text, before, U"case number") ||
        ends_with_word(text, before, U"filed under no.");
    const bool filing = ends_with_word(text, before, U"document no.") || ends_with_word(text, before, U"document number");
    if (!public_law && !docket && !lawsuit && !filing) return false;
    if (separator == U':' && !docket && !lawsuit) return false;
    std::array<std::u32string_view, 5> fields{};
    std::array<char32_t, 4> separators{};
    fields[0] = first;
    size_t count = 1;
    bool dash = false;
    for (; count < fields.size() && end < text.size(); ++count) {
        const auto sep = text[end];
        if (sep != U'-' && !(sep == U':' && count == 1)) break;
        dash |= sep == U'-';
        separators[count - 1] = sep;
        const auto start = ++end;
        while (end < text.size() && (digit(text[end]) || letter(text[end])) && end - start < 12) ++end;
        const auto part = text.substr(start, end - start);
        if (part.empty() ||
            (!std::all_of(part.begin(), part.end(), digit) &&
             (part.size() > 4 || !std::all_of(part.begin(), part.end(), letter)))) return false;
        fields[count] = part;
    }
    if (!dash || !std::all_of(fields[count - 1].begin(), fields[count - 1].end(), digit) ||
        (end < text.size() && (letter(text[end]) || digit(text[end]) || text[end] == U'-' ||
         text[end] == U'/' || text[end] == U'_' ||
         (text[end] == U'.' && end + 1 < text.size() && digit(text[end + 1]))))) return false;
    const auto head = ascii(first);
    if ((docket || lawsuit) && year_shape(first)) emit(out, true, english_year(head));
    else if (public_law && first.size() == 3 && first[0] != U'0' && first[1] == U'0')
        emit(out, true, std::string(en_small[first[0] - U'0']) + " oh " + en_small[first[2] - U'0']);
    else if (first.front() == U'0') emit(out, true, digit_words(head, true));
    else emit(out, true, cardinal(head, true));
    for (size_t i = 1; i < count; ++i) {
        const bool division = separators[i - 1] == U':';
        emit(out, true, division ? "colon" : "dash");
        if (division && fields[i].size() == 2 && digit(fields[i].front()) && fields[i].front() != U'0')
            emit(out, true, cardinal(ascii(fields[i]), true));
        else emit_identifier(out, fields[i], true);
    }
    at = end;
    return true;
}

bool english_legal_section(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) || text[at - 1] == U'.')) return false;
    auto end = at;
    while (end < text.size() && digit(text[end]) && end - at < 3) ++end;
    const auto abbreviation = skip_space(text, end);
    if (abbreviation == end || abbreviation == text.size() ||
        (text[abbreviation] != U'C' && text[abbreviation] != U'U')) return false;
    const bool cfr = matches(text, abbreviation, U"CFR") || matches(text, abbreviation, U"C.F.R.");
    const bool usc = matches(text, abbreviation, U"USC") || matches(text, abbreviation, U"U.S.C.");
    if (!cfr && !usc) return false;
    const auto marker = skip_space(text, abbreviation + (text[abbreviation + 1] == U'.' ? 6 : 3));
    const bool part = cfr && matches(text, marker, U"Part ");
    if (!part && (marker == text.size() || text[marker] != U'§')) return false;
    const auto start = skip_space(text, marker + (part ? 5 : 1));
    auto section = start;
    while (section < text.size() && digit(text[section]) && section - start < 5) ++section;
    if (section == start) return false;
    auto fraction = section;
    auto stop_at = section;
    if (section + 1 < text.size() && text[section] == U'.' && digit(text[section + 1])) {
        fraction = section + 1;
        stop_at = fraction;
        while (stop_at < text.size() && digit(text[stop_at]) && stop_at - fraction < 6) ++stop_at;
    }
    if (stop_at < text.size() && (letter(text[stop_at]) || digit(text[stop_at]) || text[stop_at] == U'-' ||
        (stop_at + 1 < text.size() && text[stop_at] == U'.' && digit(text[stop_at + 1])))) return false;
    emit(out, true, cardinal(ascii(text.substr(at, end - at)), true));
    emit(out, true, cfr ? "C F R" : "U S C");
    emit(out, true, part ? "Part" : "section");
    const auto value = text.substr(start, section - start);
    if (value.front() == U'0') emit(out, true, digit_words(ascii(value), true));
    else emit(out, true, year_shape(value) ? english_year(ascii(value)) : cardinal(ascii(value), true));
    if (fraction != section) emit(out, true, "point " + digit_words(ascii(text.substr(fraction, stop_at - fraction)), true));
    at = stop_at;
    return true;
}

bool english_address_unit(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]))) return false;
    constexpr std::pair<std::u32string_view, const char*> labels[]{
        {U"apt", "Apartment"}, {U"bldg", "Building"}, {U"ste", "Suite"}, {U"building", "Building"},
    };
    for (const auto& [label, reading] : labels) {
        const auto word_end = at + label.size();
        if (!matches(text, at, label) || word_end >= text.size() ||
            (!blank(text[word_end]) && text[word_end] != U'.')) continue;
        auto start = skip_space(text, word_end + (text[word_end] == U'.'));
        if (start < text.size() && text[start] == U'#') start = skip_space(text, start + 1);
        auto end = start;
        while (end < text.size() && end - start < 5 && digit(text[end])) ++end;
        if (end == start) return false;
        const auto suffix = end;
        if (end < text.size() && letter(text[end])) ++end;
        if (end < text.size() && (letter(text[end]) || digit(text[end]) || text[end] == U'-' ||
            text[end] == U'/' || (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])))) return false;
        if (label == U"building") {
            if (suffix == end || !upper_letter(text[suffix]) || !upper_letter(text[at])) return false;
            const auto before = field_label_end(text, at);
            const auto after = skip_space(text, end);
            const bool location = ends_with_word(text, before, U"at") || ends_with_word(text, before, U"in") ||
                ends_with_word(text, before, U"to") || ends_with_word(text, before, U"inside");
            const bool predicate = matches(text, after, U"is ") || matches(text, after, U"was ") ||
                matches(text, after, U"has ") || matches(text, after, U"will ");
            if (!location && !predicate && after < text.size() && letter(text[after])) return false;
        }
        emit(out, true, reading);
        const auto digits = ascii(text.substr(start, suffix - start));
        emit(out, true, digits.front() == '0' ? digit_words(digits, true) : cardinal(digits, true));
        if (end > suffix) emit_identifier(out, text.substr(suffix, 1), true);
        at = end;
        return true;
    }
    return false;
}

bool english_dimensions(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    const auto first = amount_number(text, at);
    if (first.whole.empty()) return false;
    const bool marked = inch_mark(text, at, first.end, true);
    const auto separator = skip_space(text, first.end + marked);
    if (separator >= text.size()) return false;
    const bool by = marked && matches(text, separator, U"by ");
    if (!by && lower(text[separator]) != U'x' && text[separator] != U'×') return false;
    const auto second = amount_number(text, skip_space(text, separator + (by ? 2 : 1)));
    if (second.whole.empty()) return false;
    if (marked) {
        if (second.end >= text.size() || (text[second.end] != U'"' && text[second.end] != U'″')) return false;
        const bool modifier = inch_modifier(text, second.end);
        const auto inches = [&](const AmountNumber& n) {
            return scalar_reading(n.whole, n.decimal, true) +
                (modifier || (n.whole == "1" && n.decimal.empty()) ? " inch" : " inches");
        };
        emit(out, true, inches(first) + " by " + inches(second));
        at = second.end + 1;
        return true;
    }
    if (text[separator] == U'×') return false;
    const auto suffix = skip_space(text, second.end);
    const auto* unit = measurement_unit(text, second.end, suffix);
    constexpr std::u32string_view dimension_units[]{
        U"mm", U"cm", U"m", U"km", U"in", U"ft", U"yd",
        U"mm2", U"cm2", U"m2", U"km2", U"ft2", U"mm²", U"cm²", U"m²", U"km²", U"ft²", U"sq ft",
    };
    if (!unit || std::find(std::begin(dimension_units), std::end(dimension_units), unit->suffix) ==
                 std::end(dimension_units)) return false;
    const auto phrase = scalar_reading(first.whole, first.decimal, true) + " by " +
                        scalar_reading(second.whole, second.decimal, true);
    emit(out, true, with_unit(phrase, *unit, true, second.whole == "1" && second.decimal.empty()));
    at = suffix + unit->suffix.size();
    return true;
}

std::string grouped_english_cardinal(std::string_view whole) {
    constexpr std::string_view groups[]{"", "thousand", "million", "billion", "trillion", "quadrillion", "quintillion"};
    std::string result;
    size_t length = (whole.size() - 1) % 3 + 1;
    for (size_t from = 0; from < whole.size(); length = 3) {
        const auto chunk = number(whole.substr(from, length));
        from += length;
        if (!chunk) continue;
        if (!result.empty()) result += ' ';
        if (chunk < 100 && from == whole.size() && !result.empty()) result += "and ";
        result += from == whole.size() && chunk >= 100
            ? field_cardinal(whole.substr(from - length, length)) : en_cardinal(chunk);
        const auto scale = groups[(whole.size() - from) / 3];
        if (!scale.empty()) { result += ' '; result += scale; }
    }
    return result;
}

// A highway identifier may include a branch letter or plural suffix.
// Mask the complete field before deciding between a road and a quantity.
bool highway_reference(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at + 3 >= text.size() || !upper_letter(text[at + 1]) ||
        (at && !blank(text[at - 1]) && text[at - 1] != U'(') ||
        (!blank(text[at + 2]) && text[at + 2] != U'-')) return false;
    const auto prefix = text.substr(at, 2);
    constexpr std::u32string_view labels[]{U"MD", U"SR", U"US", U"CR", U"SH", U"FM",
        U"NY", U"NJ", U"PA", U"VA", U"NC", U"CA", U"TX", U"BR", U"AL", U"IL"};
    if (std::find(std::begin(labels), std::end(labels), prefix) == std::end(labels)) return false;
    auto start = skip_space(text, at + 3);
    // A tokenized designation can have spaces on both sides of a dash.
    // Do not consume an attached sign in a field such as "MD -20".
    const bool separated = blank(text[at + 2]) && start + 1 < text.size() &&
                           text[start] == U'-' && blank(text[start + 1]);
    if (separated) start = skip_space(text, start + 1);
    if (start == text.size() || !digit(text[start]) || text[start] == U'0') return false;
    auto end = start;
    while (end < text.size() && digit(text[end]) && end - start < 4) ++end;
    const auto suffix = skip_space(text, end);
    const bool branch = suffix < text.size() && upper_letter(text[suffix]) && plain_boundary(text, suffix + 1);
    const bool plural = end < text.size() && end - start == 2 && text[end] == U's';
    const auto tail = branch ? suffix + 1 : end + plural;
    if (!plain_boundary(text, tail)) return false;
    if (!branch && !plural && suffix < text.size() &&
        (has_quantity_suffix(text, suffix) || spelled_english_unit(text, suffix))) return false;
    auto role = route_reference(text, at, tail);
    // For "follow XX 12 A to YY 34 B", carry the governing verb over
    // one preceding route. Explicit electrical evidence takes priority.
    if (role == ReferenceIntent::unknown && at >= 7) {
        const auto link = text.substr(0, at);
        const auto join = link.substr(at - 4) == U" to " ? 4u :
                          link.substr(at - 5) == U" and " ? 5u : 0u;
        if (join) {
            auto n = at - join;
            if (n && upper_letter(text[n - 1])) {
                --n;
                if (n && blank(text[n - 1])) --n;
            }
            const auto last = n;
            while (n && digit(text[n - 1]) && last - n < 4) --n;
            if (n >= 3 && n < last && (blank(text[n - 1]) || text[n - 1] == U'-') &&
                std::find(std::begin(labels), std::end(labels), text.substr(n - 3, 2)) != std::end(labels) &&
                route_reference(text, n - 3, tail) == ReferenceIntent::reference)
                role = ReferenceIntent::reference;
        }
    }
    if (separated && role != ReferenceIntent::reference) return false;
    if (plural && role == ReferenceIntent::measurement) {
        // Keep the prefix as letters; let the normal unit path render seconds.
        emit_identifier(out, prefix, true);
        at = start;
        return true;
    }
    const bool current = branch && text[suffix] == U'A' && role == ReferenceIntent::measurement;
    if (!current && role != ReferenceIntent::reference) return false;
    const auto digits = ascii(text.substr(start, end - start));
    emit_identifier(out, prefix, true);
    emit(out, true, plural ? decade_words(digits) :
         !current && digits.size() == 4 ? english_year(digits) : cardinal(digits, true));
    if (current) emit(out, true, digits == "1" ? "amp" : "amps");
    else if (branch) emit(out, true, utf8(text[suffix]));
    at = tail;
    return true;
}

// Locations, numbered items and other short references can look like
// measurements. Leave decimals, compounds, equations, paths, explicit
// serials and uncertain contexts to the dedicated parsers.
bool normalize_letter_reference(std::u32string_view text, size_t& at, TextLocale locale,
                                std::vector<TextUnit>& out) {
    if (at && !blank(text[at - 1]) && !han(text[at - 1]) &&
        std::u32string_view(U":(#").find(text[at - 1]) == text.npos) return false;
    auto end = at;
    while (end < text.size() && digit(text[end]) && end - at < 4) ++end;
    const bool spaced = end < text.size() && blank(text[end]);
    const auto suffix = spaced ? skip_space(text, end) : end + (end < text.size() && text[end] == U'-');
    const auto tail = suffix + 1;
    if (suffix >= text.size() || !upper_letter(text[suffix]) || !plain_boundary(text, tail)) return false;
    if (tail < text.size() && !blank(text[tail]) && !han(text[tail]) && !stop(text[tail]) &&
        std::u32string_view(U",;:、)]}’”'\"").find(text[tail]) == text.npos) return false;
    const bool position = text[suffix] == U'B' && end == at + 1 && text[at] >= U'1' && text[at] <= U'3';
    const bool storm = text[suffix] == U'W' && end - at == 2;
    const auto domain = (position || storm) && (spaced || suffix == end) && locale != TextLocale::mandarin
        ? domain_reference(text, at, tail, position) : ReferenceIntent::unknown;
    if (domain == ReferenceIntent::measurement) return false;
    if (domain == ReferenceIntent::reference) {
        emit(out, true, cardinal(ascii(text.substr(at, end - at)), true));
        emit(out, true, utf8(text[suffix]));
        at = tail;
        return true;
    }
    if (spaced && text[suffix] > U'D') return false;
    // Reuse the masked field classifier for separated codes, before
    // interpreting a single letter as an SI unit or a duration.
    if (spaced && at && infer_dimension_id(text, field_label_end(text, at), tail)) {
        emit_identifier(out, text.substr(at, end - at), number_english(text, at, tail, locale));
        emit(out, true, utf8(text[suffix]));
        at = tail;
        return true;
    }
    const auto spatial = text[suffix] == U'D' && end == at + 1 && text[at] != U'0'
        ? classify_spatial_d(text, at, tail) : ReferenceIntent::unknown;
    const auto intent = spatial == ReferenceIntent::unknown ? classify_reference(text, at, tail) : spatial;
    if (intent == ReferenceIntent::unknown || (spaced && intent == ReferenceIntent::measurement)) return false;
    // In "set the unit to 24-V" the noun labels the object, not the value.
    if (spatial == ReferenceIntent::unknown && intent == ReferenceIntent::reference && at && blank(text[at - 1])) {
        auto before = at;
        while (before && blank(text[before - 1])) --before;
        if (ends_with_word(text, before, U"at") || ends_with_word(text, before, U"to") ||
            ends_with_word(text, before, U"for") || ends_with_word(text, before, U"on")) return false;
        if ((spaced || suffix == end) && ends_with_word(text, before, U"is") &&
            (ends_with_word(text, before, U"unit is") || ends_with_word(text, before, U"device is") ||
             (text[suffix] == U'C' && (ends_with_word(text, before, U"room is") ||
                                       ends_with_word(text, before, U"apartment is"))))) return false;
    }
    if (end == suffix && scale_alias(text, suffix)) {
        const auto scale = classify_scale(text, at, tail);
        if (scale != ScaleIntent::unknown && scale != ScaleIntent::literal) return false;
    }
    const bool english = number_english(text, at, tail, locale);
    const auto digits = ascii(text.substr(at, end - at));
    if (intent == ReferenceIntent::measurement) {
        if (english || suffix == end) return false;
        const auto* unit = measurement_unit(text, end, suffix);
        if (!unit || unit->suffix.size() != 1) return false;
        emit(out, false, cardinal(digits, false) + unit->zh);
        at = tail;
        return true;
    }
    emit(out, english, cardinal(digits, english));
    emit(out, true, utf8(text[suffix]));
    at = tail;
    return true;
}

bool english_hyphenated_measurement(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    auto end = at;
    const auto whole = scan_whole(text, end);
    std::string decimal;
    if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) {
        ++end;
        decimal = scan_digits(text, end);
    }
    if (end + 1 >= text.size() || text[end] != U'-' || !letter(text[end + 1])) return false;
    const auto begin = end + 1;
    auto word_end = begin;
    while (word_end < text.size() && letter(text[word_end])) ++word_end;
    const auto word = text.substr(begin, word_end - begin);
    // A hyphen here joins the number and its unit, as in "7.2-millimeter".
    constexpr std::u32string_view units[]{
        U"millimeter", U"millimeters", U"centimeter", U"centimeters", U"meter", U"meters", U"kilometer", U"kilometers",
        U"millimetre", U"millimetres", U"centimetre", U"centimetres", U"metre", U"metres", U"kilometre", U"kilometres",
        U"inch", U"inches", U"foot", U"feet", U"yard", U"yards", U"mile", U"miles", U"gram", U"grams",
        U"kilogram", U"kilograms", U"ounce", U"ounces", U"pound", U"pounds", U"liter", U"liters",
        U"milliliter", U"milliliters", U"gallon", U"gallons", U"volt", U"volts", U"watt", U"watts",
        U"second", U"seconds", U"minute", U"minutes", U"hour", U"hours", U"day", U"days", U"week", U"weeks",
    };
    const bool spelled = std::any_of(std::begin(units), std::end(units), [&](const auto unit) {
        return unit.size() == word.size() && matches(text, begin, unit);
    });
    const auto value = scalar_reading(whole, decimal, true);
    if (spelled) {
        emit(out, true, value + " " + ascii(word));
        at = word_end;
        return true;
    }
    if (const auto* unit = measurement_unit(text, end, begin)) {
        const auto tail = begin + unit->suffix.size();
        const auto after_unit = tail < text.size() && text[tail] == U'.' &&
            unit_period(text, tail) == UnitPeriod::continuation ? tail + 1 : tail;
        const auto next = skip_space(text, after_unit);
        const bool adjective = next > after_unit && next < text.size() && letter(text[next]);
        emit(out, true, with_unit(value, *unit, true, adjective || (whole == "1" && decimal.empty())));
        at = tail;
        return true;
    }
    return false;
}

// A citation may contain spaced initials and a semicolon-separated author
// list. Only suppress an initial's stop if a parenthesized date follows.
bool citation_initial(std::u32string_view text, size_t dot) {
    auto end = dot;
    while (end && blank(text[end - 1])) --end;
    if (!end || !upper_letter(text[end - 1]) || (end > 1 && (letter(text[end - 2]) || digit(text[end - 2]))))
        return false;
    if (!follows_author_name(text, end - 1)) return false;
    text = text.substr(dot + 1, 160);
    auto at = skip_space(text, 0);
    while (at < text.size()) {
        if (text[at] == U'(') {
            const auto first = skip_space(text, at + 1);
            if (!year_shape(text.substr(first, 4)) || !digit(text[first + 1]) ||
                !digit(text[first + 2]) || !digit(text[first + 3])) return false;
            const auto next = skip_space(text, first + 4);
            return next < text.size() && (text[next] == U')' || text[next] == U'-' || text[next] == U'—');
        }
        if (text[at] == U';' || text[at] == U',' || text[at] == U'&') {
            at = skip_space(text, at + 1);
            continue;
        }
        if (!upper_letter(text[at])) return false;
        const auto first = at++;
        while (at < text.size() && letter(text[at])) ++at;
        const bool initial = at == first + 1;
        at = skip_space(text, at);
        if (initial && at < text.size() && text[at] == U'.') at = skip_space(text, at + 1);
    }
    return false;
}

bool english_dotted_initialism(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) || text[at - 1] == U'.')) return false;
    if (text.substr(at, 5) == U"Ph.D." && plain_boundary(text, at + 5)) {
        emit(out, true, "PHD");
        at += 5;
        if (skip_space(text, at) == text.size()) --at;
        return true;
    }
    auto pos = at;
    std::string letters;
    bool spaced = false;
    while (pos + 1 < text.size() && upper_letter(text[pos]) && text[pos + 1] == U'.') {
        letters += static_cast<char>(text[pos]);
        pos += 2;
        const auto next = skip_space(text, pos);
        if ((letters.size() == 1 || spaced) && next > pos && next + 1 < text.size() &&
            upper_letter(text[next]) && text[next + 1] == U'.') {
            spaced = true;
            pos = next;
        }
    }
    const auto next = skip_space(text, pos);
    const bool name = spaced && letters != "US" && next > pos && next + 1 < text.size() &&
        upper_letter(text[next]) && letter(text[next + 1]) && !upper_letter(text[next + 1]);
    if (letters.size() < (spaced && !name ? 3 : 2) || (pos < text.size() &&
        (letter(text[pos]) || digit(text[pos]) || text[pos] == U'$'))) return false;
    // A following sentence boundary remains available to the general punctuation path.
    if (pos == text.size() || (!name && next > pos && next < text.size() && upper_letter(text[next]))) --pos;
    if (spaced) {
        for (const auto initial : letters) emit(out, true, std::string(1, initial));
    } else {
        emit(out, true, std::move(letters));
    }
    at = pos;
    return true;
}

bool english_punctuation(std::u32string_view text, size_t at, std::vector<TextUnit>& out,
                         bool abbreviation_period = false) {
    const auto c = text[at];
    constexpr std::u32string_view audible = U",.;:!?…";
    constexpr std::u32string_view silent = U"\"'‘’“”`-—()[]{}";
    const bool pause = !abbreviation_period && audible.find(c) != audible.npos;
    if (!pause && !abbreviation_period && silent.find(c) == silent.npos) return false;
    const bool left = at && !blank(text[at - 1]);
    const bool right = at + 1 < text.size() && !blank(text[at + 1]);
    const auto boundary = c == U':' ? U',' : c == U';' || c == U'…' ? U'.' : c;
    out.push_back({pause ? TextKind::punctuation : TextKind::silent_punctuation, utf8(boundary), left, right, c});
    return true;
}

size_t music_label_end(std::u32string_view text, size_t at) {
    auto before = at;
    while (before && (blank(text[before - 1]) || text[before - 1] == U':')) --before;
    if (ends_with_word(text, before, U"is")) {
        before -= 2;
        while (before && blank(text[before - 1])) --before;
    }
    return before;
}

bool normalize_music_note(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (at + 1 >= text.size() || (at && (letter(text[at - 1]) || digit(text[at - 1])))) return false;
    auto end = at + 1;
    const auto mark = text[end];
    if (mark != U'♯' && mark != U'♭' && mark != U'♮' && mark != U'#' && mark != U'b' &&
        mark != U'm' && !digit(mark)) return false;

    const auto before = music_label_end(text, at);
    const bool note_label = ends_with_word(text, before, U"note") || ends_with_word(text, before, U"chord") ||
        ends_with_word(text, before, U"key") || ends_with_word(text, before, U"scale") ||
        ends_with_word(text, before, U"音符") || ends_with_word(text, before, U"和弦") ||
        ends_with_word(text, before, U"调式");
    const auto tail_label = [&](size_t pos) {
        pos = skip_space(text, pos);
        return matches(text, pos, U"大调") || matches(text, pos, U"小调") || matches(text, pos, U"和弦");
    };
    const bool sharp = mark == U'♯' || mark == U'#';
    const bool flat = mark == U'♭' || mark == U'b';
    const bool natural = mark == U'♮';
    if (sharp || flat || natural) ++end;
    const bool major = matches(text, end, U"maj");
    const bool minor = !major && end < text.size() && text[end] == U'm';
    end += major || (minor && matches(text, end, U"min")) ? 3 : minor ? 1 : 0;
    const auto extension_start = end;
    while (end < text.size() && digit(text[end]) && end - extension_start < 2) ++end;
    if (end < text.size() && (letter(text[end]) || digit(text[end]) || text[end] == U'_' ||
        (text[end] == U'.' && end + 1 < text.size() && digit(text[end + 1])))) return false;

    const bool unicode_accidental = mark == U'♯' || mark == U'♭' || natural;
    if (!unicode_accidental && !major && !note_label && !tail_label(end)) return false;
    if (extension_start != end) {
        const auto extension = text.substr(extension_start, end - extension_start);
        if (extension != U"5" && extension != U"6" && extension != U"7" && extension != U"9" &&
            extension != U"11" && extension != U"13" && !unicode_accidental) return false;
    }

    const auto language = number_language(text, at, end, locale);
    const bool english = language != TextLanguage::mandarin;
    if (!english && (sharp || flat || natural)) emit(out, false, sharp ? "升" : flat ? "降" : "还原");
    emit(out, true, utf8(text[at]));
    if (english && (sharp || flat || natural)) emit(out, true, sharp ? "sharp" : flat ? "flat" : "natural");
    if (major || minor) emit(out, english, english ? (major ? "major" : "minor") : (major ? "大" : "小"));
    if (extension_start < end) {
        const auto extension = number(ascii(text.substr(extension_start, end - extension_start)));
        emit(out, english, english && major && extension == 7 ? "seventh" :
            english ? en_cardinal(extension) : zh_cardinal(extension));
    }
    at = end;
    return true;
}

bool normalize_music_meter(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    auto slash = at + 1;
    if (slash < text.size() && digit(text[slash])) ++slash;
    if (slash + 1 >= text.size() || text[slash] != U'/' || !digit(text[slash + 1]) ||
        text[at] == U'0' || (at && (digit(text[at - 1]) || letter(text[at - 1]) ||
        text[at - 1] == U'/' || text[at - 1] == U'.'))) return false;
    auto end = slash + 2;
    if (end < text.size() && digit(text[end])) ++end;
    if (end < text.size() && (letter(text[end]) || digit(text[end]) || text[end] == U'/' ||
        (text[end] == U'.' && end + 1 < text.size() && digit(text[end + 1])))) return false;
    const auto denominator = number(ascii(text.substr(slash + 1, end - slash - 1)));
    if (!denominator || denominator > 64 || (denominator & (denominator - 1)) ||
        (end - slash == 3 && text[slash + 1] == U'0')) return false;
    const auto before = music_label_end(text, at);
    const bool english = locale != TextLocale::mandarin &&
        (ends_with_word(text, before, U"time signature") ||
         matches(text, skip_space(text, end), U"time signature"));
    const auto next = skip_space(text, end);
    const bool mandarin = locale != TextLocale::english && matches(text, next, U"拍") &&
        !matches(text, next, U"拍卖") && !matches(text, next, U"拍摄") && !matches(text, next, U"拍照");
    if (!english && !mandarin) return false;
    const auto numerator = number(ascii(text.substr(at, slash - at)));
    if (english) emit(out, true, en_cardinal(numerator) + " " + en_cardinal(denominator));
    else emit(out, false, zh_cardinal(numerator) + zh_cardinal(denominator));
    at = end;
    return true;
}

bool normalize_chord_progression(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    const auto before = music_label_end(text, at);
    const bool english = locale != TextLocale::mandarin && ends_with_word(text, before, U"chord progression");
    if (!english && (locale == TextLocale::english || !ends_with_word(text, before, U"和弦进行"))) return false;
    constexpr std::u32string_view degrees[]{U"I", U"II", U"III", U"IV", U"V", U"VI", U"VII"};
    auto end = at;
    std::string reading;
    size_t count = 0;
    for (; count < 16; ++count) {
        const auto start = end;
        while (end < text.size() && (text[end] == U'I' || text[end] == U'V')) ++end;
        const auto degree = std::find(std::begin(degrees), std::end(degrees), text.substr(start, end - start));
        if (degree == std::end(degrees) || (end < text.size() && (letter(text[end]) || digit(text[end])))) return false;
        const auto index = static_cast<size_t>(degree - std::begin(degrees)) + 1;
        if (english && count) reading += ' ';
        reading += english ? en_small[index] : zh_digits[index];
        const auto separator = skip_space(text, end);
        if (separator == text.size() || (text[separator] != U'-' && text[separator] != U'—') ||
            skip_space(text, separator + 1) == text.size()) break;
        end = skip_space(text, separator + 1);
    }
    if (count == 0 || count == 16) return false;
    emit(out, english, std::move(reading));
    at = end;
    return true;
}

bool normalize_music_tempo(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    const auto equals = skip_space(text, at + 1);
    if (equals == text.size() || text[equals] != U'=') return false;
    auto end = skip_space(text, equals + 1);
    const auto start = end;
    while (end < text.size() && digit(text[end]) && end - start < 4) ++end;
    if (end == start || end - start > 3 || text[start] == U'0' ||
        (end < text.size() && (letter(text[end]) || (text[end] == U'.' && end + 1 < text.size() && digit(text[end + 1])))))
        return false;
    const auto value = number(ascii(text.substr(start, end - start)));
    const auto language = number_language(text, at, end, locale);
    const bool english = language != TextLanguage::mandarin;
    const bool quarter = text[at] == U'♩';
    emit(out, english, english ? std::string(quarter ? "quarter note equals " : "eighth note equals ") + en_cardinal(value) :
        std::string(quarter ? "四分音符等于" : "八分音符等于") + zh_cardinal(value));
    at = end;
    return true;
}

bool prose_dash(std::u32string_view text, size_t& at, bool english, std::vector<TextUnit>& out) {
    if (at + 1 >= text.size() || text[at + 1] != U'-') return false;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    // A prose word or a colon introduces a parenthetical dash. Leave numeric
    // operands and single-letter variables to the number and math parsers.
    if (!before || !(han(text[before - 1]) || text[before - 1] == U':' ||
        (before >= 2 && letter(text[before - 1]) && letter(text[before - 2])))) return false;
    auto end = at + 2;
    while (end < text.size() && text[end] == U'-') ++end;
    const auto next = skip_space(text, end);
    if (next >= text.size()) return false;
    auto currency_end = next;
    if (!digit(text[next]) &&
        !(text[next] == U'.' && next + 1 < text.size() && digit(text[next + 1])) &&
        !currency_token(text, currency_end, true)) return false;
    // Keep the written punctuation, while shielding the final dash from the sign parser.
    if (english) {
        for (; at < end; ++at) english_punctuation(text, at, out);
    } else at = end;
    return true;
}

// A missing space can hide a sign ("fell to-5"). Preserve product names,
// ranges and versions unless the preceding word supports a signed value.
bool attached_negative(std::u32string_view text, size_t at) {
    auto start = at;
    while (start && letter(text[start - 1])) --start;
    if ((start && !blank(text[start - 1])) || upper_letter(text[at - 1])) return false;
    const auto word = text.substr(start, at - start);
    auto role = classify_attached_sign(word);
    if (start && text[start - 1] == U' ' && (role == AttachedSign::measurement || role == AttachedSign::unknown)) {
        auto first = start - 1;
        while (first && letter(text[first - 1])) --first;
        const auto subject = text.substr(first, start - 1 - first);
        const auto pair = [](std::u32string_view left, std::u32string_view right) {
            char32_t cue[18];
            if (left.size() + 1 + right.size() > std::size(cue)) return AttachedSign::unknown;
            auto end = std::copy(left.begin(), left.end(), cue);
            *end++ = U' ';
            end = std::copy(right.begin(), right.end(), end);
            return classify_attached_sign({cue, static_cast<size_t>(end - cue)});
        };
        // "Choose display-12V" selects a name, not a signed reading.
        if (!subject.empty() && pair(subject, U"id") == AttachedSign::keep) return false;
        // Resolve "the app logged-7mV" vs "the sensor labeled-7V".
        // A known name cannot fall back to the generic past-tense mask.
        if (role == AttachedSign::unknown && !subject.empty() && !upper_letter(word.front())) {
            role = pair(U"verb", word);
            if (role == AttachedSign::unknown && word.size() >= 5 && text.substr(at - 2, 2) == U"ed") {
                role = pair(subject, U"ed");
                // Unknown noun and verb: retain the determiner in a short
                // clause, but never override a recognized product subject.
                if (role == AttachedSign::unknown && first && text[first - 1] == U' ') {
                    auto det = first - 1;
                    while (det && letter(text[det - 1])) --det;
                    role = pair(text.substr(det, first - 1 - det), U"noun ed");
                }
            }
        }
    }
    if (role == AttachedSign::unknown || role == AttachedSign::keep) return false;
    auto end = at + 1;
    while (end < text.size() && digit(text[end])) ++end;
    if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) {
        ++end;
        while (end < text.size() && digit(text[end])) ++end;
    }
    if (end < text.size() && (text[end] == U'-' || text[end] == U'/' || text[end] == U':' ||
        (text[end] == U'.' && end + 1 < text.size() && digit(text[end + 1])))) return false;
    const auto suffix = skip_space(text, end);
    if (suffix < text.size() && (text[suffix] == U'%' || measurement_unit(text, end, suffix) ||
        spelled_english_unit(text, suffix))) return true;
    return role == AttachedSign::negative && (end == text.size() || blank(text[end]) || stop(text[end]));
}

void normalize_number(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    const size_t start = at;
    const char32_t sign = text[at] == U'+' || text[at] == U'-' || text[at] == U'−' ? text[at++] : 0;
    auto whole = scan_whole(text, at);
    const bool implicit_zero = whole.empty() &&
        (!start || (!letter(text[start - 1]) && !digit(text[start - 1]) && text[start - 1] != U'.'));
    if (whole.empty()) whole = "0";
    const bool thousands_separators = at - start > whole.size() + (sign ? 1 : 0);
    std::string decimal;
    if (at + 1 < text.size() && text[at] == U'.' && digit(text[at + 1])) {
        ++at;
        decimal = scan_digits(text, at);
    } else if (at < text.size() && blank(text[at]) && whole.size() <= 6 &&
               (whole.size() == 1 || whole.front() != '0')) {
        const auto first = spaced_decimal_start(text, start, at);
        if (first != at) {
            at = first;
            decimal = scan_digits(text, at);
        }
    }
    const size_t unit_suffix = skip_space(text, at);
    const auto alias = scale_alias(text, unit_suffix);
    const auto intent = alias ? classify_scale(text, start, unit_suffix + 1) : ScaleIntent::unknown;
    const auto* measurement = measurement_unit(text, at, unit_suffix, std::u32string_view::npos, intent);
    if (measurement && text[unit_suffix] == U'M' && measurement->suffix.size() == 1 &&
        locale != TextLocale::mandarin) {
        constexpr std::u32string_view chemistry[]{U"concentration", U"molarity"};
        if (has_left_label(text, start, chemistry)) {
            emit(out, true, (sign ? sign == U'+' ? "plus " : "minus " : "") +
                scalar_reading(whole, decimal, true) + " molar");
            at = unit_suffix + 1;
            return;
        }
    }
    if (alias && (!measurement || measurement->suffix.size() == 1)) {
        const auto end = unit_suffix + 1;
        const auto tail = skip_space(text, end);
        const bool standalone = skip_space(text, 0) == start &&
            (tail == text.size() || (stop(text[tail]) && skip_space(text, tail + 1) == text.size()));
        // A separated, unqualified capital M is not the SI spelling of meter.
        // Retain a detached B on fractional values when the domain is unknown.
        const bool capital = text[unit_suffix] == alias;
        // A product name uses an attached, case-sensitive brand. "3 m
        // of tape", "3M users" and "3M long" are quantities.
        bool brand = false;
        if (alias == U'M' && !sign && whole == "3" && decimal.empty() && unit_suffix == at) {
            for (std::u32string_view product : {U"tape", U"adhesive", U"mask", U"respirator", U"brand",
                                               U"胶带", U"膠帶", U"口罩", U"品牌"})
                if (matches(text, tail, product) && (tail + product.size() == text.size() ||
                    !letter(text[tail + product.size()]))) { brand = true; break; }
        }
        const bool literal = capital && (brand || (intent == ScaleIntent::literal && (alias != U'K' || measurement)) ||
            (intent == ScaleIntent::unknown && standalone && unit_suffix > at &&
             (alias == U'M' || (alias == U'B' && !decimal.empty()))));
        if (intent == ScaleIntent::count || literal || (intent == ScaleIntent::molar && text[unit_suffix] == U'M')) {
            const bool english = number_english(text, start, end, locale);
            auto reading = !literal && intent == ScaleIntent::count
                ? scaled_count(whole, decimal, alias, english) : scalar_reading(whole, decimal, english);
            if (!literal && intent == ScaleIntent::molar) reading += english ? " molar" : "摩尔每升";
            if (sign) reading = join(english,
                english ? (sign == U'+' ? "plus" : "minus") : (sign == U'+' ? "正" : "负"), reading);
            emit(out, english, std::move(reading));
            if (literal) emit(out, true, utf8(alias));
            at = end;
            return;
        }
    }
    if (locale != TextLocale::mandarin && !sign && decimal.empty() && !measurement &&
        year_shape(text.substr(start, at - start)) && (unit_suffix == text.size() || stop(text[unit_suffix]))) {
        auto before = start;
        while (before && blank(text[before - 1])) --before;
        if (career_date(text, before) || news_dateline_year(text, before) || marginal_year(text, before, unit_suffix)) {
            emit(out, true, english_year(whole));
            return;
        }
    }
    const size_t context_end = measurement ? unit_suffix + measurement->suffix.size() : at;
    const auto phone_suffix = !measurement && decimal.empty() ? phone_suffix_language(text, at) : TextLanguage::unknown;
    auto language = phone_suffix == TextLanguage::unknown ? number_language(text, start, context_end, locale) : phone_suffix;
    const auto previous = language == TextLanguage::unknown ? preceding_number_context(text, start) : NumberContext{};
    if (language == TextLanguage::unknown) language = previous.language;
    // A short number standing alone before a sentence break can inherit
    // the next word's language ("5! Well done"). Never cross a paragraph.
    if (language == TextLanguage::unknown && !measurement && at < text.size() &&
        (text[at] == U'!' || text[at] == U'?' || text[at] == U'.')) {
        auto next = at + 1;
        while (next < text.size() && (text[next] == U' ' || text[next] == U'\t')) ++next;
        if (next + 1 < text.size() && letter(text[next]) && letter(text[next + 1]))
            language = TextLanguage::english;
    }
    const bool en = language == TextLanguage::english;
    const auto scale = magnitude(text, at, en);
    const auto label = number_label(text, start, false);
    auto use = phone_suffix != TextLanguage::unknown ? NumberUse::phone : label;
    if (use == NumberUse::quantity && !thousands_separators) {
        const auto learned = classify_number(text, start, at, false);
        if (learned.margin >= 1.25f) use = learned.use;
    }
    if (en && !sign && decimal.empty() && !measurement && whole.size() <= 3 && whole.front() != '0' &&
        (use == NumberUse::digits || use == NumberUse::phone) && adjacent_titles(text, at) &&
        !short_identifier_label(text, start) && !english_identifier_context(text, start) &&
        label == NumberUse::quantity) {
        // Mask both the instruction before the title and the next title.
        // Keep digit spelling only with evidence from the current field.
        const auto open = text.substr(0, start).find_last_of(U'"');
        if (open != text.npos && start - open <= 128 && start > open + 1 &&
            (whole.size() == 2 ||
             short_count_margin(text.substr(open + 1, at - open - 1), start - open - 1, at - open - 1) >= -1.f))
            use = NumberUse::quantity;
    }
    if (previous.end && en && decimal.empty() && !measurement) {
        const auto explicit_use = number_label(text, previous.end, false);
        if (explicit_use == NumberUse::digits || explicit_use == NumberUse::phone) use = explicit_use;
    }
    const bool short_field = en && !sign && !measurement && !scale.spoken && decimal.empty() &&
        whole.size() >= 2 && whole.size() <= 3 && whole.front() != '0' && start && blank(text[start - 1]) &&
        (at == text.size() || blank(text[at]) || stop(text[at]) || text[at] == U',');
    const bool repetitions = short_field && repetition_suffix(text, at);
    const bool short_id = short_field && !repetitions && short_identifier_label(text, start);
    if (repetitions) use = NumberUse::quantity;
    else if (short_id && use == NumberUse::quantity && short_count_margin(text, start, at) <= -1.f)
        use = NumberUse::digits;
    if (en && use == NumberUse::digits && !sign && decimal.empty() && whole.size() <= 3 &&
        whole.front() != '0' && start && blank(text[start - 1]) && (at == text.size() || blank(text[at]) || stop(text[at]))) {
        auto before = start;
        while (before && blank(text[before - 1])) --before;
        if (ends_with_word(text, before, U"example") || ends_with_word(text, before, U"exercise"))
            use = NumberUse::quantity;
    }
    // A weak digit prediction can leak across a packet boundary. Preserve
    // quoted codes and padded values, but read quoted counts as numbers.
    if (en && (use == NumberUse::digits || use == NumberUse::phone) && !sign && decimal.empty() && whole.size() <= 3 &&
        whole.front() != '0' && start && text[start - 1] == U'"') {
        const bool plural = starts_utterance(text, start - 1) && matches(text, at, U"'s") &&
            (at + 2 == text.size() || blank(text[at + 2]) || text[at + 2] == U'"');
        auto prior = start - 1;
        while (prior && blank(text[prior - 1])) --prior;
        if (plural || (at < text.size() && text[at] == U'"' && ends_with_word(text, prior, U"says") &&
                       infer_inches(text, prior - 4, at + 1))) use = NumberUse::quantity;
    }
    const auto cap = [&](std::string_view digits) { return cardinal(digits, en); };
    auto value = en && thousands_separators && whole.size() > 15 && whole.size() <= 21
        ? grouped_english_cardinal(whole) + (decimal.empty() ? "" : " point " + digit_words(decimal, true))
        : scalar_reading(whole, decimal, en, !start && thousands_separators && measurement && context_end == text.size());
    // A numeric pair separated by punctuation may form a complete
    // field. Don't lengthen isolated integers or sentence-final counts.
    if (en && !start && !sign && decimal.empty() && at < text.size() && whole.size() >= 3) {
        const auto gap = text[at] == U',' ? 1u : text.substr(at, 3) == U"..." ? 3u : 0u;
        if (gap && at + gap < text.size() && std::all_of(text.begin() + at + gap, text.end(), digit))
            value = field_cardinal(whole);
    }
    if (en && implicit_zero && !decimal.empty() && !measurement)
        value = "point " + digit_words(decimal, true);
    const auto signed_reading = [&](const std::string& reading) {
        return sign ? join(en, en ? (sign == U'+' ? "plus" : "minus") : (sign == U'+' ? "正" : "负"), reading) : reading;
    };
    if (unit_suffix < text.size() && text[unit_suffix] == U'‱') {
        emit(out, en, en ? signed_reading(value) + " per ten thousand" : signed_reading("万分之" + value));
        at = unit_suffix + 1;
        return;
    }
    if (matches(text, unit_suffix, U"bp")) {
        const auto end = unit_suffix + (matches(text, unit_suffix, U"bps") ? 3 : 2);
        if ((end == text.size() || (!letter(text[end]) && !digit(text[end]))) && basis_point_context(text, start, end)) {
            const bool singular = whole == "1" && decimal.find_first_not_of('0') == decimal.npos;
            emit(out, en, signed_reading(value) + (en ? (singular ? " basis point" : " basis points") : "个基点"));
            at = end;
            return;
        }
    }

    if (!sign && decimal.empty()) {
        auto colons = colon_reading(text, start, whole, at, en);
        if (!colons.empty()) {
            emit(out, en, std::move(colons));
            return;
        }
        if (prime_measurement(text, start, at, whole, locale, out) || blood_pressure(text, start, at, whole, locale, out)
            || phone_alternatives(text, start, at, whole, en, out)) return;
    }
    if (measurement_range(text, start, at, whole, decimal, sign, measurement, locale, out)) return;
    if (en && !sign && decimal.empty() &&
        label == NumberUse::quantity) {
        auto fraction_end = start;
        if (english_fraction(text, fraction_end, out)) { at = fraction_end; return; }
    }
    if (!measurement && !scale.spoken && inch_mark(text, start, at)) {
        const bool singular = (whole == "1" && decimal.empty()) || (en && inch_modifier(text, at));
        emit(out, en, signed_reading(value) + (en ? (singular ? " inch" : " inches") : "英寸"));
        ++at;
        return;
    }
    if (en && !sign && decimal.empty() && !measurement && !scale.spoken
        && (at == text.size() || (!letter(text[at]) && !digit(text[at]) && text[at] != U'%'))
        && at - start == 4 && label == NumberUse::quantity) {
        const auto digits = text.substr(start, at - start);
        const auto regional = year_shape(digits) ? mirrored_regional_number(text, start, at) : RegionalNumber::unknown;
        if (regional == RegionalNumber::quantity) {
            emit(out, true, value);
            return;
        }
        if (regional == RegionalNumber::unknown && year_shape(digits) &&
            (use == NumberUse::digits || use == NumberUse::phone) &&
            (matches(text, unit_suffix, U"was ") || matches(text, unit_suffix, U"were "))) {
            // A collective subject is often mistaken for a telephone label.
            auto prev = start;
            while (prev && blank(text[prev - 1])) --prev;
            if (ends_with_word(text, prev, U"of") && !english_identifier_context(text, start) &&
                calendar_noun_margin(text, start, at) < -2.f) use = NumberUse::quantity;
        }
        bool prose_count = false;
        if (regional == RegionalNumber::year || historical_year(text, start, at) ||
            (year_shape(digits) && !english_quantity_noun(text, unit_suffix) &&
             !english_count_noun(text, start, unit_suffix) && infer_english_year(text, start, at, prose_count))) {
            emit(out, true, number(whole) < 2100 ? english_year(whole) : value);
            return;
        }
        if (prose_count) {
            emit(out, true, value);
            return;
        }
    }
    const bool padded_fragment = whole.size() > 1 && whole.front() == '0' && start >= 2 &&
        text[start - 1] == U',' && digit(text[start - 2]);
    if (en && !sign && decimal.empty() && !padded_fragment && whole.size() <= 15 &&
        !measurement && !scale.spoken && valid_ordinal_suffix(text, at, whole)) {
        emit(out, true, en_ordinal(number(whole)));
        at += 2;
        return;
    }
    // Correct a malformed ordinal only when the surrounding text supports
    // a rank. Bare strings and identifiers retain both suffix letters.
    if (en && !sign && decimal.empty() && !padded_fragment && whole.size() <= 15 &&
        !measurement && !scale.spoken && ordinal_suffix(text, at)) {
        const auto end = at + 2;
        if ((end == text.size() || !digit(text[end])) && infer_ordinal_repair(text, start, end)) {
            emit(out, true, en_ordinal(number(whole)));
        } else {
            const bool serial = whole.size() >= 3 || whole.front() == '0' ||
                                use == NumberUse::digits || use == NumberUse::phone;
            emit(out, true, serial ? digit_words(whole, true) : value);
            auto suffix_letters = ascii(text.substr(at, 2));
            for (auto& c : suffix_letters) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
            emit(out, true, suffix_letters);
        }
        at = end;
        return;
    }
    if (!measurement && !scale.spoken && decimal.empty() && (use == NumberUse::digits || use == NumberUse::phone)
        && (!sign || (sign == U'+' && use == NumberUse::phone))) {
        auto digits = whole;
        size_t next = at;
        while (next < text.size()) {
            size_t group = next;
            while (group < text.size() && (blank(text[group]) || text[group] == U'-'
                    || (use == NumberUse::phone && (text[group] == U'(' || text[group] == U')')))) ++group;
            if (group == next || group == text.size() || !digit(text[group])) break;
            digits += scan_digits(text, group);
            next = group;
        }
        const auto tail = skip_space(text, next);
        // A spelled unit or a partitive phrase can establish a quantity despite a weak digit cue.
        bool partitive = false;
        if (next == at && matches(text, tail, U"of ")) {
            const auto noun = skip_space(text, tail + 3);
            for (const std::u32string_view word : {U"them", U"us", U"the", U"that", U"those", U"these",
                                                   U"my", U"our", U"his", U"her", U"their", U"your"}) {
                const auto end = noun + word.size();
                if (matches(text, noun, word) && (end == text.size() || !letter(text[end]))) {
                    partitive = true;
                    break;
                }
            }
        }
        const bool comparison = en && next == at && whole.front() != '0' && english_comparative_quantity(text, start);
        const bool measurement_value = en && next == at && whole.front() != '0' && english_measurement_predicate(text, start);
        const bool spelled_quantity = en && next == at && tail > next &&
            (english_quantity_noun(text, tail) || (whole.front() != '0' &&
                english_count_noun(text, start, tail) && !english_identifier_context(text, start)));
        const bool shared_quantity = en && next == at && whole.front() != '0' &&
            english_shared_quantity_suffix(text, tail) && !english_identifier_context(text, start);
        const bool clock_hour = en && next == at && tail > next && whole.size() <= 2 && whole.front() != '0' &&
            number(whole) <= 12 && matches(text, tail, U"o'clock") &&
            (tail + 7 == text.size() || (!letter(text[tail + 7]) && !digit(text[tail + 7])));
        const bool english_quantity = en && (comparison || measurement_value || spelled_quantity ||
            shared_quantity || clock_hour || (tail > next && partitive)) &&
            label == NumberUse::quantity;
        const bool single_english_scalar = en && !sign && next == at &&
            whole.size() >= 2 && whole.size() <= 6 && whole.front() != '0' &&
            (at == text.size() || blank(text[at]) || stop(text[at]) || text[at] == U',' || text[at] == U';') &&
            label == NumberUse::quantity;
        const bool explicit_phone = en && use == NumberUse::phone && whole.size() >= 3 &&
            label == NumberUse::phone;
        // Only re-evaluate unlabelled short integers. Preserve existing
        // quantity decisions and leave years, groups and padded codes alone.
        const bool count = single_english_scalar && !short_id && !english_identifier_context(text, start) &&
            ((whole.size() == 4 && matches(text, tail, U"to ") && tail + 3 < text.size() &&
              digit(text[tail + 3]) && (tail + 4 == text.size() || stop(text[tail + 4]))) ||
             (use == NumberUse::digits && infer_english_quantity(text, start, at)) ||
             (whole.size() <= 3 && (short_count_margin(text, start, at) >= 1.f ||
                                    infer_count_noun(text, start, at))));
        // A counter can also begin a noun after an ID or phone number.
        // Keep explicit labels and grouped or zero-padded fields intact.
        const bool mandarin_count = !en && !sign && next == at && whole.front() != '0' &&
            whole.size() >= 2 && whole.size() <= 6 && tail < text.size() &&
            (std::u32string_view(U"人名家户辆所支场票张册班").find(text[tail]) != text.npos ||
             (start && text[start - 1] == U'第' && whole.size() <= 3 &&
              (text[tail] == U'号' || text[tail] == U'號') && tail + 1 < text.size() && han(text[tail + 1]))) &&
            label == NumberUse::quantity &&
            infer_mandarin_count(text, start, at);
        // Exclude whitespace and trailing delivery instructions from the
        // classifier window. Preserve padded addresses and explicit IDs.
        const auto street_number = [&] {
            if (en || sign || next != at || whole.front() == '0' || whole.size() < 2 || whole.size() > 4 ||
                label != NumberUse::quantity || tail == text.size() ||
                (text[tail] != U'号' && text[tail] != U'號')) return false;
            auto left = start;
            while (left && blank(text[left - 1])) --left;
            if (left < 2 || !han(text[left - 2]) ||
                std::u32string_view(U"路街巷弄道").find(text[left - 1]) == text.npos) return false;
            // Mask the digits and fold 號 to 号 only in the model input.
            const char32_t context[]{text[left - 2], text[left - 1], U'号'};
            return infer_mandarin_count({context, 3}, 2, 2);
        };
        if ((explicit_phone || !has_quantity_suffix(text, tail)) && !english_quantity && !count &&
            !mandarin_count && !street_number()) {
            value = digit_words(digits, en, use == NumberUse::phone);
            if (sign) value = join(en, en ? "plus" : "加", value);
            at = next;
            emit(out, en, std::move(value));
            return;
        }
    }
    if (!sign && decimal.empty() && at + 1 < text.size() && digit(text[at + 1])) {
        const auto separator = text[at];
        size_t next = at + 1;
        const auto second = scan_digits(text, next);
        if (whole.size() == 4 && (separator == U'-' || separator == U'/') && second.size() <= 2 &&
            number(second) >= 1 && number(second) <= 12 && next + 1 < text.size() && text[next] == separator && digit(text[next + 1])) {
            ++next;
            const auto day = scan_digits(text, next);
            if (day.size() <= 2 && number(day) >= 1 && number(day) <= 31) {
                constexpr const char* months[]{"", "January", "February", "March", "April", "May", "June",
                    "July", "August", "September", "October", "November", "December"};
                value = en ? std::string(months[number(second)]) + " " + en_ordinal(number(day)) + " " + cap(whole)
                           : digit_words(whole, false) + "年" + zh_cardinal(number(second)) + "月" + zh_cardinal(number(day)) + "日";
                at = next;
                emit(out, en, std::move(value));
                return;
            }
        }
        if (separator == U'/' && second.size() < 8 && number(second) > 0) {
            const auto bottom = number(second);
            value = en ? cap(whole) + (bottom == 2 ? (whole == "1" ? " half" : " halves") :
                    bottom == 4 ? (whole == "1" ? " quarter" : " quarters") : " divided by " + cap(second))
                       : cap(second) + "分之" + cap(whole);
            at = next;
            emit(out, en, std::move(value));
            return;
        }
        if (separator == U'-' && whole.size() <= 3 && second.size() <= 3) {
            at = next;
            emit(out, en, cap(whole) + (en ? " to " : "到") + cap(second));
            return;
        }
    }

    size_t suffix = skip_space(text, at);
    bool dotted = false;
    if (!decimal.empty()) {
        while (at + 1 < text.size() && text[at] == U'.' && digit(text[at + 1])) {
            ++at;
            dotted = true;
            value = join(en, join(en, value, en ? "point" : "点"), digit_words(scan_digits(text, at), en));
        }
    }
    if (sign) value = signed_reading(value);
    suffix = skip_space(text, at);
    if (suffix < text.size() && (text[suffix] == U'%' || text[suffix] == U'‰')) {
        const bool thousand = text[suffix] == U'‰';
        if (en) emit(out,true,value + (thousand ? " per mille" : " percent"));
        else {
            auto integer = std::string_view(whole);
            while (integer.size() > 1 && integer.front() == '0') integer.remove_prefix(1);
            emit(out, false, signed_reading(std::string(thousand ? "千分之" : "百分之") +
                                           scalar_reading(integer, decimal, false)));
        }
        at = suffix + 1;
        return;
    }
    if (en && suffix == at && suffix < text.size() && text[suffix] == U'º' &&
        (suffix + 1 == text.size() || !letter(text[suffix + 1]))) {
        emit(out, true, value + (whole == "1" && decimal.empty() ? " degree" : " degrees"));
        at = suffix + 1;
        return;
    }
    const bool standalone_inches = en && suffix == at && suffix < text.size() &&
        (text[suffix] == U'″' || (text[suffix] == U'"' && start == skip_space(text, 0))) &&
        skip_space(text, suffix + 1) == text.size();
    if (standalone_inches) {
        emit(out, true, value + (whole == "1" && decimal.empty() ? " inch" : " inches"));
        at = suffix + 1;
        return;
    }
    if (!dotted) {
        std::u32string_view native;
        if (!measurement && !en && suffix < text.size() && han(text[suffix]) &&
            text.substr(suffix, 12).find(U'/') != std::u32string_view::npos)
            native = mandarin_rate_unit(text, suffix);
        auto numerator_end = measurement ? unit_suffix + measurement->suffix.size() : suffix + native.size();
        const auto slash = skip_space(text, numerator_end);
        if ((measurement || en || !native.empty()) && slash < text.size() && text[slash] == U'/') {
            auto rate = measurement ? with_unit(value, *measurement, en, whole == "1" && decimal.empty()) : value;
            for (const auto ch : native) rate += utf8(ch);
            if (per_unit(text, numerator_end, rate, en)) {
                emit(out, en, std::move(rate));
                at = numerator_end;
                return;
            }
        }
    }
    if (const auto* unit = dotted ? measurement_unit(text, at, suffix) : measurement) {
        const bool modifier = en && unit->suffix == U"in" && inch_modifier(text, suffix + 1, start);
        emit(out, en, with_unit(value, *unit, en, modifier || (whole == "1" && decimal.empty())));
        at = suffix + unit->suffix.size();
        return;
    }
    if (en && scale.spoken) {
        value = join(true, value, scale.spoken);
        at = scale.end;
        const auto scaled_suffix = skip_space(text, at);
        if (const auto* unit = measurement_unit(text, at, scaled_suffix)) {
            value = with_unit(value, *unit, true, false);
            at = scaled_suffix + unit->suffix.size();
        }
        emit(out, true, std::move(value));
        return;
    }
    // An unmarked local price with a conventional fractional part can use RMB subunits.
    const bool unmarked_money = use == NumberUse::money &&
        (!decimal.empty() || label == NumberUse::money);
    if (!en && !dotted && unmarked_money
        && !has_quantity_suffix(text, suffix)) {
        value = currency_value(currencies[0], whole, decimal, scale, false);
        at = scale.end;
        if (sign) value = (sign == U'+' ? "正" : "负") + value;
    }
    if (!en && !sign && decimal.empty() && at < text.size() && text[at] == U'年' && whole.size() == 4)
        value = digit_words(whole, false);
    emit(out, en, std::move(value));
}

// Protect technical notation before evaluating the prose adapter. A short
// window centered on the pair reduces interference from unrelated names.
SymbolIntent prose_slash(std::u32string_view text, size_t at, size_t after) {
    if (!at || after >= text.size()) return SymbolIntent::keep;
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    if (!before || !((han(text[before - 1]) && han(text[after])) ||
        (letter(text[before - 1]) && letter(text[after])))) return SymbolIntent::keep;
    auto tail = after;
    while (tail < text.size() && (letter(text[tail]) || han(text[tail]))) ++tail;
    if (tail < text.size() && (!plain_boundary(text, tail) || text[tail] == U'/' || text[tail] == U'@' ||
        (text[tail] == U'.' && tail + 1 < text.size() && letter(text[tail + 1])))) return SymbolIntent::keep;
    auto start = before;
    while (start && before - start < 32 && !stop(text[start - 1]) && text[start - 1] != U',' &&
           text[start - 1] != U'/' && text[start - 1] != U'.') --start;
    if (start && (text[start - 1] == U'/' || text[start - 1] == U'\\')) return SymbolIntent::keep;
    const auto prefix = text.substr(start, before - start);
    for (const auto word : {U"路径", U"路徑", U"文件", U"目录", U"目錄", U"網址", U"网址", U"单位", U"單位",
                            U"输入", U"輸入", U"照抄", U"代码", U"地址", U"逐字"})
        if (prefix.find(word) != prefix.npos) return SymbolIntent::keep;
    bool choice = false;
    bool indirect = false;
    for (auto pos = start; pos < before; ++pos) {
        if (pos > start && letter(text[pos - 1])) continue;
        if (matches(text, pos, U"want to ") || matches(text, pos, U"like to ") ||
            matches(text, pos, U"like the ") || matches(text, pos, U"want the ")) indirect = true;
        for (const std::u32string_view field : {U"path", U"folder", U"directory", U"file", U"link",
                U"url", U"code", U"token", U"username", U"account", U"identifier", U"password", U"address"}) {
            const auto end = pos + field.size();
            if (end < before && (blank(text[end]) || text[end] == U':' || text[end] == U'=') &&
                matches(text, pos, field)) return SymbolIntent::keep;
        }
        for (auto cue : {U"type ", U"spell ", U"literal", U"unit ", U"copy ", U"open ", U"keyboard ",
                         U"go to ", U"route ", U"input ", U"enter ", U"navigate ", U"access "})
            if (pos + std::u32string_view(cue).size() < before && matches(text, pos, cue)) return SymbolIntent::keep;
        for (auto cue : {U"选", U"選", U"喜欢", U"喜歡", U"回答", U"回复", U"回覆", U"确认", U"偏好",
                         U"想要", U"显示", U"勾选", U"choose ", U"select ", U"pick ", U"options ", U"either ",
                         U"reply ", U"answer ", U"prefer ", U"like ", U"want ", U"whether ", U"respond "})
            if (matches(text, pos, cue)) choice = true;
    }
    const bool english = letter(text[after]);
    auto left = before;
    while (left && letter(text[left - 1])) --left;
    if (english && left && !blank(text[left - 1]) && text[left - 1] != U'(') return SymbolIntent::keep;
    const auto next = skip_space(text, tail);
    if (next < text.size() && (text[next] == U'/' || matches(text, next, U"literally"))) return SymbolIntent::keep;
    if (english) {
        const auto command = next < text.size() && text[next] == U',' ? skip_space(text, next + 1) : next;
        for (const auto cue : {U"as written", U"exactly as written", U"as a path", U"as a filename",
                               U"as a code", U"read it literally", U"spell it out"})
            if (matches(text, command, cue)) return SymbolIntent::keep;
        // In questions the alternatives can follow a comma or a colon.
        auto gap = left;
        while (gap && blank(text[gap - 1])) --gap;
        if (gap && (text[gap - 1] == U',' || text[gap - 1] == U':')) {
            --gap;
            while (gap && blank(text[gap - 1])) --gap;
            for (const auto cue : {U"prefer", U"choose", U"select", U"pick"})
                if (ends_with_word(text, gap, cue)) choice = true;
        }
    }
    if (english && before - left == 3 && tail - after == 2 &&
        matches(text, left, U"and") && matches(text, after, U"or"))
        return left == skip_space(text, 0) && next == text.size() ? SymbolIntent::keep : SymbolIntent::punctuation;
    if (english) {
        for (auto i = left + 1; i < tail; ++i)
            if (i != after && upper_letter(text[i])) return SymbolIntent::keep;
    } else if (!choice || text[after] == U'键' || text[after] == U'鍵') return SymbolIntent::keep;
    if (choice && !indirect && classify_symbol(text, at, at + 1, 1.f) == SymbolIntent::choice) return SymbolIntent::choice;
    if (!english)
        return classify_prose_slash(text, at) == SymbolIntent::choice ? SymbolIntent::choice : SymbolIntent::keep;
    if (before - left < 2 || tail - after < 2 || (left == skip_space(text, 0) && next == text.size()))
        return SymbolIntent::keep;
    const auto role = classify_prose_slash(text, at);
    const auto pair = classify_prose_slash(text.substr(left, tail - left), at - left);
    // Title spacing and neighboring capitals distinguish a publication
    // separator from a literal path.
    const bool spaced = before < at && after > at + 1;
    bool heading = false;
    if (spaced && !choice && upper_letter(text[left]) && upper_letter(text[after])) {
        auto prev = left;
        while (prev && blank(text[prev - 1])) --prev;
        const auto end = prev;
        while (prev && letter(text[prev - 1])) --prev;
        heading = (end > prev + 1 && upper_letter(text[prev])) ||
            (next < text.size() && upper_letter(text[next]));
    }
    const auto reading = classify_slash_role(text.substr(left, before - left),
                                             text.substr(after, tail - after), pair, heading);
    if (reading == SlashRole::compound)
        return choice && !indirect ? SymbolIntent::choice : SymbolIntent::punctuation;
    if (reading == SlashRole::heading) return SymbolIntent::layout;
    const bool pronoun = before - left == 3 && matches(text, left, U"his") && tail - after == 3 &&
                         matches(text, after, U"her");
    if ((choice || pronoun) && (role == SymbolIntent::choice || pair == SymbolIntent::choice))
        return SymbolIntent::choice;
    if (pair == SymbolIntent::punctuation) return pair;
    if (role == SymbolIntent::punctuation && spaced) return role;
    return SymbolIntent::keep;
}

bool named_dash(std::u32string_view text, size_t& at, size_t previous, char32_t glyph, TextLocale locale,
                std::vector<TextUnit>& out) {
    if (!at || text[at - 1] == text[at]) return false;
    auto end = at + 1;
    // Chinese uses a pair of em dashes for one punctuation mark.
    if (glyph == U'—' && end < text.size() && text[end] == glyph) ++end;
    if (end < text.size() && text[end] == text[at]) return false;
    size_t left = at, right = end;
    if (end < text.size() && ((text[at - 1] == U'“' && text[end] == U'”') ||
        ((text[at - 1] == U'"' || text[at - 1] == U'\'') && text[end] == text[at - 1]))) {
        --left;
        ++right;
    }
    auto before = left;
    while (before && blank(text[before - 1])) --before;
    const auto after = skip_space(text, right);
    if (!before || digit(text[before - 1]) || (after < text.size() && digit(text[after])) ||
        (after + 1 < text.size() && text[after] == U'.' && digit(text[after + 1])) ||
        (before == left && letter(text[before - 1]))) return false;
    // Restrict the learned decision to editing contexts. Ordinary dashes
    // between prose fragments and numeric ranges keep their existing paths.
    auto verb = before;
    if (ends_with_word(text, before, U"an")) verb -= 2;
    else if (ends_with_word(text, before, U"a")) --verb;
    while (verb && blank(text[verb - 1])) --verb;
    size_t action = verb;
    for (const std::u32string_view cue : {U"use", U"使用", U"填写", U"type", U"enter", U"insert", U"paste", U"copy", U"write", U"print",
            U"add", U"remove", U"delete", U"press", U"input", U"replace", U"the literal", U"the symbol",
            U"the character", U"输入", U"键入", U"打出", U"敲入", U"填入", U"复制", U"插入", U"删除",
            U"添加", U"粘贴", U"按下", U"请按", U"输出", U"打印", U"写下", U"写出", U"符号", U"字符"}) {
        if (ends_with_word(text, verb, cue)) { action -= cue.size(); break; }
    }
    const bool editing = action < verb;
    const auto word = [&](std::u32string_view w) {
        return matches(text, after, w) && (after + w.size() == text.size() || !letter(text[after + w.size()]));
    };
    const bool key = (matches(text, after, U"键") && !matches(text, after, U"键盘") &&
                      (editing || ends_with_word(text, before, U"或") || ends_with_word(text, before, U"按"))) ||
                     (ends_with_word(text, before, U"the") && (word(U"key") || word(U"symbol") || word(U"character")));
    // A coordinated second glyph inherits the first decision, but never
    // across a clause boundary, a number or additional prose.
    bool coordinated = false;
    if (previous && before > previous && before - previous <= 8) {
        const auto join = skip_space(text, previous);
        const auto word = text.substr(join, before - join);
        coordinated = word == U"or" || word == U"and" || word == U"或" || word == U"和";
    }
    if (!key && !coordinated) {
        if (!editing) return false;
        if (left == at) {
            auto limit = action;
            while (limit && blank(text[limit - 1])) --limit;
            auto start = limit;
            const bool latin = letter(text[action]);
            if (latin) {
                while (start && limit - start < 18 && letter(text[start - 1])) --start;
            } else if (start && han(text[start - 1])) --start;
            if (!names_dash(text.substr(start, limit - start), latin)) return false;
        }
    }
    const bool english = number_english(text, left, right, locale);
    const char* name = glyph == U'—' ? (english ? "em dash" : "破折号") :
                       glyph == U'–' ? (english ? "en dash" : "短破折号") :
                       glyph == U'−' ? (english ? "minus sign" : "减号") : (english ? "hyphen" : "短横线");
    emit(out, english, name);
    at = end;
    return true;
}

bool normalize_symbol_intent(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    const auto c = text[at];
    const auto past = at + (c == U'/' && at + 1 < text.size() && text[at + 1] == U'/' ? 2 : 1);
    const auto after = skip_space(text, past);
    const bool punctuation = std::u32string_view(U".。,;:!?").find(c) != std::u32string_view::npos;
    if (punctuation && (!at || !blank(text[at - 1]) || after == text.size())) return false;
    if (past < text.size() && (text[past] == c || (c == U'&' && text[past] == U'&'))) return false;
    if (at && (digit(text[at - 1]) || text[at - 1] == c)) return false;
    const bool signed_number = (c == U'-' || c == U'−' || c == U'+') && after > past &&
        after < text.size() && digit(text[after]);
    if (!signed_number && after < text.size() && digit(text[after])) return false;

    bool named = false;
    bool explicit_name = false;
    if (!at || !letter(text[at - 1])) {
        for (const std::u32string_view cue : {U"键", U"按键", U"字符", U"符号", U"按钮", U"key", U"character", U"symbol",
                                               U"button", U"as a symbol", U"as a character", U"on the keyboard",
                                               U"作为", U"作為", U"as the delimiter", U"as a delimiter",
                                               U"as the separator", U"as a separator"}) {
            const auto end = after + cue.size();
            if (matches(text, after, cue) && (end == text.size() || !letter(text[end]))) {
                // A title after a colon, e.g. ": Key Findings", is not a key name.
                if (punctuation && upper_letter(text[after])) continue;
                auto article = at;
                while (article && blank(text[article - 1])) --article;
                explicit_name = ends_with_word(text, article, U"the") &&
                    (cue == U"character" || cue == U"symbol" || cue == U"key");
                named = true;
                break;
            }
        }
        if (!named && after < text.size()) {
            auto before = at;
            while (before && blank(text[before - 1])) --before;
            for (const auto cue : {U"输入", U"键入", U"敲入", U"复制", U"粘贴", U"填入", U"按下", U"请按", U"the literal", U"type", U"enter", U"paste", U"press"}) {
                if (ends_with_word(text, before, cue)) { named = true; break; }
            }
        }
    }
    if (!named && c == U'/' && past == at + 1) {
        const auto role = prose_slash(text, at, after);
        if (role == SymbolIntent::layout) {
            out.push_back({TextKind::punctuation, ","});
            at = past;
            return true;
        }
        if (role == SymbolIntent::choice || role == SymbolIntent::punctuation) {
            const bool english = letter(text[after]);
            if (role == SymbolIntent::choice) emit(out, english, english ? "or" : "或");
            at = past;
            return true;
        }
    }

    if (!named && !signed_number) return false;
    // An instruction after a label is its own clause. A colon is still
    // available to the model when the colon itself is the named character.
    size_t scope = 0;
    if (named) {
        scope = at;
        while (scope && at - scope < 18 && text[scope - 1] != U':') --scope;
    }
    const auto intent = classify_symbol(text.substr(scope), at - scope, past - scope);
    if (named && (explicit_name || intent == SymbolIntent::literal)) {
        const char* en = nullptr;
        const char* zh = nullptr;
        switch (c) {
            case U'.': en = "period"; zh = "点号"; break;
            case U'。': en = "ideographic full stop"; zh = "句号"; break;
            case U',': en = "comma"; zh = "逗号"; break;
            case U';': en = "semicolon"; zh = "分号"; break;
            case U':': en = "colon"; zh = "冒号"; break;
            case U'!': en = "exclamation mark"; zh = "感叹号"; break;
            case U'?': en = "question mark"; zh = "问号"; break;
            case U'=': en = "equals sign"; zh = "等号"; break;
            case U'^': en = "caret"; zh = "脱字符"; break;
            case U'×': en = "multiplication sign"; zh = "乘号"; break;
            case U'-': en = "hyphen"; zh = "短横线"; break;
            case U'−': en = "minus sign"; zh = "减号"; break;
            case U'+': en = "plus sign"; zh = "加号"; break;
            case U'&': en = "ampersand"; zh = "和号"; break;
            case U'/': if (past - at == 2) { en = "double slash"; zh = "双斜杠"; } break;
            default: break;
        }
        if (!en) {
            if (const auto* symbol = spoken_symbol(text.substr(at, past - at), false)) {
                en = symbol->en;
                zh = symbol->zh;
            }
        }
        if (!en) return false;
        const bool english = number_english(text, at, past, locale);
        emit(out, english, english ? en : zh);
        at = past;
        return true;
    }
    if (!signed_number || intent != (c == U'+' ? SymbolIntent::positive : SymbolIntent::negative)) return false;
    auto end = after;
    while (end < text.size() && digit(text[end])) ++end;
    if (end + 1 < text.size() && text[end] == U'.' && digit(text[end + 1])) {
        ++end;
        while (end < text.size() && digit(text[end])) ++end;
    }
    const auto suffix = skip_space(text, end);
    // A separated ASCII dash is also common in tables and model names.
    // Only attach it to a physical quantity in a measurement context.
    if (c == U'-' && at != 0) {
        auto before = at;
        while (before && blank(text[before - 1])) --before;
        if (before && (digit(text[before - 1]) || upper_letter(text[before - 1]))) return false;
        if (suffix == text.size() || text[suffix] == U'%') return false;
    }
    const auto* unit = measurement_unit(text, end, suffix);
    if (!unit && !native_unit_suffix(text, suffix) && !spelled_english_unit(text, suffix)) return false;
    const bool en = number_english(text, at, end, locale);
    emit(out, en, en ? (c == U'+' ? "plus" : "minus") : (c == U'+' ? "正" : "负"));
    at = after;
    normalize_number(text, at, locale, out);
    return true;
}

// Short prefix plus an extension outside the calendar range, or a
// fragment of an ISBN registration group. Keep round ranges like 1-5000
// as intervals. Leave expressions with context to the normal parsers.
bool compact_reference(std::u32string_view text, TextLocale locale, std::vector<TextUnit>& out) {
    if (text.size() < 5 || text.size() > 7) return false;
    const auto dash = text.find(U'-');
    if (dash < 1 || dash > 3) return false;
    const auto prefix = text.substr(0, dash);
    const auto tail = text.substr(dash + 1);
    if (!std::all_of(prefix.begin(), prefix.end(), digit) || !std::all_of(tail.begin(), tail.end(), digit))
        return false;
    const bool isbn = (prefix == U"978" || prefix == U"979") && tail.size() <= 2;
    const bool extension = dash <= 2 && tail.size() == 4 && (tail.front() == U'0' || tail.front() >= U'3');
    if (!isbn && !extension) return false;
    const bool en = locale == TextLocale::english;
    if (extension && tail.front() != U'0' && prefix.front() != U'0' && tail.substr(2) == U"00") {
        emit(out, en, cardinal(ascii(prefix), en) + (en ? " to " : "到") + cardinal(ascii(tail), en));
        return true;
    }
    emit(out, en, en && isbn ? field_cardinal(ascii(prefix)) : digit_words(ascii(prefix), en));
    emit(out, en, en ? "dash" : "横线");
    emit(out, en, digit_words(ascii(tail), en));
    return true;
}

// A whole bare "number - number" field has no adjacent language to
// disambiguate it. Keep labelled cases in the normal score, year, serial
// and math parsers. A long fixed-width tail is common in reference numbers.
bool spaced_numeric_field(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (at != 0 || text.size() > 36) return false;
    auto end = at;
    const auto lhs = scan_digits(text, end);
    if (lhs.empty() || lhs.size() > 12 || end == text.size() || !blank(text[end])) return false;
    const auto dash = skip_space(text, end);
    if (dash + 1 >= text.size() || text[dash] != U'-' || !blank(text[dash + 1])) return false;
    end = skip_space(text, dash + 1);
    const auto rhs = scan_digits(text, end);
    if (rhs.empty() || rhs.size() > 16 || (end != text.size() && !(end + 1 == text.size() && stop(text[end]))))
        return false;
    const bool english = locale == TextLocale::english;
    const bool serial = lhs.size() >= 2 && lhs.size() <= 4 && (rhs.size() > 4 || (rhs.size() > 1 && rhs[0] == '0'));
    if (lhs.size() == 4 && (rhs.size() == 4 || rhs.size() == 2) && year_shape(text.substr(0, 4))) return false;
    emit(out, english, lhs[0] == '0' ? digit_words(lhs, english) :
        english && serial ? field_cardinal(lhs) : cardinal(lhs, english));
    emit(out, english, serial ? (english ? "dash" : "横线") : (english ? "minus" : "减"));
    emit(out, english, serial ? digit_words(rhs, english) : cardinal(rhs, english));
    at = end;
    return true;
}

// Keep digit runs on a keypad distinct from arithmetic. Masked numbers,
// Markdown emphasis and unlabelled products must not become dial strings.
bool keypad_sequence(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    const auto key = [](char32_t c) { return c == U'*' || c == U'#'; };
    if (at && (digit(text[at - 1]) || key(text[at - 1]) || letter(text[at - 1]) ||
               std::u32string_view(U".+-/=_").find(text[at - 1]) != text.npos)) return false;
    auto end = at;
    auto mark = text.npos;
    bool doubled_prefix = false;
    unsigned digits = 0;
    while (end < text.size() && end - at < 40) {
        const auto c = text[end];
        if (digit(c)) ++digits;
        else if (key(c)) {
            if (end > at && c == text[end - 1]) {
                if (end != at + 1 || end + 1 >= text.size() || !digit(text[end + 1])) return false;
                doubled_prefix = true;
            }
            if (mark == text.npos) mark = end;
        } else break;
        ++end;
    }
    if (!digits || mark == text.npos || !plain_boundary(text, end) ||
        (end < text.size() && key(text[end]))) return false;
    const auto tail = skip_space(text, end);
    if (tail < text.size() && std::u32string_view(U"=+-/*×÷^<>").find(text[tail]) != text.npos) return false;
    const bool dial = key(text[at]) && text[end - 1] == U'#';
    // A repeated service prefix needs a terminating hash. Keep Markdown
    // emphasis and masked digit strings on their original paths.
    if (doubled_prefix && !dial) return false;
    if (!dial) {
        constexpr std::u32string_view labels[]{U"dial", U"press", U"keypad", U"password", U"passcode",
            U"pin", U"access code", U"key sequence", U"拨打", U"撥打", U"拨号", U"密码", U"密碼", U"验证码",
            U"按键", U"按下", U"请按", U"键盘输入", U"按键输入"};
        constexpr std::u32string_view entry[]{U"enter", U"type", U"code", U"输入", U"键入", U"輸入", U"按"};
        if (!has_left_label(text, at, labels) && !matches(text, tail, U"on the keypad") &&
            !matches(text, tail, U"on your keypad") &&
            !(has_left_label(text, at, entry) && (text[end - 1] == U'#' ||
              classify_symbol(text, mark, mark + 1) == SymbolIntent::literal))) return false;
    }
    const bool en = number_english(text, at, end, locale);
    while (at < end) {
        if (digit(text[at])) emit(out, en, digit_words(scan_digits(text, at), en));
        else if (text[at++] == U'*') emit(out, en, en ? "asterisk" : "星号");
        else emit(out, en, en ? "hash" : "井号");
    }
    return true;
}

// For "12/34 is your PIN", pass the noun phrase to the symbol model.
// Do not use the number itself, the speaker or the possessive as a cue.
SymbolIntent postfix_pair(std::u32string_view text, size_t tail, char32_t mark) {
    if (tail == text.size()) return SymbolIntent::keep;
    if (letter(text[tail])) {
        for (const std::u32string_view link : {U"is ", U"was ", U"as ", U"will be "}) {
            if (!matches(text, tail, link)) continue;
            auto head = skip_space(text, tail + link.size());
            for (const std::u32string_view det : {U"my ", U"your ", U"our ", U"his ", U"her ", U"their ",
                                                U"the ", U"a ", U"an ", U"its "}) {
                if (!matches(text, head, det)) continue;
                head = skip_space(text, head + det.size());
                break;
            }
            if (head == text.size() || !letter(text[head])) return SymbolIntent::keep;
            // Bound the model to plausible fields. A word such as "number"
            // is only a candidate: rational number and order number differ.
            constexpr std::u32string_view nouns[]{U"number", U"code", U"id", U"identifier", U"pin",
                U"otp", U"key", U"password", U"passcode", U"login", U"username", U"combination",
                U"extension", U"serial", U"sequence"};
            auto end = head;
            bool candidate = false;
            for (int i = 0; i < 2; ++i) {
                if (i) {
                    if (end >= text.size() || text[end] != U' ' || end + 1 >= text.size() ||
                        !letter(text[end + 1])) break;
                    ++end;
                }
                while (end < text.size() && end - head < 24 && letter(text[end])) ++end;
                for (const auto noun : nouns) candidate |= ends_with_word(text, end, noun);
            }
            return candidate ? classify_postfix_pair(mark, text.substr(head, end - head)) : SymbolIntent::keep;
        }
        return SymbolIntent::keep;
    }
    if (text[tail] != U'是' && text[tail] != U'为' && !matches(text, tail, U"作为")) return SymbolIntent::keep;
    auto head = skip_space(text, tail + (text[tail] == U'作' ? 2 : 1));
    for (const std::u32string_view det : {U"我的", U"你的", U"您的", U"他的", U"她的", U"我们的", U"一个", U"个"}) {
        if (matches(text, head, det)) {
            head = skip_space(text, head + det.size());
            break;
        }
    }
    auto end = head;
    while (end < text.size() && end - head < 5 && han(text[end])) ++end;
    const auto phrase = text.substr(head, end - head);
    if (phrase.find_first_of(U"码号令钥数") == phrase.npos) {
        // A ratio or a calculation result has no ID noun. Only allow a
        // confident fraction here, never promote a bare word to a code.
        if (mark != U'/' || (phrase.find_first_of(U"比率值积商") == phrase.npos &&
            phrase.find(U"结果") == phrase.npos)) return SymbolIntent::keep;
        return classify_postfix_pair(mark, phrase) == SymbolIntent::fraction ?
            SymbolIntent::fraction : SymbolIntent::keep;
    }
    return classify_postfix_pair(mark, phrase);
}

// Preserve a preposed device within the symbol model's bounded window.
std::u32string_view instruction_device(std::u32string_view text, size_t head,
                                       std::u32string_view cue, char32_t (&phrase)[16]) {
    auto prior = head - cue.size();
    while (prior && blank(text[prior - 1])) --prior;
    if (prior && text[prior - 1] == U',') {
        --prior;
        while (prior && blank(text[prior - 1])) --prior;
    }
    constexpr std::u32string_view devices[]{
        U"calculator", U"keyboard", U"keypad", U"phone", U"计算器上", U"计算器中",
        U"计算器", U"键盘上", U"键盘", U"手机上", U"按键区", U"计算器里", U"电话上"};
    for (auto device : devices) {
        if (han(cue.front()) != han(device.front()) || !ends_with_word(text, prior, device)) continue;
        if (device.size() + cue.size() + !han(cue.front()) > std::size(phrase)) break;
        auto pos = std::copy(device.begin(), device.end(), phrase);
        if (!han(cue.front())) *pos++ = U' ';
        pos = std::copy(cue.begin(), cue.end(), pos);
        return {phrase, static_cast<size_t>(pos - phrase)};
    }
    return cue;
}

// Limit the learned override to direct instructions or character fields.
// Numeric expressions outside these contexts keep the usual math parser.
SymbolIntent spelled_instruction(std::u32string_view text, size_t label_end, size_t mark, size_t tail) {
    if (han(text[label_end - 1])) {
        if (text[mark] != U'*') return SymbolIntent::keep;
        // Preserve the device name and the action after the two masked
        // operands. A bare request to read a product stays on the math path.
        constexpr std::u32string_view cues[]{
            U"逐字读出", U"逐字念出", U"逐位读出", U"原样输入",
            U"原样复制", U"逐字输入", U"逐字复制", U"原样写下", U"逐字符读出", U"按字符读出",
            U"原样读出", U"输入", U"键入", U"按下", U"按", U"填入", U"敲入", U"输出",
            U"读出", U"念出", U"复制", U"写下", U"写出", U"显示"};
        auto end = tail;
        while (end < text.size() && end - tail < 16 && han(text[end])) ++end;
        for (const auto cue : cues) {
            if (!ends_with_word(text, label_end, cue)) continue;
            char32_t phrase[16];
            const auto expanded = instruction_device(text, label_end, cue, phrase);
            if (expanded.size() <= 2 && end == tail) return SymbolIntent::keep;
            return classify_spelled_pair(expanded, U'*', text.substr(tail, end - tail));
        }
        return SymbolIntent::keep;
    }
    if (ends_with_word(text, label_end, U"are") || ends_with_word(text, label_end, U"was")) {
        label_end -= 3;
        while (label_end && blank(text[label_end - 1])) --label_end;
    }
    constexpr std::u32string_view cues[]{
        U"string", U"characters", U"wildcard", U"spell out", U"literal", U"pattern", U"sequence",
        U"symbols", U"text", U"type out", U"token", U"substring", U"say", U"read", U"write", U"type",
        U"enter", U"copy", U"print", U"repeat", U"show", U"input", U"send", U"use", U"record", U"display",
        U"spell", U"pronounce"};
    constexpr std::u32string_view star_actions[]{
        U"press", U"tap", U"key in", U"punch in", U"calculate", U"evaluate", U"compute", U"multiply",
        U"answer", U"result", U"expression", U"fraction", U"equation", U"solve", U"simplify", U"divide"};
    const auto find = [&](const auto& words) -> std::u32string_view {
        for (auto word : words)
            if (ends_with_word(text, label_end, word)) return word;
        return {};
    };
    auto cue = find(cues);
    if (cue.empty() && text[mark] == U'*') cue = find(star_actions);
    if (!cue.empty()) {
        // Keep the object of a coordinated action in the classifier window.
        for (const std::u32string_view link : {U"and then ", U"then ", U"and "}) {
            if (!matches(text, tail, link)) continue;
            const auto action = skip_space(text, tail + link.size());
            for (const auto verb : {U"press ", U"tap ", U"hit ", U"push ", U"select "})
                if (matches(text, action, verb)) tail = action;
            break;
        }
        auto end = tail;
        for (unsigned word = 0; word < 3 && end < text.size() && letter(text[end]); ++word) {
            while (end < text.size() && letter(text[end]) && end - tail < 16) ++end;
            if (end - tail >= 16 || end + 1 >= text.size() || !blank(text[end]) || !letter(text[end + 1])) break;
            if (word < 2) ++end;
        }
        char32_t phrase[16];
        const auto expanded = text[mark] == U'*' ? instruction_device(text, label_end, cue, phrase) : cue;
        return classify_spelled_pair(expanded, text[mark], text.substr(tail, end - tail));
    }
    return SymbolIntent::keep;
}

// Only route explicit instructions. Ordinary ranges, dates and grouped
// phone numbers must retain their existing parsers.
bool dash_command(std::u32string_view text, size_t& at, size_t mark, size_t end, size_t tail,
                  TextLocale locale, std::vector<TextUnit>& out) {
    if (!at || mark - at > 8 || end - mark > 9) return false;
    const auto head = field_label_end(text, at);
    constexpr std::u32string_view dictation[]{
        U"spell out", U"spell", U"string", U"characters", U"symbols", U"literal", U"pattern",
        U"逐字读出", U"原样输入", U"逐字输入", U"逐字符输入", U"逐字朗读", U"照抄", U"逐字念出",
        U"逐字符读出", U"逐位读出"};
    constexpr std::u32string_view actions[]{
        U"enter", U"type", U"press", U"write", U"read", U"say", U"show", U"copy", U"input",
        U"print", U"repeat", U"display", U"record", U"use", U"send", U"输入", U"键入",
        U"按下", U"读出", U"朗读", U"读", U"写出", U"写下", U"复制", U"显示", U"念出", U"填入"};
    const auto find_cue = [&](const auto& words) -> std::u32string_view {
        for (auto word : words)
            if (ends_with_word(text, head, word)) return word;
        return {};
    };
    auto cue = find_cue(dictation);
    bool standalone = !cue.empty();
    if (!standalone) cue = find_cue(actions);
    if (cue.empty() && (tail == text.size() || stop(text[tail]) || text[tail] == U',' || text[tail] == U';')) {
        // For complete fields only, distinguish literal separators from
        // subtraction and conventional grouping (e.g. telephone numbers).
        constexpr std::u32string_view labels[]{
            U"password", U"passcode", U"pin", U"otp", U"token", U"access code", U"security code", U"serial number", U"serial",
            U"identifier", U"device id", U"user id", U"key sequence", U"phone number",
            U"telephone number", U"mobile number", U"fax number", U"page number",
            U"score", U"range", U"period", U"subtract", U"compute", U"evaluate", U"calculate",
            U"密码", U"口令", U"验证码", U"取件码", U"序列号", U"设备编号", U"产品编号", U"编号", U"识别码",
            U"门禁码", U"激活码", U"电话", U"手机号码", U"电话号码", U"联系电话", U"区间", U"范围",
            U"比分", U"页码", U"计算", U"求差", U"口算", U"算出"};
        cue = find_cue(labels);
        // A year span after a generic 编号 keeps its established grouped reading.
        if (cue == U"编号" && mark - at == 4 && end - mark == 5 &&
            year_shape(text.substr(at, 4)) && year_shape(text.substr(mark + 1, 4))) return false;
        standalone = true;
    }
    if (cue.empty()) return false;
    // Pass the actual number end so "in" can be a preposition.
    if (native_unit_suffix(text, tail) || measurement_unit(text, end, tail) ||
        spelled_english_unit(text, tail)) return false;
    char32_t phrase[16];
    const auto expanded = instruction_device(text, head, cue, phrase);
    if (expanded.size() > cue.size()) standalone = true;
    cue = expanded;
    // Ordinary action verbs can precede arbitrary counted nouns. Only
    // project a following instruction phrase into the classifier.
    if (!standalone) {
        if (tail == text.size()) return false;
        if (han(cue.front())) {
            if (std::u32string_view(U"作原逐按并到在求的然再后接").find(text[tail]) == text.npos)
                return false;
        } else {
            constexpr std::u32string_view links[]{
                U"as", U"on", U"into", U"in", U"and", U"then", U"using", U"with", U"for",
                U"to", U"literally", U"verbatim", U"unchanged", U"exactly", U"character", U"one",
                U"symbol", U"digit", U"letter", U"key"};
            if (std::none_of(std::begin(links), std::end(links), [&](auto link) {
                return matches(text, tail, link) &&
                       (tail + link.size() == text.size() || !letter(text[tail + link.size()]));
            })) return false;
        }
    }
    // Retain the device noun in the fixed-size window, even with
    // articles and modifiers ("on the numeric keypad").
    auto context = text.substr(tail);
    if (letter(cue.front())) {
        for (std::u32string_view prep : {U"on ", U"in ", U"with ", U"into ", U"using "}) {
            if (!matches(text, tail, prep)) continue;
            auto next = skip_space(text, tail + prep.size());
            for (std::u32string_view det : {U"the ", U"a ", U"your ", U"my ", U"this "}) {
                if (matches(text, next, det)) { next = skip_space(text, next + det.size()); break; }
            }
            for (std::u32string_view modifier : {U"numeric ", U"digital ", U"pocket ", U"virtual "}) {
                if (!matches(text, next, modifier)) continue;
                const auto noun = skip_space(text, next + modifier.size());
                for (std::u32string_view device : {U"keypad", U"keyboard", U"calculator", U"phone"})
                    if (matches(text, noun, device) &&
                        (noun + device.size() == text.size() || !letter(text[noun + device.size()])))
                        context = text.substr(noun, device.size());
            }
            break;
        }
    }
    const auto intent = classify_dash_command(cue, context);
    if (intent == SymbolIntent::keep) return false;
    const bool en = number_english(text, at, end, locale);
    const auto left = ascii(text.substr(at, mark - at));
    const auto right = ascii(text.substr(mark + 1, end - mark - 1));
    if (intent == SymbolIntent::code) {
        emit(out, en, digit_words(left, en));
        emit(out, en, en ? "dash" : "横线");
        emit(out, en, digit_words(right, en));
    } else {
        if ((left.size() > 1 && left.front() == '0') || (right.size() > 1 && right.front() == '0'))
            return false;
        emit(out, en, cardinal(left, en) + (en ? " minus " : "减") + cardinal(right, en));
    }
    at = end;
    return true;
}

// Check compact numeric pairs only. Leave dates, paths and chained expressions
// to their dedicated parsers. The classifier decides if the label denotes an ID.
bool labelled_numeric_pair(std::u32string_view text, size_t& at, TextLocale locale,
                           std::vector<TextUnit>& out, bool& arithmetic) {
    if (at && !blank(text[at - 1]) && !han(text[at - 1]) && text[at - 1] != U':') return false;
    auto mark = at;
    while (mark < text.size() && digit(text[mark])) ++mark;
    if (mark >= text.size() || (text[mark] != U'/' && text[mark] != U'*' && text[mark] != U'-')) return false;
    auto end = mark + 1;
    const auto second = scan_digits(text, end);
    if (second.empty()) return false;
    auto label_end = field_label_end(text, at);
    if (ends_with_word(text, label_end, U"was")) {
        const auto before = field_label_end(text, label_end - 3);
        if (ends_with_word(text, before, U"combination")) label_end = before;
    }
    const bool key = text[mark] != U'-' && (ends_with_word(text, label_end, U"key") ||
                                             ends_with_word(text, label_end, U"密钥"));
    const auto pair_end = end;
    // Validate the complete field before emitting anything. Mixed operators
    // and incomplete groups still belong to the ordinary expression parser.
    if (key) {
        for (unsigned groups = 2; end < text.size() && text[end] == text[mark]; ++groups) {
            if (groups >= 8 || mark - at > 8 || second.size() > 8) return false;
            const auto start = ++end;
            while (end < text.size() && digit(text[end]) && end - start < 8) ++end;
            if (end == start) return false;
        }
    }
    if (!plain_boundary(text, end)) return false;
    const auto tail = skip_space(text, end);
    if (tail < text.size() && std::u32string_view(U":+-−=*/^<>×÷%#").find(text[tail]) != text.npos) return false;
    if (text[mark] == U'-') return dash_command(text, at, mark, end, tail, locale, out);
    constexpr std::u32string_view fields[]{
        U"id", U"identifier", U"extension", U"code", U"passcode", U"pin", U"password", U"serial", U"token", U"otp",
        U"number", U"combination",
        U"key sequence", U"key", U"密钥", U"编号", U"编码", U"识别码", U"验证码",
        U"序列号", U"工号", U"密码", U"取件码", U"提取码", U"货号", U"分机号", U"流水号", U"单号",
        U"口令", U"激活码", U"查询码", U"门禁码", U"确认码", U"预约号", U"票号", U"登记号", U"零件号"};
    size_t start = 0;
    bool found = false;
    for (const auto label : fields) {
        if (!ends_with_word(text, label_end, label)) continue;
        // A Chinese field name can be glued to an arbitrary owner or heading.
        // Keep English modifiers to distinguish e.g. order and rational numbers.
        if (han(label.front())) start = label_end - label.size();
        found = true;
        break;
    }
    // A qualified token instruction has both an action and a right
    // context. Use the instruction model before the generic ID parser.
    if (found && text[mark] == U'*' && tail < text.size() && letter(text[tail]) &&
        ends_with_word(text, label_end, U"token")) found = false;
    if (found) {
        if (key) {
            // Preserve the modifier in the bounded classifier window even
            // for long keys and when an owner or copula surrounds the label.
            auto begin = label_end - (han(text[label_end - 1]) ? 2 : 3);
            if (!han(text[begin]) && begin && blank(text[begin - 1])) {
                --begin;
                while (begin && label_end - begin < 24 &&
                       (letter(text[begin - 1]) || text[begin - 1] == U'-')) --begin;
            }
            bool known;
            if (!literal_key_field(text.substr(begin, label_end - begin), text[mark], known)) {
                // An unseen modifier may still have an explicit instruction,
                // e.g. "enter your ... key". Never override a known math cue.
                if (known || !begin || !blank(text[begin - 1])) return false;
                const auto det = begin - 1;
                const auto length = ends_with_word(text, det, U"your") ? 4u :
                                    ends_with_word(text, det, U"the") ? 3u : 0u;
                if (!length || det <= length || !blank(text[det - length - 1])) return false;
                const auto stop = det - length - 1;
                auto verb = stop;
                while (verb && letter(text[verb - 1])) --verb;
                if (verb == stop || stop - verb > 12) return false;
                char32_t cue[16];
                text.copy(cue, stop - verb, verb);
                std::copy_n(U" key", 4, cue + (stop - verb));
                if (!literal_key_field({cue, stop - verb + 4}, text[mark], known)) return false;
            }
        } else if (ends_with_word(text, label_end, U"combination")) {
            // Preserve the modifier instead of the copula and digit widths
            // in the symbol model's bounded input, as in train_symbol_ids.
            const auto noun = label_end - 11;
            if (!noun || !blank(text[noun - 1])) return false;
            auto begin = noun - 1;
            while (begin && letter(text[begin - 1]) && noun - begin <= 16) --begin;
            auto context = std::u32string(text.substr(begin, noun - begin - 1));
            if (context.empty()) return false;
            context += U" combo";
            bool known;
            if (!literal_key_field(context, text[mark], known)) return false;
        } else if (!is_identifier_separator(text.substr(start), mark - start)) return false;
    } else {
        const auto intent = postfix_pair(text, tail, text[mark]);
        // A confident mathematical reading must survive a competing digit
        // prediction from the generic number parser (e.g. "12/34是分数").
        if (intent == SymbolIntent::fraction && text[mark] == U'/' && !at && han(text[tail]) &&
            mark <= 3 && second.size() <= 3 && text[at] != U'0' && second[0] != '0' &&
            !number_english(text, at, end, locale)) {
            emit(out, false, cardinal(second, false) + "分之" + cardinal(ascii(text.substr(at, mark)), false));
            at = end;
            return true;
        }
        // "As a code" can describe a result or the original characters.
        // Let the action participate in that decision, preserving the field
        // reading if the instruction model abstains.
        const bool qualified = text[mark] == U'*' && matches(text, tail, U"as ");
        if (intent == SymbolIntent::keep || (intent == SymbolIntent::code && qualified)) {
            const auto reading = label_end && (letter(text[label_end - 1]) || han(text[label_end - 1]))
                ? spelled_instruction(text, label_end, mark, tail) : SymbolIntent::keep;
            // Never lose significant leading zeros to a multiplication override.
            const bool padded = (mark - at > 1 && text[at] == U'0') ||
                                (second.size() > 1 && second.front() == '0');
            arithmetic = !padded && reading == SymbolIntent::multiply;
            if (arithmetic || (reading != SymbolIntent::code && intent != SymbolIntent::code)) return false;
        } else if (intent != SymbolIntent::code) return false;
    }
    const auto first = ascii(text.substr(at, mark - at));
    const bool en = number_english(text, at, end, locale);
    emit(out, en, digit_words(first, en));
    emit(out, en, text[mark] == U'*' ? (en ? "asterisk" : "星号") : (en ? "slash" : "斜杠"));
    emit(out, en, digit_words(second, en));
    for (auto pos = pair_end; pos < end;) {
        emit(out, en, text[pos++] == U'*' ? (en ? "asterisk" : "星号") : (en ? "slash" : "斜杠"));
        emit(out, en, digit_words(scan_digits(text, pos), en));
    }
    at = end;
    return true;
}

bool normalize_symbol_pair(std::u32string_view text, size_t& at, TextLocale locale, std::vector<TextUnit>& out) {
    if (at && (letter(text[at - 1]) || digit(text[at - 1]) ||
        std::u32string_view(U".+−-/*").find(text[at - 1]) != std::u32string_view::npos)) return false;
    auto first_end = at + 1;
    while (first_end < text.size() && digit(text[first_end]) && first_end - at <= 12) ++first_end;
    if (first_end - at > 12) return false;
    const auto mark = skip_space(text, first_end);
    if (mark == text.size() || std::u32string_view(U"-+*/").find(text[mark]) == std::u32string_view::npos)
        return false;
    const auto second_start = skip_space(text, mark + 1);
    auto end = second_start;
    while (end < text.size() && digit(text[end]) && end - second_start <= 12) ++end;
    if (end == second_start || end - second_start > 12 || !plain_boundary(text, end)) return false;
    const auto tail = skip_space(text, end);
    if (tail < text.size() && std::u32string_view(U":+-−=*/^<>×÷%").find(text[tail]) != std::u32string_view::npos)
        return false;
    if (has_quantity_suffix(text, tail) || spelled_english_unit(text, tail)) return false;
    // Keep arithmetic verbs local to this clause and match complete English
    // words. "Divided into 1/12 slices" describes a fraction.
    auto start = at;
    while (start && at - start < 28 && !stop(text[start - 1]) && text[start - 1] != U',' &&
           text[start - 1] != U';') --start;
    const auto cue_in_clause = [&](std::u32string_view cue) {
        for (size_t pos = start; pos + cue.size() <= at; ++pos) {
            if (letter(cue.front()) && pos && letter(text[pos - 1])) continue;
            if (letter(cue.back()) && pos + cue.size() < at && letter(text[pos + cue.size()])) continue;
            if (matches(text, pos, cue)) return true;
        }
        return false;
    };
    const bool wide = first_end - at > 3 || end - second_start > 3;
    if (wide && (!at || (text[mark] != U'-' && text[mark] != U'/'))) return false;
    auto intent = classify_symbol(text, mark, mark + 1);
    if (text[mark] == U'/' && cue_in_clause(U"分数")) intent = SymbolIntent::fraction;
    if (intent == SymbolIntent::score || intent == SymbolIntent::range) {
        // Otherwise a page number, catalog reference or serial can become a range.
        bool labelled = false;
        for (const auto cue : {U"range", U"interval", U"limits", U"bounds", U"pages", U"chapters", U"sections", U"volumes", U"范围", U"区间",
                               U"比分", U"score", U"scored", U"match", U"won", U"final", U"lost"})
            if (cue_in_clause(cue)) { labelled = true; break; }
        if (!labelled) return false;
    }
    if (intent == SymbolIntent::minus || intent == SymbolIntent::plus ||
        intent == SymbolIntent::multiply || intent == SymbolIntent::divide) {
        bool arithmetic = false;
        for (const auto cue : {U"计算", U"求值", U"加法", U"减法", U"乘法", U"除法", U"差值", U"求商", U"求积", U"求差", U"求和", U"口算", U"算一", U"算出",
                               U"compute", U"calculate", U"evaluate", U"solve", U"subtract", U"multiply", U"divide",
                               U"difference", U"quotient", U"product", U"sum", U"division", U"work out"}) {
            if (cue_in_clause(cue)) { arithmetic = true; break; }
        }
        if (!arithmetic) return false;
    }
    const char* en = nullptr;
    const char* zh = nullptr;
    switch (text[mark]) {
        case U'-':
            if (intent == SymbolIntent::minus) { en = " minus "; zh = "减"; }
            if (intent == SymbolIntent::range) { en = " to "; zh = "到"; }
            if (intent == SymbolIntent::score) { en = " to "; zh = "比"; }
            break;
        case U'+': if (intent == SymbolIntent::plus) { en = " plus "; zh = "加"; } break;
        case U'/': if (intent == SymbolIntent::divide) { en = " divided by "; zh = "除以"; } break;
        case U'*': if (intent == SymbolIntent::multiply) { en = " times "; zh = "乘以"; } break;
    }
    const bool fraction = !wide && text[mark] == U'/' && intent == SymbolIntent::fraction &&
        (cue_in_clause(U"分数") || cue_in_clause(U"占") || cue_in_clause(U"值") || cue_in_clause(U"概率") ||
         cue_in_clause(U"完成") || cue_in_clause(U"剩") || cue_in_clause(U"有")) &&
        !number_english(text, at, end, locale) && text[second_start] != U'0';
    if (!en && !fraction) return false;
    const auto first = ascii(text.substr(at, first_end - at));
    const auto second = ascii(text.substr(second_start, end - second_start));
    if ((first.size() > 1 && first.front() == '0') || (second.size() > 1 && second.front() == '0')) return false;
    const bool english = number_english(text, at, end, locale);
    if (fraction) emit(out, false, cardinal(second, false) + "分之" + cardinal(first, false));
    else emit(out, english, cardinal(first, english) + (english ? en : zh) + cardinal(second, english));
    at = end;
    return true;
}

}  // namespace

std::string latin_lookup(std::string_view spelling) {
    std::string result;
    for (size_t i = 0; i < spelling.size();) {
        const auto c = read_scalar(spelling, i);
        if (c >= 0x300 && c <= 0x36f) continue;
        const auto expansion = ligature(c);
        if (!expansion.empty()) result.append(expansion.begin(), expansion.end());
        else {
            const auto base = fold(c);
            if (base < 128) result.push_back(static_cast<char>(base));
        }
    }
    return result;
}

TextLocale locale_from_language(TextLanguage language) {
    if (language == TextLanguage::english) return TextLocale::english;
    if (language == TextLanguage::mandarin) return TextLocale::mandarin;
    return TextLocale::automatic;
}

TextLocale latex_locale(std::string_view before, std::string_view after) {
    std::u32string context;
    const auto add = [&](std::string_view text) {
        for (size_t i = 0; i < text.size();) context.push_back(fold(read_scalar(text, i)));
    };
    add(before);
    const auto from = context.size();
    add(after);
    return locale_from_language(number_language(context, from, from, TextLocale::automatic));
}

TextLocale latex_prose_locale(std::string_view text) {
    // A standalone formula borrows the latest prose language, across sentence boundaries.
    size_t end = text.size();
    const size_t floor = end > 192 ? end - 192 : 0;
    while (end > floor) {
        size_t start = end - 1;
        while (start && (static_cast<unsigned char>(text[start]) & 0xc0) == 0x80) --start;
        const auto c = static_cast<unsigned char>(text[start]);
        if (c >= 0x80) {
            size_t next = start;
            const size_t width = c < 0xc2 ? 0 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : c < 0xf5 ? 4 : 0;
            if (width == end - start && c >= 0xe3 && c <= 0xf4) {
                try {
                    const auto scalar = read_scalar(text, next);
                    if (han(scalar) || (scalar >= 0x20000 && scalar <= 0x323af)) return TextLocale::mandarin;
                } catch (const std::runtime_error&) {
                    // The Markdown filter can pass through arbitrary bytes outside formulas.
                }
            }
        } else if (letter(c)) {
            while (start && letter(static_cast<unsigned char>(text[start - 1]))) --start;
            const bool joined_number = (start && digit(static_cast<unsigned char>(text[start - 1]))) ||
                (end < text.size() && digit(static_cast<unsigned char>(text[end])));
            if (end - start > 1 && !joined_number) {
                size_t left = start;
                while (left && blank(static_cast<unsigned char>(text[left - 1]))) --left;
                if (left && digit(static_cast<unsigned char>(text[left - 1])) && end - start <= 8) {
                    const auto token = text.substr(start, end - start);
                    const std::u32string suffix(token.begin(), token.end());
                    const auto* unit = measurement_unit(suffix, 0, 0);
                    if ((unit && unit->suffix.size() == suffix.size()) || iso_currency(suffix, 0)) {
                        end = start;
                        continue;
                    }
                }
                return TextLocale::english;
            }
        }
        end = start;
    }
    return TextLocale::automatic;
}

// A technical product name immediately preceding a compact version
// number does not by itself establish an English sentence.
bool product_version(std::u32string_view text, size_t& at, std::vector<TextUnit>& out) {
    auto before = at;
    while (before && blank(text[before - 1])) --before;
    if (!before || !letter(text[before - 1])) return false;
    constexpr std::u32string_view platforms[]{U"Android", U"Windows", U"iOS", U"iPadOS", U"macOS",
        U"iPhone", U"Python", U"Java", U"JDK", U"Node.js", U"React", U"Ubuntu", U"Debian",
        U"PostgreSQL", U"MySQL", U"Linux", U"Chromium", U"Chrome", U"Firefox", U"CUDA", U"PyTorch",
        U"TensorFlow", U"GPT", U"PHP", U"Rust", U"OpenSSL", U"Redis", U"Ruby", U"TypeScript"};
    bool product = false;
    for (auto name : platforms) {
        if (lower(name.back()) == lower(text[before - 1]) && ends_with_word(text, before, name)) {
            product = true;
            break;
        }
    }
    if (!product) return false;
    auto end = at;
    std::string spoken;
    for (unsigned count = 0; count < 5; ++count) {
        const auto part = scan_digits(text, end);
        if (part.empty() || part.size() > 4) return false;
        if (count) spoken += "点";
        spoken += cardinal(part, false);
        if (end + 1 >= text.size() || text[end] != U'.' || !digit(text[end + 1])) break;
        ++end;
    }
    if (!plain_boundary(text, end) || (end < text.size() && (digit(text[end]) || text[end] == U'%'))) return false;
    // Require a local Mandarin cue, not punctuation from another sentence.
    auto left = before;
    while (left && !blank(text[left - 1]) && !stop(text[left - 1]) && !han(text[left - 1])) --left;
    auto tail = skip_space(text, end);
    for (std::u32string_view edition : {U"Pro Max", U"Pro", U"Plus", U"Mini", U"Ultra", U"Max"}) {
        if (matches(text, tail, edition) && plain_boundary(text, tail + edition.size())) {
            tail = skip_space(text, tail + edition.size());
            break;
        }
    }
    if (!(left && han(text[left - 1])) && !(tail < text.size() && (han(text[tail]) ||
        (left == 0 && stop(text[tail]) && tail + 1 == text.size())))) return false;
    emit(out, false, std::move(spoken));
    at = end;
    return true;
}

// A short uninterrupted code or tag in Chinese text has no English
// language cue of its own. Exclude English prose, URLs and multiple clauses.
bool mandarin_technical_label(std::u32string_view text) {
    if (text.size() > 96) return false;
    bool attached = false, email = false, tag = false;
    size_t words = 0;
    for (size_t i = 0; i < text.size();) {
        const auto c = text[i++];
        if (han(c) || blank(c)) continue;
        if (stop(c) || c == U',' || c == U';') {
            if (i == text.size()) break;
            if (c != U'.' || (!email && (i < 2 || !digit(text[i - 2]) || !digit(text[i])))) return false;
        } else if (c == U'@') {
            email = i > 1 && i < text.size() && letter(text[i]);
        } else if (c == U'#' && i < text.size() && letter(text[i])) {
            tag = true;
        } else if (letter(c)) {
            const auto begin = i - 1;
            while (i < text.size() && letter(text[i])) ++i;
            if (email) continue;
            if (i < text.size() && digit(text[i])) attached = true;
            if (i - begin >= 2 && ++words > 1) return false;
        }
    }
    return attached || tag || email;
}

std::vector<TextUnit> normalize_text(std::string_view text, TextLocale locale) {
    return normalize_text(text, locale, MarkdownMode::strip);
}

std::vector<TextUnit> normalize_text(std::string_view text, TextLocale locale, MarkdownMode markdown) {
    return normalize_text(text, locale, markdown, LatinMode::ascii);
}

std::vector<TextUnit> normalize_text(std::string_view text, TextLocale locale, MarkdownMode markdown, LatinMode latin) {
    std::string cleaned;
    if (markdown == MarkdownMode::strip) text = strip_markdown(text, cleaned, locale);
    std::u32string input;
    // Keep folded offsets for the structured parsers. Only plain words
    // need the original Latin spelling, including combining marks.
    struct LatinMark { size_t at; char32_t scalar; };
    std::vector<LatinMark> marks;
    std::vector<size_t> en_dashes;
    input.reserve(std::min<size_t>(text.size(), 128) + 3);
    bool has_east_asian = false, has_english = false, has_digits = false, has_vulgar_fractions = false;
    for (size_t i = 0; i < text.size();) {
        const auto scalar = read_scalar(text, i);
        if (scalar < 0x80 && scalar != U'[') {
            has_english = has_english || letter(scalar);
            has_digits = has_digits || digit(scalar);
            input.push_back(scalar);
            continue;
        }
        // Validate a possible IPA span before spelling normalization.
        // Otherwise e.g. the vowel in [ˈkæt] would become two letters.
        if (scalar == U'[') {
            const auto span = text.substr(i - 1, 4 * 258);
            const auto close = span.find(']');
            if (close != span.npos && close >= 3 &&
                (i + close == text.size() || text[i + close] != '(') &&
                !parse_pronunciation(span.substr(0, close + 1)).empty()) {
                const auto end = i + close;
                input.push_back(scalar);
                while (i < end) input.push_back(read_scalar(text, i));
                has_english = true;
                continue;
            }
        }
        if (scalar == U'Å' || scalar == U'Å') {
            auto prev = input.size(), next = i;
            while (prev && blank(input[prev - 1])) --prev;
            if (prev && digit(input[prev - 1]) && (i == text.size() || !letter(fold(read_scalar(text, next))))) {
                input.push_back(U'Å');
                continue;
            }
        }
        if (scalar >= 0x300 && scalar <= 0x36f && !input.empty() && letter(input.back())) {
            if (latin == LatinMode::preserve) marks.push_back({input.size() - 1, scalar});
            continue;
        }
        const auto expansion = ligature(scalar);
        if (!expansion.empty()) {
            if (latin == LatinMode::preserve) marks.push_back({input.size(), scalar});
            has_english = true;
            input.append(expansion);
            continue;
        }
        auto folded = fold(scalar);
        // U+25CB is also a Markdown bullet. Only interpret it as zero
        // inside an ideographic numeral, never as a standalone marker.
        if (scalar == U'○' && !input.empty() && i < text.size()) {
            constexpr std::u32string_view numerals = U"零一二三四五六七八九";
            auto next = i;
            const auto following = fold(read_scalar(text, next));
            if (numerals.find(input.back()) != numerals.npos &&
                (numerals.find(following) != numerals.npos || following == U'○' || following == U'年'))
                folded = U'零';
        }
        if (latin == LatinMode::preserve && scalar < 0x1f00 && scalar != folded && letter(folded))
            marks.push_back({input.size(), scalar});
        has_english = has_english || letter(folded);
        has_digits = has_digits || digit(folded);
        if (scalar == U'–') en_dashes.push_back(input.size());
        has_east_asian = has_east_asian || han(scalar) || (scalar >= 0x3000 && scalar <= 0x303f) ||
            (scalar >= 0xff00 && std::u32string_view(U"，！？；：").find(scalar) != std::u32string_view::npos);
        has_vulgar_fractions = has_vulgar_fractions || (folded >= U'¼' && is_vulgar_fraction(folded));
        if (scalar == 0xfe0e || scalar == 0xfe0f || scalar == 0xfeff || scalar == 0x200e || scalar == 0x200f) continue;
        const auto unit = expanded_unit_character(scalar);
        if (unit.empty()) input.push_back(folded);
        else input.append(unit);
        if ((unit.empty() && scalar != U'K') || i == text.size()) continue;
        auto next = i;
        const auto following = fold(read_scalar(text, next));
        if (!letter(following)) continue;
        const bool hour_suffix = following == U'h' &&
            (unit == U"mA" || unit == U"mW" || unit == U"MW" || unit == U"kW" || unit == U"W") &&
            (next == text.size() || !letter(fold(read_scalar(text, next))));
        if (!hour_suffix) input.push_back(U' ');
    }
    // Keep lookahead local and bounded, including a trailing number or sign.
    input.append(3, U'\0');
    if (locale == TextLocale::automatic && has_east_asian && has_english &&
        (has_digits || input.find_first_of(U"#@") != input.npos) &&
        mandarin_technical_label({input.data(), input.size() - 3})) locale = TextLocale::mandarin;
    // Compact decade headings have a language cue. A spaced s and
    // quantities embedded in a sentence still use the normal unit path.
    if (locale == TextLocale::automatic && has_english && !has_east_asian) {
        const std::u32string_view raw(input.data(), input.size() - 3);
        if ((raw.size() == 5 || (raw.size() == 6 && raw.back() == U'.')) &&
            digit(raw[1]) && digit(raw[2]) && raw[3] == U'0' && raw[4] == U's' &&
            ((raw[0] == U'1' && raw[1] >= U'5') || (raw[0] == U'2' && raw[1] == U'0'))) locale = TextLocale::english;
    }
    // Avoid parsing every word as a possible e-mail or host in ordinary
    // prose. Schemes require :// and bare domains need an alphabetic TLD.
    // A numeric or compass-prefixed coordinate always needs a degree
    // sign. Native direction words and geo: URIs have their own syntax.
    const bool has_degree = input.find(U'°') != input.npos;
    const bool has_dash = input.find(U'-') != input.npos;
    const bool page_dash = has_dash || (has_digits && input.find(U'—') != input.npos);
    const bool slash = input.find(U'/') != input.npos;
    bool electronic = slash && input.find(U"://") != input.npos;
    for (auto dot = input.find(U'.'); !electronic && dot != input.npos; dot = input.find(U'.', dot + 1))
        electronic = dot + 2 < input.size() && ((letter(input[dot + 1]) && letter(input[dot + 2])) ||
            (han(input[dot + 1]) && han(input[dot + 2])));
    const bool has_keys = has_digits && (input.find(U'*') != input.npos || input.find(U'#') != input.npos);
    const bool english_layout = locale == TextLocale::english ||
        (locale == TextLocale::automatic && !has_east_asian && (has_english || !has_digits));
    std::vector<TextUnit> out;
    if (input.size() >= 24) out.reserve(8);
    std::u32string_view previous_name;
    size_t english_number = std::u32string_view::npos;
    size_t page_end = 0;
    SuffixSeries series;
    size_t named_dash_end = 0;
    const auto default_locale = locale;
    size_t english_answer_end = 0;
    for (size_t at = 0; at + 3 < input.size();) {
        const char32_t c = input[at];
        const std::u32string_view text(input.data(), input.size() - 3);
        if (english_layout && at && (digit(c) || c == U'$') &&
            normalize_english_answer(text, at, english_answer_end, out)) continue;
        locale = at < english_answer_end ? TextLocale::english : default_locale;
        if (c == U'[') {
            const auto end = text.substr(at, 258).find(U']');
            if (end != text.npos && end >= 3 && (at + end + 1 == text.size() || text[at + end + 1] != U'(')) {
                std::string transcription;
                for (const auto ch : text.substr(at, end + 1)) transcription += utf8(ch);
                if (!parse_pronunciation(transcription).empty()) {
                    out.push_back({TextKind::pronunciation, std::move(transcription)});
                    at += end + 1;
                    continue;
                }
            }
        }
        if (locale != TextLocale::english && (lower(c) == U'n' || lower(c) == U'o') &&
            mandarin_music_number(text, at, out)) continue;
        // Isolated phonetic letters cannot be sent to the ASCII lexicon.
        // Keep a few common character names and spell other code points
        // instead of silently dropping a stand-alone letter.
        if (c >= 0x180 && c <= 0x2af && (!at || !letter(text[at - 1])) && !letter(input[at + 1])) {
            if (c == U'ƛ') emit(out, true, "lambda with stroke");
            else if (c == U'ɧ') emit(out, true, "heng with hook");
            else if (c == U'ə') emit(out, true, "schwa");
            else if (c == U'ʃ') emit(out, true, "esh");
            else if (c == U'ʒ') emit(out, true, "ezh");
            else {
                emit(out, true, "U plus");
                for (unsigned shift : {12, 8, 4, 0}) {
                    const auto hex = (c >> shift) & 15;
                    emit(out, true, hex < 10 ? en_small[hex] : utf8(U'A' + hex - 10));
                }
            }
            ++at;
            continue;
        }
        // An explicitly named HTML element is not a pair of comparisons.
        if (c == U'<' && english_layout && letter(input[at + 1])) {
            auto end = at + 1;
            while (end < text.size() && end - at <= 16 && (letter(text[end]) || digit(text[end]))) ++end;
            constexpr std::u32string_view tags[]{U"tag", U"element", U"html", U"opening tag", U"start tag"};
            if (end < text.size() && text[end] == U'>' && has_left_label(text, at, tags)) {
                emit(out, true, ascii(text.substr(at + 1, end - at - 1)));
                at = end + 1;
                continue;
            }
        }
        bool arithmetic = false;
        if ((has_keys || slash || has_dash) && digit(c) && labelled_numeric_pair(text, at, locale, out, arithmetic)) continue;
        // The explicit key name already supplies the suffix in 星号键 / 井号键.
        if ((c == U'*' || c == U'#') && (matches(text, at + 1, U"号键") || matches(text, at + 1, U"號鍵"))) {
            emit(out, false, c == U'*' ? "星号" : "井号");
            at += 2;
            continue;
        }
        if (has_keys && !arithmetic && (digit(c) || c == U'*' || c == U'#') && keypad_sequence(text, at, locale, out)) continue;
        if (letter(c) && spoken_hardware(text, at, !has_east_asian || locale == TextLocale::english, out)) continue;
        if (has_east_asian && locale != TextLocale::english &&
            (digit(c) || (letter(c) && (digit(input[at + 1]) || blank(input[at + 1])))) &&
            normalize_local_number(text, at, out)) continue;
        const bool year_candidate = (c == U'1' || (c == U'2' && input[at + 1] == U'0')) &&
            digit(input[at + 1]) && digit(input[at + 2]) && digit(input[at + 3]);
        auto range_mark = en_dashes.end();
        if (!en_dashes.empty() && (digit(c) || c == U'+' || c == U'-' || c == U'−' || c == U'.' || c == U'负' ||
                                   (has_vulgar_fractions && is_vulgar_fraction(c)))) {
            range_mark = std::upper_bound(en_dashes.begin(), en_dashes.end(), at);
            if (range_mark != en_dashes.end() && *range_mark - at <= 32 &&
                (has_vulgar_fractions || text.substr(at, *range_mark - at + 16).find(U'/') != text.npos) &&
                fractional_interval(text, at, *range_mark, locale, out)) continue;
        }
        if (locale != TextLocale::mandarin && (upper_letter(c) || (c >= U'1' && c <= U'3' && blank(input[at + 1]))) &&
            scripture_reference(text, at, out)) continue;
        if ((c >= U'A' && c <= U'G' && normalize_music_note(text, at, locale, out)) ||
            ((c == U'I' || c == U'V') && (!letter(input[at + 1]) || input[at + 1] == U'I' || input[at + 1] == U'V') &&
             normalize_chord_progression(text, at, locale, out)) ||
            ((c == U'♩' || c == U'♪') && normalize_music_tempo(text, at, locale, out)) ||
            (digit(c) && (input[at + 1] == U'/' || input[at + 2] == U'/') &&
             normalize_music_meter(text, at, locale, out))) continue;
        if ((digit(c) || c == U'#') && normalize_document_code(text, at, locale, out)) continue;
        if (english_layout && digit(c) && (english_legal_section(text, at, out) ||
            (page_dash && (english_citation_pages(text, at, out) || contextual_dash_amount(text, at, out))))) continue;
        if (locale != TextLocale::mandarin &&
            ((lower(c) == U'a' && lower(input[at + 1]) == U'p') ||
             (lower(c) == U'b' && (lower(input[at + 1]) == U'l' || lower(input[at + 1]) == U'u')) ||
             (lower(c) == U's' && lower(input[at + 1]) == U't')) && english_address_unit(text, at, out)) continue;
        // Plural alphanumeric labels (W2s, A320s) are not second counts.
        if (!at && english_layout && upper_letter(c) && text.size() >= 3 && text.size() <= 5 &&
            text.back() == U's' && std::all_of(text.begin() + 1, text.end() - 1, digit)) {
            emit_identifier(out, text, true);
            break;
        }
        if (!at && digit(c) && english_layout && text.size() >= 5 && text.size() <= 25) {
            const auto field = text.substr(0, text.size() - stop(text.back()));
            if (letter(field.back()) && standalone_serial(field, out)) {
                at = field.size();
                continue;
            }
        }
        if (digit(c) && lower(input[at + (digit(input[at + 1]) ? 2 : 1)]) == U's') {
            // An explicit definition can change the role suggested by a
            // preceding label ("the entry 4s indicates a delay").
            if (english_layout && (!at || blank(text[at - 1])) && input[at + 1] == U's') {
                const auto role = classify_suffix_definition(text, at, at + 2);
                if (role != DigitSuffix::unknown) {
                    emit(out, true, en_small[c - U'0']);
                    emit(out, true, role == DigitSuffix::literal ? "S" : c == U'1' ? "second" : "seconds");
                    at += 2;
                    continue;
                }
            }
            if (at >= series.end) series = classify_series(text, at, english_layout);
            if (at < series.end) {
                auto end = at;
                const auto digits = scan_digits(text, end);
                if (series.kind == SeriesKind::era) {
                    emit(out, true, decade_words(digits));
                } else if (series.kind == SeriesKind::duration) {
                    emit(out, true, en_cardinal(number(digits)) + (digits == "1" ? " second" : " seconds"));
                } else {
                    const bool en = number_english(text, at, end + 1, locale);
                    emit(out, en, digit_words(digits, en));
                    emit(out, true, "S");
                }
                at = end + 1;
                continue;
            }
        }
        if ((digit(c) || c == U'$') && normalize_field_id(text, at, locale, out)) continue;
        if (digit(c) && numbered_title(text, at, locale, out)) continue;
        if (!english_layout && (digit(c) || c == U'#') && normalize_technology(text, at, out)) continue;
        if (english_layout && digit(c) && (!at || blank(text[at - 1])) &&
            at + 1 < text.size() && lower(text[at + 1]) == U's' &&
            (at + 2 == text.size() || (!letter(text[at + 2]) && !digit(text[at + 2]))) &&
            infer_suffix_role(text, at, at + 2, SuffixRole::product)) {
            emit(out, true, en_cardinal(c - U'0') + " S");
            at += 2;
            continue;
        }
        if (english_layout && digit(c) && (english_sports_age_group(text, at, out) ||
                                         english_number_alternative(text, at, out) ||
                                         english_regnal_citation(text, at, out))) continue;
        // At the start of a title the number classifier has no left
        // context. A named sporting event supplies the calendar evidence.
        if (!at && year_candidate && english_layout && blank(input[4])) {
            const auto next = skip_space(text, 4);
            bool event_title = false;
            for (const std::u32string_view event : {U"Winter Olympics", U"Summer Olympics", U"World Cup"}) {
                const auto end = next + event.size();
                if (text.substr(next, event.size()) == event && (end == text.size() || stop(text[end]) || blank(text[end])))
                    event_title = true;
            }
            if (event_title) {
                emit(out, true, english_year(ascii(text.substr(0, 4))));
                at = next;
                continue;
            }
        }
        if (english_layout && digit(c) && at + 1 < text.size() && text[at + 1] == U's' &&
            (!at || blank(text[at - 1])) &&
            (at + 2 == text.size() || blank(text[at + 2]) || stop(text[at + 2]) ||
             text[at + 2] == U',' || text[at + 2] == U';' || text[at + 2] == U')')) {
            const auto role = classify_digit_suffix(text, at, at + 2);
            if (role == DigitSuffix::literal || role == DigitSuffix::seconds) {
                emit(out, true, en_small[c - U'0']);
                emit(out, true, role == DigitSuffix::literal ? "S" : c == U'1' ? "second" : "seconds");
                at += 2;
                continue;
            }
            if (infer_digit_plural(text, at, at + 2)) {
                constexpr const char* plurals[]{"zeros", "ones", "twos", "threes", "fours",
                                                  "fives", "sixes", "sevens", "eights", "nines"};
                emit(out, true, plurals[c - U'0']);
                at += 2;
                continue;
            }
        }
        if (english_layout && digit(c) && english_short_pair(text, at, out)) continue;
        if (year_candidate && locale != TextLocale::mandarin &&
            (english_journal_citation(text, at, out) || english_year_list(text, at, out) ||
             family_year_pair(text, at, out))) continue;
        // Let explicit year lists and citations consume the complete
        // construction before scoring a single number in prose.
        if (year_candidate && english_layout && (c == U'2' || input[at + 1] >= U'5')) {
            auto before = at;
            while (before && blank(text[before - 1])) --before;
            if (before && text[before - 1] == U':' && archive_boundary(text, at + 4)) {
                const auto archive = archive_heading(text, before);
                if (archive != CalendarMark::unknown) {
                    const auto field = ascii(text.substr(at, 4));
                    emit(out, true, archive == CalendarMark::year ? english_year(field) : en_cardinal(number(field)));
                    at += 4;
                    continue;
                }
            }
            const auto role = classify_edition_year(text, at, at + 4);
            if (role != EditionReading::unknown) {
                const auto field = ascii(text.substr(at, 4));
                emit(out, true, role == EditionReading::year ? english_year(field) :
                                role == EditionReading::digits ? digit_words(field, true) : en_cardinal(number(field)));
                at += 4;
                continue;
            }
        }
        if (has_digits && english_layout && upper_letter(c) && highway_reference(text, at, out)) continue;
        if (has_digits && english_layout && upper_letter(c) && at + 1 < text.size() &&
            (text[at + 1] == U'.' || blank(text[at + 1])) && archive_citation(text, at, out)) continue;
        if ((lower(c) == U'a' || lower(c) == U'b' || lower(c) == U'c') && at + 1 < text.size() && text[at + 1] == U'.' &&
            normalize_prefixed_era(text, at, locale, out)) continue;
        if (english_layout && ((year_candidate && english_decade_span(text, at, out)) ||
                               ((digit(c) || c == U'Q' || c == U'H') && english_fiscal_period(text, at, out)) ||
                               (c == U'4' && english_retirement_plan(text, at, out)) ||
                               ((c == U'\'' || digit(c)) && english_decade(text, at, out)) ||
                               (upper_letter(c) && english_dotted_initialism(text, at, out)) ||
                               ((letter(c) || digit(c)) && normalize_english_passcode(text, at, out)))) continue;
        if (!at && english_layout && upper_letter(c) && text.size() >= 8 && text.size() <= 60 &&
            text.substr(text.size() - 4, 2) == U", " && upper_letter(text.back()) &&
            upper_letter(text[text.size() - 2]) && !upper_letter(text[1]) &&
            text.find(U',') == text.size() - 4) {
            english_address_locality(text, at, out, true);
            if (at) continue;
        }
        if (english_layout && ((digit(c) && english_address(text, at, out)) ||
                               (has_dash && letter(c) && english_weekday_range(text, at, out)) ||
                               (year_candidate && (paired_year_ranges(text, at, out) || english_year_range(text, at, out) ||
                                                   parenthetical_year_alternatives(text, at, out) ||
                                                   marked_calendar_field(text, at, out) ||
                                                   timeline_heading_year(text, at, out) ||
                                                   (page_dash && contextual_dash_years(text, at, out)))) ||
                               (digit(c) && title_article_after_number(text, at, out)) ||
                               ((upper_letter(c) || (c == U'm' && input[at + 1] == U'r') ||
                                 (c == U's' && input[at + 1] == U't') ||
                                 ((c == U'j' || c == U's') && input[at + 1] == U'r') || (c == U'd' && input[at + 1] == U'r') ||
                                 (c == U'p' && input[at + 1] == U'r')) && english_title(text, at, out)) ||
                               ((upper_letter(c) || c == U'v' || c == U'p' ||
                                 (c == U'l' && input[at + 1] == U't') || (c == U'n' && matches(text, at, U"no.")) ||
                                 (c == U'a' && input[at + 1] == U'p') || (c == U'i' && input[at + 1] == U'n')) &&
                                english_abbreviation(text, at, out, english_number, page_end)))) continue;
        if (locale != TextLocale::mandarin && lower(c) == U'l' && english_labelled_coordinate(text, at, out)) continue;
        if (((has_degree && (digit(c) || std::u32string_view(U"NSEW").find(c) != text.npos)) ||
             (has_east_asian && std::u32string_view(U"北南东西東").find(c) != text.npos) ||
             (lower(c) == U'g' && matches(text, at, U"geo:"))) &&
            normalize_coordinate(text, at, locale, out)) continue;
        if (lower(c) == U'c' && (!at || !letter(text[at - 1])) && matches(text, at, U"covid-19") &&
            plain_boundary(text, at + 8) && !(at + 9 < text.size() && text[at + 8] == U'.' && digit(text[at + 9]))) {
            emit(out, true, "covid nineteen");
            at += 8;
            continue;
        }
        if (english_layout && c == U'Δ' && letter(input[at + 1]) &&
            !letter(input[at + 2])) {
            emit(out, true, "delta");
            emit(out, true, utf8(input[at + 1]));
            at += 2;
            if (at + 1 < text.size() && text[at] == U'/' && text[at + 1] == U'Δ') {
                emit(out, true, "over");
                ++at;
            }
            continue;
        }
        if (english_layout && (!at || blank(text[at - 1]))) {
            if (c == U'2' && matches(text, at, U"24/7") && plain_boundary(text, at + 4)) {
                const auto next = skip_space(text, at + 4);
                const auto before = field_label_end(text, at);
                constexpr std::u32string_view availability[]{U"support", U"service", U"access", U"coverage",
                    U"availability", U"monitoring", U"assistance", U"operation"};
                bool continuous = !at && next == text.size();
                for (const auto cue : availability) continuous |= matches(text, next, cue);
                for (const auto cue : {U"open", U"available", U"running", U"operates", U"online", U"work", U"works"})
                    continuous |= ends_with_word(text, before, cue);
                if (continuous) {
                    emit(out, true, "twenty four seven");
                    at += 4;
                    continue;
                }
            }
            if (c == U'A' && matches(text, at, U"A/B ") &&
                (matches(text, at + 4, U"test") || matches(text, at + 4, U"experiment") ||
                 matches(text, at + 4, U"comparison"))) {
                emit(out, true, "A B");
                at += 3;
                continue;
            }
        }
        if (!at && digit(c) && compact_reference(text, locale, out)) break;
        if (!at && digit(c) && text.find(U" - ") != text.npos && spaced_numeric_field(text, at, locale, out)) continue;
        // Resolve frequency notation before a short alphanumeric token can
        // be parsed as a serial. Keep paths and compound IDs (1/f-4s) intact.
        if (english_layout && c == U'1' && text.substr(at, 3) == U"1/f" &&
            (!at || blank(text[at - 1]) || text[at - 1] == U'(')) {
            const auto tail = skip_space(text, at + 3);
            const bool bare = !at && (tail == text.size() || (tail + 1 == text.size() && stop(text[tail])));
            if (bare || (tail > at + 3 && (matches(text, tail, U"noise") || matches(text, tail, U"spectrum")))) {
                emit(out, true, "one per F");
                at += 3;
                continue;
            }
        }
        if (slash && !at && digit(c) && numeric_serial_fields(text, at, locale, out)) continue;
        if (slash && digit(c) && at && (blank(text[at - 1]) || text[at - 1] == U':' ||
            text[at - 1] == U'=' || han(text[at - 1])) && text.substr(at, 48).find(U'/') != text.npos &&
            (normalize_slash_identifier(text, at, locale, out) || normalize_identifier(text, at, locale, out))) continue;
        if (digit(c) && has_east_asian && has_english && locale != TextLocale::english &&
            product_version(text, at, out)) continue;
        if (digit(c) && (normalize_sports_score(text,at,locale,out) ||
                         ((has_east_asian || locale == TextLocale::mandarin) &&
                          normalize_mandarin_meridiem(text,at,locale,out)) ||
                         (has_east_asian && normalize_colloquial_count(text,at,locale,out)) ||
                         normalize_era(text,at,locale,out) ||
                         normalize_mandarin_date(text,at,locale,out) ||
                         normalize_chinese_identifiers(text,at,locale,out) ||
                         (slash && measured_fraction(text, at, locale, out)) ||
                         normalize_symbol_pair(text,at,locale,out) ||
                         normalize_labelled_ratio(text,at,locale,out) ||
                         (slash && normalize_spaced_fraction(text,at,locale,out)))) continue;
        if (slash && (c == U'-' || c == U'−' || c == U'+' || c == U'负') &&
            measured_fraction(text, at, locale, out)) continue;
        if (has_vulgar_fractions && (digit(c) || is_vulgar_fraction(c) || c == U'+' || c == U'-' || c == U'−' || c == U'负')
            && normalize_vulgar_fraction(text, at, out, locale)) continue;
        if ((c==U'-' || c==U'−' || c==U'负') && normalize_signed_fraction(text,at,locale,out)) continue;
        if (slash && (han(c) || letter(c) || c == U'µ') && normalize_rate_label(text, at, locale, out)) continue;
        if (upper_letter(c) && normalize_trade_initialism(text,at,out)) continue;
        if (electronic && (han(c) || letter(c) || digit(c) || c == U'_') && normalize_electronic(text, at, locale, out)) continue;
        if (lower(c) == U'i' && normalize_isbn(text, at, locale, out)) continue;
        // Spell unambiguous standalone initialisms in the exported text too.
        // Leave extensions, contractions, mixed IDs and ambiguous words intact.
        if (english_layout && upper_letter(c) && (!at || blank(text[at - 1]) || text[at - 1] == U'(')) {
            auto end = at + 1;
            while (end < text.size() && end - at < 4 && upper_letter(text[end])) ++end;
            if (end > at + 1 && (end == text.size() || blank(text[end]) || text[end] == U')' ||
                                 text[end] == U',' || stop(text[end]))) {
                constexpr std::u32string_view initials[]{U"PDF", U"ISBN", U"UK", U"BBC", U"TV", U"CD", U"DVD",
                    U"UN", U"IUCN", U"HIV", U"CNN", U"EU", U"CEO", U"USB",
                    U"IRS", U"DEA", U"MRI", U"RNA", U"IDE", U"COO", U"FY", U"MLB"};
                const auto word = text.substr(at, end - at);
                if (std::find(std::begin(initials), std::end(initials), word) != std::end(initials)) {
                    emit_identifier(out, word, true);
                    at = end;
                    continue;
                }
            }
        }
        if (lower(c) == U'v' && normalize_version(text, at, locale, out)) continue;
        if ((upper_letter(c) || digit(c) || c == U'$') && normalize_ticker(text, at, locale, out)) continue;
        if ((digit(c) || upper_letter(c) || han(c) || c == U'#' ||
             (letter(c) && at && (blank(text[at - 1]) || text[at - 1] == U':' || text[at - 1] == U'='))) &&
            normalize_identifier(text, at, locale, out)) continue;
        if (has_dash && has_east_asian && !english_layout && upper_letter(c) && mixed_name(text, at, previous_name, out)) continue;
        if (digit(c) && has_english && normalize_letter_reference(text, at, locale, out)) continue;
        if (english_layout && (c == U'#' || c == U'@') && normalize_social_tag(text, at, out)) continue;
        if (english_layout && c == U'#' && english_rank(text, at, out)) continue;
        if (c == U'S' && normalize_prefixed_serial(text, at, locale, out)) continue;
        if ((upper_letter(c) || c == U'(' || c == U'[') && normalize_formula(text, at, locale, out)) continue;
        if (english_layout && upper_letter(c) && normalize_compact_identifier(text, at, out)) continue;
        if (c == U'-' && prose_dash(text, at, english_layout, out)) continue;
        if ((digit(c) || c == U'.' || c == U'+' || c == U'-' || c == U'−') && normalize_scientific(text, at, locale, out)) continue;
        if (std::u32string_view(U"xyzXYZ").find(c) != std::u32string_view::npos && normalize_scripted_variable(text, at, locale, out)) continue;
        if (((letter(c) && std::u32string_view(U"ivxlcdm").find(lower(c)) != std::u32string_view::npos) ||
             (c >= U'Ⅰ' && c <= U'ⅿ') || c == U'超') && normalize_roman(text, at, locale, out)) continue;
        if (letter(c) && normalize_exchange(text, at, locale, out)) continue;
        if (digit(c) && normalize_exchange_amount(text, at, locale, out)) continue;
        if (!blank(c) && normalize_money(text, at, locale, out)) continue;
        if (letter(c) && (at == 0 || !letter(text[at - 1])) &&
            locale != TextLocale::mandarin && named_date(text, at, out, english_layout)) continue;
        if (english_layout && upper_letter(c) && short_calendar_name(text, at, out)) continue;
        if (locale != TextLocale::mandarin && c >= U'0' && c <= U'3' && day_first_date_range(text, at, out)) continue;
        if (range_mark != en_dashes.end() && (digit(c) || c == U'+' || c == U'-' || c == U'−' || c == U'.') &&
            printed_number_range(text, at, *range_mark, locale, out)) continue;
        if ((digit(c) || c == U'+' || c == U'(') && number_english(text, at, at, locale) &&
            english_structured_number(text, at, locale, out, english_layout)) continue;
        if ((digit(c) || c == U'+' || c == U'(') && locale == TextLocale::automatic && at == skip_space(text, 0) &&
            (english_telephone(text, at, true, out, true) ||
             (english_layout && english_vanity_number(text, at, out)))) continue;
        if (english_layout && digit(c) &&
            (english_hyphenated_measurement(text, at, out) || english_dimensions(text, at, out))) continue;
        if (english_layout && ((upper_letter(c) && english_letter_grade(text, at, out)) ||
            ((letter(c) || digit(c)) && normalize_hyphenated_identifier(text, at, out)))) continue;
        if (english_layout && c == U'-' && at >= 2 && letter(text[at - 1]) && letter(text[at - 2]) &&
            at + 1 < text.size() && digit(text[at + 1])) {
            if (!std::binary_search(en_dashes.begin(), en_dashes.end(), at) && attached_negative(text, at))
                normalize_number(text, at, TextLocale::english, out);
            else
                english_punctuation(text, at++, out);
            continue;
        }
        const bool en_dash = c == U'-' && std::binary_search(en_dashes.begin(), en_dashes.end(), at);
        if ((c == U'—' || c == U'-' || c == U'−') &&
            named_dash(text, at, named_dash_end, en_dash ? U'–' : c, locale, out)) {
            named_dash_end = at;
            continue;
        }
        // A folded en dash is never an ASCII hyphen in an editing command.
        if (!en_dash && std::u32string_view(U"-−+*/&.。\\,;:!?=^×").find(c) != std::u32string_view::npos &&
            normalize_symbol_intent(text, at, locale, out)) continue;
        if ((digit(c) || letter(c) || c == U'(' || c == U'+' || c == U'-' || c == U'−'
             || c == U'|' || c == U'±' || c == U'√' || c == U'∛' || c == U'π' || c == U'∞')
            && normalize_math(text, at, locale, out)) continue;
        const bool sign = c == U'+' || c == U'-' || c == U'−';
        if (digit(c) || (c == U'.' && digit(input[at + 1]))
            || (sign && (digit(input[at + 1]) || (input[at + 1] == U'.' && digit(input[at + 2]))))) {
            bool english_field = at == english_number || at < page_end;
            if (year_candidate && english_layout && locale == TextLocale::automatic &&
                (!at || blank(text[at - 1]) || text[at - 1] == U'(')) {
                const auto comma = skip_space(text, at + 4);
                if (comma < text.size() && text[comma] == U',' &&
                    page_locator(text, skip_space(text, comma + 1)) != text.npos) english_field = true;
            }
            normalize_number(text, at, english_field ? TextLocale::english : locale, out);
            continue;
        }
        if (han(c)) emit(out, false, utf8(c));
        else if (letter(c)) {
            const size_t start = at;
            while (letter(input[at]) || (input[at] == U'\'' && letter(input[at + 1]))) ++at;
            std::string word;
            auto next = start;
            if (!marks.empty()) {
                auto mark = std::lower_bound(marks.begin(), marks.end(), start,
                    [](const LatinMark& m, size_t pos) { return m.at < pos; });
                for (; mark != marks.end() && mark->at < at; ++mark) {
                    const auto c = mark->scalar;
                    const bool combining = c >= 0x300 && c <= 0x36f;
                    const size_t cut = mark->at + combining;
                    while (next < cut) word.push_back(input[next++]);
                    word += utf8(c);
                    if (!combining) next = mark->at + (ligature(c).empty() ? 1 : 2);
                }
            }
            word.append(input.begin() + next, input.begin() + at);
            // Preserve a productive prefix, so re-sign and resign stay distinct.
            if (english_layout && (word == "re" || word == "Re") && input[at] == U'-' &&
                !std::binary_search(en_dashes.begin(), en_dashes.end(), at)) {
                size_t end = at + 1;
                while (end < text.size() && input[end] >= U'a' && input[end] <= U'z') ++end;
                if (end >= at + 4 && (end == text.size() ||
                    (!letter(input[end]) && !digit(input[end]) && input[end] != U'\''))) {
                    word += ascii(text.substr(at, end - at));
                    at = end;
                }
            }
            if ((word == "Wi" || word == "wi" || word == "WI") && matches(input, at, U"-fi")) { word = "wifi"; at += 3; }
            if (english_layout && spell_name(text, start, at, word)) {
                emit_identifier(out, text.substr(start, at - start), true);
                continue;
            }
            if (word == "GPS") word = "G P S";
            emit(out, true, std::move(word));
            continue;
        } else {
            if (english_layout && c == U'\'' && at + 1 < text.size() && lower(text[at + 1]) == U's' &&
                (at + 2 == text.size() || !letter(text[at + 2])) && at && !blank(text[at - 1]) &&
                !out.empty() && out.back().kind == TextKind::english) {
                out.back().text += "'s";
                at += 2;
                continue;
            }
            if (english_layout && text.substr(at, 3) == U"...") {
                const bool left = at && !blank(text[at - 1]);
                out.push_back({TextKind::punctuation, ".", left, true});
                out.push_back({TextKind::silent_punctuation, ".", true, true});
                out.push_back({TextKind::silent_punctuation, ".", true});
                at += 3;
                continue;
            }
            if (english_layout && c == U'§') { emit(out, true, "section"); ++at; continue; }
            const bool abbreviation_period = c == U'.' && (unit_period(text, at) == UnitPeriod::continuation ||
                (english_layout && has_digits && citation_initial(text, at)));
            if (c == U';' && english_layout && has_digits) {
                auto previous = at;
                while (previous && blank(text[previous - 1])) --previous;
                if (previous && text[previous - 1] == U'.' && citation_initial(text, previous - 1)) {
                    out.push_back({TextKind::punctuation, ",", true, false, U';'});
                    ++at;
                    continue;
                }
            }
            if ((english_layout || abbreviation_period) && english_punctuation(text, at, out, abbreviation_period)) {
                ++at;
                continue;
            }
            if (english_layout && std::u32string_view(U"$€₩£¥₹₽₺%").find(c) != text.npos) {
                // In compact symbol strings, say each currency name once.
                // A monetary amount, percentage or ticker was handled above.
                const auto adjacent = [](char32_t ch) {
                    return std::u32string_view(U"$€₩£¥₹₽₺%#").find(ch) != std::u32string_view::npos;
                };
                if ((at && adjacent(text[at - 1])) || adjacent(input[at + 1]) ||
                    (c == U'$' && at && letter(text[at - 1]) && at + 1 == text.size())) {
                    if (const auto* symbol = spoken_symbol(text.substr(at), false)) {
                        // English convention in a list of currency signs is
                        // yen unless the surrounding words indicate CNY.
                        const auto* regional = c == U'¥' ? scoped_currency(text, at, at + 1, c, nullptr) : nullptr;
                        const std::string_view name = c == U'¥' && (!regional || regional->iso == U"jpy")
                            ? "yen" : symbol->en;
                        emit(out, true, std::string(name.substr(0, name.find(" sign"))));
                        ++at;
                        continue;
                    }
                }
            }
            if (const auto* symbol = spoken_symbol(text.substr(at), false)) {
                const bool english = number_english(text, at, at + symbol->text.size(), locale);
                emit(out, english, english ? symbol->en : symbol->zh);
                at += symbol->text.size();
                continue;
            }
            switch (c) {
                case U'、':
                    // Retain the list delimiter in textual exports. SPX
                    // still receives its usual comma pause.
                    out.push_back({TextKind::punctuation, ",", true, true, c});
                    break;
                case U',': case U':': out.push_back({TextKind::punctuation, ","}); break;
                case U'.': case U'。': case U';': case U'\n': case U'…': out.push_back({TextKind::punctuation, "."}); break;
                case U'?': out.push_back({TextKind::punctuation, "?"}); break;
                case U'!': out.push_back({TextKind::punctuation, "!"}); break;
                default: break;
            }
        }
        ++at;
    }
    return out;
}

std::string normalized_text(const std::vector<TextUnit>& units, bool written_punctuation) {
    std::string text;
    bool attach_next = false;
    for (const auto& unit : units) {
        if (unit.kind == TextKind::continuation ||
            (!written_punctuation && unit.kind == TextKind::silent_punctuation)) continue;
        const bool delimiter = unit.written_punctuation == U'、';
        if (!text.empty() && !attach_next && !delimiter && !(written_punctuation && unit.attach_left)) text += ' ';
        if ((written_punctuation || delimiter) && unit.written_punctuation) text += utf8(unit.written_punctuation);
        else text += unit.text;
        attach_next = delimiter || (written_punctuation && unit.attach_right);
    }
    return text;
}

}  // namespace spx_g2p
