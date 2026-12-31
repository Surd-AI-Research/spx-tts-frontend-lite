#include "latex.h"
#include "text_normalizer.h"

#include <algorithm>
#include <utility>

namespace spx_g2p {
namespace {

using View = std::string_view;
bool digit(char c) { return c >= '0' && c <= '9'; }
bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

bool escaped(View text, size_t at) {
    size_t begin = at;
    while (begin && text[begin - 1] == '\\') --begin;
    return (at - begin) % 2 != 0;
}

struct Word {
    View key;
    View zh;
    View en;
};

struct Phrase {
    std::string speech;
    bool compound = false;
    bool needs_operand = true;
    bool root_scope = false;

    void operand() {
        compound |= !needs_operand;
        needs_operand = false;
    }

    void infix() {
        compound = true;
        needs_operand = true;
    }
};

constexpr Word symbols[] = {
    {"+", "加", "plus"}, {"-", "减", "minus"}, {"−", "减", "minus"},
    {"=", "等于", "equals"}, {"*", "乘以", "times"}, {"/", "除以", "divided by"},
    {"<", "小于", "is less than"}, {">", "大于", "is greater than"},
    {"≤", "小于等于", "is less than or equal to"}, {"≥", "大于等于", "is greater than or equal to"},
    {"×", "乘以", "times"}, {"÷", "除以", "divided by"},
    {",", "逗号", "comma"}, {"!", "阶乘", "factorial"},
};

constexpr Word infix_commands[] = {
    {"times", "乘以", "times"}, {"cdot", "乘以", "times"}, {"div", "除以", "divided by"},
    {"pm", "正负", "plus or minus"}, {"mp", "负正", "minus or plus"},
    {"le", "小于等于", "is less than or equal to"}, {"leq", "小于等于", "is less than or equal to"},
    {"ge", "大于等于", "is greater than or equal to"}, {"geq", "大于等于", "is greater than or equal to"},
    {"ne", "不等于", "does not equal"}, {"neq", "不等于", "does not equal"},
    {"approx", "约等于", "is approximately equal to"},
};

constexpr Word commands[] = {
    {"infty", "无穷大", "infinity"},
    {"alpha", "阿尔法", "alpha"}, {"beta", "贝塔", "beta"}, {"gamma", "伽马", "gamma"},
    {"delta", "德尔塔", "delta"}, {"Delta", "德尔塔", "delta"}, {"theta", "西塔", "theta"},
    {"lambda", "兰姆达", "lambda"}, {"mu", "缪", "mu"}, {"pi", "圆周率", "pi"},
    {"sigma", "西格玛", "sigma"}, {"omega", "欧米伽", "omega"},
    {"sin", "正弦", "sine"}, {"cos", "余弦", "cosine"}, {"tan", "正切", "tangent"},
    {"log", "对数", "log"}, {"ln", "自然对数", "natural log"},
};

class Parser {
public:
    Parser(View text, bool en) : text_(text), en_(en) {}
    std::string parse() {
        Phrase result;
        if (!sequence(result, 0, '\0') || !have_value_) return {};
        return std::move(result.speech);
    }

private:
    View text_;
    bool en_;
    size_t i_ = 0;
    bool have_value_ = false;

    void append(std::string& out, View part) const {
        if (part.empty()) return;
        if (en_ && !out.empty()) out += ' ';
        out += part;
    }

    void say(std::string& out, View zh, View en) const { append(out, en_ ? en : zh); }
    void spaces() { while (i_ < text_.size() && space(text_[i_])) ++i_; }
    char peek() const { return i_ < text_.size() ? text_[i_] : '\0'; }
    bool followed_by_script() const {
        auto next = i_;
        while (next < text_.size() && space(text_[next])) ++next;
        return next < text_.size() && (text_[next] == '^' || text_[next] == '_');
    }

    bool bar(bool closing) {
        if (peek() == '|') {
            ++i_;
            return true;
        }
        for (View token : {View("\\vert"), closing ? View("\\rvert") : View("\\lvert")}) {
            if (text_.substr(i_, token.size()) != token) continue;
            if (i_ + token.size() < text_.size() && letter(text_[i_ + token.size()])) continue;
            i_ += token.size();
            return true;
        }
        return false;
    }

    bool sequence(Phrase& out, unsigned depth, char close) {
        if (depth > 16) return false;
        for (;;) {
            spaces();
            if (close == '|' && bar(true)) return !out.needs_operand;
            if (!peek() || (close && peek() == close)) {
                if (!close) return i_ == text_.size();
                if (peek() != close) return false;
                ++i_;
                return true;
            }
            if (!atom(out, depth)) return false;
        }
    }

    bool group(Phrase& out, unsigned depth, View& raw) {
        spaces();
        const size_t start = i_;
        if (peek() == '{') {
            ++i_;
            if (!sequence(out, depth + 1, '}')) return false;
            raw = text_.substr(start + 1, i_ - start - 2);
        } else {
            if (!peek() || !atom(out, depth + 1, true)) return false;
            raw = text_.substr(start, i_ - start);
        }
        while (!raw.empty() && space(raw.front())) raw.remove_prefix(1);
        while (!raw.empty() && space(raw.back())) raw.remove_suffix(1);
        return !out.speech.empty();
    }

    bool group(Phrase& out, unsigned depth) {
        View raw;
        return group(out, depth, raw);
    }

    void scoped(std::string& out, const Phrase& operand, bool script_base = false) const {
        const bool group = operand.compound || (script_base && operand.root_scope);
        if (group) say(out, "左括号", "open parenthesis");
        append(out, operand.speech);
        if (group) say(out, "右括号", "close parenthesis");
    }

    void speak_number(std::string& out, View digits) {
        append(out, normalized_text(normalize_text(digits, en_ ? TextLocale::english : TextLocale::mandarin,
                                                   MarkdownMode::literal)));
        have_value_ = true;
    }

    bool command(Phrase& phrase, unsigned depth) {
        auto& out = phrase.speech;
        ++i_;
        if (peek() && View(",;:! \\").find(peek()) != View::npos) { ++i_; return true; }
        if (peek() == '%') { ++i_; say(out, "百分号", "percent"); return true; }
        const auto start = i_;
        while (letter(peek())) ++i_;
        const auto name = text_.substr(start, i_ - start);
        if (name == "left" || name == "right") {
            spaces();
            if (peek() == '.') ++i_;
            return true;
        }
        if (name == "quad" || name == "qquad") return true;
        if (name == "frac" || name == "dfrac" || name == "tfrac") {
            Phrase numerator, denominator;
            if (!group(numerator, depth) || !group(denominator, depth)) return false;
            const bool scripted = followed_by_script();
            if (scripted) say(out, "左括号", "open parenthesis");
            if (en_) {
                scoped(out, numerator);
                append(out, "over");
                scoped(out, denominator);
            } else {
                scoped(out, denominator);
                append(out, "分之");
                scoped(out, numerator);
            }
            if (scripted) say(out, "右括号", "close parenthesis");
            phrase.operand();
            phrase.compound |= !scripted;
            return true;
        }
        if (name == "sqrt") {
            Phrase degree, radicand;
            spaces();
            if (peek() == '[') {
                ++i_;
                if (!sequence(degree, depth + 1, ']') || degree.speech.empty()) return false;
            }
            if (!group(radicand, depth)) return false;
            const bool scripted = followed_by_script();
            if (scripted) say(out, "左括号", "open parenthesis");
            if (degree.speech.empty()) say(out, "根号", "square root of");
            else if (en_ && degree.speech == "three") append(out, "cube root of");
            else if (en_) {
                append(out, "root of order");
                scoped(out, degree);
                append(out, "of");
            } else {
                scoped(out, degree);
                append(out, "次方根");
            }
            scoped(out, radicand);
            if (scripted) say(out, "右括号", "close parenthesis");
            phrase.operand();
            phrase.root_scope |= !scripted;
            return true;
        }
        for (const auto& word : infix_commands) {
            if (word.key != name) continue;
            say(out, word.zh, word.en);
            phrase.infix();
            have_value_ = true;
            return true;
        }
        for (const auto& word : commands) {
            if (word.key == name) {
                say(out, word.zh, word.en);
                phrase.operand();
                have_value_ = true;
                return true;
            }
        }
        return false;
    }

    bool atom(Phrase& phrase, unsigned depth, bool single = false) {
        if (depth > 16) return false;
        auto& out = phrase.speech;
        if (bar(false)) {
            Phrase inner;
            if (!sequence(inner, depth + 1, '|')) return false;
            const bool scripted = followed_by_script();
            if (scripted) say(out, "左括号", "open parenthesis");
            if (en_) append(out, "absolute value of");
            scoped(out, inner);
            if (!en_) append(out, "的绝对值");
            if (scripted) say(out, "右括号", "close parenthesis");
            phrase.operand();
            return true;
        }
        const char c = peek();
        if (c == '\\') return command(phrase, depth);
        if (c == '{' || c == '(' || c == '[') {
            ++i_;
            const char close = c == '{' ? '}' : c == '(' ? ')' : ']';
            Phrase inner;
            if (!sequence(inner, depth + 1, close)) return false;
            const bool explicit_group = c != '{';
            const bool scripted = !explicit_group && followed_by_script();
            if (explicit_group) say(out, "左括号", "open parenthesis");
            if (scripted) scoped(out, inner, true);
            else {
                if (!en_ && !out.empty() && !inner.speech.empty() &&
                    letter(out.back()) && letter(inner.speech.front())) out += ' ';
                append(out, inner.speech);
            }
            if (explicit_group) say(out, "右括号", "close parenthesis");
            else if (!scripted) {
                phrase.compound |= inner.compound;
                phrase.root_scope |= inner.root_scope;
            }
            phrase.operand();
            return true;
        }
        if (c == '^' || c == '_') {
            if (out.empty()) return false;
            ++i_;
            Phrase value;
            View raw;
            if (!group(value, depth, raw)) return false;
            if (c == '^' && raw == "2") say(out, "平方", "squared");
            else if (c == '^' && raw == "3") say(out, "立方", "cubed");
            else {
                say(out, c == '_' ? "下标" : "的", c == '_' ? "subscript" : "to the power of");
                scoped(out, value);
                if (c == '^' && !en_) append(out, "次方");
            }
            return true;
        }
        if (digit(c) || (c == '.' && i_ + 1 < text_.size() && digit(text_[i_ + 1]))) {
            const auto start = i_++;
            if (!single) {
                while (digit(peek())) ++i_;
                if (c != '.' && peek() == '.' && i_ + 1 < text_.size() && digit(text_[i_ + 1])) {
                    ++i_;
                    while (digit(peek())) ++i_;
                }
            }
            speak_number(out, text_.substr(start, i_ - start));
            phrase.operand();
            return true;
        }
        if (letter(c)) {
            // Separate variables in implicit products such as mc.
            if (!out.empty() && !en_ && letter(out.back())) out += ' ';
            append(out, text_.substr(i_, 1));
            ++i_;
            phrase.operand();
            have_value_ = true;
            return true;
        }
        for (const auto& symbol : symbols) {
            if (text_.substr(i_, symbol.key.size()) == symbol.key) {
                if (phrase.needs_operand && (symbol.key == "-" || symbol.key == "−")) {
                    say(out, "负", "negative");
                } else {
                    say(out, symbol.zh, symbol.en);
                    if (c != '!' && (c != '+' || !phrase.needs_operand)) phrase.infix();
                }
                i_ += symbol.key.size();
                return true;
            }
        }
        return false;
    }
};

}  // namespace

LatexSpan latex_span(View text, size_t at) {
    const auto suffix = text.substr(at);
    View close;
    bool display = false;
    size_t width = 2;
    if (suffix.substr(0, 2) == "\\(") close = "\\)";
    else if (suffix.substr(0, 2) == "\\[") { close = "\\]"; display = true; }
    else if (suffix.substr(0, 2) == "$$") { close = "$$"; display = true; }
    else if (!suffix.empty() && suffix.front() == '$') { close = "$"; width = 1; }
    else return {};
    if (escaped(text, at)) return {};

    const auto view = suffix.substr(0, kMaxLatexSpan);
    size_t end = view.find(close, width);
    while (end != View::npos && escaped(view, end)) end = view.find(close, end + close.size());
    const bool explicit_delimiter = close != "$";
    if (end == View::npos)
        return {{}, 0, display && suffix.size() < kMaxLatexSpan, explicit_delimiter};

    const size_t stop = end + close.size();
    auto body = view.substr(width, end - width);
    if (!display && body.find('\n') != View::npos) return {};
    if (!explicit_delimiter) {
        if (body.empty() || (stop < suffix.size() && (digit(suffix[stop]) || suffix[stop] == '$'))) return {};
        if (space(body.front()) || space(body.back())) {
            // Whitespace-padded dollars are only math with visible formula syntax.
            if (body.find_first_of("\\_^=+*/<>(){}|") == View::npos) return {};
            while (!body.empty() && space(body.front())) body.remove_prefix(1);
            while (!body.empty() && space(body.back())) body.remove_suffix(1);
        }
    }
    return {body, at + stop, false, explicit_delimiter};
}

std::string speak_latex(View body, bool english, bool explicit_delimiter) {
    // Currency also begins with a dollar sign. Require a compact atom or a math cue.
    if (!explicit_delimiter) {
        const bool numeric = !body.empty() && std::any_of(body.begin(), body.end(), digit) &&
            std::all_of(body.begin(), body.end(), [](char c) { return digit(c) || c == '.'; });
        const bool expression = body.find_first_of("\\_^=+*/<>(){}|") != View::npos ||
            body.find("×") != View::npos || body.find("÷") != View::npos ||
            body.find("≤") != View::npos || body.find("≥") != View::npos;
        const bool compact = body.size() <= 2 && body.find_first_of(" \t\r\n") == View::npos;
        const bool subtraction = body.find('-') != View::npos && body.find_first_of(" \t") == View::npos;
        if (!numeric && !expression && !compact && !subtraction) return {};
    }
    const auto reading = Parser(body, english).parse();
    if (!reading.empty()) return reading;
    return explicit_delimiter || body.find('\\') != View::npos ? (english ? "formula" : "公式") : "";
}

}  // namespace spx_g2p
