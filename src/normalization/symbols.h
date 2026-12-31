#pragma once

#include <string_view>

namespace spx_g2p {

struct SpokenSymbol {
    std::u32string_view text;
    const char* zh;
    const char* en;
    bool math;
};

// Longest tokens take precedence. The same lexicon serves expressions and isolated symbols.
const SpokenSymbol* spoken_symbol(std::u32string_view text, bool expression);

}  // namespace spx_g2p
