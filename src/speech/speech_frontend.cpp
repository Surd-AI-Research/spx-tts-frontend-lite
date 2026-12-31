#include "speech_frontend.h"

#include <array>
#include <charconv>
#include <map>
#include <memory>
#include <stdexcept>

#include "g2p.h"
#include "text_normalizer.h"
#include "pronunciation.h"

namespace spx_tts {
namespace {

struct PhoneTable {
    unsigned bos, eos, zh, en, space, comma, period, question, exclamation;
    std::map<std::string, Phones> syllables;

    // Tokenize directly in the supplied asset. Each row is bounded so a
    // missing field can never consume the first token of the following row.
    static std::string_view line(std::string_view& input) {
        const auto end = input.find('\n');
        const auto row = input.substr(0, end);
        input.remove_prefix(end == input.npos ? input.size() : end + 1);
        return row;
    }

    static constexpr auto whitespace = " \t\r\v\f";

    static bool skip_spaces(std::string_view& row) {
        const auto first = row.find_first_not_of(whitespace);
        row.remove_prefix(first == row.npos ? row.size() : first);
        return !row.empty();
    }

    static std::string_view token(std::string_view& row) {
        skip_spaces(row);
        const auto field = row.substr(0, row.find_first_of(whitespace));
        row.remove_prefix(field.size());
        return field;
    }

    static unsigned number(std::string_view& row, unsigned limit = 407) {
        if (skip_spaces(row)) {
            unsigned value;
            const auto result = std::from_chars(row.data(), row.data() + row.size(), value);
            if (result.ec == std::errc{} && value < limit) {
                row.remove_prefix(result.ptr - row.data());
                return value;
            }
        }
        throw std::runtime_error("invalid SPX TTS phone number");
    }

    explicit PhoneTable(std::string_view asset) {
        auto header = line(asset);
        for (auto marker : {&bos, &eos, &zh, &space, &period, &comma, &question, &exclamation})
            *marker = number(header);
        auto classes = line(asset);
        token(classes);  // Phone kinds are consumed by the synthesizer.
        en = number(classes);
        while (!asset.empty()) {
            auto row = line(asset);
            const auto key = token(row);
            if (key.empty()) continue;
            Phones phones;
            while (skip_spaces(row)) {
                phones.ids.push_back(number(row));
                if (!skip_spaces(row) || row.front() != ':')
                    throw std::runtime_error("invalid SPX TTS syllable");
                row.remove_prefix(1);
                phones.stress.push_back(number(row, 2));
            }
            if (!phones.ids.empty()) syllables.emplace(std::string(key), std::move(phones));
        }
        if (syllables.empty()) throw std::runtime_error("missing Mandarin syllable table");
    }
};

void append(Phones& result, unsigned id, unsigned stress = 0) {
    result.ids.push_back(id);
    result.stress.push_back(stress);
}

// Spell only whole technical initialisms. Ordinary words such as "us" and
// "ram", and acronyms pronounced as words, stay with the English lexicon.
bool append_initialism(std::vector<std::string>& words, std::string_view token) {
    static constexpr std::string_view names[]{
        "AI", "API", "ASR", "BPE", "CER", "CNN", "CPU", "CRC", "CSS", "CSV", "CTC",
        "DMA", "DNN", "DNS", "DSP", "FFT", "FPGA", "GPS", "GPT", "GPU", "HDMI", "HTML",
        "HTTP", "HTTPS", "ID", "IOT", "IP", "LCD", "LLM", "LSTM", "MFCC", "ML", "MLP",
        "NLP", "NPU", "OCR", "PCM", "PDF", "RGB", "RMS", "RNN", "RTF", "SDK", "SNR",
        "SPI", "SPX", "SSD", "SSH", "TCP", "TTS", "UI", "URL", "USB", "UUID", "VAD",
        "WER", "XML", "ADC", "BLE", "BMS", "CDN", "CLI", "CVV",
        "DDR", "EMMC", "ESP", "GPIO", "IIR", "IPC", "IRQ",
        "MCU", "NFC", "NVME", "OTA", "PCB", "PCI", "PWM", "RFID", "RTC",
        "RTP", "SBC", "SDIO", "SDR", "SMS", "SMTP", "SSID", "TLS", "TV", "UDP",
        "UHF", "VHF", "VPN", "XHR"
    };
    char folded[7];  // Longest supported name is ChatGPT.
    if (token.size() < 2 || token.size() > sizeof(folded) + 2) return false;
    const auto tail = token.substr(token.size() - 2);
    const bool possessive = tail == "'s" || tail == "'S";
    if (possessive) token.remove_suffix(2);
    if (token.size() < 2 || token.size() > sizeof(folded)) return false;
    for (size_t i = 0; i < token.size(); ++i) {
        const char c = token[i];
        folded[i] = c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c;
    }
    const auto known = [](std::string_view value) {
        for (auto name : names) if (name == value) return true;
        return false;
    };
    std::string_view stem(folded, token.size());
    bool inflected = possessive;
    if (stem == "OPENAI" || stem == "CHATGPT") {
        words.emplace_back(stem == "OPENAI" ? "Open" : "Chat");
        stem.remove_prefix(4);
    } else if (!known(stem)) {
        // Prefer the complete form (HTTPS) to a possible plural (APIs).
        if (possessive || token.back() != 's' || token.front() != stem.front()) return false;
        stem.remove_suffix(1);
        if (!known(stem)) return false;
        inflected = true;
    }
    // Use the stress and boundaries of explicit letters. Let the lexicon
    // choose the inflection on the final letter, e.g. A P I's.
    for (char c : stem) words.emplace_back(1, c);
    if (inflected) words.back() += "'s";
    return true;
}

void append_english_words(std::vector<std::string>& words, const std::string& token) {
    if (append_initialism(words, token)) return;
    // Recover word boundaries in product names (e.g. OpenStreetMap). Do not
    // split other abbreviations, initials, or surname prefixes like Mac-.
    const auto lower = [](char c) { return c >= 'a' && c <= 'z'; };
    const auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    size_t start = 0;
    for (size_t i = 3; i + 2 < token.size(); ++i) {
        if (i - start < 3 || !lower(token[i - 1]) || !upper(token[i]) ||
            !lower(token[i + 1]) || !lower(token[i + 2])) continue;
        const std::string_view prefix(token.data() + start, i - start);
        if (prefix == "Mac" || prefix == "Van" || prefix == "Von" || prefix == "Fitz") continue;
        words.emplace_back(prefix);
        start = i;
    }
    words.push_back(token.substr(start));
}

std::vector<Phones> mandarin_words(const PhoneTable& table, void* model, const std::string& text) {
    std::vector<uint32_t> chars;
    for (size_t at = 0; at < text.size();) chars.push_back(spx_g2p::read_scalar(text, at));
    std::vector<std::string> readings;
    readings.reserve(chars.size());
    for (size_t index = 0; index < chars.size(); ++index) {
        std::array<char, 32> reading{};
        int size = g2p_predict(model, text.c_str(), index, reading.data(), reading.size());
        if (size < 3 || static_cast<size_t>(size) > reading.size())
            throw std::runtime_error("Mandarin prediction failed");
        const std::string_view source(reading.data(), size - 1);
        if (source == "xx" || source == "xx5") {
            readings.emplace_back();
        } else if (source.back() >= '1' && source.back() <= '5') {
            readings.emplace_back(source);
        } else {
            // The G2P API returns the original scalar when no reading is available.
            size_t offset = 0;
            if (spx_g2p::read_scalar(source, offset) != chars[index] || offset != source.size())
                throw std::runtime_error("Invalid Mandarin pronunciation");
            readings.emplace_back();
        }
    }
    for (size_t i = 0; i + 1 < readings.size(); ++i) {
        if (readings[i].empty() || readings[i + 1].empty()) continue;
        const char following = readings[i + 1].back();
        if (chars[i] == U'不' && readings[i] == "bu4" && following == '4') readings[i].back() = '2';
        if (chars[i] == U'一' && readings[i] == "yi1" && (i == 0 || chars[i - 1] != U'第')) {
            // In digit strings (years, serial numbers) 一 keeps its citation tone.
            constexpr std::u32string_view digits = U"零〇一二三四五六七八九";
            if (digits.find(chars[i + 1]) != digits.npos ||
                (i && digits.find(chars[i - 1]) != digits.npos)) continue;
            if (following == '4') readings[i].back() = '2';
            else if (following >= '1' && following <= '3') readings[i].back() = '4';
        }
    }
    for (size_t i = 0; i + 1 < readings.size(); ++i)
        if (!readings[i].empty() && !readings[i + 1].empty() &&
            readings[i].back() == '3' && readings[i + 1].back() == '3') readings[i].back() = '2';

    std::vector<Phones> result;
    result.reserve(readings.size());
    for (auto& reading : readings) {
        if (reading.empty()) continue;
        const unsigned tone = reading.back() - '0';
        reading.pop_back();
        for (const std::string_view spelling : {"ü", "u:", "u\u0308"}) {
            if (const auto umlaut = reading.find(spelling); umlaut != reading.npos) {
                reading.replace(umlaut, spelling.size(), "v");
                break;
            }
        }
        // The Mandarin lexicon encodes the unstressed 儿 suffix as r5.
        // It shares the rhotic vowel with er, keeping its neutral tone.
        if (reading == "r" && tone == 5) reading = "er";
        const auto syllable = table.syllables.find(reading);
        if (syllable == table.syllables.end()) throw std::runtime_error("unsupported pinyin syllable: " + reading);
        const auto& units = syllable->second;
        Phones phones;
        for (size_t i = 0; i < units.ids.size(); ++i)
            append(phones, units.ids[i], units.stress[i] ? tone + 2 : 0);
        result.push_back(std::move(phones));
    }
    return result;
}

}  // namespace

struct Frontend::Impl {
    PhoneTable table;
    EnglishFrontend english;
    std::string model_path;
    std::string lexicon_path;
    std::unique_ptr<void, decltype(&g2p_free)> cached{nullptr, g2p_free};
};

Frontend::Frontend(std::string_view phones, std::string_view english_lexicon, std::string_view english_network,
                   std::string mandarin_model, std::string mandarin_lexicon)
    : impl_(new Impl{PhoneTable(phones), EnglishFrontend(english_lexicon, english_network),
                    std::move(mandarin_model), std::move(mandarin_lexicon)}) {}

Frontend::~Frontend() = default;

std::vector<TextClause> Frontend::prepare(std::string_view text, bool keep_model) {
    return prepare(text, keep_model, spx_g2p::MarkdownMode::strip);
}

std::vector<TextClause> Frontend::prepare(std::string_view text, bool keep_model, spx_g2p::MarkdownMode markdown, bool streaming) {
    const auto& table = impl_->table;
    const auto& english = impl_->english;
    std::unique_ptr<void, decltype(&g2p_free)> temporary(nullptr, g2p_free);
    auto& model = keep_model ? impl_->cached : temporary;
    std::string cleaned;
    const auto readable = markdown == spx_g2p::MarkdownMode::strip
        ? spx_g2p::strip_markdown(text, cleaned) : text;
    const auto units = spx_g2p::normalize_text(readable, spx_g2p::TextLocale::automatic,
                                                   spx_g2p::MarkdownMode::literal,
                                                   spx_g2p::LatinMode::preserve);
    using spx_g2p::TextKind;
    std::vector<TextClause> result;
    Phones clause{{table.bos}, {0}};
    unsigned language = 0;
    auto flush = [&](unsigned punctuation, const char* boundary) {
        if (clause.ids.size() < 3) return;
        if (punctuation) append(clause, punctuation);
        append(clause, table.eos);
        result.push_back({std::move(clause), boundary});
        clause = Phones{{table.bos}, {0}};
        language = 0;
    };
    // Leave room for the last syllables of short dates and prices. The
    // acoustic pass has its own hard frame budget for unusually slow speech.
    constexpr size_t clause_limit = 56;
    auto push = [&](const Phones& word, unsigned marker) {
        if (word.ids.empty()) return;
        if (streaming && clause.ids.size() + word.ids.size() + 3 > clause_limit) flush(0, "continuation");
        if (language) append(clause, table.space);
        if (language != marker) append(clause, marker);
        language = marker;
        for (size_t i = 0; i < word.ids.size(); ++i) {
            if (streaming && clause.ids.size() >= clause_limit - 2) {
                flush(0, "continuation");
                append(clause, marker);
                language = marker;
            }
            append(clause, word.ids[i], word.stress[i]);
        }
    };
    for (size_t at = 0; at < units.size();) {
        const auto& unit = units[at];
        // Keep the first acoustic pass short for spelled addresses. Split
        // only at a separator, without punctuation or an extra spoken pause.
        if (streaming && result.empty() && clause.ids.size() >= 9 && clause.ids.size() <= 28 &&
            unit.kind == TextKind::mandarin && language == table.en &&
            ((unit.text.find("短横线") == 0 && unit.text.find("点") != std::string::npos) ||
             (unit.text.find("斜杠") == 0 && at + 2 < units.size() &&
              units[at + 2].text.find("点") == 0))) {
            flush(0, "continuation");
        }
        if (unit.kind == TextKind::english) {
            std::vector<std::string> words;
            while (at < units.size() && (units[at].kind == TextKind::english ||
                                         units[at].kind == TextKind::silent_punctuation)) {
                if (units[at].kind == TextKind::english) {
                    const auto& word = units[at].text;
                    // Retain ordinary pronouns, including in all-caps phrases.
                    // Only expand an ambiguous initialism with a clear noun cue.
                    bool spell_pair = false;
                    if ((word == "IT" || word == "US") && at + 1 < units.size()) {
                        const auto& next = units[at + 1];
                        const auto equal = [](std::string_view text, std::string_view cue) {
                            if (text.size() != cue.size()) return false;
                            for (size_t j = 0; j < cue.size(); ++j) {
                                char c = text[j];
                                if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
                                if (c != cue[j]) return false;
                            }
                            return true;
                        };
                        const auto starts_noun = [&](std::string_view cue) {
                            if (next.kind == TextKind::mandarin)
                                return next.text.compare(0, cue.size(), cue) == 0;
                            return next.kind == TextKind::english && equal(next.text, cue);
                        };
                        static constexpr std::string_view technology[]{"support", "department",
                            "desk", "team", "manager", "systems", "services", "security", "infrastructure",
                            "engineer", "industry", "部门", "行业", "支持", "服务", "团队", "工程师", "系统"};
                        static constexpr std::string_view country[]{"office", "offices", "branch", "headquarters",
                            "passport", "citizen", "citizens", "dollar", "dollars", "government", "market", "embassy"};
                        if (word == "IT") {
                            spell_pair = starts_noun("help") && at + 2 < units.size() && equal(units[at + 2].text, "desk");
                            for (auto cue : technology) if (starts_noun(cue)) { spell_pair = true; break; }
                        } else {
                            for (auto cue : country) if (starts_noun(cue)) { spell_pair = true; break; }
                        }
                        // A preceding verb can make the pair a pronoun: "make IT support ..." or "give US office space".
                        if (spell_pair && !words.empty()) {
                            for (auto verb : {"let", "make", "does", "did", "can", "will", "give", "send", "show", "tell"})
                                if (equal(words.back(), verb)) spell_pair = false;
                        }
                    }
                    if (spell_pair) {
                        words.emplace_back(1, word[0]);
                        words.emplace_back(1, word[1]);
                    } else {
                        append_english_words(words, word);
                    }
                }
                ++at;
            }
            // Keep the protocol letters together and leave the whole
            // Mandarin host for the following acoustic pass.
            constexpr std::string_view scheme = "冒号斜杠斜杠";
            if (streaming && result.empty() && language == table.zh && clause.ids.size() >= 9 &&
                (words.size() == 4 || words.size() == 5) && at < units.size() &&
                units[at].text.size() > scheme.size() && units[at].text.find(scheme) == 0)
                flush(0, "continuation");
            for (size_t i = 0; i < words.size(); ++i) {
                if (streaming && result.empty() && clause.ids.size() >= 9 && clause.ids.size() <= 24 &&
                    i + 3 < words.size() && words[i] == "slash" && words[i + 2] == "dot")
                    flush(0, "continuation");
                // Budget a spelled name as a unit. A continuation between
                // the last two letters of an initialism sounds like a pause.
                const auto letter = [](const std::string& s) {
                    return s.size() == 1 && s[0] >= 'A' && s[0] <= 'Z';
                };
                auto word = english.pronounce(words, i);
                if (streaming && letter(words[i])) {
                    const auto start = i;
                    while (i + 1 < words.size() && i - start < 5 && letter(words[i + 1])) {
                        auto next = english.pronounce(words, i + 1);
                        if (word.ids.size() + next.ids.size() + 5 > clause_limit) break;
                        append(word, table.space);
                        for (size_t j = 0; j < next.ids.size(); ++j)
                            append(word, next.ids[j], next.stress[j]);
                        ++i;
                    }
                }
                push(word, table.en);
            }
        } else if (unit.kind == TextKind::pronunciation) {
            Phones word;
            for (const auto& token : spx_g2p::parse_pronunciation(unit.text)) {
                if (!token.boundary) {
                    append(word, token.id, token.stress);
                    continue;
                }
                push(word, table.en);
                word = {};
                const char c = token.boundary;
                if (c == ' ' || c == '-') continue;
                flush(c == ',' ? table.comma : c == '?' ? table.question : c == '!' ? table.exclamation : table.period,
                      c == ',' ? "comma" : "sentence");
            }
            push(word, table.en);
            ++at;
        } else if (unit.kind == TextKind::mandarin) {
            if (!model) model.reset(g2p_load_with_dictionary(impl_->model_path.c_str(), impl_->lexicon_path.c_str()));
            if (!model) throw std::runtime_error("G2P model allocation or load failed");
            for (const auto& word : mandarin_words(table, model.get(), unit.text)) push(word, table.zh);
            ++at;
        } else if (unit.kind == TextKind::punctuation) {
            const auto punct = unit.text[0];
            const unsigned token = punct == ',' ? table.comma : punct == '?' ? table.question
                : punct == '!' ? table.exclamation : table.period;
            flush(token, punct == ',' ? "comma" : "sentence");
            ++at;
        } else if (unit.kind == TextKind::continuation) {
            flush(0, "continuation");
            ++at;
        } else {
            ++at;
        }
    }
    flush(0, "continuation");
    if (result.empty() && readable.data() == text.data()) throw std::runtime_error("no readable text");
    return result;
}

}  // namespace spx_tts
