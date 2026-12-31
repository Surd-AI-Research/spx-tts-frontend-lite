#include "english_frontend.h"
#include "text_normalizer.h"
#include "pronunciation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numeric>
#include <stdexcept>

namespace spx_tts {
namespace {

constexpr size_t kBlock = 16;
constexpr size_t kPackedPhones = 62;
constexpr size_t kDefaultHidden = 127;
constexpr size_t kMaxHidden = 160;
constexpr size_t kInputChannels = 64;
constexpr size_t kLabels = 70;

uint32_t number(const char* bytes) {
    uint32_t value;
    std::memcpy(&value, bytes, sizeof(value));
    return value;
}

void unpack_phones(Phones& output, std::string_view codes, bool secondary = false) {
    for (unsigned char code : codes) {
        output.ids.push_back(code / 3);
        output.stress.push_back(secondary && code % 3 ? 2 : code % 3);
    }
}

std::string decode_packed_phones(std::string_view data, std::string_view phone_table) {
    std::string result;
    uint32_t buffer = 0;
    unsigned bits = 0;
    size_t at = 0;
    const auto refill = [&](unsigned size) {
        while (bits < size && at < data.size()) {
            buffer |= uint32_t(static_cast<unsigned char>(data[at++])) << bits;
            bits += 8;
        }
        return bits >= size;
    };
    // Codes 1 through 62 index the table. Code 63 carries a literal byte.
    // Zero is reserved for padding, so no phone count is needed in each entry.
    while (refill(6)) {
        const auto code = buffer & 63u;
        buffer >>= 6;
        bits -= 6;
        if (code == 0) break;
        if (code == 63) {
            if (!refill(8)) throw std::runtime_error("truncated English phone escape");
            result += static_cast<char>(buffer & 255u);
            buffer >>= 8;
            bits -= 8;
        } else {
            result += phone_table[code - 1];
        }
    }
    if (at != data.size() || buffer != 0 || result.empty())
        throw std::runtime_error("invalid packed English pronunciation");
    return result;
}

bool upper(char c) { return c >= 'A' && c <= 'Z'; }
bool letter(char c) { return upper(c) || (c >= 'a' && c <= 'z'); }
char lower(char c) { return upper(c) ? c + ('a' - 'A') : c; }

std::string lower(std::string value) {
    for (char& c : value) c = lower(c);
    return value;
}

std::string_view sense(const std::vector<std::string>& words, size_t index, std::string_view word) {
    const auto previous = index ? lower(words[index - 1]) : std::string{};
    const auto following = index + 1 < words.size() ? lower(words[index + 1]) : std::string{};
    auto near = [&](std::initializer_list<std::string_view> options) {
        for (size_t i = index > 5 ? index - 5 : 0; i < std::min(words.size(), index + 6); ++i) {
            if (i == index) continue;
            const auto token = lower(words[i]);
            if (std::find(options.begin(), options.end(), token) != options.end()) return true;
        }
        return false;
    };
    const bool verbal = previous == "to" || previous == "please" || previous == "will" || previous == "can"
        || previous == "should" || previous == "would" || previous == "must" || previous == "could";
    const bool nominal = previous == "a" || previous == "an" || previous == "the" || previous == "this"
        || previous == "my" || previous == "your" || previous == "our";
    if (word == "read") {
        if (verbal || index == 0) return "present";
        if (near({"yesterday", "ago", "already", "have", "has", "had", "last"})) return "past";
        return "present";
    }
    if (word == "live") {
        if (following == "show" || following == "stream" || following == "music" || following == "broadcast") return "adj";
        if (verbal || previous == "i" || previous == "you" || previous == "we" || previous == "they") return "vrb";
    }
    if (word == "lead") return near({"pipe", "pipes", "metal", "paint", "poisoning", "lead-free"}) ? "nou" : "nou-vrb";
    if (word == "bass") return near({"fish", "fishing", "lake", "river", "caught"}) ? "corp" : "bass";
    if (word == "wind") return verbal || following == "up" ? "vrb" : "nou";
    if (word == "close") {
        if (verbal || index == 0) return "vrb";
        if (following == "to" || previous == "very" || previous == "so") return "adj-nou";
    }
    const bool subject = previous == "i" || previous == "we" || previous == "you" || previous == "they";
    if (word == "record" || word == "use" || word == "object" || word == "project" || word == "produce" || word == "increase") {
        if (verbal || subject || index == 0) return "vrb";
        if (nominal || previous == "latest") return "nou";
    }
    // Select an existing dictionary sense only when the local grammar
    // distinguishes the verb from its noun or adjective.
    if (word == "present") return verbal || subject ? "vrb" : "adj-nou";
    if (word == "conduct" || word == "permit" || word == "reject") {
        if (verbal || subject) return "vrb";
        if (nominal) return "nou";
    }
    if (word == "produce" && (previous == "fresh" || previous == "organic" ||
        previous == "local" || previous == "seasonal" || previous == "farm")) return "nou";
    if (word == "tear" && !verbal && !subject &&
        near({"cheek", "cheeks", "eye", "eyes", "eyelid", "cry", "cried", "shed", "rolling", "rolled"}))
        return "nou";
    return {};
}

struct Matrix {
    const char* scale;
    const char* bias;
    const int8_t* weights;
    size_t rows, cols;

    Matrix(const char*& cursor, size_t n, size_t m) : scale(cursor), bias(cursor + 4 * n),
        weights(reinterpret_cast<const int8_t*>(cursor + 8 * n)), rows(n), cols(m) {
        cursor += 8 * n + (n * m + 3) / 4 * 4;
    }

    static float load(const char* ptr) {
        float value;
        std::memcpy(&value, ptr, sizeof(value));
        return value;
    }

    void apply(const float* input, float* out) const {
        std::array<int8_t, 2 * kMaxHidden> quantized{};
        float peak = 1e-9f;
        for (size_t i = 0; i < cols; ++i) peak = std::max(peak, std::abs(input[i]));
        const float factor = 127.0f / peak;
        for (size_t i = 0; i < cols; ++i) quantized[i] = std::round(input[i] * factor);
        const float activation_scale = peak / 127.0f;
        for (size_t row = 0; row < rows; ++row) {
            int sum = 0;
            const auto* data = weights + row * cols;
            for (size_t i = 0; i < cols; ++i) sum += data[i] * quantized[i];
            out[row] = load(bias + 4 * row) + sum * (load(scale + 4 * row) * activation_scale);
        }
    }
};

float sigmoid(float value) { return 1.0f / (1.0f + std::exp(-value)); }

void gru_direction(const float* input, size_t frames, size_t channels, const Matrix& ih,
                   const Matrix& hh, size_t hidden, bool reverse, float* output) {
    std::array<float, kMaxHidden> state{};
    std::array<float, 3 * kMaxHidden> gates{}, recurrent{};
    for (size_t i = 0; i < frames; ++i) {
        const size_t frame = reverse ? frames - 1 - i : i;
        ih.apply(input + frame * channels, gates.data());
        hh.apply(state.data(), recurrent.data());
        for (size_t j = 0; j < hidden; ++j) {
            const float reset = sigmoid(gates[j] + recurrent[j]);
            const float update = sigmoid(gates[hidden + j] + recurrent[hidden + j]);
            const float candidate = std::tanh(gates[2 * hidden + j] + reset * recurrent[2 * hidden + j]);
            state[j] = (1 - update) * candidate + update * state[j];
        }
        std::copy_n(state.begin(), hidden, output + frame * 2 * hidden + (reverse ? hidden : 0));
    }
}

size_t network_bytes(size_t hidden, size_t header) {
    const auto matrix_bytes = [](size_t rows, size_t columns) {
        return 8 * rows + (rows * columns + 3) / 4 * 4;
    };
    const size_t model = 2 * (matrix_bytes(3 * hidden, kInputChannels)
        + matrix_bytes(3 * hidden, 2 * hidden) + 2 * matrix_bytes(3 * hidden, hidden));
    return header + kLabels * 4 + 30 * kInputChannels * 4 + model + matrix_bytes(kLabels, 2 * hidden);
}

using namespace std::literals::string_view_literals;

struct Affix {
    std::string_view spelling;
    std::string_view phones;
};

#include "english_affix_phones.inc"

template<size_t N, typename T>
bool contains(const T (&values)[N], T target) {
    return std::find(values,values+N,target)!=values+N;
}

std::string_view plural_phones(unsigned last) {
    if (contains(kSibilants, last)) return kSchwaZ;
    return contains(kVoicelessPlural, last) ? kS : kZ;
}

bool ends_with(std::string_view word,std::string_view suffix) {
    return word.size()>=suffix.size() && word.substr(word.size()-suffix.size())==suffix;
}

#include "loanword_context.inc"

bool document_sense(const std::vector<std::string>& words, size_t at) {
    static_assert(std::size(kLoanKeys) == std::size(kLoanWeights));
    const auto weight = [](unsigned position, const std::string& word) {
        uint32_t h = 2166136261u ^ (position * 16777619u);
        for (unsigned char c : word) h = (h ^ static_cast<unsigned char>(lower(c))) * 16777619u;
        const auto it = std::lower_bound(std::begin(kLoanKeys), std::end(kLoanKeys), h);
        return it != std::end(kLoanKeys) && *it == h ? kLoanWeights[it - kLoanKeys] : 0;
    };
    int score = -12;
    if (at) score += weight(0, words[at - 1]);
    if (at > 1) score += weight(1, words[at - 2]);
    if (at + 1 < words.size()) score += weight(2, words[at + 1]);
    return score >= 6;
}

// English approximations in the existing SPX inventory. Keep the lexical
// distinction even when the ASCII lexicon knows the unaccented homograph.
std::string_view loanword(std::string_view stem, bool marked, const std::vector<std::string>& words, size_t index) {
    if ((stem == "resume" || stem == "expose") && (marked || document_sense(words, index)))
        return stem == "resume" ? "R EH1 Z AH0 M EY2" : "EH2 K S P OW0 Z EY1";
    if (!marked) return {};
    struct Reading { std::string_view word, phones; };
    constexpr Reading readings[]{
        {"rose", "R OW0 Z EY1"}, {"pate", "P AE2 T EY1"}, {"sake", "S AA1 K EY2"},
        {"jose", "HH OW0 Z EY1"}, {"muller", "M Y UW1 L ER0"}, {"d'etre", "D EH1 T R AH0"},
        {"fiance", "F IY2 AA0 N S EY1"}, {"fiancee", "F IY2 AA0 N S EY1"},
        {"jalapeno", "HH AE2 L AH0 P EY1 N Y OW0"}, {"pinata", "P IY0 N Y AA1 T AH0"},
        {"senor", "S EY0 N Y AO1 R"}, {"senora", "S EY0 N Y AO1 R AH0"},
        {"cliche", "K L IY0 SH EY1"}, {"entree", "AA1 N T R EY2"},
        {"souffle", "S UW0 F L EY1"}, {"touche", "T UW0 SH EY1"},
    };
    for (const auto& entry : readings) if (stem == entry.word) return entry.phones;
    return {};
}

size_t unstressed_distance(const std::vector<unsigned>& neural,size_t start,std::string_view reference) {
    std::vector<size_t> row(reference.size()+1);
    std::iota(row.begin(),row.end(),0);
    for (size_t i=start;i<neural.size();++i) {
        size_t diagonal=row[0];
        row[0]=i-start+1;
        for (size_t j=1;j<row.size();++j) {
            const auto prior=row[j];
            const unsigned phone=static_cast<unsigned char>(reference[j-1])/3;
            row[j]=std::min({row[j-1]+1,row[j]+1,diagonal+(neural[i]!=phone)});
            diagonal=prior;
        }
    }
    return row.back();
}

}  // namespace

EnglishFrontend::EnglishFrontend(std::string_view lexicon, std::string_view network)
    : lexicon_(lexicon), network_(network), entries_(0), blocks_(0) {
    if (lexicon.size() < 16) throw std::runtime_error("truncated English firmware lexicon");
    front_coded_ = lexicon.substr(0, 4) == "M8EF";
    const bool packed = lexicon.substr(0, 4) == "M8EP";
    const auto version = lexicon.substr(4, 4);
    const bool root_repairs = version == "0003";
    const bool trusted_roots = root_repairs || version == "0002";
    const size_t lexicon_header = 16 + (packed ? kPackedPhones : 0);
    if (lexicon.size() < lexicon_header || (!packed && !front_coded_ && lexicon.substr(0, 4) != "M8EN") ||
        (!trusted_roots && version != "0001"))
        throw std::runtime_error("invalid English firmware lexicon");
    if (packed) packed_phone_table_ = lexicon.substr(16, kPackedPhones);
    size_t header = 8;
    hidden_ = kDefaultHidden;
    if (network.size() >= 12 && network.substr(0, 8) == "M8NN0002") {
        hidden_ = number(network.data() + 8);
        header = 12;
    } else if (network.substr(0, 8) != "M8NN0001") {
        throw std::runtime_error("invalid English firmware network header");
    }
    if (hidden_ < kDefaultHidden || hidden_ > kMaxHidden || network.size() != network_bytes(hidden_, header))
        throw std::runtime_error("invalid English firmware network shape");
    network_.remove_prefix(header);
    entries_ = number(lexicon.data() + 8);
    blocks_ = number(lexicon.data() + 12);
    if (root_repairs) {
        constexpr size_t footer_bytes = 12;
        if (lexicon_.size() < 16 + footer_bytes || entries_ > (1u << 17))
            throw std::runtime_error("invalid English stem repairs");
        const auto* footer = lexicon_.data() + lexicon_.size() - footer_bytes;
        const auto stress_entries = number(footer);
        const auto override_entries = number(footer + 4);
        const auto override_bytes = number(footer + 8);
        const size_t stress_bytes = 4 * size_t(stress_entries);
        const size_t index_bytes = 4 * size_t(override_entries);
        const auto lex_end = lexicon_.size() - footer_bytes;
        if (stress_entries > entries_ || override_entries > entries_ || override_bytes > (1u << 15)
            || stress_bytes + index_bytes + override_bytes > lex_end - 16)
            throw std::runtime_error("invalid English stem repair lengths");
        const auto repairs = lex_end - stress_bytes - index_bytes - override_bytes;
        root_stress_ = lexicon_.substr(repairs, stress_bytes);
        root_override_index_ = lexicon_.substr(repairs + stress_bytes, index_bytes);
        root_overrides_ = lexicon_.substr(repairs + stress_bytes + index_bytes, override_bytes);
        lexicon_ = lexicon_.substr(0, repairs);
    }
    if (trusted_roots) {
        const size_t approval_bytes = (static_cast<size_t>(entries_) + 7) / 8;
        if (approval_bytes >= lexicon_.size()) throw std::runtime_error("invalid English stem bitmap");
        root_bitmap_ = lexicon_.substr(lexicon_.size() - approval_bytes);
        lexicon_.remove_suffix(approval_bytes);
    }
    if (!entries_ || blocks_ != 1 + (entries_ - 1) / kBlock ||
        lexicon_.size() <= lexicon_header || blocks_ > (lexicon_.size() - lexicon_header - 1) / 4)
        throw std::runtime_error("invalid English lexicon index");
}

std::string EnglishFrontend::lookup(std::string_view word, size_t* index) const {
    const auto header_size = 16 + packed_phone_table_.size();
    const auto body = lexicon_.substr(header_size + blocks_ * 4);
    auto offset = [&](size_t index) { return number(lexicon_.data() + header_size + index * 4); };
    bool packed_codes = false;
    unsigned shared = 0;
    // A spelling has at most 15 shared bytes and a one-byte suffix length.
    char spelling[15 + 255];
    std::string_view previous;
    auto entry = [&](size_t& at, bool key_only) {
        if (at >= body.size()) throw std::runtime_error("English lexicon offset outside asset");
        const unsigned header = static_cast<unsigned char>(body[at++]);
        size_t suffix = header & 15;
        if (suffix == 15) {
            if (at >= body.size()) throw std::runtime_error("truncated English lexicon entry");
            suffix = static_cast<unsigned char>(body[at++]);
        }
        if (suffix >= body.size() - at) throw std::runtime_error("truncated English lexicon word");
        const auto text = body.substr(at, suffix);
        if (key_only) return text;  // Binary search only needs the block key.
        at += suffix;
        size_t length = static_cast<unsigned char>(body[at++]);
        if (front_coded_) {
            shared = length >> 4;
            length &= 15;
            if (length == 15) {
                if (at == body.size()) throw std::runtime_error("truncated English phone length");
                length = static_cast<unsigned char>(body[at++]);
            }
        } else {
            packed_codes = !packed_phone_table_.empty() && (length & 128u);
            if (packed_codes) length &= 127u;
        }
        if (length > body.size() - at) throw std::runtime_error("truncated English pronunciation");
        const auto codes = body.substr(at, length);
        at += length;
        if ((header >> 4) > previous.size()) throw std::runtime_error("invalid English lexicon prefix");
        std::memcpy(spelling + (header >> 4), text.data(), suffix);
        previous = {spelling, (header >> 4) + suffix};
        return codes;
    };

    size_t low = 0, high = blocks_;
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        size_t at = offset(middle);
        if (entry(at, true) <= word) low = middle + 1;
        else high = middle;
    }
    if (!low) return {};
    const auto block = low - 1;
    size_t at = offset(block);
    // The four-bit prefix can only refer to these first 15 bytes.
    // Keep the cache on the stack and materialize only the matched entry.
    char prefix[15];
    size_t available = 0;
    const auto count = std::min(kBlock, entries_ - block * kBlock);
    for (size_t i = 0; i < count; ++i) {
        const auto codes = entry(at, false);
        if (shared > available) throw std::runtime_error("invalid English pronunciation prefix");
        if (previous == word) {
            if (index != nullptr) *index = block*kBlock+i;
            if (shared) {
                std::string result(prefix, shared);
                result.append(codes);
                return result;
            }
            return packed_codes ? decode_packed_phones(codes, packed_phone_table_) : std::string(codes);
        }
        if (previous > word) break;
        if (front_coded_) {
            const size_t bytes = std::min(codes.size(), sizeof(prefix) - shared);
            std::memcpy(prefix + shared, codes.data(), bytes);
            available = shared + bytes;
        }
    }
    return {};
}

Phones EnglishFrontend::spell(std::string_view word) const {
    Phones phones;
    for (size_t i = 0; i < word.size(); ++i) {
        if (!letter(word[i])) continue;
        const char name[]{'~', lower(word[i])};
        unpack_phones(phones, lookup({name, sizeof(name)}), i + 1 < word.size());
    }
    return phones;
}

Phones EnglishFrontend::guess(std::string_view word) const {
    constexpr size_t channels = kInputChannels;
    if (word.size() > 48) return spell(word);
    const auto* labels = network_.data();
    const auto* slot = labels + kLabels * 4;
    const auto* embedding = slot + 2 * channels * 4;
    const char* cursor = embedding + 28 * channels * 4;
    std::vector<float> features(word.size() * 2 * channels);
    for (size_t i = 0; i < word.size(); ++i) {
        const size_t code = word[i] == '\'' ? 27 : word[i] - 'a' + 1;
        if (!code || code >= 28) return spell(word);
        for (size_t frame = 0; frame < 2; ++frame) {
            for (size_t j = 0; j < channels; ++j)
                features[(i * 2 + frame) * channels + j] = Matrix::load(embedding + (code * channels + j) * 4)
                    + Matrix::load(slot + (frame * channels + j) * 4);
        }
    }
    const size_t frames = word.size() * 2;
    for (size_t layer = 0; layer < 2; ++layer) {
        const size_t input_width = layer ? 2 * hidden_ : channels;
        std::vector<float> output(frames * 2 * hidden_);
        for (bool reverse : {false, true}) {
            const Matrix ih(cursor, 3 * hidden_, input_width);
            const Matrix hh(cursor, 3 * hidden_, hidden_);
            gru_direction(features.data(), frames, input_width, ih, hh, hidden_, reverse, output.data());
        }
        features = std::move(output);
    }
    const Matrix classifier(cursor, kLabels, 2 * hidden_);
    Phones phones;
    size_t previous = 0;
    std::array<float, kLabels> logits{};
    for (size_t i = 0; i < frames; ++i) {
        classifier.apply(features.data() + i * 2 * hidden_, logits.data());
        const size_t label = std::max_element(logits.begin(), logits.end()) - logits.begin();
        if (label && label != previous) {
            const auto* row = labels + 4 * label;
            unpack_phones(phones, {row + 1, static_cast<unsigned char>(*row)});
        }
        previous = label;
    }
    return phones.ids.empty() ? spell(word) : phones;
}

std::string EnglishFrontend::reviewed_root(std::string_view root) const {
    if (root.size() < 3 || root.size() > 15 || !std::all_of(root.begin(), root.end(), letter))
        return {};
    if (root_bitmap_.empty()) {
        const auto training_root = lookup("^" + std::string(root));
        return training_root.empty() ? lookup(root) : training_root;
    }
    size_t index = 0;
    const auto recorded = lookup(root, &index);
    if (recorded.empty()) return {};
    const auto mask = static_cast<unsigned char>(root_bitmap_[index / 8]);
    if ((mask & (1u << (index % 8))) == 0) return {};

    constexpr unsigned payload_bits = 15;
    constexpr unsigned payload_mask = (1u << payload_bits) - 1;
    const auto repair = [&](std::string_view table, uint32_t& payload) {
        size_t low = 0;
        size_t high = table.size() / 4;
        while (low < high) {
            const size_t middle = low + (high - low) / 2;
            const uint32_t value = number(table.data() + 4 * middle);
            if ((value >> payload_bits) < index) low = middle + 1;
            else high = middle;
        }
        if (low >= table.size() / 4) return false;
        const uint32_t value = number(table.data() + 4 * low);
        payload = value & payload_mask;
        return (value >> payload_bits) == index;
    };

    uint32_t data = 0;
    if (repair(root_override_index_, data)) {
        if (data >= root_overrides_.size()) throw std::runtime_error("invalid English stem offset");
        const size_t count = static_cast<unsigned char>(root_overrides_[data]);
        if (count > root_overrides_.size() - data - 1)
            throw std::runtime_error("truncated English stem pronunciation");
        return std::string(root_overrides_.substr(data + 1, count));
    }
    std::string value(recorded);
    if (repair(root_stress_, data)) {
        for (char& phone : value) {
            const auto byte = static_cast<unsigned char>(phone);
            phone = static_cast<char>(byte - byte % 3);
        }
        for (const auto& [pos, accent] : {std::pair<unsigned, unsigned>{data >> 10, 1},
                                         {(data >> 5) & 31u, 2}, {data & 31u, 2}}) {
            if (pos < value.size()) value[pos] = static_cast<char>(static_cast<unsigned char>(value[pos]) + accent);
        }
    }
    return value;
}

Phones EnglishFrontend::compose(std::string_view word, Phones neural) const {
    const auto last_id = [](std::string_view base) {
        return static_cast<unsigned>(static_cast<unsigned char>(base.back())) / 3u;
    };
    const auto ending = [&](std::string_view base, bool past) {
        const auto last = last_id(base);
        if (past) {
            if (contains(kDentalStops,last)) return kSchwaD;
            return contains(kVoicelessPast,last) ? kT : kD;
        }
        return plural_phones(last);
    };
    const auto append = [](std::string_view first, std::string_view next) {
        Phones out;
        unpack_phones(out,first);
        unpack_phones(out,next);
        return out;
    };

    for (auto [prefix, sound] : kProductivePrefixes) {
        if (word.size() < prefix.size() + 3 || word.substr(0,prefix.size()) != prefix) continue;
        const auto base = reviewed_root(word.substr(prefix.size()));
        if (base.size() < 2) continue;
        const auto max_start = std::min(neural.ids.size(),sound.size()+2);
        for (size_t start=0;start<=max_start;++start) {
            if (unstressed_distance(neural.ids,start,base) <= 12) return append(sound,base);
        }
        break;
    }
    const auto accept = [&](std::string_view base) {
        return base.size() >= 3 && base.size() <= neural.ids.size() && neural.ids.size() - base.size() <= 3
            && std::equal(base.begin(),base.end(),neural.ids.begin(),
                          [](unsigned char a,unsigned b){return a/3==b;});
    };
    if (word.size()>=5 && word.back()=='s') {
        auto base=reviewed_root(word.substr(0,word.size()-1));
        if (base.empty() && ends_with(word,"ies"))
            base=reviewed_root(std::string(word.substr(0,word.size()-3))+"y");
        if (base.empty() && ends_with(word,"es")) base=reviewed_root(word.substr(0,word.size()-2));
        if (accept(base)) return append(base,ending(base,false));
    }
    if (word.size()>=6 && ends_with(word,"ed")) {
        auto base=reviewed_root(word.substr(0,word.size()-2));
        if (base.empty()) base=reviewed_root(word.substr(0,word.size()-1));
        if (base.empty() && ends_with(word,"ied"))
            base=reviewed_root(std::string(word.substr(0,word.size()-3))+"y");
        if (accept(base)) return append(base,ending(base,true));
    }
    for (const auto& [suffix, sound] : kStressPreservingSuffixes) {
        if (word.size() < suffix.size() + 3 || !ends_with(word, suffix)) continue;
        const auto stem = word.substr(0, word.size() - suffix.size());
        const auto compatible = [&](const std::string& base) {
            return accept(base) && base.size() + sound.size() == neural.ids.size()
                && std::equal(sound.begin(), sound.end(), neural.ids.begin() + base.size(),
                              [](unsigned char a, unsigned b) { return a / 3 == b; });
        };
        auto base = reviewed_root(stem);
        if (compatible(base)) return append(base, sound);
        if (suffix == "ing" || suffix == "er" || suffix == "est") {
            base = reviewed_root(std::string(stem) + "e");
            if (compatible(base)) return append(base, sound);
            if (stem.size() >= 4 && stem.back() == stem[stem.size() - 2]) {
                base = reviewed_root(stem.substr(0, stem.size()-1));
                if (compatible(base)) return append(base, sound);
            }
        }
        if (stem.back() == 'i' && (suffix == "ly" || suffix == "ness" || suffix == "est")) {
            base = reviewed_root(std::string(stem.substr(0, stem.size()-1)) + "y");
            if (compatible(base)) return append(base, sound);
        }
    }
    return neural;
}

Phones EnglishFrontend::pronounce(const std::vector<std::string>& words, size_t index) const {
    const auto& spelling = words[index];
    const bool accented = std::any_of(spelling.begin(), spelling.end(), [](unsigned char c) { return c >= 128; });
    const auto folded = accented ? spx_g2p::latin_lookup(spelling) : std::string{};
    const auto& original = accented ? folded : spelling;
    const auto word = lower(original);
    if (word.empty()) return {};
    // Use two syllables for the given name. The single centering
    // diphthong in the fallback entry can collapse to “me” in mixed speech.
    if (word == "mia" && original != "MIA") {
        Phones phones;
        for (const auto& token : spx_g2p::pronunciation::arpabet("M IY1 AH0")) {
            phones.ids.push_back(token.id);
            phones.stress.push_back(token.stress);
        }
        return phones;
    }
    if (word.compare(0, 3, "re-") == 0 && word.size() > 3 &&
        std::all_of(word.begin() + 3, word.end(), letter)) {
        // Attach the prefix to the stem without an intervening word pause.
        auto stem = pronounce({word.substr(3)}, 0);
        Phones out;
        for (const auto& phone : spx_g2p::pronunciation::ipa("ɹi")) {
            out.ids.push_back(phone.id);
            out.stress.push_back(phone.stress);
        }
        out.ids.insert(out.ids.end(), stem.ids.begin(), stem.ids.end());
        out.stress.insert(out.stress.end(), stem.stress.begin(), stem.stress.end());
        return out;
    }
    // Unstressed function words in connected speech. Preserve acronyms,
    // single-letter labels and emphatic phrase-final pronunciations.
    const bool letter_sequence = original == "A" && words.size() > 1 &&
        words[1].size() == 1 && upper(words[1].front());
    const bool sentence_case = index == 0 && !letter_sequence &&
        std::string_view(original).substr(1) == std::string_view(word).substr(1);
    if (index + 1 < words.size() && (original == word || sentence_case)) {
        struct FunctionWord { std::string_view word, reading; };
        static constexpr FunctionWord forms[] = {
            {"to", "tə"},
            {"and", "ænd"},
            {"were", "wɜːɹ"},
            {"has", "hɐz"},
            {"for", "fɚ"},
            {"of", "ɐv"},
            {"was", "wɐz"},
            {"a", "ɐ"},
            {"an", "ɐn"},
            {"can", "kɐn"},
            {"have", "hɐv"},
            {"from", "fɹɐm"},
            {"but", "bɐt"},
            {"at", "ɐt"},
        };
        std::string_view reading;
        for (const auto& form : forms) {
            if (form.word == word) {
                reading = form.reading;
                break;
            }
        }
        if (word == "the" || word == "to") {
            const auto next = lower(words[index + 1]);
            const auto prefix = [&](std::string_view s) { return next.compare(0, s.size(), s) == 0; };
            const bool vowel = (!next.empty() && std::string_view("aeiou").find(next.front()) != next.npos &&
                !prefix("univ") && !prefix("unit") && !prefix("unif") && !prefix("unio") &&
                !prefix("euro") && !prefix("use") && !prefix("usual") && next != "one") ||
                prefix("hour") || prefix("honest") || prefix("honor") || prefix("heir");
            if (vowel) reading = word == "the" ? "ðɪ" : "tuː";
        }
        if (!reading.empty()) {
            Phones phones;
            for (const auto& token : spx_g2p::pronunciation::ipa(reading)) {
                phones.ids.push_back(token.id);
                phones.stress.push_back(token.stress);
            }
            return phones;
        }
    }
    if (accented || word.compare(0, 6, "resume") == 0 || word.compare(0, 6, "expose") == 0) {
        std::string_view root(word);
        const bool possessive = ends_with(root, "'s");
        const bool plural = !possessive && ends_with(root, "s");
        if (possessive || plural) root.remove_suffix(possessive ? 2 : 1);
        const auto reading = loanword(root, accented, words, index);
        if (!reading.empty()) {
            Phones phones;
            for (const auto& token : spx_g2p::pronunciation::arpabet(reading)) {
                phones.ids.push_back(token.id);
                phones.stress.push_back(token.stress);
            }
            if ((possessive || plural) && !phones.ids.empty())
                unpack_phones(phones, plural_phones(phones.ids.back()));
            return phones;
        }
    }
    const bool meridiem = original == "AM" || original == "PM";
    const bool era = original == "AD" || original == "BC" || original == "CE" || original == "BCE";
    const bool literal_suffix = original == "ST" || original == "ND" || original == "RD" || original == "TH";
    if (meridiem || era || literal_suffix) {
        constexpr std::string_view number_words[]{"zero", "one", "two", "three", "four", "five", "six",
            "seven", "eight", "nine", "ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen",
            "sixteen", "seventeen", "eighteen", "nineteen", "twenty", "thirty", "forty", "fifty",
            "sixty", "seventy", "eighty", "ninety", "hundred", "thousand"};
        const auto numeric_word = [&](std::string_view value) {
            return std::find(std::begin(number_words), std::end(number_words), value) != std::end(number_words);
        };
        if ((index && numeric_word(words[index - 1])) ||
            (era && index + 1 < words.size() && numeric_word(words[index + 1]))) return spell(word);
    }
    std::string_view core(original);
    if (upper(core.front())) {
        if (core.size() >= 4 && (ends_with(core, "'s") || ends_with(core, "'S"))) {
            core.remove_suffix(2);
        } else if (core.size() >= 4 && ends_with(core, "es") &&
                   std::string_view("SXZ").find(core[core.size() - 3]) != std::string_view::npos) {
            core.remove_suffix(2);
        } else if (core.size() >= 3 && core.back() == 's') {
            core.remove_suffix(1);
        }
    }
    const bool uppercase_core = core.size() >= 2 && core.size() <= 6 &&
        std::all_of(core.begin(), core.end(), upper);
    const bool inflected = uppercase_core && core.size() != original.size();
    const auto stem = std::string_view(word).substr(0, inflected ? core.size() : word.size());
    constexpr std::string_view initials[]{"ai", "api", "bbc", "cpu", "gpu", "http", "https", "id", "ip",
        "iot", "lcd", "ntp", "oled", "os", "pc", "pdf", "rfid", "sms", "ssid", "tcp", "tv", "ui", "un", "url", "vlan"};
    const bool initialism = uppercase_core && contains(initials, stem);
    bool country = false;
    if (uppercase_core && stem == "us") {
        const auto previous = index ? lower(words[index - 1]) : std::string{};
        const auto following = index + 1 < words.size() ? lower(words[index + 1]) : std::string{};
        constexpr std::string_view country_nouns[]{"administration", "agencies", "army", "border",
            "citizen", "citizens", "congress", "dollar", "dollars", "economy", "embassy", "government",
            "market", "military", "navy", "policy", "president", "senate", "visa"};
        country = previous == "the" || contains(country_nouns, std::string_view(following)) ||
            (inflected && (ends_with(original, "'s") || ends_with(original, "'S")));
    }
    std::string pronunciation;
    if (!initialism && !country) {
        if (!inflected) {
            const auto alternate = sense(words, index, word);
            if (!alternate.empty()) pronunciation = lookup(word + '~' + std::string(alternate));
        }
        if (pronunciation.empty()) pronunciation = lookup(stem);
    }
    if (word.size() == 1 && ((word != "a" && word != "i") || original == "A")) return spell(word);
    if (uppercase_core && pronunciation.empty()) {
        auto phones = spell(stem);
        if (inflected && !phones.ids.empty()) unpack_phones(phones, plural_phones(phones.ids.back()));
        return phones;
    }
    if (!pronunciation.empty()) {
        Phones phones;
        unpack_phones(phones, pronunciation);
        if (index + 1 < words.size() && !uppercase_core) {
            // The lexicon marks primary stress even on many monosyllables.
            // Retain the vowel but do not give every function word an accent.
            static constexpr std::string_view weak[] = {
                "all", "am", "an", "are", "as", "at", "be", "been", "but", "by", "can", "could", "did",
                "do", "does", "down", "from", "had", "have", "he", "her", "him", "his", "i", "if", "in",
                "is", "it", "its", "me", "my", "not", "off", "on", "or", "our", "out", "she", "should",
                "so", "some", "than", "that", "their", "them", "then", "there", "these", "they", "this",
                "those", "up", "us", "we", "were", "what", "when", "where", "which", "while", "who", "will",
                "with", "would", "you", "your"
            };
            if (contains(weak, std::string_view(word)))
                std::fill(phones.stress.begin(), phones.stress.end(), 0);
        }
        if (inflected) unpack_phones(phones, plural_phones(phones.ids.back()));
        return phones;
    }
    if (word.size() > 3 && ends_with(word, "'s")) {
        // The apostrophe marks a clitic. Keep the known stem's pronunciation
        // and choose the ending from its final phone, as with initialisms.
        const auto root = std::string_view(word).substr(0, word.size() - 2);
        auto base = upper(original.front()) ? lookup(root) : reviewed_root(root);
        if (base.empty()) base = lookup(root);
        if (!base.empty()) {
            Phones phones;
            unpack_phones(phones, base);
            unpack_phones(phones, plural_phones(phones.ids.back()));
            return phones;
        }
    }
    return compose(word,guess(word));
}

}  // namespace spx_tts
