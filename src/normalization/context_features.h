#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

namespace spx_g2p {

inline bool context_boundary(char32_t c) {
    return c == U'。' || c == U'.' || c == U'!' || c == U'?' || c == U','
        || c == U'、' || c == U';' || c == U'\n';
}

template<size_t Buckets, size_t Width>
void accumulate_context(std::array<int32_t, Width>& hidden, const int8_t (&weights)[Buckets][Width],
                        std::u32string_view context, unsigned side) {
    for (size_t first = 0; first < context.size(); ++first) {
        uint32_t shared = 2166136261u;
        uint32_t local = shared ^ side;
        for (size_t pos = first; pos < std::min(first + 3, context.size()); ++pos) {
            auto c = context[pos];
            if (c >= U'A' && c <= U'Z') c += U'a' - U'A';
            shared = (shared ^ c) * 16777619u;
            local = (local ^ c) * 16777619u;
            const auto& a = weights[shared % Buckets];
            const auto& b = weights[local % Buckets];
            for (size_t i = 0; i < Width; ++i) hidden[i] += a[i] + b[i];
        }
    }
}

}  // namespace spx_g2p
