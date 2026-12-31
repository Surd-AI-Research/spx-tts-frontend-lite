#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace spx_tts {

struct Phones {
    std::vector<unsigned> ids;
    std::vector<unsigned> stress;
};

class EnglishFrontend {
public:
    EnglishFrontend(std::string_view lexicon, std::string_view network);
    Phones pronounce(const std::vector<std::string>& words, size_t at) const;

private:
    friend struct EnglishLexiconTest;
    std::string lookup(std::string_view word, size_t* entry = nullptr) const;
    Phones spell(std::string_view word) const;
    Phones guess(std::string_view word) const;
    Phones compose(std::string_view word, Phones neural) const;
    std::string reviewed_root(std::string_view root) const;

    std::string_view lexicon_;
    std::string_view network_;
    std::string_view packed_phone_table_;
    std::string_view root_bitmap_;
    std::string_view root_stress_;
    std::string_view root_override_index_;
    std::string_view root_overrides_;
    unsigned entries_;
    unsigned blocks_;
    size_t hidden_;
    bool front_coded_;
};

}  // namespace spx_tts
