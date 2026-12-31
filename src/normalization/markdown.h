#pragma once

#include <string>
#include <string_view>

namespace spx_g2p {

enum class TextLocale { automatic, english, mandarin };

enum class MarkdownMode { strip, literal };

// Returns the original view when there are no edits. Otherwise returns a view of storage.
std::string_view strip_markdown(std::string_view text, std::string& storage,
                                TextLocale locale = TextLocale::automatic);

// Accepts arbitrary byte chunks, including a partial UTF-8 character.
class MarkdownStream {
public:
    explicit MarkdownStream(TextLocale locale = TextLocale::automatic) : locale_(locale) {}
    std::string push(std::string_view bytes);
    std::string finish();

private:
    std::string drain(bool final);
    std::string pending_;
    TextLocale locale_;
    TextLocale prose_locale_ = TextLocale::automatic;
    char fence_ = '\0';
    size_t fence_width_ = 0;
    bool table_ = false;
    bool previous_ = false;
    bool continued_ = false;
};

}  // namespace spx_g2p
