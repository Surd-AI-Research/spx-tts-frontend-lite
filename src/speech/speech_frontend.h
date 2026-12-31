#pragma once

#include <memory>

#include "english_frontend.h"
#include "markdown.h"

namespace spx_tts {

struct TextClause {
    Phones phones;
    const char* boundary;
};

class Frontend {
public:
    // The English assets remain owned by the caller and must outlive this instance.
    // A frontend instance is used by one synthesis stream at a time.
    Frontend(std::string_view phones, std::string_view english_lexicon, std::string_view english_network,
             std::string mandarin_model, std::string mandarin_lexicon);
    ~Frontend();

    std::vector<TextClause> prepare(std::string_view text, bool keep_model);
    std::vector<TextClause> prepare(std::string_view text, bool keep_model, spx_g2p::MarkdownMode markdown,
                                    bool streaming = true);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace spx_tts
