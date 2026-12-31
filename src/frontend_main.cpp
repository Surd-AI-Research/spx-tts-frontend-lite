#include "speech_frontend.h"
#include "text_normalizer.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <stdexcept>

namespace {

std::string read_asset(const std::filesystem::path& path) {
    // The streaming bridge starts this program per phone packet. Read
    // each fixed-size asset directly into its final allocation.
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const std::streamoff bytes = input.tellg();
    if (bytes < 0) throw std::runtime_error("cannot size asset " + path.string());
    std::string data(static_cast<size_t>(bytes), '\0');
    if (!input.seekg(0).read(data.data(), bytes))
        throw std::runtime_error("cannot read asset " + path.string());
    return data;
}

// A board may have an older normalizer. Send the host reading only when
// parsing it again preserves every language, pronunciation and clause break.
std::string device_text(std::string_view text) {
    using namespace spx_g2p;
    const auto units = normalize_text(text, TextLocale::automatic, MarkdownMode::literal, LatinMode::preserve);
    const auto candidate = normalized_text(units, true);
    if (candidate.empty() || candidate == text) return std::string(text);
    const auto replay = normalize_text(candidate, TextLocale::automatic, MarkdownMode::literal, LatinMode::preserve);
    const auto same = [](const TextUnit& a, const TextUnit& b) {
        return a.kind == b.kind && a.text == b.text;
    };
    if (std::equal(units.begin(), units.end(), replay.begin(), replay.end(), same)) return candidate;
    // Expanding the day and year can turn the silent comma of a written
    // date into a pause. Try expanding just the preceding field and
    // require the same exact replay check on the complete sentence.
    const auto comma = text.find(',');
    const auto split = candidate.find(',');
    if (comma != text.npos && split != candidate.npos &&
        std::any_of(units.begin(), units.end(), [](const auto& unit) {
            return unit.kind == TextKind::silent_punctuation;
        })) {
        auto partial = candidate.substr(0, split);
        partial.append(text.substr(comma));
        const auto check = normalize_text(partial, TextLocale::automatic, MarkdownMode::literal, LatinMode::preserve);
        if (std::equal(units.begin(), units.end(), check.begin(), check.end(), same)) return partial;
    }
    return std::string(text);
}

int hex_digit(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    throw std::runtime_error("invalid hex chunk");
}

void stream_markdown(spx_g2p::TextLocale locale) {
    spx_g2p::MarkdownStream stream(locale);
    constexpr std::string_view digits = "0123456789abcdef";
    for (std::string line; std::getline(std::cin, line);) {
        if (line.size() % 2) throw std::runtime_error("odd-length hex chunk");
        std::string bytes;
        bytes.reserve(line.size() / 2);
        for (size_t i = 0; i < line.size(); i += 2) {
            bytes.push_back(char(hex_digit(line[i]) * 16 + hex_digit(line[i + 1])));
        }
        const auto clean = line.empty() ? stream.finish() : stream.push(bytes);
        for (unsigned char ch : clean) std::cout << digits[ch / 16] << digits[ch % 16];
        std::cout << std::endl;
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "Usage: g2p-frontend ASSETS_DIR|--normalize[-en|-zh|-ascii]|--spoken[-en]|--device-text|--strip-markdown|--stream-markdown"
                         " [--document] [--literal] [--desktop]\n";
            return 2;
        }
        const std::string_view command(argv[1]);
        if (command == "--stream-markdown") {
            using spx_g2p::TextLocale;
            auto locale = TextLocale::automatic;
            if (argc == 4 && std::string_view(argv[2]) == "--locale") {
                const std::string_view value(argv[3]);
                if (value == "en") locale = TextLocale::english;
                else if (value == "zh") locale = TextLocale::mandarin;
                else if (value != "auto") return 2;
            } else if (argc != 2) return 2;
            stream_markdown(locale);
            return 0;
        }
        auto markdown = spx_g2p::MarkdownMode::strip;
        bool document = false, framed = false;
        bool streaming = true;
        for (int i = 2; i < argc; ++i) {
            const std::string_view option(argv[i]);
            if (option == "--framed") framed = true;
            else if (option == "--document") document = true;
            else if (option == "--desktop") streaming = false;
            else if (option == "--literal") markdown = spx_g2p::MarkdownMode::literal;
            else {
                std::cerr << "Unknown option " << option << '\n';
                return 2;
            }
        }
        auto read_input = [&](const auto& consume) {
            if (document) {
                const std::string text{std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>()};
                consume(text);
                return;
            }
            for (std::string line; std::getline(std::cin, line);) consume(line);
        };
        if (command == "--device-text") {
            if (argc != 2) return 2;
            read_input([](std::string_view text) { std::cout << device_text(text) << '\n'; });
            return 0;
        }
        if (command == "--strip-markdown") {
            if (argc != 2) return 2;
            document = true;
            read_input([](std::string_view text) {
                std::string storage;
                std::cout << spx_g2p::strip_markdown(text, storage);
            });
            return 0;
        }
        const bool spoken = command == "--spoken" || command == "--spoken-en";
        if (spoken || command == "--normalize-ascii" || command == "--normalize" || command == "--normalize-en" || command == "--normalize-zh") {
            using spx_g2p::TextLocale;
            const auto locale = command == "--normalize-en" || command == "--spoken-en" ? TextLocale::english :
                                command == "--normalize-zh" ? TextLocale::mandarin : TextLocale::automatic;
            read_input([&](std::string_view text) {
                const auto latin = command == "--normalize-ascii" ? spx_g2p::LatinMode::ascii
                                                                  : spx_g2p::LatinMode::preserve;
                const auto units = spx_g2p::normalize_text(text, locale, markdown, latin);
                std::cout << spx_g2p::normalized_text(units, spoken) << '\n';
            });
            return 0;
        }
        const std::filesystem::path assets(argv[1]);
        const auto phones = read_asset(assets / "speech/phones.txt");
        const auto lexicon = read_asset(assets / "speech/english_lexicon.bin");
        const auto network = read_asset(assets / "speech/english_nn.bin");
        spx_tts::Frontend frontend(phones, lexicon, network, (assets / "model.bin").string(), (assets / "lexicon.bin").string());
        auto emit = [&](std::string_view text, std::ostream& out) {
            if (text.empty()) return;
            for (const auto& clause : frontend.prepare(text, true, markdown, streaming)) {
                out << clause.boundary;
                for (size_t i = 0; i < clause.phones.ids.size(); ++i)
                    out << ' ' << clause.phones.ids[i] << ':' << clause.phones.stress[i];
                out << '\n';
            }
        };
        if (framed) {
            // Byte counts preserve newlines and keep errors local to one request.
            for (std::string header; std::getline(std::cin, header);) {
                size_t size = std::stoull(header);
                if (size > (16u << 20)) return 2;
                std::string text(size, '\0');
                if (!std::cin.read(text.data(), size)) return 2;
                std::ostringstream reply;
                try {
                    emit(text, reply);
                } catch (const std::exception& e) {
                    std::string msg(e.what());
                    std::cout << "E" << msg.size() << '\n' << msg << std::flush;
                    continue;
                }
                const auto bytes = reply.str();
                std::cout << "O" << bytes.size() << '\n' << bytes << std::flush;
            }
        } else {
            read_input([&](std::string_view text) { emit(text, std::cout); });
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
