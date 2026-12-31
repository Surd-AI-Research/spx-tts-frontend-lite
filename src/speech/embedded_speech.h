#pragma once

#include "speech_frontend.h"

namespace spx_tts {

std::vector<TextClause> prepare_text(std::string_view text, std::string_view phone_table, bool keep_model);

std::vector<TextClause> prepare_text(std::string_view text, std::string_view phone_table, bool keep_model,
                                    spx_g2p::MarkdownMode markdown);

}  // namespace spx_tts
