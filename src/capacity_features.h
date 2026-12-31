#pragma once

// Feature extraction for the capacity Transformer. Input is the target's Han span.
unsigned capacity_hash(std::string_view key) {
    // The trained feature table uses unkeyed BLAKE2b with a four-byte digest.
    // All feature strings fit one 128-byte block (RFC 7693).
    if (key.size() > 128) throw std::runtime_error("capacity feature exceeds BLAKE2b block");
    constexpr uint64_t iv[] = {
        0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
        0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
    };
    constexpr unsigned order[10][16] = {
        {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15},
        {14,10,4,8,9,15,13,6,1,12,0,2,11,7,5,3},
        {11,8,12,0,5,2,15,13,10,14,3,6,7,1,9,4},
        {7,9,3,1,13,12,11,14,2,6,5,10,4,0,15,8},
        {9,0,5,7,2,4,10,15,14,1,11,12,6,8,3,13},
        {2,12,6,10,0,11,8,3,4,13,7,5,15,14,1,9},
        {12,5,1,15,14,13,4,10,0,7,6,3,9,2,8,11},
        {13,11,7,14,12,1,3,9,5,0,15,4,8,6,2,10},
        {6,15,14,9,11,3,0,8,12,2,13,7,1,4,10,5},
        {10,2,8,4,7,6,1,5,15,11,9,14,3,12,13,0},
    };
    uint64_t message[16]{}, state[16];
    for (size_t i = 0; i < key.size(); ++i)
        message[i / 8] |= uint64_t(static_cast<unsigned char>(key[i])) << (8 * (i % 8));
    std::copy(iv, iv + 8, state);
    std::copy(iv, iv + 8, state + 8);
    constexpr uint64_t parameters = 0x01010004;
    state[0] ^= parameters;
    state[12] ^= key.size();
    state[14] = ~state[14];
    auto rotate = [](uint64_t v, unsigned n) { return (v >> n) | (v << (64 - n)); };
    auto mix = [&](unsigned a, unsigned b, unsigned c, unsigned d, uint64_t x, uint64_t y) {
        state[a] += state[b] + x;
        state[d] = rotate(state[d] ^ state[a], 32);
        state[c] += state[d];
        state[b] = rotate(state[b] ^ state[c], 24);
        state[a] += state[b] + y;
        state[d] = rotate(state[d] ^ state[a], 16);
        state[c] += state[d];
        state[b] = rotate(state[b] ^ state[c], 63);
    };
    for (unsigned round = 0; round < 12; ++round) {
        const auto& at = order[round % 10];
        for (unsigned i = 0; i < 4; ++i)
            mix(i, 4+i, 8+i, 12+i, message[at[2*i]], message[at[2*i+1]]);
        for (unsigned i = 0; i < 4; ++i)
            mix(i, 4+(i+1)%4, 8+(i+2)%4, 12+(i+3)%4, message[at[8+2*i]], message[at[9+2*i]]);
    }
    return (iv[0] ^ parameters ^ state[0] ^ state[8]) & 4095;
}

class CapacityFeatures {
public:
    explicit CapacityFeatures(const char* model_path) {
#ifdef G2P_EMBEDDED_ASSETS
        // Embedded readers resolve asset names, not filesystem paths.
        const std::string_view name(model_path);
        const auto slash = name.rfind('/');
        std::string path(name.substr(0, slash == name.npos ? 0 : slash + 1));
        path += "teacher-features.bin";
#else
        const auto path = (std::filesystem::path(model_path).parent_path() / "teacher-features.bin").string();
#endif
        Reader reader(path.c_str());
        char magic[8];
        reader.read(magic, sizeof(magic));
        if (std::string_view(magic, sizeof(magic)) != "G2PF0002")
            throw std::runtime_error("invalid capacity feature assets");
        total_log = std::log(static_cast<double>(reader.number()));
        const auto tag_count = reader.number(2);
        tags.reserve(tag_count);
        for (unsigned i = 0; i < tag_count; ++i) tags.push_back(reader.string());
        const auto pos_count = reader.number();
        if (pos_count > 1000000) throw std::runtime_error("invalid POS dictionary size");
        pos_words.reserve(pos_count);
        std::u16string previous;
        for (unsigned i = 0; i < pos_count; ++i) {
            auto entry = read_word(reader, pos_pool, pos_max, previous);
            const auto tag = reader.number(1);
            const auto frequency = read_varuint(reader);
            if (tag >= tags.size() || !frequency) throw std::runtime_error("invalid POS entry");
            pos_words.push_back({entry, tag, frequency});
        }
        const auto reading_count = reader.number(2);
        readings.reserve(reading_count);
        for (unsigned i = 0; i < reading_count; ++i) readings.push_back(reader.string());
        const auto count = reader.number();
        if (count > 1000000) throw std::runtime_error("invalid phrase dictionary size");
        py_words.reserve(count);
        previous.clear();
        for (unsigned i = 0; i < count; ++i) {
            auto word = read_word(reader, py_pool, py_max, previous);
            py_words.push_back({word, static_cast<unsigned>(py_ids.size())});
            for (unsigned j = 0; j < word.length; ++j) {
                auto id = reader.number(2);
                if (id >= readings.size()) throw std::runtime_error("invalid pinyin entry");
                py_ids.push_back(id);
            }
        }
        const auto chars = reader.number();
        if (chars > 65536) throw std::runtime_error("invalid character dictionary size");
        for (unsigned i = 0; i < chars; ++i) {
            auto character = reader.number(2), id = reader.number(2);
            if (id >= readings.size()) throw std::runtime_error("invalid pinyin entry");
            py_chars.emplace(character, id);
        }
    }

    std::vector<unsigned> operator()(std::u16string_view context, size_t target) const {
        const auto words = segment(context);
        auto word = std::find_if(words.begin(), words.end(), [&](const auto& item) {
            return target < item.end;
        });
        std::vector<unsigned> result;
        result.reserve(19);
        for (auto neighbor = word == words.begin() ? word : word - 1;
             neighbor != words.end() && neighbor <= word + 1; ++neighbor) {
            auto offset = std::to_string(neighbor - word);
            result.push_back(capacity_hash("p" + offset + ":" + neighbor->tag));
            result.push_back(capacity_hash("P" + offset + ":" + neighbor->tag.substr(0, 1)));
        }
        result.push_back(capacity_hash("word:" + utf8(context.substr(word->start, word->end - word->start))));
        result.push_back(capacity_hash("position:" + std::to_string(target - word->start)));
        result.push_back(capacity_hash("wordclass:" + std::to_string(word->end - word->start) + ":" + word->tag));
        result.insert(result.end(), 3, capacity_hash("dict:" + pinyin(context, target)));
        std::u16string padded = u"~~";
        padded.append(context);
        padded += u"~~";
        constexpr int windows[][2] = {{-1,1},{1,1},{-2,2},{1,2},{-1,3},{-2,3},{0,3}};
        for (const auto& window : windows)
            result.push_back(capacity_hash(std::to_string(window[0]) + ":" +
                utf8(std::u16string_view(padded).substr(target + 2 + window[0], window[1]))));
        return result;
    }

private:
    struct Word { unsigned offset, length; };
    struct PosWord { Word word; unsigned tag, frequency; };
    struct PinyinWord { Word word; unsigned readings_offset; };
    struct Segment { size_t start, end; std::string tag; };

    static Word read_word(Reader& reader, std::u16string& pool, unsigned& max_length,
                          std::u16string& previous) {
        const auto prefix = reader.number(1), suffix = reader.number(1);
        if (prefix > previous.size() || !suffix) throw std::runtime_error("invalid dictionary word");
        previous.resize(prefix);
        for (unsigned j = 0; j < suffix; ++j) previous.push_back(reader.number(2));
        const auto length = prefix + suffix;
        Word result{static_cast<unsigned>(pool.size()), length};
        pool.append(previous);
        max_length = std::max(max_length, static_cast<unsigned>(length));
        return result;
    }

    static unsigned read_varuint(Reader& reader) {
        unsigned result=0;
        for (unsigned shift=0;shift<32;shift+=7) {
            const auto byte=reader.number(1);
            result|=(byte & 127)<<shift;
            if (byte<128) return result;
        }
        throw std::runtime_error("invalid dictionary frequency");
    }

    static std::string utf8(std::u16string_view input) {
        std::string result;
        for (auto ch : input) result += encode(ch);
        return result;
    }

    static bool jieba_han(char16_t ch) { return ch >= u'\u4e00' && ch <= u'\u9fd5'; }

    template <typename Entry>
    static const Entry* find(const std::vector<Entry>& entries, const std::u16string& pool,
                             std::u16string_view query) {
        auto view = [&](const Entry& entry) {
            return std::u16string_view(pool.data() + entry.word.offset, entry.word.length);
        };
        auto match = std::lower_bound(entries.begin(), entries.end(), query,
            [&](const Entry& entry, auto key) { return view(entry) < key; });
        return match != entries.end() && view(*match) == query ? &*match : nullptr;
    }

    std::vector<Segment> segment(std::u16string_view context) const {
        struct Route { double value = 0; size_t end = 0; const PosWord* entry = nullptr; };
        std::vector<Route> route(context.size() + 1);
        size_t block_end = context.size();
        for (size_t i = context.size(); i-- > 0;) {
            if (!jieba_han(context[i])) {
                route[i] = {0, i+1, nullptr};
                block_end = i;
                continue;
            }
            auto& best = route[i];
            best.value = -std::numeric_limits<double>::infinity();
            for (size_t end = i + 1; end <= std::min(block_end, i + pos_max); ++end) {
                auto match = find(pos_words, pos_pool, context.substr(i, end-i));
                if (!match) continue;
                const auto value = std::log(double(match->frequency)) - total_log + route[end].value;
                if (value >= best.value) best = {value, end, match};
            }
            if (!best.entry) best = {-total_log + route[i+1].value, i+1, nullptr};
        }
        std::vector<Segment> words;
        for (size_t i = 0; i < context.size(); i = route[i].end) {
            auto& next = route[i];
            words.push_back({i, next.end, next.entry ? tags[next.entry->tag] : "x"});
        }
        return words;
    }

    std::string pinyin(std::u16string_view context, size_t target) const {
        for (size_t start = 0; start <= target;) {
            size_t length = std::min<size_t>(py_max, context.size() - start);
            for (; length; --length) {
                auto entry = find(py_words, py_pool, context.substr(start, length));
                if (!entry) continue;
                if (target < start + length) return readings[py_ids[entry->readings_offset + target - start]];
                break;
            }
            if (length) start += length;
            else if (start++ == target) break;
        }
        auto match = py_chars.find(context[target]);
        return match == py_chars.end() ? encode(context[target]) : readings[match->second];
    }

    double total_log{};
    unsigned pos_max{}, py_max{};
    std::vector<std::string> tags, readings;
    std::u16string pos_pool, py_pool;
    std::vector<PosWord> pos_words;
    std::vector<PinyinWord> py_words;
    std::vector<uint16_t> py_ids;
    std::unordered_map<char16_t,unsigned> py_chars;
};
