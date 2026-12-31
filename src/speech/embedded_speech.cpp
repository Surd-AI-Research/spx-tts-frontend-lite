#include "embedded_speech.h"

#include <cstring>
#ifdef SPX_DEFLATE_ENGLISH
#include "miniz.h"
#include <cstdint>
#include <stdexcept>
#endif

extern const char model_start[] asm("_binary_model_bin_start");
extern const char model_end[] asm("_binary_model_bin_end");
extern const char lexicon_start[] asm("_binary_lexicon_bin_start");
extern const char lexicon_end[] asm("_binary_lexicon_bin_end");
extern const char english_start[] asm("_binary_english_lexicon_bin_start");
extern const char english_end[] asm("_binary_english_lexicon_bin_end");
extern const char network_start[] asm("_binary_english_nn_bin_start");
extern const char network_end[] asm("_binary_english_nn_bin_end");

std::string_view embedded_g2p_asset(const char* name) {
    if (std::strcmp(name, "model") == 0) return {model_start, size_t(model_end - model_start)};
    if (std::strcmp(name, "lexicon") == 0) return {lexicon_start, size_t(lexicon_end - lexicon_start)};
    return {};
}

namespace spx_tts {

static std::string_view english_data() {
#ifdef SPX_DEFLATE_ENGLISH
    // Frontend retains views into the lexicon throughout its lifetime.
    static const auto data = [] {
        const size_t bytes = english_end - english_start;
        uint32_t size = 0;
        if (bytes <= sizeof(size)) throw std::runtime_error("missing English lexicon");
        std::memcpy(&size, english_start, sizeof(size));
        if (!size || size > 4 * 1024 * 1024) throw std::runtime_error("invalid English lexicon size");
        std::string unpacked(size, '\0');
        if (tinfl_decompress_mem_to_mem(unpacked.data(), size, english_start + sizeof(size),
                bytes - sizeof(size), TINFL_FLAG_PARSE_ZLIB_HEADER) != size)
            throw std::runtime_error("invalid compressed English lexicon");
        return unpacked;
    }();
    return data;
#else
    return {english_start, size_t(english_end - english_start)};
#endif
}

std::vector<TextClause> prepare_text(std::string_view text, std::string_view phone_table, bool keep_model) {
    return prepare_text(text, phone_table, keep_model, spx_g2p::MarkdownMode::strip);
}

std::vector<TextClause> prepare_text(std::string_view text, std::string_view phone_table, bool keep_model,
                                    spx_g2p::MarkdownMode markdown) {
    static Frontend frontend(phone_table, english_data(),
                             {network_start, size_t(network_end - network_start)}, "model", "lexicon");
    return frontend.prepare(text, keep_model, markdown);
}

}  // namespace spx_tts
