#pragma once

#include <string>
#include <string_view>

namespace spx_g2p {

enum class TextLocale;
constexpr size_t kMaxLatexSpan = 2048;

struct LatexSpan {
    std::string_view body;
    size_t end = 0;
    bool wait = false;
    bool explicit_delimiter = false;
};

LatexSpan latex_span(std::string_view text, size_t at);
std::string speak_latex(std::string_view body, bool english, bool explicit_delimiter);
TextLocale latex_locale(std::string_view before, std::string_view after);
TextLocale latex_prose_locale(std::string_view text);

}  // namespace spx_g2p
