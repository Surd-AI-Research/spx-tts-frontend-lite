#pragma once

#include <string_view>
#include <vector>

namespace spx_g2p {

// The same English phone inventory as the SPX lexicon and network.
// Boundaries are interpreted by SPX's normal word and clause code.
struct PronunciationToken {
    unsigned id;
    unsigned stress;
    char boundary = 0;
};

namespace pronunciation {

struct Entry {
    std::string_view text;
    unsigned id;
};

inline std::vector<PronunciationToken> arpabet(std::string_view text) {
    static constexpr Entry phones[]{
        {"AA",53},{"AE",51},{"AH",52},{"AO",55},{"AW",63},{"AY",60},{"EH",50},{"ER",58},
        {"EY",59},{"IH",47},{"IY",49},{"OW",62},{"OY",61},{"UH",56},{"UW",57},
        {"B",18},{"CH",39},{"D",20},{"DH",26},{"F",23},{"G",22},{"HH",31},{"JH",40},
        {"K",21},{"L",35},{"M",32},{"N",33},{"NG",34},{"P",17},{"R",36},{"S",27},
        {"SH",29},{"T",19},{"TH",25},{"V",24},{"W",38},{"Y",37},{"Z",28},{"ZH",30}
    };
    std::vector<PronunciationToken> result;
    bool vowel = false;
    while (!text.empty()) {
        const auto end = text.find_first_of(" \t");
        auto part = text.substr(0, end);
        if (part.empty()) return {};
        const bool marked = part.back() >= '0' && part.back() <= '2';
        unsigned stress = 0;
        if (marked) {
            stress = part.back() - '0';
            part.remove_suffix(1);
        }
        unsigned id = 0;
        for (const auto& phone : phones) if (phone.text == part) { id = phone.id; break; }
        if (!id || (id >= 43) != marked) return {};
        vowel |= marked;
        if (part == "AH" && !stress) id = 43;
        if (part == "ER" && !stress) id = 45;
        if (part == "IY" && stress != 1) { id = 48; stress = 0; }
        result.push_back({id, stress});
        if (end == text.npos) break;
        text.remove_prefix(end + 1);
        while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    }
    if (!vowel || result.size() < 2) return {};
    return result;
}

inline std::vector<PronunciationToken> ipa(std::string_view text) {
    // Prefer a long vowel or diphthong to its individual characters.
    static constexpr Entry phones[]{
        {"ɑːɹ",66},{"ɔːɹ",67},{"oːɹ",68},{"aɪɚ",72},{"aɪə",73},
        {"tʃ",39},{"dʒ",40},{"iː",49},{"ɑː",53},{"ɔː",55},{"uː",57},{"ɜː",58},
        {"eɪ",59},{"aɪ",60},{"ɔɪ",61},{"oʊ",62},{"aʊ",63},{"iə",64},{"oː",65},
        {"ɑɹ",66},{"ɔɹ",67},{"ɪɹ",69},{"ɛɹ",70},{"ʊɹ",71},{"əl",74},{"n̩",75},
        {"p",17},{"b",18},{"t",19},{"d",20},{"k",21},{"ɡ",22},{"g",22},{"f",23},{"v",24},
        {"θ",25},{"ð",26},{"s",27},{"z",28},{"ʃ",29},{"ʒ",30},{"h",31},{"m",32},{"n",33},
        {"ŋ",34},{"l",35},{"ɫ",35},{"ɹ",36},{"r",36},{"j",37},{"w",38},{"ɾ",41},{"ʔ",42},
        {"ə",43},{"ɐ",44},{"ɚ",45},{"ᵻ",46},{"ɪ",47},{"i",48},{"ɛ",50},{"æ",51},
        {"ʌ",52},{"ɑ",53},{"ɔ",54},{"ʊ",56},{"u",57},{"ɝ",58},{"a",76},{"e",77},{"o",78}
    };
    std::vector<PronunciationToken> result;
    unsigned stress = 0;
    bool vowel = false;
    while (!text.empty()) {
        if (text.substr(0, 2) == "ˈ" || text.substr(0, 2) == "ˌ") {
            if (stress) return {};
            stress = text.substr(0, 2) == "ˈ" ? 1 : 2;
            text.remove_prefix(2);
            continue;
        }
        const auto c = text.front();
        if (std::string_view(" -,.!?").find(c) != text.npos) {
            if (stress || result.empty()) return {};
            // A single dot between phones is a syllable break.
            if (c == '.' && text.substr(0, 2) != ".." && text.size() > 1 && text[1] != ' ') {
                text.remove_prefix(1);
                continue;
            }
            result.push_back({0, 0, c});
            do { text.remove_prefix(1); } while (!text.empty() && text.front() == c);
            continue;
        }
        const Entry* match = nullptr;
        for (const auto& phone : phones) {
            if (text.substr(0, phone.text.size()) == phone.text) { match = &phone; break; }
        }
        if (!match) return {};
        const bool nucleus = match->id >= 43;
        result.push_back({match->id, nucleus ? stress : 0});
        if (nucleus) { vowel = true; stress = 0; }
        text.remove_prefix(match->text.size());
    }
    if (!vowel || stress) return {};
    return result;
}

}  // namespace pronunciation

// Accept only complete bracketed transcriptions with positive phonetic
// evidence. Ordinary bracketed words, Markdown links and units stay literal.
inline std::vector<PronunciationToken> parse_pronunciation(std::string_view text) {
    if (text.size() < 4 || text.front() != '[' || text.back() != ']') return {};
    text = text.substr(1, text.size() - 2);
    if (text.front() >= 'A' && text.front() <= 'Z') return pronunciation::arpabet(text);
    for (unsigned char c : text) if (c >= 128) return pronunciation::ipa(text);
    return {};
}

}  // namespace spx_g2p
