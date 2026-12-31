#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "markdown.h"

namespace spx_g2p {

// The existing C++ overloads keep returning ASCII lookup forms.
// TTS and Unicode exports preserve the spelling until pronunciation.
enum class LatinMode { ascii, preserve };
enum class TextKind { mandarin, english, punctuation, silent_punctuation, continuation, pronunciation };

struct TextUnit {
    TextKind kind;
    std::string text;
    bool attach_left = false;
    bool attach_right = false;
    char32_t written_punctuation = 0;
};

std::vector<TextUnit> normalize_text(std::string_view text, TextLocale locale = TextLocale::automatic);
std::vector<TextUnit> normalize_text(std::string_view text, TextLocale locale, MarkdownMode markdown);
std::vector<TextUnit> normalize_text(std::string_view text, TextLocale locale, MarkdownMode markdown, LatinMode latin);
std::string normalized_text(const std::vector<TextUnit>& units, bool written_punctuation = false);
// ASCII fallback for English lexicon and neural G2P inputs.
std::string latin_lookup(std::string_view spelling);
uint32_t read_scalar(std::string_view text, size_t& at);

}  // namespace spx_g2p
