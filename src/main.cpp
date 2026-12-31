// Small Mandarin lexical pronunciation classifier. The runtime needs only C++17.
#include <algorithm>
#include <array>
#include <bitset>
#include "g2p.h"
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#ifndef G2P_EMBEDDED_ASSETS
#include <filesystem>
#include <fstream>
#endif
#ifndef G2P_LIBRARY
#include <iomanip>
#include <iostream>
#endif
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <memory>
#include <unordered_map>
#include <vector>
#ifdef G2P_EMBEDDED_MODEL_COMPRESSED
#include "miniz.h"
#endif
#if defined(__AVX2__) && defined(__FMA__)
#include <immintrin.h>
#endif

using Text = std::u32string;

Text decode(const std::string& input) {
    Text output;
    for (size_t i = 0; i < input.size();) {
        auto first = static_cast<unsigned char>(input[i++]);
        unsigned extra = first < 0x80 ? 0 : first >= 0xf0 ? 3 : first >= 0xe0 ? 2 : 1;
        if ((extra && first < 0xc2) || first > 0xf4 || i + extra > input.size())
            throw std::runtime_error("invalid UTF-8");
        uint32_t cp = extra ? first & (0x7f >> (extra + 1)) : first;
        for (unsigned j = 0; j < extra; ++j) {
            auto next = static_cast<unsigned char>(input[i++]);
            if ((next & 0xc0) != 0x80) throw std::runtime_error("invalid UTF-8");
            cp = (cp << 6) | (next & 63);
        }
        if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) ||
            (extra == 3 && cp < 0x10000) || (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff)
            throw std::runtime_error("invalid UTF-8");
        output.push_back(cp);
    }
    return output;
}

std::string encode(char32_t cp) {
    if (cp < 0x80) return {static_cast<char>(cp)};
    unsigned count = cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    std::string bytes(count, '\0');
    for (unsigned j = count - 1; j; --j) {
        bytes[j] = static_cast<char>(0x80 | (cp & 63));
        cp >>= 6;
    }
    bytes[0] = static_cast<char>((0xff << (8 - count)) | cp);
    return bytes;
}

bool han(char32_t ch) {
    return ch >= 0x3400 && ch <= 0x9fff;
}

#ifdef G2P_EMBEDDED_ASSETS
std::string_view embedded_g2p_asset(const char* name);
#endif

class Reader {
public:
#ifdef G2P_EMBEDDED_ASSETS
#ifdef SPX_MMAP_MODEL
    // The firmware image owns this storage for the lifetime of the model.
    std::basic_string_view<int8_t> mapped_int8(size_t count) {
#ifdef G2P_EMBEDDED_MODEL_COMPRESSED
        if (packed) throw std::runtime_error("expected a raw flash matrix");
#endif
        if (count > bytes.size()) throw std::runtime_error("truncated flash matrix");
        const auto* data = reinterpret_cast<const int8_t*>(bytes.data());
        bytes.remove_prefix(count);
        return {data, count};
    }
#endif
    explicit Reader(const char* path) : bytes(embedded_g2p_asset(path)) {
        if (bytes.empty()) throw std::runtime_error("missing embedded model asset");
#ifdef G2P_EMBEDDED_MODEL_COMPRESSED
        if (bytes.substr(0, 8) == "G2PZ0001") {
            bytes.remove_prefix(8);
            const auto size = number();
            if (size < 32 || size > 8 * 1024 * 1024)
                throw std::runtime_error("invalid embedded model size");
            packed = std::make_unique<Packed>(size);
        }
#endif
    }
    void read(void* out, size_t n) {
#ifdef G2P_EMBEDDED_MODEL_COMPRESSED
        if (packed) {
            auto target = static_cast<char*>(out);
            while (n) {
                if (!packed->available) packed->refill(bytes);
                const auto len = std::min(n, packed->available);
                std::memcpy(target, packed->ring.data() + packed->begin, len);
                packed->begin += len;
                packed->available -= len;
                target += len;
                n -= len;
            }
            return;
        }
#endif
        if (n > bytes.size()) throw std::runtime_error("truncated model file");
        std::memcpy(out, bytes.data(), n);
        bytes.remove_prefix(n);
    }
#else
    explicit Reader(const char* path) : stream(path, std::ios::binary) {
        if (!stream) throw std::runtime_error("cannot open model file");
    }
    void read(void* out, size_t n) {
        if (!stream.read(static_cast<char*>(out), n)) throw std::runtime_error("truncated model file");
    }
#endif
    uint32_t number(unsigned n = 4) {
        uint32_t value = 0;
        for (unsigned i = 0; i < n; ++i) {
            uint8_t byte;
            read(&byte, 1);
            value |= uint32_t(byte) << (8 * i);
        }
        return value;
    }
    float real() {
        uint32_t bits = number();
        float value;
        static_assert(sizeof(float) == sizeof(bits));
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }
    std::string string() {
        std::string output(number(2), '\0');
        read(output.data(), output.size());
        return output;
    }
private:
#ifdef G2P_EMBEDDED_ASSETS
    std::string_view bytes;
#ifdef G2P_EMBEDDED_MODEL_COMPRESSED
    struct Packed {
        explicit Packed(size_t size) : size(size) { tinfl_init(&decoder); }

        void refill(std::string_view& source) {
            if (finished) throw std::runtime_error("truncated embedded model");
            begin = produced % ring.size();
            auto input = source.size();
            auto output = ring.size() - begin;
            const auto status = tinfl_decompress(&decoder,
                reinterpret_cast<const mz_uint8*>(source.data()), &input,
                ring.data(), ring.data() + begin, &output, TINFL_FLAG_PARSE_ZLIB_HEADER);
            source.remove_prefix(input);
            produced += output;
            finished = status == TINFL_STATUS_DONE;
            if ((!finished && status != TINFL_STATUS_HAS_MORE_OUTPUT) || !output ||
                    produced > size || (finished && produced != size))
                throw std::runtime_error("cannot decompress embedded model");
            available = output;
        }

        tinfl_decompressor decoder{};
        std::array<mz_uint8, TINFL_LZ_DICT_SIZE> ring{};
        size_t size, produced = 0, begin = 0, available = 0;
        bool finished = false;
    };
    std::unique_ptr<Packed> packed;
#endif
#else
    std::ifstream stream;
#endif
};

struct Matrix {
    size_t cols = 0;
    std::vector<float> scale, weights, bias;
#if defined(G2P_EMBEDDED_ASSETS) && defined(SPX_MMAP_MODEL)
    std::basic_string_view<int8_t> quantized;
#else
    std::vector<int8_t> quantized;
#endif

    void load(Reader& r, size_t rows, size_t width, unsigned bits, bool has_bias) {
        cols = width;
        if (bits == 8 || bits == 6 || bits == 4) {
            for (size_t i = 0; i < rows; ++i) scale.push_back(r.real());
#if defined(G2P_EMBEDDED_ASSETS) && defined(SPX_MMAP_MODEL)
            if (bits != 8) throw std::runtime_error("expected signed 8-bit flash weights");
            quantized = r.mapped_int8(rows * width);
#else
            quantized.resize(rows * width);
            if (bits == 8) {
                r.read(quantized.data(), quantized.size());
            } else {
                std::vector<uint8_t> packed((quantized.size() * bits + 7) / 8);
                r.read(packed.data(), packed.size());
                const unsigned center = 1u << (bits - 1);
                const unsigned mask = 2 * center - 1;
                unsigned window = 0, available = 0;
                size_t next = 0;
                for (auto& value : quantized) {
                    if (available < bits) {
                        window |= static_cast<unsigned>(packed[next++]) << available;
                        available += 8;
                    }
                    value = static_cast<int8_t>(static_cast<int>(window & mask) - static_cast<int>(center));
                    window >>= bits;
                    available -= bits;
                }
            }
#endif
        } else {
            weights.resize(rows * width);
            for (auto& w : weights) w = r.real();
        }
        if (has_bias) {
            for (size_t i = 0; i < rows; ++i) bias.push_back(r.real());
        }
    }

    void add(size_t row, std::vector<float>& into) const {
        size_t start = row * cols;
        if (scale.empty()) {
            for (size_t i = 0; i < cols; ++i) into[i] += weights[start + i];
        } else {
            for (size_t i = 0; i < cols; ++i) into[i] += scale[row] * quantized[start + i];
        }
    }

    float dot(size_t row, const std::vector<float>& from) const {
        size_t start = row * cols;
        std::array<float,8> partial{};
        size_t i=0;
#if defined(__AVX2__) && defined(__FMA__)
        __m256 lanes=_mm256_setzero_ps();
        if (scale.empty()) {
            for (; i+7<cols; i+=8) {
                const auto input=_mm256_loadu_ps(from.data()+i);
                const auto weight=_mm256_loadu_ps(weights.data()+start+i);
                lanes=_mm256_fmadd_ps(weight,input,lanes);
            }
            _mm256_storeu_ps(partial.data(),lanes);
            for (; i<cols; ++i) partial[i%8]+=weights[start+i]*from[i];
        } else {
            for (; i+7<cols; i+=8) {
                const auto input=_mm256_loadu_ps(from.data()+i);
                const auto bytes=_mm_loadl_epi64(reinterpret_cast<const __m128i*>(quantized.data()+start+i));
                const auto weight=_mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(bytes));
                lanes=_mm256_fmadd_ps(weight,input,lanes);
            }
            _mm256_storeu_ps(partial.data(),lanes);
            for (; i<cols; ++i) partial[i%8]+=quantized[start+i]*from[i];
        }
#else
        if (scale.empty()) {
            for (; i+7 < cols; i+=8)
                for (size_t k=0;k<8;++k) partial[k]+=weights[start+i+k]*from[i+k];
            for (; i<cols; ++i) partial[i%8]+=weights[start+i]*from[i];
        } else {
            for (; i+7 < cols; i+=8)
                for (size_t k=0;k<8;++k) partial[k]+=quantized[start+i+k]*from[i+k];
            for (; i<cols; ++i) partial[i%8]+=quantized[start+i]*from[i];
        }
#endif
        float sum=0;
        for (float value : partial) sum+=value;
        return (scale.empty() ? sum : sum*scale[row]) + (bias.empty() ? 0.f : bias[row]);
    }
};

uint32_t mix(uint32_t state, uint32_t value) { return (state ^ value) * 16777619u; }

#ifdef SPX_MMAP_MODEL
// Compact immutable lookup table. A fixed key and a short reading avoid
// thousands of individual heap allocations in the embedded frontend.
struct FlashPhrase {
    std::array<char16_t, 5> key{};
    uint16_t votes;
    unsigned char position;
    std::array<char, 8> reading{};
    static bool less(const FlashPhrase& lhs, const FlashPhrase& rhs) {
        return lhs.key < rhs.key || (lhs.key == rhs.key && lhs.position < rhs.position);
    }
    static FlashPhrase from(std::u32string_view word, size_t at) {
        FlashPhrase result{};
        if (word.size() > result.key.size() || at >= word.size())
            throw std::runtime_error("invalid embedded phrase");
        std::copy(word.begin(), word.end(), result.key.begin());
        result.position = at;
        return result;
    }
};
#endif

struct Phrase {
    std::string pinyin;
    unsigned count;
};

using Frames = std::vector<std::vector<float>>;

std::vector<float> layer_norm(const std::vector<float>& row, const std::vector<float>& scale,
                              const std::vector<float>& offset) {
    float mean=0, variance=0;
    for (float v : row) mean+=v;
    mean/=row.size();
    for (float v : row) variance+=(v-mean)*(v-mean);
    const float inverse=1/std::sqrt(variance/row.size()+1e-5f);
    std::vector<float> out(row.size());
    for (size_t j=0;j<row.size();++j)
        out[j]=(row[j]-mean)*inverse*scale[j]+offset[j];
    return out;
}

struct Attention {
    Matrix qkv, projection, expand, contract;
    std::array<std::vector<float>,2> scales, offsets;
    void load(Reader& r,unsigned width,unsigned bits,unsigned expansion=2) {
        for (unsigned i=0;i<2;++i) {
            scales[i].resize(width);offsets[i].resize(width);
            for (float& v : scales[i]) v=r.real();
            for (float& v : offsets[i]) v=r.real();
        }
        qkv.load(r,3*width,width,bits,true);
        projection.load(r,width,width,bits,true);
        expand.load(r,expansion*width,width,bits,true);
        contract.load(r,width,expansion*width,bits,true);
    }

    void apply(Frames& frames,size_t first,size_t last,bool final,size_t center=8) const {
        const unsigned width=frames.front().size(), head_width=width/4;
        Frames v(frames.size(),std::vector<float>(width*3));
        for (size_t i=first;i<last;++i) {
            auto normalized=layer_norm(frames[i],scales[0],offsets[0]);
            for (unsigned j=0;j<3*width;++j) v[i][j]=qkv.dot(j,normalized);
        }
        auto target_first=final ? center : first;
        auto target_last=final ? center+1 : last;
        for (size_t i=target_first;i<target_last;++i) {
            std::vector<float> merged(width), logits(last-first);
            for (unsigned head=0;head<4;++head) {
                unsigned start=head*head_width;
                for (size_t k=first;k<last;++k) {
                    float score=0;
                    for (unsigned j=start;j<start+head_width;++j) score+=v[i][j]*v[k][width+j];
                    logits[k-first]=score/std::sqrt(float(head_width));
                }
                float maximum=*std::max_element(logits.begin(),logits.end()), denom=0;
                for (float& value : logits) {
                    value=std::exp(value-maximum);
                    denom+=value;
                }
                for (size_t k=first;k<last;++k)
                    for (unsigned j=start;j<start+head_width;++j)
                        merged[j]+=logits[k-first]/denom*v[k][2*width+j];
            }
            for (unsigned j=0;j<width;++j) frames[i][j]+=projection.dot(j,merged);
            auto normalized=layer_norm(frames[i],scales[1],offsets[1]);
            std::vector<float> expanded(expand.bias.size());
            for (size_t j=0;j<expanded.size();++j) expanded[j]=std::max(0.f,expand.dot(j,normalized));
            for (unsigned j=0;j<width;++j) frames[i][j]+=contract.dot(j,expanded);
        }
    }
};

// Packed entries in sorted order, with one shared phrase pool. Lookups
// use substring views, so the cold path does not allocate one string per word.
#ifdef SPX_MAPPED_LEXICON
// The linker need not align embedded assets. UTF-16BE keys preserve the
// native dictionary's code-unit ordering in bytewise string_view comparisons.
class Lexicon {
public:
    Lexicon(const char* path, const std::unordered_map<char32_t,std::vector<unsigned>>& classes) {
        const auto data=embedded_g2p_asset(path);
        if (data.substr(0,8)!="SPXL0001") throw std::runtime_error("invalid mapped lexicon");
        Reader reader(path);
        char magic[8];
        reader.read(magic,8);
        threshold=reader.real();
        count=reader.number();
        const auto n=reader.number(2), targets=reader.number(2);
        const auto index=reader.number(), chars=reader.number();
        if (!std::isfinite(threshold) || threshold<0 || threshold>1.02f ||
            !count || count>150000 || !n || n>1024 || chars>=(1u<<20) ||
            index>data.size() || data.size()-index!=count*5+chars*2)
            throw std::runtime_error("invalid mapped lexicon dimensions");
        for (unsigned i=0;i<targets;++i) {
            const auto cp=reader.number(2);
            if (!classes.count(cp)) fallback_targets.push_back(static_cast<char16_t>(cp));
        }
        readings.reserve(n);
        unsigned consumed=28+targets*2;
        for (unsigned i=0;i<n;++i) {
            readings.push_back(reader.string());
            consumed+=2+readings.back().size();
        }
        if (consumed!=index) throw std::runtime_error("invalid mapped lexicon offset");
        entries=reinterpret_cast<const uint8_t*>(data.data()+index);
        pool=data.substr(index+count*5);
    }

    bool covers_fallback(char32_t target) const {
        return std::binary_search(fallback_targets.begin(),fallback_targets.end(),target);
    }

    const std::string* find(const Text& text,size_t pos,size_t lo,size_t hi,bool* reviewed=nullptr) const {
        const size_t from=pos-lo>9 ? pos-9 : lo;
        const size_t end=std::min(hi,pos+10);
        std::array<char,38> local{};
        for (size_t i=from;i<end;++i) {
            local[2*(i-from)]=char(text[i]>>8);
            local[2*(i-from)+1]=char(text[i]);
        }
        for (size_t length=std::min<size_t>(10,hi-lo);length>=2;--length) {
            const std::string* first_match=nullptr;
            size_t first=std::max(lo,pos>=length-1 ? pos-length+1 : 0);
            for (size_t start=first;start<=pos && start+length<=hi;++start) {
                const std::string_view key(local.data()+2*(start-from),2*length);
                const auto index=pos-start;
                size_t left=0,right=count;
                while (left<right) {
                    const auto mid=(left+right)/2;
                    const auto* item=entries+5*mid;
                    const int order=word(item).compare(key);
                    if (order<0 || (!order && position(item)<index)) left=mid+1;
                    else right=mid;
                }
                if (left==count) continue;
                const auto* item=entries+5*left;
                if (position(item)!=index || word(item)!=key) continue;
                const unsigned reading=item[3] | ((item[4]&3u)<<8);
                if (reading>=readings.size()) throw std::runtime_error("invalid mapped reading");
                if (item[4]&0x40u) {
                    if (reviewed) *reviewed=true;
                    return &readings[reading];
                }
                if (!first_match) first_match=&readings[reading];
            }
            if (first_match) return first_match;
        }
        return nullptr;
    }

    float threshold{};

private:
    static unsigned position(const uint8_t* e) { return (e[4]>>2)&15u; }
    std::string_view word(const uint8_t* e) const {
        const auto offset=e[0] | (e[1]<<8) | ((e[2]&15u)<<16);
        return pool.substr(offset*2,(e[2]>>4)*2);
    }
    unsigned count=0;
    const uint8_t* entries=nullptr;
    std::string_view pool;
    std::vector<std::string> readings;
    std::vector<char16_t> fallback_targets;
};
#else
class Lexicon {
public:
    Lexicon(const char* path, const std::unordered_map<char32_t,std::vector<unsigned>>& classes) {
        Reader reader(path);
        char magic[8];
        reader.read(magic,sizeof(magic));
        const std::string_view format(magic,8);
        const bool has_review_flags=format=="G2PD0004";
        const bool front_coded=has_review_flags || format=="G2PD0003";
        const unsigned character_bytes=format=="G2PD0001" ? 4 : 2;
        if (!front_coded && format!="G2PD0002" && format!="G2PD0001")
            throw std::runtime_error("invalid dictionary pack");
        threshold=reader.real();
        const unsigned count=reader.number(), pronunciations=reader.number(2);
        if (count>150000 || !pronunciations || !std::isfinite(threshold) || threshold<0 || threshold>1.02f)
            throw std::runtime_error("invalid dictionary metadata");
        for (unsigned i=0;i<pronunciations;++i) readings.push_back(reader.string());
        entries.reserve(count);
        pool.reserve(count*4);
        if (front_coded) {
            read_front_coded(reader, count, classes, has_review_flags);
            return;
        }
        for (unsigned i=0;i<count;++i) {
            unsigned length=reader.number(1), index=reader.number(1), reading=reader.number(2);
            if (length<2 || length>10 || index>=length || reading>=readings.size())
                throw std::runtime_error("invalid dictionary entry");
            Entry entry{static_cast<uint32_t>(pool.size()),static_cast<uint16_t>(reading),
                        static_cast<uint8_t>(length),static_cast<uint8_t>(index)};
            for (unsigned j=0;j<length;++j) {
                const auto character=reader.number(character_bytes);
                if (!han(character)) throw std::runtime_error("invalid dictionary character");
                pool.push_back(static_cast<char16_t>(character));
            }
            if (!entries.empty() && !less(entries.back(),word(entry),index))
                throw std::runtime_error("unsorted or duplicate dictionary entry");
            entries.push_back(entry);
            record_fallback(classes,pool[entry.offset+index]);
        }
    }

    bool covers_fallback(char32_t target) const {
        return std::binary_search(fallback_targets.begin(),fallback_targets.end(),target);
    }

    const std::string* find(const Text& text,size_t pos,size_t lo,size_t hi,bool* reviewed=nullptr) const {
        const size_t from=pos-lo>9 ? pos-9 : lo;
        const size_t end=std::min(hi,pos+10);
        std::array<char16_t,19> local{};
        for (size_t i=from;i<end;++i) local[i-from]=static_cast<char16_t>(text[i]);
        for (size_t length=std::min<size_t>(10,hi-lo);length>=2;--length) {
            const std::string* first_match=nullptr;
            size_t first=std::max(lo,pos>=length-1 ? pos-length+1 : 0);
            for (size_t start=first;start<=pos && start+length<=hi;++start) {
                std::u16string_view text_key(local.data()+start-from,length);
                auto index=pos-start;
                auto it=std::lower_bound(entries.begin(),entries.end(),index,[&](const Entry& e,size_t at) {
                    return less(e,text_key,at);
                });
                if (it==entries.end() || position(*it)!=index || word(*it)!=text_key) continue;
                if (!has_review_entries || (it->index & kReviewed)) {
                    if (reviewed) *reviewed = !has_review_entries || (it->index & kReviewed);
                    return &readings[it->reading];
                }
                if (!first_match) first_match=&readings[it->reading];
            }
            if (first_match) return first_match;
        }
        return nullptr;
    }

    float threshold{};

private:
    static constexpr unsigned kReviewed=0x80;
    bool has_review_entries=false;
    struct Entry { uint32_t offset; uint16_t reading; uint8_t length,index; };
    static unsigned position(const Entry& entry) { return entry.index & ~kReviewed; }
    void record_fallback(const std::unordered_map<char32_t,std::vector<unsigned>>& classes,char16_t target) {
        if (classes.count(target)) return;
        const auto at=std::lower_bound(fallback_targets.begin(),fallback_targets.end(),target);
        if (at==fallback_targets.end() || *at!=target) fallback_targets.insert(at,target);
    }

    void read_front_coded(Reader& reader,unsigned count,
                          const std::unordered_map<char32_t,std::vector<unsigned>>& classes,
                          bool has_review_flags) {
        has_review_entries=has_review_flags;
        // Separate length, reading and suffix streams improve DEFLATE packing.
        // Reuse the entry array while decoding, so no large staging buffer is needed.
        entries.resize(count);
        for (auto& item : entries) item.length=reader.number(1);
        for (auto& item : entries) {
            item.index=reader.number(1);
            item.reading=reader.number(2);
        }
        std::array<char16_t,10> previous{};
        unsigned previous_length=0;
        for (size_t i=0;i<entries.size();++i) {
            auto& item=entries[i];
            const unsigned prefix=item.length>>4;
            const unsigned suffix=item.length&15;
            const unsigned length=prefix+suffix;
            if (prefix>previous_length || length<2 || length>previous.size() ||
                (!has_review_flags && (item.index & kReviewed)) ||
                position(item)>=length || item.reading>=readings.size())
                throw std::runtime_error("invalid front-coded dictionary entry");
            for (unsigned j=prefix;j<length;++j) {
                const auto character=reader.number(2);
                if (!han(character)) throw std::runtime_error("invalid dictionary character");
                previous[j]=static_cast<char16_t>(character);
            }
            item.length=length;
            if (i && !less(entries[i-1], {previous.data(),length}, position(item)))
                throw std::runtime_error("unsorted or duplicate dictionary entry");
            if (i && prefix==previous_length && suffix==0) item.offset=entries[i-1].offset;
            else {
                item.offset=static_cast<uint32_t>(pool.size());
                pool.append(previous.data(),length);
            }
            previous_length=length;
            record_fallback(classes, previous[position(item)]);
        }
    }
    std::u16string_view word(const Entry& e) const { return {pool.data()+e.offset,e.length}; }
    bool less(const Entry& entry,std::u16string_view key,size_t index) const {
        const int order=word(entry).compare(key);
        return order<0 || (order==0 && position(entry)<index);
    }
    std::u16string pool;
    std::vector<Entry> entries;
    std::vector<std::string> readings;
    std::vector<char16_t> fallback_targets;
};

#endif

#include "capacity_features.h"

class CapacityNetwork {
public:
    CapacityNetwork(Reader& reader, const char* path, unsigned width,
                    unsigned window, unsigned layers, unsigned bits, unsigned labels,
                    unsigned vocabulary_size, unsigned unknown, unsigned bos, unsigned eos)
        : width(width), window(window), unknown(unknown), bos(bos), eos(eos),
          features(path) {
        for (unsigned i=0;i<vocabulary_size;++i) {
            auto ch=reader.number(), id=reader.number();
            vocabulary.emplace(ch,id);
        }
        const auto embedding_rows=reader.number();
        if (!embedding_rows || embedding_rows>1000000 || unknown>=embedding_rows ||
            bos>=embedding_rows || eos>=embedding_rows)
            throw std::runtime_error("invalid capacity character vocabulary");
        for (const auto& item : vocabulary)
            if (item.second>=embedding_rows) throw std::runtime_error("invalid capacity character ID");
        embedding.load(reader,embedding_rows,width,bits,false);
        position.load(reader,2*window+1,width,bits,false);
        local.load(reader,4097,32,bits,false);
        local_project.load(reader,width,32,bits,false);
        blocks.resize(layers);
        for (auto& layer : blocks) layer.load(reader,width,bits,3);
        norm_weight.resize(width);
        norm_bias.resize(width);
        for (auto& value : norm_weight) value=reader.real();
        for (auto& value : norm_bias) value=reader.real();
        head.load(reader,width,width,bits,true);
        output.load(reader,labels,width,bits,true);
    }

    unsigned predict(const Text& text,size_t target,size_t lo,size_t hi,
                     const std::vector<unsigned>& candidates,float* confidence) const {
        const auto start=target-lo>window ? target-window : lo;
        const auto end=std::min(hi,target+window+1);
        const auto center=target-start+1;
        Frames frames(end-start+2,std::vector<float>(width));
        std::u16string context;
        context.reserve(end-start);
        for (size_t i=start;i<end;++i) {
            context.push_back(static_cast<char16_t>(text[i]));
            auto it=vocabulary.find(text[i]);
            embedding.add(it==vocabulary.end() ? unknown : it->second,frames[i-start+1]);
        }
        embedding.add(bos,frames.front());
        embedding.add(eos,frames.back());
        for (size_t i=0;i<frames.size();++i) {
            const auto distance=static_cast<int>(i)-static_cast<int>(center);
            const auto shift=static_cast<int>(window);
            position.add(std::clamp(distance,-shift,shift)+shift,frames[i]);
        }
        for (size_t i=0;i<blocks.size();++i)
            blocks[i].apply(frames,0,frames.size(),i+1==blocks.size(),center);

        std::vector<float> sparse(32);
        for (auto id : features(context,center-1)) local.add(id,sparse);
        auto& state=frames[center];
        for (unsigned i=0;i<width;++i) state[i]+=local_project.dot(i,sparse);
        auto normalized=layer_norm(state,norm_weight,norm_bias);
        for (unsigned i=0;i<width;++i) {
            const auto z=head.dot(i,normalized);
            state[i]=0.5f*z*(1.f+std::erf(z*0.7071067811865475f));
        }
        std::vector<float> scores;
        scores.reserve(candidates.size());
        for (auto candidate : candidates) scores.push_back(output.dot(candidate,state));
        const auto largest=std::max_element(scores.begin(),scores.end());
        if (confidence) {
            float sum=0;
            for (float value : scores) sum+=std::exp(value-*largest);
            *confidence=1.f/sum;
        }
        return candidates[largest-scores.begin()];
    }

private:
    unsigned width,window,unknown,bos,eos;
    CapacityFeatures features;
    std::unordered_map<char32_t,unsigned> vocabulary;
    Matrix embedding,position,local,local_project,head,output;
    std::vector<Attention> blocks;
    std::vector<float> norm_weight,norm_bias;
};

namespace {
#include "mandarin_fallback.inc"

std::string supplementary_pinyin(char32_t codepoint) {
    if (codepoint > 0xffff) return {};
    const auto page = fallback_pages[codepoint >> 8];
    if (page == 255) return {};
    const auto block = 8u * page + ((codepoint & 255u) >> 5);
    const auto bit = uint32_t{1} << (codepoint & 31u);
    const auto mask = fallback_masks[block];
    if (!(mask & bit)) return {};
    const auto rank = fallback_offsets[block] + std::bitset<32>(mask & (bit - 1)).count();
    const auto offset = rank + rank / 2;
    const auto packed = unsigned(fallback_entries[offset]) | (unsigned(fallback_entries[offset + 1]) << 8);
    const auto code = (packed >> (rank % 2 ? 4 : 0)) & 0xfff;
    std::string pinyin(fallback_syllables[code >> 3]);
    pinyin.push_back('0' + (code & 7));
    return pinyin;
}
// Back off to the ordinary pronunciation model for unseen or weak cues.
#include "dang_context.inc"
std::string_view dang_reading(std::u32string_view left, std::u32string_view right) {
    static_assert(std::size(kDangKeys) == std::size(kDangWeights));
    const auto weight = [](uint32_t key) {
        const auto it = std::lower_bound(std::begin(kDangKeys), std::end(kDangKeys), key);
        return it != std::end(kDangKeys) && *it == key ? kDangWeights[it - kDangKeys] : 0;
    };
    // Skip a short possessive modifier. Its head can denote either a
    // person or a possession (我的老师 / 我的手表). Preserve duration markers.
    const auto modifier = right.substr(0, 4).find(U'的');
    if ((modifier == 1 || modifier == 2 || modifier == 3) &&
        right.substr(0, modifier).find_first_of(U"年月日周天届次回时任") == right.npos)
        right.remove_prefix(modifier + 1);
    int score = left.empty() ? 0 : weight(left.back());
    uint32_t h = 2166136261u;
    constexpr std::u32string_view numerals = U"零一二三四五六七八九十百千两兩几幾半多";
    const bool single = right.size() == 1;
    for (size_t i = 0; i < 4 && !right.empty(); ++i) {
        auto c = right.front();
        right.remove_prefix(1);
        if (!i && numerals.find(c) != numerals.npos) {
            while (!right.empty() && numerals.find(right.front()) != numerals.npos) right.remove_prefix(1);
            c = U'#';
        }
        h = (h ^ c) * 16777619u;
        if (i) score += weight(h);
    }
    if (single) score += weight((h ^ U'$') * 16777619u);
    if (score >= 12) return "dang1";
    if (score <= -12) return "dang4";
    return {};
}

std::string_view grammatical_reading(const Text& text, size_t pos, size_t lo, size_t hi) {
    const std::u32string_view context(text.data() + lo, hi - lo);
    const auto left = context.substr(0, pos - lo);
    const auto right = context.substr(pos - lo + 1);
    const auto ends = [&](std::u32string_view term) {
        return left.size() >= term.size() && left.substr(left.size() - term.size()) == term;
    };
    const auto starts = [&](std::u32string_view term) { return right.substr(0, term.size()) == term; };
    if ((text[pos] == U'当' || text[pos] == U'當') && starts(U"了"))
        return dang_reading(left, right.substr(1));
    // A duration after 一干就是 describes working, unlike 一干人等 or 衣服一干就收.
    if (text[pos] == U'干' && ends(U"一") && (starts(U"就是") || starts(U"便是"))) {
        const auto duration = right.substr(2);
        const auto unit = duration.find_first_not_of(U"一二三四五六七八九十百两几数多半个来");
        if (unit && unit < duration.size() && std::u32string_view(U"年月天周日季载时钟").find(duration[unit]) !=
                std::u32string_view::npos) return "gan4";
    }
    const auto ability_verb = [](std::u32string_view subject) {
        if (subject.empty()) return false;
        if (subject.size() >= 2 && (subject.substr(subject.size() - 2) == U"克服" ||
            subject.substr(subject.size() - 2) == U"处理" || subject.substr(subject.size() - 2) == U"處理"))
            return true;
        return std::u32string_view(U"来來到做办辦过過写寫卖賣买買干幹见見说說看听聽吃喝搬扛提拿走跑接修撑撐管学學改付装裝").find(subject.back()) !=
            std::u32string_view::npos;
    };

    switch (text[pos]) {
    case U'传':
    case U'傳': {
        for (const auto title : {U"大唐双龙", U"大唐雙龍", U"仙剑奇侠", U"仙劍奇俠", U"虹猫蓝兔",
                                 U"虹貓藍兔", U"乔布斯", U"喬布斯", U"江泽民", U"江澤民"})
            if (ends(title)) return "zhuan4";
        if (ends(U"自") || (ends(U"列") && right.empty())) return "zhuan4";
        for (const auto continuation : {U"给", U"給", U"说", U"說", U"达", U"達", U"播", U"递", U"遞"})
            if (starts(continuation)) return "chuan2";
        if (ends(U"盛") || ends(U"流") || ends(U"消息外") || ends(U"资料外") || ends(U"資料外") ||
            ends(U"别外") || ends(U"別外") || ends(U"勿外") || ends(U"禁止外"))
            return "chuan2";
        if (left == U"外" && (starts(U"当初") || starts(U"當初"))) return "chuan2";
        return {};
    }
    case U'和':
        // A conjunction between nouns has the same reading as in 和平.
        // Leave mixing, kneading, harmonizing and mahjong to the lexicon.
        if (ends(U"温暖") || ends(U"溫暖") || starts(U"面包") || starts(U"面積") ||
            starts(U"面积") || starts(U"面试")) return "he2";
        if (ends(U"暖") || ends(U"搅") || ends(U"攪") || ends(U"拌") || ends(U"调") ||
            ends(U"附") || ends(U"应") || ends(U"應") || ends(U"掺") || ends(U"唱") ||
            ends(U"随声") || ends(U"一唱一") || starts(U"面") || starts(U"泥") ||
            starts(U"牌") || starts(U"药") || starts(U"弄") || starts(U"稀泥")) return {};
        return "he2";
    case U'的':
        if (ends(U"目") || ends(U"标") || ends(U"標") || ends(U"有") || ends(U"打") ||
            ends(U"中") || starts(U"确") || starts(U"確") || starts(U"士") ||
            starts(U"哥") || starts(U"姐") || starts(U"卢")) return {};
        return "de5";
    case U'强':
    case U'強':
        if (starts(U"行") && !ends(U"加") && !ends(U"增")) return "qiang2";
        return {};
    case U'於':
        return left.empty() ? "" : "yu2";
    case U'地': {
        for (const auto noun : {U"注册", U"註冊", U"发源", U"發源"})
            if (ends(noun)) return "di4";
        if ((right.empty() && (ends(U"伤心") || ends(U"傷心"))) ||
            ((starts(U"善良") || starts(U"仁厚")) && ends(U"心"))) return "di4";
        if ((ends(U"各个") || ends(U"各個")) && starts(U"方")) return "di4";
        if (!right.empty()) {
            for (const auto adverb : {U"拼命", U"死命", U"慵懒", U"慵懶", U"漫无目的", U"漫無目的",
                                      U"一刻不离", U"一刻不離", U"足额", U"足額", U"马不停蹄",
                                      U"馬不停蹄", U"前瞻性", U"长年累月", U"長年累月"})
                if (ends(adverb)) return "de5";
        }
        if ((!right.empty() && std::u32string_view(U"区域球方点图形理震铁址段带标下面盘处产狱名基貌位质雷毯板道权块界表税势心磁皮勤空").find(right.front()) != right.npos) ||
            (!left.empty() && std::u32string_view(U"土耕田本当场园草高平荒内外大各房湿空用征领山阵摊基属实异墓落林营战腹产就遍沙原边天海陆").find(left.back()) != left.npos) ||
            starts(U"平线") || ends(U"沿海") || ends(U"殖民") || ends(U"所在") ||
            ends(U"居住") || ends(U"目的") || ends(U"出生") || ends(U"暂住") ||
            ends(U"宅基") || ends(U"一亩") || ends(U"一块") || ends(U"一片")) return "di4";
        return {};
    }
    case U'背': {
        for (const auto object : {U"枪", U"槍", U"书包", U"書包", U"电脑包", U"電腦包", U"上书包",
                                 U"上書包", U"上电脑包", U"上電腦包", U"我去上学", U"我去上學"})
            if (starts(object)) return "bei1";
        if (left.empty() && right == U"我") return "bei1";
        if (ends(U"错我不") || ends(U"錯我不")) return "bei1";
        if (starts(U"过身") || starts(U"過身")) return "bei4";
        if (starts(U"着") || starts(U"著")) {
            const auto action = right.substr(1, 9);
            if (action.empty() || std::u32string_view(U"我你他她爸妈媽").find(action.front()) == action.npos)
                return {};
            if (ends(U"偷偷") || ((ends(U"别") || ends(U"別")) && action.substr(0, 2) == U"我搞"))
                return "bei4";
            if (action.find(U"去看了") != action.npos || action.find(U"去买了") != action.npos ||
                action.find(U"去買了") != action.npos || action.find(U"去买房") != action.npos ||
                action.find(U"去買房") != action.npos) return "bei4";
        }
        return {};
    }
    case U'重': {
        if (starts(U"檐") || starts(U"簷")) return "chong2";
        if ((starts(U"练") || starts(U"練")) && !ends(U"注") && !ends(U"侧") && !ends(U"側") && !ends(U"着"))
            return "chong2";
        if (ends(U"无限") || ends(U"無限")) {
            if (starts(U"制") || starts(U"製")) return "chong2";
        }
        if (starts(U"装步兵") || starts(U"裝步兵") || ((ends(U"体重") || ends(U"體重")) && right.empty()))
            return "zhong4";
        if (starts(U"创") || starts(U"創")) {
            if (right.size() == 1 || std::u32string_view(U"伤傷后後").find(right[1]) != right.npos ||
                ends(U"受到") || ends(U"遭受")) return "zhong4";
        }
        const auto after_pair = starts(U"重") ? right.substr(1) : ends(U"重") ? right : std::u32string_view{};
        for (const auto impact : {U"地倒", U"地踢", U"地摔", U"地砸", U"地打", U"地撞", U"地捶"})
            if (after_pair.substr(0, std::u32string_view(impact).size()) == impact) return "zhong4";
        return {};
    }
    case U'长':
    case U'長': {
        for (const auto growth : {U"个子", U"個子", U"胖了", U"壮了", U"壯了", U"痘", U"高了"})
            if (starts(growth)) return "zhang3";
        // With a growth or deposit as its object, 长 is a verb. Keep
        // measurements and degree complements (e.g. 长了点) separate.
        if (starts(U"了") || starts(U"出")) {
            auto object = right.substr(1);
            if (object.substr(0, 1) == U"了") object.remove_prefix(1);
            for (const auto amount : {U"一层", U"一層", U"一片", U"许多", U"許多", U"不少", U"很多"}) {
                const std::u32string_view prefix(amount);
                if (object.substr(0, prefix.size()) == prefix) {
                    object.remove_prefix(prefix.size());
                    break;
                }
            }
            for (const auto growth : {U"锈", U"鏽", U"铁锈", U"鐵鏽", U"霉", U"青苔", U"苔藓", U"苔蘚",
                                      U"杂草", U"雜草", U"新芽", U"嫩芽", U"新叶", U"新葉", U"白发", U"白髮",
                                      U"胡子", U"胡须", U"鬍鬚", U"痘", U"斑点", U"斑點"}) {
                const std::u32string_view noun(growth);
                if (object.substr(0, noun.size()) == noun) return "zhang3";
            }
        }
        if (ends(U"此消彼")) return "zhang3";
        const bool grows_long = starts(U"长了") || starts(U"長了");
        const bool follows_growth = starts(U"了") && (ends(U"长") || ends(U"長"));
        if (grows_long || follows_growth) {
            constexpr std::u32string_view subjects[]{U"头发", U"頭髮", U"胡子", U"指甲", U"草", U"枝条", U"枝條"};
            for (const auto subject : subjects) {
                if (grows_long && ends(subject)) return "zhang3";
                if (follows_growth && left.size() > subject.size() &&
                    left.substr(left.size() - subject.size() - 1, subject.size()) == subject) return "chang2";
            }
        }
        if (right.empty() && (left == U"腿" || ends(U"裤腿") || ends(U"褲腿"))) return "chang2";
        if (starts(U"的") && (ends(U"英尺") || ends(U"厘米") || ends(U"公分") || ends(U"毫米")))
            return "chang2";
        return {};
    }
    case U'了': {
        if ((ends(U"得了") || ends(U"不了")) &&
            (right.empty() || starts(U"吧") || starts(U"吗") || starts(U"嗎") || starts(U"呢")))
            return "le5";
        if ((ends(U"得") || ends(U"不")) && ability_verb(left.substr(0, left.size() - 1)))
            return "liao3";
        if (left == U"不" && right.empty()) return "le5";
        return {};
    }
    case U'中': {
        const bool object_noun = starts(U"箭头") || starts(U"箭頭") || starts(U"弹性") || starts(U"彈性") ||
            starts(U"毒素") || starts(U"招商");
        for (const auto container : {U"图", U"圖", U"表格", U"文字", U"句子", U"过程", U"過程", U"界面"})
            if (ends(container)) return object_noun ? "zhong1" : std::string_view{};
        if (object_noun) return {};
        for (const auto affected : {U"箭", U"彈", U"弹", U"毒", U"獎", U"奖", U"伏", U"招",
                                    U"了彩票", U"了头奖", U"了頭獎", U"了大奖", U"了大獎",
                                    U"了顶会", U"了頂會", U"了埋伏", U"了圈套", U"了骗局", U"了騙局"}) {
            if (starts(affected)) return "zhong4";
        }
        return {};
    }
    case U'都': {
        for (const auto root : {U"城", U"市", U"邑", U"督", U"尉", U"统", U"護", U"护", U"會", U"会", U"府"})
            if (starts(root)) return {};
        for (const auto whole : {U"全部", U"全都", U"大家", U"人人", U"个个", U"双方", U"两者", U"幾乎", U"几乎",
                                 U"所有人", U"每个人", U"每个人员", U"每一项", U"无一例外"})
            if (ends(whole)) return "dou1";
        for (const auto group : {U"们", U"核", U"公司", U"学校", U"村民", U"产品", U"社区", U"设备", U"系统"}) {
            if (!ends(group)) continue;
            for (const auto predicate : {U"位于", U"含有", U"能夠", U"能够", U"没有", U"必须", U"可以", U"需要", U"应当"})
                if (starts(predicate)) return "dou1";
        }
        if (left.find(U"还是") != left.npos || left.find(U"无论") != left.npos || left.find(U"不论") != left.npos) {
            for (const auto predicate : {U"与", U"不", U"需要", U"可以", U"能够", U"一样", U"取决于"})
                if (starts(predicate)) return "dou1";
        }
        return {};
    }
    case U'为':
    case U'為': {
        if (starts(U"争抢") || starts(U"爭搶")) {
            for (const auto group : {U"波人", U"拨人", U"撥人", U"批人", U"群人"})
                if (ends(group)) return "wei4";
        }
        if (ends(U"都") && (starts(U"这件事") || starts(U"這件事"))) return "wei4";
        if (!left.empty() && std::u32string_view(U"我你他她您").find(left.back()) != std::u32string_view::npos) {
            const auto before_pronoun = left.substr(0, left.size() - 1);
            if (before_pronoun.size() >= 2) {
                const auto verb = before_pronoun.substr(before_pronoun.size() - 2);
                if (verb == U"称呼" || verb == U"稱呼") return "wei2";
            }
        }
        if (starts(U"准") || starts(U"宜") || starts(U"主") || starts(U"上") || starts(U"下") ||
            starts(U"基础") || starts(U"基礎")) {
            const auto begin = left.size() > 12 ? left.size() - 12 : 0;
            if (left.find(U"以", begin) != left.npos) return "wei2";
        }
        for (const auto transition : {U"任命", U"选举", U"转变", U"转化", U"改名", U"改称", U"改任", U"改建", U"降格", U"升格"})
            if (ends(transition)) return "wei2";
        if (left == U"图" || left == U"圖") return "wei2";
        for (const auto figure : {U"上图", U"上圖", U"下图", U"下圖", U"左图", U"左圖", U"右图", U"右圖", U"此图", U"此圖"})
            if (ends(figure)) return "wei2";
        if (left.empty()) {
            const auto taxonomy = right.substr(0, 24);
            const auto family = taxonomy.find(U'科');
            if (family != taxonomy.npos &&
                (taxonomy.find(U"属的动物", family + 1) != taxonomy.npos ||
                 taxonomy.find(U"属的植物", family + 1) != taxonomy.npos)) return "wei2";
        }
        if (left.size() >= 3 && ends(U"府")) {
            const auto prior = left.substr(left.size() > 6 ? left.size() - 6 : 0);
            const auto change = prior.find_last_of(U"降升改");
            const auto jurisdiction = right.substr(0, 5).find_first_of(U"州县郡府");
            if (change != prior.npos && change + 2 < prior.size() && prior.find(U'的', change) == prior.npos &&
                jurisdiction != right.npos && jurisdiction > 0) return "wei2";
        }
        if (starts(U"所") && !left.empty() && left.back() != U'因') return {};
        if (!left.empty() && std::u32string_view(U"成作認认視视稱称謂谓定分化算列改當当選选姓").find(left.back()) != left.npos)
            return {};
        for (const auto purpose : {U"了", U"他而", U"她而", U"你而", U"我而", U"之动容", U"之動容", U"之一振",
                                  U"之振奋", U"之振奮"})
            if (starts(purpose)) return "wei4";
        if (ends(U"不") && (starts(U"名利") || starts(U"金钱") || starts(U"金錢") || starts(U"钱工作") ||
                            starts(U"錢工作"))) return "wei4";
        if (left.empty()) {
            for (const auto purpose : {U"支持", U"防止", U"避免", U"争取", U"爭取", U"偷到", U"争抢", U"爭搶"})
                if (starts(purpose)) return "wei4";
        }
        // The object of the preposition precedes the verb, e.g. 为居民提供服务.
        const auto object_and_verb = right.substr(0, 12);
        for (const auto verb : {U"提供", U"服务", U"服務", U"争取", U"爭取", U"辩护", U"辯護", U"代言", U"捐款", U"着想", U"著想",
                                U"写一篇序", U"寫一篇序", U"说话", U"說話", U"授粉"}) {
            const auto at = object_and_verb.find(verb);
            if (at != object_and_verb.npos && at > 0 && at <= 8) return "wei4";
        }
        return {};
    }
    case U'行': {
        if ((ends(U"执") || ends(U"執")) &&
            (starts(U"业务") || starts(U"業務") || starts(U"规则") || starts(U"規則") ||
             starts(U"规定") || starts(U"規定") || starts(U"规程") || starts(U"規程")))
            return "xing2";
        for (const auto action : {U"驶", U"動", U"动", U"程", U"车", U"車", U"走", U"进", U"進"})
            if (starts(action)) return {};
        for (const auto left_cue : {U"另起一", U"第几", U"写了一", U"填一", U"上下两", U"干这一", U"干哪一"})
            if (ends(left_cue)) return "hang2";
        if (ends(U"央") && !starts(U"政")) return "hang2";
        if ((ends(U"我") || ends(U"本") || ends(U"该") || ends(U"該")) &&
            (starts(U"开户") || starts(U"開戶") || starts(U"的理财") || starts(U"的理財"))) return "hang2";
        if (starts(U"规") || starts(U"規")) {
            if (!ends(U"执") && !ends(U"執") && !ends(U"运") && !ends(U"運")) return "hang2";
        }
        if (starts(U"业") || starts(U"業")) {
            if (ends(U"执") || ends(U"執") || ends(U"进") || ends(U"進") || ends(U"运") || ends(U"運"))
                return {};
            if (right.size() == 1 && left.empty()) return "hang2";
            if (right.size() > 1 && std::u32string_view(U"协協标標恐领領资資监監发發文趋趨动動").find(right[1]) != right.npos)
                return "hang2";
        }
        if (ends(U"在") && (right.empty() || starts(U"吗") || starts(U"嗎") || starts(U"呢"))) return "hang2";
        if (!left.empty() && std::u32string_view(U"一二两三四五六七八九十几每半").find(left.back()) != left.npos) {
            for (const auto noun : {U"字", U"诗", U"代碼", U"代码", U"數據", U"数据", U"記錄", U"记录", U"表格", U"文字", U"歌詞", U"歌词"})
                if (starts(noun)) return "hang2";
        }
        return {};
    }
    case U'得': {
        if (starts(U"了") && ability_verb(left)) return "de5";
        if ((ends(U"不") && (starts(U"越界") || starts(U"擅自") || starts(U"入内") || starts(U"入內"))) ||
            ends(U"失而复") || ends(U"失而復")) return "de2";
        if (starts(U"势") || starts(U"勢") || starts(U"体") || starts(U"體") ||
            ((ends(U"别") || ends(U"別")) && starts(U"新冠"))) return "de2";
        if (ends(U"巴不") || (ends(U"搞") && right == U"定") ||
            ((ends(U"装") || ends(U"裝")) && starts(U"满满")) ||
            (ends(U"裝") && starts(U"滿滿")) ||
            (ends(U"找") && starts(U"到")) ||
            ((ends(U"说") || ends(U"說")) && (starts(U"过去") || starts(U"過去"))) ||
            ((ends(U"练") || ends(U"練")) && (starts(U"不错") || starts(U"不錯"))) ||
            (ends(U"喝") && (starts(U"酩酊") || starts(U"不省人事")))) return "de5";
        if ((ends(U"表现") || ends(U"表現")) && (starts(U"不理想") || starts(U"更好") ||
                                               starts(U"更差") || starts(U"不错") || starts(U"不錯")))
            return "de5";
        for (const auto verb : {U"跑", U"走", U"说", U"說", U"写", U"寫", U"唱", U"做", U"画", U"畫", U"睡", U"听", U"聽"})
            if (ends(verb)) {
                for (const auto degree : {U"很", U"太", U"非常", U"这么", U"這麼", U"那么", U"那麼", U"越来越", U"越來越"})
                    if (starts(degree)) return "de5";
            }
        if (left.empty() || ends(U"我") || ends(U"你") || ends(U"他") || ends(U"她") || ends(U"我们") || ends(U"大家")) {
            for (const auto obligation : {U"注意", U"小心", U"抓紧", U"抓緊", U"赶紧", U"趕緊", U"先问", U"先問", U"记住", U"記住"})
                if (starts(obligation)) return "dei3";
        }
        if (!right.empty() &&
            std::u32string_view(U"当体力分罪意知益奖失逞手出病名胜志势主").find(right.front()) != right.npos)
            return "de2";
        return {};
    }
    case U'弄': {
        if (starts(U"堂")) return "long4";
        for (const auto result : {U"好", U"清", U"懂", U"明白", U"坏", U"壞", U"丢", U"丟",
                                  U"错", U"錯", U"乱", U"亂", U"脏", U"髒", U"熟", U"成", U"伤",
                                  U"傷", U"出来", U"出來", U"醒", U"哭", U"疼"})
            if (starts(result)) return "nong4";
        const auto numeral = [](char32_t c) {
            return (c >= U'0' && c <= U'9') || (c >= U'０' && c <= U'９') ||
                std::u32string_view(U"零〇一二两兩三四五六七八九十百千万萬").find(c) != std::u32string_view::npos;
        };
        const auto space = [](char32_t c) { return c == U' ' || c == U'\t' || c == U'　'; };
        auto number_end = pos;
        while (number_end && space(text[number_end - 1])) --number_end;
        auto street_end = number_end;
        while (street_end && numeral(text[street_end - 1])) --street_end;
        if (street_end == number_end) return {};
        while (street_end && space(text[street_end - 1])) --street_end;
        if (street_end < 2 || !han(text[street_end - 2]) ||
            std::u32string_view(U"路街巷道").find(text[street_end - 1]) == std::u32string_view::npos)
            return {};
        auto detail = pos + 1;
        while (detail < text.size() && space(text[detail])) ++detail;
        if (detail == text.size() || std::u32string_view(U"，。；、：！？,.;!?）)\n").find(text[detail]) != std::u32string_view::npos)
            return "long4";
        const auto detail_start = detail;
        while (detail < text.size() && numeral(text[detail])) ++detail;
        if (detail != detail_start) {
            while (detail < text.size() && space(text[detail])) ++detail;
            if (detail < text.size() && std::u32string_view(U"号號栋棟幢单單").find(text[detail]) != std::u32string_view::npos)
                return "long4";
        }
        return {};
    }
    case U'更': {
        for (const auto adjective : {U"安全", U"舒适", U"舒適", U"稳定", U"穩定", U"准确", U"準確",
                                     U"严格", U"嚴格", U"清楚", U"清晰", U"便宜", U"昂贵", U"昂貴",
                                     U"公平", U"快捷", U"缓慢", U"緩慢", U"高效", U"可靠", U"方便",
                                     U"明显", U"明顯", U"容易", U"成熟", U"重要", U"合适", U"合適"})
            if (starts(adjective)) return "geng4";
        if (right.empty() || std::u32string_view(U"大小高低好快慢远遠近早晚长長短多少强強弱").find(right.front()) ==
            std::u32string_view::npos) return {};
        if (right.size() == 1 || std::u32string_view(U"一些點点的是就些或和及与與而且").find(right[1]) != std::u32string_view::npos)
            return "geng4";
        const auto comparison = left.substr(left.size() > 12 ? left.size() - 12 : 0);
        return comparison.find(U'比') == comparison.npos ? std::string_view{} : "geng4";
    }
    default:
        return {};
    }
}
}  // namespace

class Model {
public:
    explicit Model(const char* filename) {
        Reader r(filename);
        std::array<char,8> magic{};
        r.read(magic.data(), magic.size());
        const std::string format(magic.data(), magic.size());
        if (format=="G2PN0004") {
            load_capacity(r,filename);
            return;
        }
        contextual = format == "G2PN0002";
        attentive = format == "G2PN0003";
        if (!contextual && !attentive && format != "G2PN0001")
            throw std::runtime_error("unsupported model format");
        buckets = r.number();
        width = r.number();
        unsigned labels = r.number(), bits = r.number();
        threshold = r.real();
        min_count = r.real();
        if (!buckets || buckets > 65536 || !width || width > 256 ||
            !labels || labels > 16384 || (bits != 4 && bits != 6 && bits != 8 && bits != 32))
            throw std::runtime_error("invalid model shape");
        for (unsigned i = 0; i < labels; ++i) {
            auto ch = r.number();
            classes[ch].push_back(i);
            readings.push_back(r.string());
        }
        unsigned entries = r.number();
        if (entries>100000) throw std::runtime_error("invalid dictionary size");
        for (unsigned i = 0; i < entries; ++i) {
            auto ch = r.number();
            fallback.emplace(ch, r.string());
        }
        entries = r.number();
        if (entries>100000) throw std::runtime_error("invalid phrase table size");
#ifdef SPX_MMAP_MODEL
        phrases.reserve(entries);
#endif
        for (unsigned i = 0; i < entries; ++i) {
            auto word = decode(r.string());
            auto at = r.number(1);
            auto count = r.number(2);
            auto pinyin = r.string();
            if (at >= word.size()) throw std::runtime_error("invalid phrase position");
#ifdef SPX_MMAP_MODEL
            auto item = FlashPhrase::from(word, at);
            if (pinyin.size() >= item.reading.size() ||
                std::any_of(word.begin(), word.end(), [](char32_t c) { return !c || c > 0xffff; }))
                throw std::runtime_error("unexpected embedded phrase");
            item.votes = count;
            std::copy(pinyin.begin(), pinyin.end(), item.reading.begin());
            phrases.push_back(item);
#else
            word.push_back(at);
            phrases.emplace(std::move(word), Phrase{std::move(pinyin), count});
#endif
        }
#ifdef SPX_MMAP_MODEL
        std::sort(phrases.begin(), phrases.end(), FlashPhrase::less);
#endif
        embedding.load(r, buckets, width, bits, false);
        context.load(r, width, width, bits, true);
        output.load(r, labels, width, bits, true);
        if (contextual) {
            characters.load(r, buckets, width, bits, false);
            for (auto& block : convolution) block.load(r, width, width * 3, bits, true);
        } else if (attentive) {
            unsigned layers=r.number();
            if (!layers || layers > 8 || width % 4) throw std::runtime_error("invalid attention shape");
            characters.load(r,buckets,width,bits,false);
            positions.load(r,17,width,bits,false);
            attention.resize(layers);
            for (auto& layer : attention) layer.load(r,width,bits);
        }
    }

    void add_rules(const std::string& path) {
        Reader r(path.c_str());
        std::array<char,8> magic{};
        r.read(magic.data(),magic.size());
        if (std::string(magic.data(),magic.size())!="G2PR0001") throw std::runtime_error("invalid rule pack");
        unsigned count=r.number();
        if (count>10000) throw std::runtime_error("invalid rule count");
        for (unsigned i=0;i<count;++i) {
            auto key=decode(r.string());
            auto reading=r.string();
            auto index=r.number(1);
            if (index>=key.size()) throw std::runtime_error("invalid rule position");
            key.push_back(index);
            rules.emplace(std::move(key),std::move(reading));
        }
    }

    void add_dictionary(const char* path) { dictionary=std::make_unique<Lexicon>(path,classes); }

    std::string predict(const Text& text, size_t pos, float* confidence=nullptr) const {
        if (confidence) *confidence=1.f;
        if (pos >= text.size()) throw std::runtime_error("target index outside sentence");
        // The same character also represents ga in transliterations. The
        // reduced class inventory does not always include both readings.
        if (text[pos] == U'伽' && pos && text[pos - 1] == U'瑜') return "jia1";
        auto candidate = classes.find(text[pos]);
        if (candidate == classes.end()) {
            const bool contextual_variant = (!dictionary || dictionary->threshold > 1.f) &&
                (text[pos] == U'傳' || text[pos] == U'長' || text[pos] == U'為');
            const bool lookup_fallback = dictionary && dictionary->covers_fallback(text[pos]);
            if (contextual_variant || lookup_fallback) {
                size_t lo=pos, hi=pos+1;
                while (lo && pos-lo<9 && han(text[lo-1])) --lo;
                while (hi<text.size() && hi-pos<10 && han(text[hi])) ++hi;
                const auto grammar = contextual_variant ? grammatical_reading(text, pos, lo, hi) : std::string_view{};
                bool reviewed = false;
                if (lookup_fallback) {
                    if (const auto* p = dictionary->find(text, pos, lo, hi, &reviewed))
                        if (grammar.empty() || reviewed) return *p;
                }
                if (!grammar.empty()) return std::string(grammar);
            }
            auto common = fallback.find(text[pos]);
            if (common != fallback.end()) return common->second;
            auto supplement = supplementary_pinyin(text[pos]);
            if (!supplement.empty()) return supplement;
            return encode(text[pos]);
        }
        size_t lo = pos, hi = pos + 1;
        while (lo && han(text[lo - 1])) --lo;
        while (hi < text.size() && han(text[hi])) ++hi;
        if (!rules.empty()) {
            for (size_t length=8; length>=2; --length) {
                size_t start=std::max(lo,pos>=length-1 ? pos-(length-1) : 0);
                for (;start<=pos && start+length<=hi;++start) {
                    auto key=text.substr(start,length);
                    key.push_back(pos-start);
                    auto match=rules.find(key);
                    if (match!=rules.end()) return match->second;
                }
            }
        }
        const auto grammar = !dictionary || dictionary->threshold > 1.f
            ? grammatical_reading(text, pos, lo, hi) : std::string_view{};
        const auto use_grammar = !grammar.empty() && std::any_of(candidate->second.begin(), candidate->second.end(),
            [&](unsigned id) { return readings[id] == grammar; });
        if (dictionary && dictionary->threshold > 1.f) {
            bool reviewed = false;
            if (const auto* p = dictionary->find(text, pos, lo, hi, &reviewed))
                if (!use_grammar || reviewed) return *p;
        }
        if (use_grammar) return std::string(grammar);
        if (capacity) {
            float probability;
            auto answer=capacity->predict(text,pos,lo,hi,candidate->second,
                                          dictionary || confidence ? &probability : nullptr);
            if (confidence) *confidence=probability;
            if (dictionary && dictionary->threshold<=1.f && probability<dictionary->threshold)
                if (const auto* p=dictionary->find(text,pos,lo,hi)) return *p;
            return readings[answer];
        }
        auto get = [&](ptrdiff_t offset) -> uint32_t {
            auto at = static_cast<ptrdiff_t>(pos) + offset;
            return at < static_cast<ptrdiff_t>(lo) ? 1u :
                   at >= static_cast<ptrdiff_t>(hi) ? 2u : text[at];
        };
        std::vector<float> sum(width), hidden(width);
        for (int offset = -6; offset <= 6; ++offset)
            embedding.add(mix(mix(mix(2166136261u, 11), offset), get(offset)) % buckets, sum);
        constexpr int windows[][2] = {{-4,5},{-3,4},{-2,3},{-1,2},{0,2},{-1,3},{0,3},{0,4},
                                      {-2,5},{-1,4},{-2,4},{0,5},{-3,3},{-2,4},{-1,4},{0,3},{1,3}};
        for (const auto& window : windows) {
            uint32_t value = mix(mix(2166136261u, 22), window[0]);
            for (int j = 0; j < window[1]; ++j)
                value = mix(value, get(window[0] + j));
            embedding.add(value % buckets, sum);
        }
        if (contextual) {
            // Only infer positions that can reach the center. A three-layer
            // dilated network needs neighborhoods of decreasing width.
            constexpr int length = 17;
            std::vector<std::vector<float>> states(length, std::vector<float>(width));
            for (int i = 0; i < length; ++i) {
                auto cp = get(i - length/2);
                if (cp > 2) characters.add(1 + cp % (buckets - 1), states[i]);
            }
            for (unsigned layer = 0; layer < convolution.size(); ++layer) {
                const int dilation = 1 << layer;
                const int radius = 8 - (2*dilation - 1);
                auto next = states;
                std::vector<float> neighborhood(3*width);
                for (int i = length/2-radius; i <= length/2+radius; ++i) {
                    // PyTorch Conv1d weight storage uses input-channel major order.
                    for (unsigned j = 0; j < width; ++j)
                        for (int k = 0; k < 3; ++k)
                            neighborhood[3*j+k] = states[i+(k-1)*dilation][j];
                    for (unsigned j = 0; j < width; ++j)
                        next[i][j] += std::max(0.f,convolution[layer].dot(j,neighborhood));
                }
                states = std::move(next);
            }
            for (unsigned j = 0; j < width; ++j) sum[j] += states[length/2][j];
        }
        if (attentive) {
            Frames frames(17,std::vector<float>(width));
            const size_t first=pos-lo>=8 ? 0 : 8-(pos-lo);
            const size_t last=std::min(size_t(17),8+hi-pos);
            for (size_t i=first;i<last;++i) {
                characters.add(1+get(ptrdiff_t(i)-8)%(buckets-1),frames[i]);
                positions.add(i,frames[i]);
            }
            for (size_t i=0;i<attention.size();++i) attention[i].apply(frames,first,last,i+1==attention.size());
            for (unsigned j=0;j<width;++j) sum[j]+=frames[8][j];
        }
        for (unsigned i = 0; i < width; ++i) hidden[i] = std::max(0.f, context.dot(i, sum));
        std::vector<float> scores;
        for (auto i : candidate->second) scores.push_back(output.dot(i, hidden));
        auto best = std::max_element(scores.begin(), scores.end());
        float probability=1.f;
        if (confidence || !phrases.empty() || dictionary) {
            float normalizer=0;
            for (float value : scores) normalizer+=std::exp(value-*best);
            probability=1.f/normalizer;
            if (confidence) *confidence=probability;
        }
        if (dictionary && dictionary->threshold<=1.f && probability<dictionary->threshold)
            if (const auto* p=dictionary->find(text,pos,lo,hi)) return *p;
        if (!phrases.empty() && probability<threshold) {
                size_t longest = 0;
                unsigned votes = 0;
                std::string override;
                for (size_t start = std::max(lo, pos > 4 ? pos - 4 : 0); start <= pos; ++start) {
                    for (size_t end = pos + 1; end <= std::min(hi, start + 5); ++end) {
                        size_t length = end - start;
                        if (length < 2 || length < longest) continue;
#ifdef SPX_MMAP_MODEL
                        auto span = std::u32string_view(text).substr(start, length);
                        if (std::any_of(span.begin(), span.end(), [](char32_t c) { return !c || c>0xffff; })) continue;
                        const auto key = FlashPhrase::from(span, pos-start);
                        const auto match = std::lower_bound(phrases.begin(), phrases.end(), key, FlashPhrase::less);
                        if (match==phrases.end() || FlashPhrase::less(key,*match) || match->votes<min_count) continue;
                        const std::string py(match->reading.data());
                        const unsigned count=match->votes;
#else
                        auto key = text.substr(start, length);
                        key.push_back(pos - start);
                        auto match = phrases.find(key);
                        if (match == phrases.end() || match->second.count < min_count) continue;
                        auto [py, count] = match->second;
#endif
                        if (length > longest || count > votes || (count == votes && py > override)) {
                            longest = length;
                            votes = count;
                            override = py;
                        }
                    }
                }
                if (longest) return override;
        }
        return readings[candidate->second[best - scores.begin()]];
    }
private:
    void load_capacity(Reader& reader,const char* filename) {
        const auto width=reader.number(), layers=reader.number(), window=reader.number(), bits=reader.number();
        const auto labels=reader.number(), fallback_size=reader.number(), vocabulary_size=reader.number();
        const auto unknown=reader.number(), bos=reader.number(), eos=reader.number();
        if (!width || width>512 || width%4 || !layers || layers>12 || !window || window>32 ||
            (bits!=4 && bits!=8 && bits!=32) || !labels || labels>16384 ||
            fallback_size>100000 || vocabulary_size>100000)
            throw std::runtime_error("invalid capacity model shape");
        for (unsigned i=0;i<labels;++i) {
            auto ch=reader.number();
            classes[ch].push_back(i);
            readings.push_back(reader.string());
        }
        for (unsigned i=0;i<fallback_size;++i) {
            auto ch=reader.number();
            fallback.emplace(ch,reader.string());
        }
        capacity=std::make_unique<CapacityNetwork>(reader,filename,width,window,layers,bits,
                                                   labels,vocabulary_size,unknown,bos,eos);
    }

    std::unique_ptr<CapacityNetwork> capacity;
    unsigned buckets{}, width{};
    float threshold{}, min_count{};
    std::unique_ptr<Lexicon> dictionary;
    bool contextual = false, attentive = false;
    Matrix embedding, context, output, characters, positions;
    std::vector<Attention> attention;
    std::array<Matrix,3> convolution;
    std::vector<std::string> readings;
    std::unordered_map<char32_t,std::vector<unsigned>> classes;
    std::unordered_map<char32_t,std::string> fallback;
#ifdef SPX_MMAP_MODEL
    std::vector<FlashPhrase> phrases;
#else
    std::unordered_map<Text,Phrase> phrases;
#endif
    std::unordered_map<Text,std::string> rules;
};

// The caller owns the returned handle and the output buffer. Prediction
// returns the required buffer size (including NUL), or -1 on invalid input.
extern "C" {
void* g2p_load(const char* path) {
    try { return path ? new Model(path) : nullptr; }
    catch (...) { return nullptr; }
}

void* g2p_load_with_dictionary(const char* path,const char* dictionary_path) {
    if (!path || !dictionary_path) return nullptr;
    try {
        auto model=std::make_unique<Model>(path);
        model->add_dictionary(dictionary_path);
        return model.release();
    } catch (...) {
        return nullptr;
    }
}

void g2p_free(void* handle) { delete static_cast<Model*>(handle); }

int g2p_predict(void* handle,const char* sentence,uint32_t index,char* dest,size_t size) {
    if (!handle || !sentence || (!dest && size)) return -1;
    try {
        auto value=static_cast<const Model*>(handle)->predict(decode(sentence),index);
        if (size > value.size()) std::memcpy(dest,value.c_str(),value.size()+1);
        return static_cast<int>(value.size()+1);
    } catch (...) {
        return -1;
    }
}
}
#ifndef G2P_LIBRARY
int main(int argc, char** argv) {
    if (argc < 2 || argc > 5) {
        std::cerr << "Usage: g2p MODEL [--target|--bench|--scores] [RULES | --dict DICTIONARY]\n"
                     "--target/--bench input: Unicode-index<TAB>sentence[<TAB>gold]\n";
        return 2;
    }
    try {
        auto start = std::chrono::steady_clock::now();
        Model model(argv[1]);
        std::string mode = argc >= 3 ? argv[2] : "", line;
        if (mode=="--dict" && argc==4) {
            model.add_dictionary(argv[3]);mode.clear();
        } else if (argc==5 && std::string_view(argv[3])=="--dict") {
            model.add_dictionary(argv[4]);
        } else if (argc==4) {
            model.add_rules(argv[3]);
        } else if (argc==5) {
            throw std::runtime_error("expected --dict DICTIONARY");
        }
        if (!mode.empty() && mode != "--target" && mode != "--bench" && mode != "--scores")
            throw std::runtime_error("unknown mode");
        size_t count = 0, correct = 0;
        double micros = 0;
        while (std::getline(std::cin, line)) {
            if (mode.empty()) {
                auto text = decode(line);
                for (size_t i = 0; i < text.size(); ++i)
                    std::cout << (i ? " " : "") << model.predict(text, i);
                std::cout << '\n';
                continue;
            }
            auto first = line.find('\t'), second = line.find('\t', first + 1);
            if (first == std::string::npos || (mode == "--bench" && second == std::string::npos))
                throw std::runtime_error("expected tab-separated input");
            size_t consumed;
            size_t index = std::stoull(line.substr(0, first), &consumed);
            if (consumed != first) throw std::runtime_error("invalid target index");
            auto text = decode(line.substr(first + 1, second - first - 1));
            auto now = std::chrono::steady_clock::now();
            float confidence;
            auto out = model.predict(text,index,mode=="--scores" ? &confidence : nullptr);
            micros += std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-now).count();
            ++count;
            if (mode == "--bench") correct += out == line.substr(second + 1);
            else if (mode=="--scores") std::cout << out << '\t' << confidence << '\n';
            else std::cout << out << '\n';
        }
        if (mode == "--bench")
            std::cout << "{\"correct\":" << correct << ",\"count\":" << count
                      << ",\"mean_us\":" << micros/std::max(size_t(1),count)
                      << ",\"elapsed_ms\":" << std::chrono::duration<double,std::milli>(
                          std::chrono::steady_clock::now()-start).count() << "}\n";
    } catch (const std::exception& error) {
        std::cerr << "g2p: " << error.what() << '\n';
        return 1;
    }
}

#endif
