#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace spx_g2p {

// The exported tables are convenient to train as rows. Split them at compile
// time so every hash stays aligned without wasting padding after INT8 scores.
template<size_t C>
struct ContextTerm { uint32_t key; int8_t weights[C]; };

template<size_t C, size_t N>
struct SparseTerms {
    uint32_t keys[N];
    int8_t weights[N][C];

    const int8_t* find(uint32_t key) const {
        const auto it = std::lower_bound(keys, keys + N, key);
        return it != keys + N && *it == key ? weights[it - keys] : nullptr;
    }
};

template<size_t C, size_t N>
constexpr SparseTerms<C, N> split_terms(const ContextTerm<C> (&rows)[N]) {
    SparseTerms<C, N> table{};
    for (size_t i = 0; i < N; ++i) {
        table.keys[i] = rows[i].key;
        for (size_t j = 0; j < C; ++j) table.weights[i][j] = rows[i].weights[j];
    }
    return table;
}

}  // namespace spx_g2p
