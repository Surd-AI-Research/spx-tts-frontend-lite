#include "markdown.h"
#include "latex.h"
#include "symbol_context.h"
#include "text_normalizer.h"
#include "units.h"

#include <algorithm>
#include <array>
#include <set>
#include <stdexcept>
#include <vector>

namespace spx_g2p {
namespace {

using View = std::string_view;

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool digit(char c) { return c >= '0' && c <= '9'; }
bool alnum(char c) {
    return digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool word(char c) { return alnum(c) || static_cast<unsigned char>(c) >= 128; }
bool starts(View line, size_t at, View token) { return line.substr(at, token.size()) == token; }
bool one_of(char c, View choices) { return choices.find(c) != View::npos; }
bool equals_lowercase(View token, View lowercase) {
    return token.size() == lowercase.size() &&
        std::equal(token.begin(), token.end(), lowercase.begin(), [](char c, char lower) {
            return c == lower || (c >= 'A' && c <= 'Z' && c + ('a' - 'A') == lower);
        });
}

size_t skip_space(View text, size_t at) {
    while (at < text.size() && space(text[at])) ++at;
    return at;
}

size_t run_end(View text, size_t at) {
    size_t end = at + 1;
    while (end < text.size() && text[end] == text[at]) ++end;
    return end;
}

bool divider(View line, char marker, size_t minimum) {
    size_t count = 0;
    for (char c : line) {
        if (c == marker) ++count;
        else if (!space(c)) return false;
    }
    return count >= minimum;
}

bool table_separator(View line) {
    if (line.find('|') == View::npos) return false;
    size_t at = skip_space(line, 0);
    if (at < line.size() && line[at] == '|') at = skip_space(line, at + 1);
    bool column = false;
    while (at < line.size()) {
        if (line[at] == ':') ++at;
        const size_t start = at;
        while (at < line.size() && line[at] == '-') ++at;
        if (at - start < 3) return false;
        column = true;
        if (at < line.size() && line[at] == ':') ++at;
        at = skip_space(line, at);
        if (at == line.size()) break;
        if (line[at++] != '|') return false;
        at = skip_space(line, at);
    }
    return column;
}

class Edits {
public:
    explicit Edits(View text) : text_(text) {}

    void erase(size_t first, size_t last) {
        if (first == last) return;
        allocate();
        std::fill(changes_.begin() + first, changes_.begin() + last, erase_byte);
    }

    void comma(size_t at) {
        allocate();
        changes_[at] = ',';
    }

    View apply(std::string& storage) const {
        if (changes_.empty()) return text_;
        std::string result;
        result.reserve(text_.size());
        for (size_t i = 0; i < text_.size(); ++i) {
            if (changes_[i] != erase_byte)
                result.push_back(changes_[i] ? changes_[i] : text_[i]);
        }
        storage = std::move(result);
        return storage;
    }

private:
    void allocate() {
        if (changes_.empty()) changes_.resize(text_.size());
    }

    static constexpr char erase_byte = 1;
    View text_;
    std::vector<char> changes_;
};

size_t bullet_width(View line, size_t at) {
    for (View bullet : {"•", "‣", "▪", "◦", "⁃", "●", "○", "✅", "☑", "🔹", "🔸", "👉"}) {
        if (starts(line, at, bullet)) return bullet.size();
    }
    return 0;
}

size_t ordered_marker_end(View line, size_t at) {
    auto end = at;
    while (end < line.size() && end - at < 9 && digit(line[end])) ++end;
    return end < line.size() && one_of(line[end], ".)") ? end + 1 : at;
}

size_t quote_prefix(View line, size_t at) {
    while (at < line.size() && line[at] == '>') {
        const size_t next = skip_space(line, at + 1);
        // Preserve comparisons such as > 3 and >= 3, but allow quoted ordered lists.
        if (next < line.size() && line[next] == '=') break;
        if (next < line.size() && digit(line[next])) {
            const auto marker = ordered_marker_end(line, next);
            if (marker == next || marker == line.size() || !space(line[marker])) break;
        }
        if (next == at + 1 && next < line.size() && line[next] != '>') break;
        at = next;
    }
    return at;
}

size_t block_prefix(View line, size_t prefix, size_t at, bool& heading) {
    if (at == line.size()) return at == prefix ? 0 : at;

    if (line[at] == '#') {
        const auto end = run_end(line, at);
        if (end - at <= 6 && (end == line.size() || space(line[end]))) {
            heading = true;
            return skip_space(line, end);
        }
    }

    size_t end = at;
    const auto glyph = static_cast<unsigned char>(line[at]) >= 128 ? bullet_width(line, at) : 0;
    if (glyph) {
        end += glyph;
        if (starts(line, end, "\xef\xb8\x8f")) end += 3;  // Emoji variation selector.
    } else if (one_of(line[at], "-+*")) ++end;
    else if (digit(line[at])) end = ordered_marker_end(line, at);
    if (end > at && (glyph || (end < line.size() && space(line[end])))) {
        const auto content = skip_space(line, end);
        if (line[at] == '-' && content < line.size() && digit(line[content])) {
            auto suffix = content;
            while (suffix < line.size() && digit(line[suffix])) ++suffix;
            suffix = skip_space(line, suffix);
            if (starts(line, suffix, "°C") || starts(line, suffix, "℃") || starts(line, suffix, "摄氏度")) {
                const auto bounded = line.substr(at, 100);
                std::u32string window;
                try {
                    for (size_t byte = 0; byte < bounded.size() && window.size() < 20;)
                        window.push_back(read_scalar(bounded, byte));
                } catch (const std::runtime_error&) {
                    // The next stream chunk can complete the last code point.
                }
                if (window.size() > 1 && classify_symbol(window, 0, 1, 2.5f) == SymbolIntent::negative)
                    return at == prefix ? 0 : at;
            }
        }
        at = content;
        if (at + 3 <= line.size() && line[at] == '[' && line[at + 2] == ']' &&
            one_of(line[at + 1], " xX") && (at + 3 == line.size() || space(line[at + 3])))
            at = skip_space(line, at + 3);
        return at;
    }
    return at == prefix ? 0 : at;
}

// Bound speculative scans for incomplete links, HTML tags and inline code in streamed replies.
constexpr auto syntax_bytes = [] {
    std::array<bool, 256> bytes{};
    for (unsigned char ch : View("*_~`[<>#|\\")) bytes[ch] = true;
    return bytes;
}();

bool may_have_markup(View text) {
    for (size_t start = 0; start < text.size();) {
        size_t at = skip_space(text, start);
        if (at == text.size()) break;
        const char first = text[at];
        if (one_of(first, "-+=") || (static_cast<unsigned char>(first) >= 128 && bullet_width(text, at)))
            return true;
        if (digit(first)) {
            const auto end = ordered_marker_end(text, at);
            if (end > at && end < text.size() && space(text[end])) return true;
        }
        for (; at < text.size() && text[at] != '\n'; ++at) {
            if (syntax_bytes[static_cast<unsigned char>(text[at])]) return true;
        }
        start = at + 1;
    }
    return false;
}

constexpr size_t max_inline_span = 1024;

size_t balanced_end(View text, size_t at, char close) {
    const char open = text[at];
    unsigned depth = 1;
    for (size_t i = at + 1; i < text.size() && i - at <= max_inline_span; ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) ++i;
        else if (text[i] == open) ++depth;
        else if (text[i] == close && --depth == 0) return i + 1;
    }
    return at;
}

using References = std::set<std::string, std::less<>>;

std::string reference_key(View name) {
    std::string key;
    bool separated = false;
    for (char c : name) {
        if (space(c)) separated = !key.empty();
        else {
            if (separated) key += ' ';
            key += c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
            separated = false;
        }
    }
    return key;
}

size_t reference_definition(View line) {
    if (line.empty() || line.front() != '[') return 0;
    const auto close = balanced_end(line, 0, ']');
    if (close <= 2 || close >= line.size() || line[close] != ':') return 0;
    const auto start = skip_space(line, close + 1);
    if (start == line.size()) return 0;
    const auto target = line.substr(start);
    if (line[1] == '^' || starts(target, 0, "https://") || starts(target, 0, "http://") ||
        starts(target, 0, "<") || starts(target, 0, "/") ||
        (target.find_first_of(" \t\r") == View::npos && target.find_first_of("./") != View::npos)) return close;
    return 0;
}

size_t link_end(View line, size_t begin, size_t label_end, const References& refs) {
    if (label_end < line.size() && line[label_end] == '[') {
        const auto end = balanced_end(line, label_end, ']');
        if (end == label_end) return label_end;
        const auto label = end == label_end + 2 ? line.substr(begin + 1, label_end - begin - 2)
                                              : line.substr(label_end + 1, end - label_end - 2);
        return refs.count(reference_key(label)) ? end : label_end;
    }
    if (label_end == line.size() || line[label_end] != '(') return label_end;

    // [label](<url> "title") and balanced parentheses within ordinary URLs.
    const size_t limit = std::min(line.size(), label_end + max_inline_span);
    size_t at = skip_space(line.substr(0, limit), label_end + 1);
    unsigned depth = 1;
    char terminator = at < limit && line[at] == '<' ? '>' : '\0';
    if (terminator) ++at;
    for (; at < limit; ++at) {
        const char c = line[at];
        if (c == '\\' && at + 1 < limit) ++at;
        else if (terminator) {
            if (c == terminator) terminator = '\0';
        } else if (c == '(') ++depth;
        else if (c == ')' && --depth == 0) return at + 1;
        else if (one_of(c, "\"'") && at > label_end && space(line[at - 1])) terminator = c;
    }
    return label_end;
}

struct HtmlTag {
    View name;
    size_t begin;
    size_t end;
    bool closing = false;
    bool standalone = false;
    bool line_break = false;
};

bool html_end(View line, size_t start, HtmlTag& tag) {
    const auto window = line.substr(start, max_inline_span);
    const auto close = window.find('>');
    if (close == View::npos) return false;
    auto body = window.substr(1, close - 1);
    const bool autolink = body.find_first_of(" \t\r<>") == View::npos &&
        (starts(body, 0, "https://") || starts(body, 0, "http://") || starts(body, 0, "mailto:") ||
         (body.find('@') != View::npos && body.find('.') != View::npos));
    tag.begin = start;
    tag.end = start + close + 1;
    if (autolink) return true;
    tag.closing = !body.empty() && body.front() == '/';
    if (tag.closing) body.remove_prefix(1);
    // Only recognize known speech annotations. Keep comparisons and
    // unknown angle-bracket text intact, including unmatched opening tags.
    const auto speech = body.substr(0, body.find_first_of(" \t/="));
    for (View known : {"noise", "cough", "breathing", "pausing", "break", "singing", "pitch", "prosody", "speak"}) {
        if (!equals_lowercase(speech, known)) continue;
        tag.name = known;
        tag.standalone = !tag.closing && body.back() == '/';
        tag.line_break = tag.standalone;
        return true;
    }
    const auto name = body.substr(0, body.find_first_of(" \t/"));
    for (View known : {"a", "b", "br", "code", "del", "details", "div", "em", "h1", "h2", "h3",
                       "hr", "i", "img", "kbd", "li", "ol", "p", "pre", "s", "span", "strong",
                       "sub", "summary", "sup", "table", "tbody", "td", "th", "thead", "tr", "u", "ul"}) {
        if (equals_lowercase(name, known)) {
            tag.name = known;
            tag.line_break = known == "br" || known == "hr";
            tag.standalone = tag.line_break || known == "img" || body.back() == '/';
            return true;
        }
    }
    return false;
}

struct OpenTags {
    std::array<HtmlTag, 8> tags{};
    size_t depth = 0;
};

size_t code_end(View line, size_t start, size_t width) {
    const auto view = line.substr(0, std::min(line.size(), start + max_inline_span));
    size_t at = start + width;
    while ((at = view.find('`', at)) != View::npos) {
        const auto end = run_end(line, at);
        if (end - at == width) return at;
        at = end;
    }
    return start;
}

bool inline_markup(View line, size_t offset, bool table, const References& refs, OpenTags& html, Edits& edits, bool& comment) {
    struct Delimiter { char marker; size_t at; size_t width; };
    std::array<Delimiter, 8> pending{};
    size_t depth = 0, label_end = 0, destination_end = 0;
    const auto left_margin = skip_space(line, 0);
    for (size_t at = 0; at < line.size();) {
        const char c = line[at];
        if (comment || starts(line, at, "<!--")) {
            const auto end = line.find("-->", comment ? at : at + 4);
            comment = end == View::npos;
            const auto next = comment ? line.size() : end + 3;
            edits.erase(offset + at, offset + next);
            at = next;
            continue;
        }
        if (destination_end && at >= label_end - 1) {
            at = std::max(at, destination_end);
            destination_end = 0;
            continue;
        }
        if (c == '\\' && (at == 0 || !word(line[at - 1]))) {
            const auto token = line.substr(0, at).find_last_of(" \t\"(");
            const size_t begin = token == View::npos ? 0 : token + 1;
            const bool drive_path = at >= begin + 2 && alnum(line[begin]) && starts(line, begin + 1, ":\\");
            if (drive_path || starts(line, begin, "\\\\")) {
                const auto end = line.find_first_of(" \t\r\"", at);
                at = end == View::npos ? line.size() : end;
                continue;
            }
        }
        if (c == '\\' && at + 1 < line.size() && one_of(line[at + 1], R"(!"#$%&'()*+,-./:;<=>?@[\]^_`{|}~)")) {
            edits.erase(offset + at, offset + at + 1);
            at += 2;
            continue;
        }
        if (c == '`') {
            const auto end = run_end(line, at);
            const auto close = code_end(line, at, end - at);
            if (close != at) {
                edits.erase(offset + at, offset + end);
                edits.erase(offset + close, offset + close + end - at);
                at = close + end - at;
            } else at = end;
            continue;
        }
        if (c == '<') {
            HtmlTag tag{};
            if (html_end(line, at, tag)) {
                if (tag.name.empty()) {
                    edits.erase(offset + at, offset + at + 1);
                    edits.erase(offset + tag.end - 1, offset + tag.end);
                } else if (tag.standalone) {
                    edits.erase(offset + at, offset + tag.end);
                    if (tag.line_break && at && tag.end < line.size()) edits.comma(offset + at);
                } else if (tag.closing && html.depth && html.tags[html.depth - 1].name == tag.name) {
                    const auto opener = html.tags[--html.depth];
                    edits.erase(opener.begin, opener.end);
                    edits.erase(offset + at, offset + tag.end);
                } else if (!tag.closing && html.depth < html.tags.size()) {
                    html.tags[html.depth++] = {tag.name, offset + at, offset + tag.end};
                }
                at = tag.end;
                continue;
            }
        }
        const bool image = c == '!' && starts(line, at + 1, "[");
        if (!destination_end && (c == '[' || image)) {
            const size_t bracket = at + image;
            const size_t close = balanced_end(line, bracket, ']');
            if (close > bracket) {
                const auto end = link_end(line, bracket, close, refs);
                const bool shortcut = !refs.empty() && end == close &&
                    refs.count(reference_key(line.substr(bracket + 1, close - bracket - 2)));
                if (shortcut) {
                    edits.erase(offset + at, offset + bracket + 1);
                    edits.erase(offset + close - 1, offset + close);
                    label_end = destination_end = close;
                    at = bracket + 1;
                    continue;
                }
                if (end > close || starts(line, bracket + 1, "^")) {
                    if (end == close) {
                        edits.erase(offset + at, offset + close);
                        at = close;
                    } else {
                        edits.erase(offset + at, offset + bracket + 1);
                        edits.erase(offset + close - 1, offset + end);
                        label_end = close;
                        destination_end = end;
                        at = bracket + 1;
                    }
                    continue;
                }
            }
        }
        // Keep the URL intact, including underscores and query operators.
        if (c == ':' && starts(line, at, "://")) {
            const auto end = line.find_first_of(" \t\r<>", at + 3);
            auto stop = end == View::npos ? line.size() : end;
            if (depth) {
                while (stop > at + 3 && one_of(line[stop - 1], ".,!?)]\"'")) --stop;
                while (stop > at + 3 && line[stop - 1] == pending[depth - 1].marker) --stop;
            }
            at = stop;
            continue;
        }
        if (c == '|' && table) {
            if (left_margin == at || skip_space(line, at + 1) == line.size())
                edits.erase(offset + at, offset + at + 1);
            else edits.comma(offset + at);
        }
        if (!one_of(c, "*_~")) {
            ++at;
            continue;
        }
        const auto end = run_end(line, at);
        size_t width = end - at;
        const char before = at ? line[at - 1] : ' ';
        const char after = end < line.size() ? line[end] : ' ';
        const bool internal = (digit(before) && digit(after)) ||
            (alnum(before) && alnum(after) && (width == 1 || c != '*'));
        if (width <= 3 && (c != '~' || width == 2) && !internal) {
            size_t used = 0;
            if (!space(before) && (word(before) || !word(after) || (depth && pending[depth - 1].marker == c))) {
                while (depth && pending[depth - 1].marker == c && pending[depth - 1].width <= width) {
                    const auto opener = pending[--depth];
                    edits.erase(offset + opener.at, offset + opener.at + opener.width);
                    edits.erase(offset + at + used, offset + at + used + opener.width);
                    width -= opener.width;
                    used += opener.width;
                }
            }
            if (width && !space(after) && (word(after) || !word(before)) && depth < pending.size())
                pending[depth++] = {c, at + used, width};
        }
        at = end;
    }
    return depth != 0;
}

struct BlockPrefix {
    size_t indent;
    size_t divider_at;
    size_t body;
    size_t lead;
    bool heading;
};

bool thematic_break(View line, size_t at) {
    return at < line.size() && one_of(line[at], "-*_") && divider(line.substr(at), line[at], 3);
}

BlockPrefix inspect_prefix(View line) {
    const auto indent = skip_space(line, 0);
    auto quote = quote_prefix(line, indent);
    bool heading = false;
    auto body = block_prefix(line, indent, quote, heading);
    auto divider_at = quote;
    // A list item can immediately contain another list, block quote, or heading.
    while (body > quote && !heading && body < line.size()) {
        quote = quote_prefix(line, body);
        // Retain the start of a repeated marker run such as "* * *".
        if (quote != body || line[quote] != line[divider_at]) divider_at = quote;
        const auto nested = block_prefix(line, body, quote, heading);
        if (!nested) break;
        body = nested;
    }
    return {indent, divider_at, body, std::max(indent, body), heading};
}

bool consume_fence(View line, const BlockPrefix& prefix, char& fence, size_t& fence_width) {
    const char first = prefix.lead < line.size() ? line[prefix.lead] : '\0';
    const auto end = !prefix.heading && one_of(first, "`~") ? run_end(line, prefix.lead) : prefix.lead;
    const auto width = end - prefix.lead;
    if (fence) {
        if (first == fence && width >= fence_width && skip_space(line, end) == line.size()) fence = '\0';
        return true;
    }
    if (width < 3 || (first == '`' && line.find('`', end) != View::npos)) return false;
    fence = first;
    fence_width = width;
    return true;
}

bool block_divider(View line, const BlockPrefix& prefix, bool previous) {
    return thematic_break(line, prefix.divider_at) ||
           (previous && (divider(line.substr(prefix.lead), '=', 2) || line.substr(prefix.lead) == "-"));
}

// A shortcut/reference link can acquire its destination in a later line.
bool may_need_reference(View line) {
    for (size_t at = line.find('['); at != View::npos; at = line.find('[', at + 1)) {
        if (at && line[at - 1] == '\\') continue;
        const auto end = balanced_end(line, at, ']');
        if (end == at) continue;
        if (starts(line, at + 1, "^") || starts(line, end, ":")) continue;
        if (!starts(line, end, "(")) return true;
        at = end - 1;
    }
    return false;
}

bool sentence_period(View text, size_t at) {
    if (unit_period(text, at) != UnitPeriod::sentence) return false;
    auto start = at;
    while (start && alnum(text[start - 1])) --start;
    if (at - start <= 1 || digit(text[at - 1])) return false;
    const auto token = text.substr(start, at - start);
    // Wait for the word after a calendar abbreviation. Releasing the
    // month alone can leave the day as a separate, language-less number.
    if (token.size() >= 3 && token.size() <= 5) {
        for (const View name : {"jan", "feb", "mar", "apr", "jun", "jul", "aug", "sep", "sept", "oct", "nov",
                                "dec", "mon", "tue", "tues", "wed", "thu", "thur", "thurs", "fri", "sat", "sun"}) {
            if (!equals_lowercase(token, name)) continue;
            const auto next = skip_space(text, at + 1);
            if (next == text.size() || digit(text[next]) || (text[next] >= 'a' && text[next] <= 'z')) return false;
            break;
        }
    }
    for (const View unit : {"apt", "bldg", "ste", "op"}) {
        if (!equals_lowercase(token, unit)) continue;
        auto next = at + 1;
        while (next < text.size() && one_of(text[next], "*_~")) ++next;
        next = skip_space(text, next);
        if (next == text.size() || digit(text[next]) || text[next] == '#') return false;
        break;
    }
    if (token == "no" || token == "NO" ||
        (token.size() <= 7 && token.find_first_not_of("IVXLCDM") == View::npos)) {
        auto previous_end = start;
        while (previous_end && space(text[previous_end - 1])) --previous_end;
        auto previous_start = previous_end;
        while (previous_start && alnum(text[previous_start - 1])) --previous_start;
        const auto previous = text.substr(previous_start, previous_end - previous_start);
        if (token == "no" || token == "NO") {
            for (const View label : {"serial", "case", "docket", "document"}) {
                if (equals_lowercase(previous, label)) return false;
            }
        } else {
            constexpr View monarchs[]{"George", "Henry", "Charles", "Edward", "Elizabeth", "James", "William", "Anne", "Victoria"};
            if (std::find(std::begin(monarchs), std::end(monarchs), previous) == std::end(monarchs)) return true;
            auto count_end = previous_start;
            while (count_end && space(text[count_end - 1])) --count_end;
            auto count_start = count_end;
            while (count_start && digit(text[count_start - 1])) --count_start;
            if (count_start < count_end && count_end - count_start <= 2 &&
                (!count_start || !alnum(text[count_start - 1]))) {
                // Wait for the chapter marker after a possible regnal-year citation.
                const auto next = text.substr(skip_space(text, at + 1));
                for (View field : {"c.", "C.", "chap.", "Chap.", "chapter ", "Chapter "}) {
                    if (starts(next, 0, field) || starts(field, 0, next)) return false;
                }
            }
        }
    }
    for (View title : {"Mr", "Mrs", "Ms", "Dr", "Prof", "Sr", "Jr", "No", "Nos", "etc", "vs", "Fig", "Figs",
                       "Vol", "vol", "pp", "Ch", "St", "Ave", "Rm", "incl", "Incl", "approx", "Approx", "Maj", "Rev", "Mt", "Hon"}) {
        if (title == token) return false;
    }
    return true;
}

struct MathScan {
    size_t consumed;
    bool waiting = false;
};

void remember_prose(View text, TextLocale& prose_locale) {
    const auto observed = latex_prose_locale(text);
    if (observed != TextLocale::automatic) prose_locale = observed;
}

MathScan scan_math(View text, size_t first_line, bool final, std::string* rendered = nullptr,
                   TextLocale locale = TextLocale::automatic, TextLocale* prose_locale = nullptr) {
    size_t copied = 0, prose_start = 0;
    size_t limit = first_line;
    const auto skip_prose = [&](size_t from, size_t to) {
        if (prose_locale) remember_prose(text.substr(prose_start, from - prose_start), *prose_locale);
        prose_start = to;
    };
    for (size_t at = 0; at < limit;) {
        if (starts(text, at, "<!--")) {
            const auto end = text.find("-->", at + 4);
            const auto after = rendered ? (end == View::npos ? text.size() : end + 3) :
                (end == View::npos ? limit : end + 3);
            skip_prose(at, after);
            if (rendered && after > limit) {
                const auto next_line = text.find('\n', after);
                limit = next_line == View::npos ? text.size() : next_line + 1;
            }
            at = after;
            continue;
        }
        const char c = text[at];
        if (c == '<' && prose_locale) {
            HtmlTag tag{};
            if (html_end(text.substr(0, limit), at, tag)) {
                skip_prose(at, tag.end);
                at = tag.end;
                continue;
            }
        }
        if (c == '`') {
            const auto end = run_end(text, at);
            const auto close = code_end(text.substr(0, limit), at, end - at);
            const auto after = close == at ? end : close + end - at;
            skip_prose(at, after);
            at = after;
            continue;
        }
        if (c == ':' && starts(text, at, "://")) {
            const auto end = text.find_first_of(" \t\r\n<>", at + 3);
            const auto after = end == View::npos ? limit : end;
            auto url = at;
            while (url > prose_start && (alnum(text[url - 1]) || one_of(text[url - 1], "+-."))) --url;
            skip_prose(url, after);
            at = after;
            continue;
        }
        if (c == ']' && starts(text, at + 1, "(")) {
            const auto end = link_end(text.substr(0, limit), at, at + 1, {});
            if (end > at + 1) { skip_prose(at + 1, end); at = end; continue; }
        }

        const auto span = latex_span(text, at);
        if (span.wait && !final) return {limit, true};
        if (!span.end) {
            at += c == '\\' && starts(text, at + 1, "$") ? 2 : 1;
            continue;
        }
        if (span.end > limit) {
            const auto end = text.find('\n', span.end);
            if (end == View::npos && !final) return {limit, true};
            limit = end == View::npos ? text.size() : end + 1;
        }
        if (rendered) {
            auto selected = locale;
            if (locale == TextLocale::automatic) {
                const auto before = text.substr(prose_start, at - prose_start);
                const auto after = text.find_first_of("\n$\\`<", span.end);
                selected = latex_locale(before, text.substr(span.end, after - span.end));
                if (selected == TextLocale::automatic && prose_locale) {
                    auto previous = *prose_locale;
                    remember_prose(before, previous);
                    selected = previous;
                }
            }
            const auto reading = speak_latex(span.body, selected == TextLocale::english, span.explicit_delimiter);
            if (!reading.empty()) {
                skip_prose(at, span.end);
                rendered->append(text.substr(copied, at - copied));
                if (at && alnum(text[at - 1])) *rendered += ' ';
                *rendered += reading;
                if (span.end < text.size() && alnum(text[span.end])) *rendered += ' ';
                copied = span.end;
            } else {
                // A dollar sign can be currency immediately before an unrelated formula.
                ++at;
                continue;
            }
        }
        at = span.end;
    }
    if (prose_locale) remember_prose(text.substr(prose_start, limit - prose_start), *prose_locale);
    if (rendered && copied) rendered->append(text.substr(copied, limit - copied));
    return {limit};
}

View expand_math(View text, std::string& expanded, TextLocale locale, TextLocale* prose_locale) {
    if (locale != TextLocale::automatic) prose_locale = nullptr;
    if (!prose_locale && text.find_first_of("$\\") == View::npos) return text;
    char fence = '\0';
    size_t fence_width = 0, start = 0;
    std::string line_output;
    while (start < text.size()) {
        const auto newline = text.find('\n', start);
        const size_t next = newline == View::npos ? text.size() : newline + 1;
        const auto line = text.substr(start, (newline == View::npos ? next : newline) - start);
        const auto prefix = inspect_prefix(line);
        const bool ignored = consume_fence(line, prefix, fence, fence_width) ||
            reference_definition(line.substr(skip_space(line, prefix.body)));
        if (ignored || line.find_first_of(prose_locale ? "$\\`<:]" : "$\\") == View::npos) {
            if (!ignored && prose_locale) remember_prose(line.substr(prefix.body), *prose_locale);
            if (!expanded.empty()) expanded.append(text.substr(start, next - start));
            start = next;
            continue;
        }
        line_output.clear();
        const auto span = scan_math(text.substr(start), next - start, true, &line_output, locale, prose_locale);
        if (!line_output.empty()) {
            if (expanded.empty()) expanded.append(text.substr(0, start));
            expanded += line_output;
        } else if (!expanded.empty()) expanded.append(text.substr(start, span.consumed));
        start += span.consumed;
    }
    return expanded.empty() ? text : View(expanded);
}

// Release stable sentences before the next newline, while keeping uncertain syntax in the buffer.
size_t emit_sentence(View line, bool continued, std::string& output, std::string& storage,
                     TextLocale locale, TextLocale& prose_locale) {
    const auto prefix = inspect_prefix(line);
    if (!continued && prefix.heading) return 0;
    const size_t body = continued ? 0 : prefix.body;
    for (size_t i = body; i < line.size(); ++i) {
        const auto ch = line[i];
        if (!continued && i == prefix.lead && one_of(ch, "`~")) return 0;
        const bool ascii_stop = (ch == '!' || ch == '?' || (ch == '.' && sentence_period(line, i))) &&
            i + 1 < line.size() && (space(line[i + 1]) || one_of(line[i + 1], "*_~"));
        const bool utf8_stop = starts(line, i, "。") || starts(line, i, "！") || starts(line, i, "？");
        if (!ascii_stop && !utf8_stop) continue;
        // A separated stop may be a named key. Keep the cue on its right
        // in the same utterance even when a delta ends at the punctuation.
        if (i > body && space(line[i - 1])) continue;
        auto end = i + (utf8_stop ? 3 : 1);
        // A CJK stop can precede the closing quote of a measurement.
        // Without it, the consumer would treat the inch mark as the end
        // of the quotation. Wait for one more byte only in this case.
        if (utf8_stop && i && (end == line.size() || line[end] == '"')) {
            const auto recent = line.substr(i > 384 ? i - 384 : 0, std::min(i, size_t{384}));
            const auto mark = recent.rfind('"');
            if (mark != View::npos && mark && mark + 1 < recent.size() && digit(recent[mark - 1]) &&
                recent.rfind('"', mark - 1) != View::npos) {
                if (end == line.size()) return 0;
                ++end;
            }
        }
        const auto stop = end;
        while (end < line.size() && one_of(line[end], "*_~")) ++end;
        if (end != stop && end == line.size()) return 0;  // The next delta may extend the delimiter run.
        const auto candidate = line.substr(0, end);
        std::string math;
        auto candidate_locale = prose_locale;
        const auto content = expand_math(candidate.substr(body), math, locale, &candidate_locale);
        if (content.find('$') != View::npos) return 0;
        if (content.find_first_of("`[]<>#|\\") != View::npos) return 0;
        if (content.find_first_of("*_~") == View::npos) {
            output.append(content);
            prose_locale = candidate_locale;
            return end;
        }
        Edits edits(content);
        OpenTags html;
        bool comment = false;
        if (!inline_markup(content, 0, false, {}, html, edits, comment)) {
            output.append(edits.apply(storage));
            prose_locale = candidate_locale;
            return end;
        }
        i = end - 1;
    }
    return 0;
}

size_t after_line(View text, size_t start) {
    const auto end = text.find('\n', start);
    return end == View::npos ? View::npos : end + 1;
}

}  // namespace

static View strip_markdown_plain(View text, std::string& storage) {
    if (!may_have_markup(text)) return text;
    References refs;
    if (text.find("]:") != View::npos) {
        size_t start = 0;
        while (start < text.size()) {
            const auto next = text.find('\n', start);
            auto line = text.substr(start, next == View::npos ? next : next - start);
            line.remove_prefix(skip_space(line, 0));
            const auto close = reference_definition(line);
            if (close && line[1] != '^') refs.insert(reference_key(line.substr(1, close - 2)));
            if (next == View::npos) break;
            start = next + 1;
        }
    }
    Edits edits(text);
    OpenTags html;
    char fence = '\0';
    size_t fence_width = 0;
    bool table = false, comment = false, previous = false;
    for (size_t start = 0; start < text.size();) {
        size_t end = text.find('\n', start);
        const size_t next = end == View::npos ? text.size() : end + 1;
        if (end == View::npos) end = next;
        const auto line = text.substr(start, end - start);
        auto prefix = inspect_prefix(line);
        if (comment) prefix = {prefix.indent, prefix.indent, 0, prefix.indent, false};
        const auto body = prefix.body;
        if (!comment && consume_fence(line, prefix, fence, fence_width)) {
            edits.erase(start, next);
            table = previous = false;
        } else if (!comment && block_divider(line, prefix, previous)) {
            edits.erase(start, next);
            table = previous = false;
        } else if (!comment && table && table_separator(line)) {
            edits.erase(start, next);
        } else {
            const bool has_pipe = line.find('|') != View::npos;
            table = table && has_pipe;
            if (!comment && !table && has_pipe && next < text.size()) {
                const auto after = text.find('\n', next);
                table = table_separator(text.substr(next, after == View::npos ? after : after - next));
            }
            edits.erase(start, start + body);
            auto content = line.substr(body);
            if (!comment && reference_definition(content.substr(skip_space(content, 0)))) {
                edits.erase(start + body, next);
                content = {};
            }
            if (prefix.heading) {
                size_t tail = content.find_last_not_of(" \t\r");
                if (tail != View::npos && content[tail] == '#') {
                    while (tail && content[tail - 1] == '#') --tail;
                    if (!tail || space(content[tail - 1])) {
                        edits.erase(start + body + tail, end);
                        content = content.substr(0, tail);
                    }
                }
            }
            inline_markup(content, start + body, table, refs, html, edits, comment);
            previous = prefix.indent < line.size();
        }
        start = next;
    }
    return edits.apply(storage);
}

static View strip_markdown_context(View text, std::string& storage, TextLocale locale, TextLocale* prose_locale) {
    std::string expanded;
    const auto readable = expand_math(text, expanded, locale, prose_locale);
    const auto stripped = strip_markdown_plain(readable, storage);
    if (stripped.data() == expanded.data() && !expanded.empty()) {
        storage = std::move(expanded);
        return storage;
    }
    return stripped;
}

std::string_view strip_markdown(std::string_view text, std::string& storage, TextLocale locale) {
    auto prose_locale = TextLocale::automatic;
    return strip_markdown_context(text, storage, locale, text.find_first_of("$\\") == View::npos ? nullptr : &prose_locale);
}

std::string MarkdownStream::push(std::string_view bytes) {
    pending_.append(bytes);
    return drain(false);
}

std::string MarkdownStream::finish() {
    auto out = drain(true);
    *this = MarkdownStream{locale_};
    return out;
}

std::string MarkdownStream::drain(bool final) {
    const View text(pending_);
    std::string output, storage;
    size_t start = 0;
    while (start < text.size()) {
        size_t next = after_line(text, start);
        if (next == View::npos && !final) {
            if (!fence_ && !table_) {
                const auto cut = emit_sentence(text.substr(start), continued_, output, storage, locale_, prose_locale_);
                if (cut) {
                    continued_ = previous_ = true;
                    start += cut;
                    continue;
                }
            }
            break;
        }
        const bool newline = next != View::npos;
        if (!newline) next = text.size();
        auto line = text.substr(start, next - start - newline);
        const auto prefix = inspect_prefix(line);
        if (!continued_ && (consume_fence(line, prefix, fence_, fence_width_) ||
                            block_divider(line, prefix, previous_))) {
            table_ = previous_ = false;
            start = next;
            continue;
        }

        if (line.find_first_of("$\\") != View::npos) {
            const auto scan = scan_math(text.substr(start), next - start, final);
            if (scan.waiting) break;
            next = start + scan.consumed;
        }

        const bool has_pipe = line.find('|') != View::npos;
        const bool continuing_table = table_ && has_pipe;
        if (continuing_table || continued_) {
            if (!continuing_table || !table_separator(line)) {
                std::string math;
                const auto raw_end = next - (text[next - 1] == '\n');
                line = expand_math(text.substr(start, raw_end - start), math, locale_, &prose_locale_);
                Edits edits(line);
                OpenTags html;
                bool comment = false;
                const auto body = continued_ ? 0 : prefix.body;
                edits.erase(0, body);
                inline_markup(line.substr(body), body, continuing_table, {}, html, edits, comment);
                output.append(edits.apply(storage));
                if (newline) output += '\n';
            }
            previous_ = previous_ || prefix.indent < line.size();
            continued_ = false;
            start = next;
            continue;
        }

        bool begins_table = false;
        if (has_pipe && newline) {
            const auto after = after_line(text, next);
            if (after == View::npos && !final) break;
            const auto separator = text.substr(next, after == View::npos ? after : after - next);
            begins_table = table_separator(separator);
            if (begins_table) next += separator.size();
        }

        if (!begins_table) {
            // Keep the block together until a cross-line comment or paired tag can be resolved.
            const bool allow_html = line.find('<') != View::npos;
            if (allow_html) {
                OpenTags html;
                bool comment = false;
                size_t from = start;
                while (true) {
                    Edits probe(text.substr(from, next - from));
                    inline_markup(text.substr(from, next - from), 0, false, {}, html, probe, comment);
                    if (!comment && !html.depth) break;
                    if (next == text.size()) break;
                    from = next;
                    next = after_line(text, from);
                    if (next == View::npos) {
                        next = text.size();
                        if (!final) break;
                    }
                }
                if (!final && (comment || html.depth)) break;
            }
            if (may_need_reference(line)) {
                if (!final) break;
                next = text.size();
            }
        }
        output.append(strip_markdown_context(text.substr(start, next - start), storage, locale_, &prose_locale_));
        table_ = begins_table;
        previous_ = prefix.indent < line.size();
        start = next;
    }
    pending_.erase(0, start);
    return output;
}

}  // namespace spx_g2p
