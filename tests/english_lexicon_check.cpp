#include "english_frontend.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace spx_tts {
struct EnglishLexiconTest {
    static std::string lookup(const EnglishFrontend& frontend, std::string_view word, size_t* entry = nullptr) {
        return frontend.lookup(word, entry);
    }
    static void compare_roots(const EnglishFrontend& a, const EnglishFrontend& b) {
        if (a.root_bitmap_ != b.root_bitmap_ || a.root_stress_ != b.root_stress_ ||
            a.root_override_index_ != b.root_override_index_ || a.root_overrides_ != b.root_overrides_)
            throw std::runtime_error("stem metadata changed");
    }
};
}  // namespace spx_tts

using spx_tts::EnglishFrontend;
using spx_tts::EnglishLexiconTest;

namespace {
std::string read(const char* path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

using Entry = std::pair<std::string, std::string>;

std::vector<Entry> native_entries(const std::string& data) {
    if (data.size() < 16 || data.substr(0, 4) != "M8EN") throw std::runtime_error("expected native English dictionary");
    uint32_t count = 0, blocks = 0;
    std::memcpy(&count, data.data() + 8, sizeof(count));
    std::memcpy(&blocks, data.data() + 12, sizeof(blocks));
    size_t pos = 16 + blocks * 4;
    std::string word;
    std::vector<Entry> entries;
    for (size_t i = 0; i < count; ++i) {
        const auto header = static_cast<unsigned char>(data.at(pos++));
        const auto suffix = (header & 15) == 15 ? static_cast<unsigned char>(data.at(pos++)) : header & 15;
        word = word.substr(0, header >> 4) + data.substr(pos, suffix);
        pos += suffix;
        const auto n = static_cast<unsigned char>(data.at(pos++));
        entries.emplace_back(word, data.substr(pos, n));
        pos += n;
    }
    return entries;
}

void malformed(const std::string& network) {
    // One block, one key "a", with an invalid prefix or truncated length/payload.
    const std::string header("M8EF0001\1\0\0\0\1\0\0\0\0\0\0\0\1a", 22);
    for (const char* suffix : {"\x10", "\x0f", "\x0f\x10", "\x03\x01"}) {
        const auto bad = header + suffix;
        try {
            EnglishFrontend reader(bad, network);
            EnglishLexiconTest::lookup(reader, "a");
        } catch (const std::runtime_error&) {
            continue;
        }
        throw std::runtime_error("accepted invalid packed entry");
    }
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    const auto network = read(argv[1]);
    const auto native = read(argv[2]);
    const EnglishFrontend original(native, network);
    const auto rows = native_entries(native);
    malformed(network);
    for (int arg = 3; arg < argc; ++arg) {
        const auto packed = read(argv[arg]);
        const EnglishFrontend reader(packed, network);
        EnglishLexiconTest::compare_roots(original, reader);
        size_t i = 0;
        for (const auto& row : rows) {
            size_t index = rows.size();
            if (EnglishLexiconTest::lookup(reader, row.first, &index) != row.second || index != i)
                throw std::runtime_error("lookup or index mismatch: " + row.first);
            if (!EnglishLexiconTest::lookup(reader, row.first + "!").empty())
                throw std::runtime_error("unexpected match: " + row.first);
            ++i;
        }
        std::cout << packed.substr(0, 8) << " bytes=" << packed.size() << " verified=" << rows.size() << '\n';
    }
    return 0;
}
