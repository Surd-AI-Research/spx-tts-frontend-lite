#include "year_context.h"
#include "number_context.h"
#include "sparse_terms.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <string>

#include "year_model.inc"
#include "terminal_year.inc"
#include "year_pairs.inc"
#include "year_scope.inc"

namespace spx_g2p {
namespace {
#include "dash_context.inc"
using EditionTerm = ContextTerm<1>;
#include "edition_year.inc"
#include "heading_year.inc"
#include "prose_readings.inc"
#include "title_context.inc"
#include "calendar_abbreviations.inc"
#include "narrative_role.inc"
#include "opening_span.inc"

bool digit(char32_t c) { return c >= U'0' && c <= U'9'; }
bool letter(char32_t c) { return (c >= U'a' && c <= U'z') || (c >= U'A' && c <= U'Z'); }
bool space(char32_t c) { return c == U' ' || c == U'\t' || c == U'\r' || c == 0xa0; }
bool context_character(char32_t c) {
    return c < 128 || c == 0xa0 || c == U'—' || c == U'€' || c == U'£' || c == U'¥';
}

bool inner_apostrophe(std::u32string_view text, size_t at) {
    return text[at] == U'\'' && at && at + 1 < text.size() && letter(text[at - 1]) && letter(text[at + 1]);
}

std::u32string_view token(std::u32string_view text, size_t& at, bool left) {
    if (left) {
        while (at && space(text[at - 1])) --at;
        if (!at || text[at - 1] == U'\n' || !context_character(text[at - 1])) return {};
        const auto end = at--;
        if (letter(text[at])) {
            while (at && (letter(text[at - 1]) || inner_apostrophe(text, at - 1))) --at;
        } else if (digit(text[at])) {
            while (at && digit(text[at - 1])) --at;
        }
        return text.substr(at, end - at);
    }
    while (at < text.size() && space(text[at])) ++at;
    if (at == text.size() || text[at] == U'\n' || !context_character(text[at])) return {};
    const auto start = at++;
    if (letter(text[start])) {
        while (at < text.size() && (letter(text[at]) || inner_apostrophe(text, at))) ++at;
    } else if (digit(text[start])) {
        while (at < text.size() && digit(text[at])) ++at;
    }
    return text.substr(start, at - start);
}

std::string shape(std::u32string_view value) {
    if (value.empty()) return {};
    if (digit(value.front())) return "#" + std::to_string(value.size());
    if (value == U"—") return "—";
    if (value == U"€") return "€";
    if (value == U"£") return "£";
    if (value == U"¥") return "¥";
    std::string result;
    for (const auto c : value.substr(0, 64))
        result.push_back(static_cast<char>(c >= U'A' && c <= U'Z' ? c + (U'a' - U'A') : c));
    return result;
}

uint32_t rotl(uint32_t x, unsigned n) { return (x << n) | (x >> (32 - n)); }

// MurmurHash3 x86-32 with seed zero, matching the signed training feature hash.
uint32_t feature_hash(std::initializer_list<std::string_view> parts) {
    uint32_t hash = 0, word = 0, size = 0;
    const auto mix = [](uint32_t x) { return rotl(x * 0xcc9e2d51u, 15) * 0x1b873593u; };
    for (const auto part : parts) {
        for (const unsigned char byte : part) {
            word |= uint32_t(byte) << ((size % 4) * 8);
            if (++size % 4 == 0) {
                hash = rotl(hash ^ mix(word), 13) * 5 + 0xe6546b64u;
                word = 0;
            }
        }
    }
    hash ^= mix(word) ^ size;
    hash ^= hash >> 16;
    hash *= 0x85ebca6bu;
    hash ^= hash >> 13;
    hash *= 0xc2b2ae35u;
    hash ^= hash >> 16;
    return hash;
}

int feature(std::initializer_list<std::string_view> parts, const int8_t* weights = year_model::weights) {
    const auto hash = feature_hash(parts);
    const bool negative = (hash >> 31) != 0;
    const auto bucket = (negative ? 0u - hash : hash) % std::size(year_model::weights);
    return negative ? -weights[bucket] : weights[bucket];
}

using Context = std::array<std::string, 6>;

int context_score(const Context& context, char side, const int8_t* weights = year_model::weights, size_t limit = 6) {
    if (limit > context.size()) limit = context.size();
    const std::string_view prefix(&side, 1);
    if (context.front().empty()) return feature({prefix, ":boundary"}, weights);
    int score = 0;
    for (size_t i = 0; i < limit && !context[i].empty(); ++i) {
        const auto item = std::string_view(context[i]);
        bool seen = false;
        for (size_t j = 0; j < i; ++j) seen |= context[j] == item;
        if (!seen) score += feature({prefix, "=", item}, weights);
        const char position = static_cast<char>('0' + i);
        const std::string_view index(&position, 1);
        if (i < 3) score += feature({prefix, index, "=", item}, weights);
        if (i < 4 && i + 1 < limit && !context[i + 1].empty())
            score += feature({prefix, index, ":", item, ":", context[i + 1]}, weights);
    }
    return score;
}

bool range_connector(std::string_view term) {
    return term == "-" || term == "—" || term == "~" || term == "to" ||
           term == "through" || term == "until" || term == "and";
}

bool paired_number(const Context& context) {
    if ((range_connector(context[0]) || context[0] == ",") && context[1] == "#4") return true;
    return context[2] == "#4" &&
        ((context[0] == "," && range_connector(context[1])) ||
         (context[1] == "," && range_connector(context[0])));
}

bool date_construction(const Context& left, const Context& right) {
    if (left[0] == "(" && right[0] == ")") return true;
    for (const auto event : {"season", "election", "olympics", "championship", "census", "games"})
        if (right[0] == event && left[0] != "-") return true;

    bool temporal_preposition = false;
    for (const auto prep : {"in", "by", "of", "from", "since", "until", "before", "after", "during"})
        if (left[0] == prep) temporal_preposition = true;
    if (!temporal_preposition) return false;
    if (right[0].empty()) return true;
    if ((left[0] == "in" || left[0] == "during" || left[0] == "since" || left[0] == "until") &&
        (right[0] == "was" || right[0] == "were" || right[0] == "by" || right[0] == "is")) return true;
    for (const auto continuation : {",", ".", ";", ")", "and", "but", "when", "once", "while", "then",
                                    "the", "a", "an", "he", "she", "it", "they", "we", "his", "her",
                                    "to", "at", "on", "with", "due", "as", "after", "before", "shortly", "soon"})
        if (right[0] == continuation) return true;
    return false;
}

}  // namespace

// Mask both endpoints. The layout of a heading and surrounding words
// distinguish historical dates from prices, subtraction and part numbers.
template<bool amount, size_t N>
static int dash_margin(std::u32string_view text, size_t start, size_t end,
                       const uint32_t (&keys)[N], const int8_t (&weights)[N], int bias) {
    const auto weight = [&](std::string_view prefix, std::string_view word) {
        const auto hash = feature_hash({prefix, word});
        const auto pos = std::lower_bound(std::begin(keys), std::end(keys), hash);
        return pos != std::end(keys) && *pos == hash ? weights[pos - keys] : 0;
    };
    auto score = bias + weight("R=", shape(token(text, end, false)));
    auto word = token(text, start, true);
    const bool comma = word == U",";
    const bool separated = word == U"," || word == U":" || word == U"(";
    if (separated) {
        score += weight("sep=", shape(word));
        word = token(text, start, true);
    }
    unsigned capitals = 0;
    std::array<std::string, 5> seen;
    for (size_t i = 0; i < seen.size() && !word.empty() && letter(word.front()); ++i) {
        seen[i] = shape(word);
        if (amount && i < 3) score += weight(i == 0 ? "0=" : i == 1 ? "1=" : "2=", seen[i]);
        if (std::find(seen.begin(), seen.begin() + i, seen[i]) == seen.begin() + i)
            score += weight("L=", seen[i]);
        if (word.front() >= U'A' && word.front() <= U'Z')
            ++capitals;
        word = token(text, start, true);
    }
    if (!amount && comma && capitals >= 3) score += weight("long_title", "");
    return score + (separated && capitals >= 2 ? weight("heading", "") : 0);
}

int journal_margin(std::u32string_view text, size_t volume, size_t end) {
    return dash_margin<true>(text, volume, end, kJournalKeys, kJournalWeights, kJournalBias);
}

int dash_year_margin(std::u32string_view text, size_t start, size_t end) {
    return dash_margin<false>(text, start, end, kDashKeys, kDashWeights, kDashBias);
}

int dash_amount_margin(std::u32string_view text, size_t start, size_t end) {
    return dash_margin<true>(text, start, end, kAmountKeys, kAmountWeights, kAmountBias);
}

// Score the context around both endpoints together. For an age followed
// by a year only the year is masked, leaving the age shape on the left.
int year_pair_margin(std::u32string_view text, size_t start, size_t end) {
    if (end > text.size() || end < start || end - start < 4) return 0;
    Context left{}, right{};
    const char prefix[]{static_cast<char>(text[start]), static_cast<char>(text[start + 1])};
    // In coordinated ranges the second clause can omit its subject.
    // Borrow the first range's context only across an exact adjacent pair.
    auto probe = start;
    if (shape(token(text, probe, true)) == "between" && shape(token(text, probe, true)) == "and") {
        auto last = token(text, probe, true);
        if (last == U",") last = token(text, probe, true);
        if (shape(last) == "#4" && shape(token(text, probe, true)) == "and" &&
            shape(token(text, probe, true)) == "#4") {
            const auto prior = probe;
            if (shape(token(text, probe, true)) == "between") start = prior;
        }
    }
    // A short parenthetical or an offset appositive can hide the noun or
    // verb that governs "from ... to ...". Never cross a sentence or line.
    auto scope = start;
    size_t after_from = 0;
    if (shape(token(text, scope, true)) == "from") {
        const auto closer = token(text, scope, true);
        if (closer == U")" || closer == U"]") {
            const auto open = closer == U")" ? U"(" : U"[";
            for (int n = 0; n < 12; ++n) {
                const auto item = token(text, scope, true);
                if (item == open) {
                    after_from = scope;
                    break;
                }
                if (item.empty() || (!letter(item.front()) && item != U"," && item != U"-")) break;
            }
        } else if (closer == U",") {
            // Skip a paired comma only for an adverbial, not a named
            // institution such as "a local association, from ...".
            const auto before_comma = scope;
            const auto noun = shape(token(text, scope, true));
            const auto prep = shape(token(text, scope, true));
            if (((noun == "average" && prep == "on") || (noun == "total" && prep == "in")) &&
                token(text, scope, true) == U",") after_from = scope;
            else after_from = before_comma;
        }
    }
    bool proper = false;
    for (size_t i = 0; i < 5; ++i) {
        if (i == 1 && after_from) start = after_from;
        const auto word = token(text, start, true);
        if (word.empty() || (!letter(word.front()) && !digit(word.front()))) break;
        left[i] = shape(word);
        // Suppress hash collisions from previously unseen place names.
        if (i == 1) proper = word.front() >= U'A' && word.front() <= U'Z';
        if (i == 2 && proper && (left[2] == "in" || left[2] == "to" ||
                                 left[2] == "near" || left[2] == "outside" || left[2] == "at")) left[1] = "<name>";
    }
    // A change to an amount and a personal migration can both be
    // followed by an unlabelled range. Resolve the governing phrase first.
    if (left[0] == "from" || left[0] == "between") {
        for (const auto noun : {"salary", "wage", "price", "fare", "rent", "balance", "fee"}) {
            if (left[1] == noun || (left[2] == noun &&
                (left[1] == "moved" || left[1] == "rose" || left[1] == "fell" ||
                 left[1] == "ranged" || left[1] == "changed"))) return -96;
        }
        if (left[1] == "emigrated" || left[1] == "immigrated") return 96;
    }
    const auto next = token(text, end, false);
    if (!next.empty() && letter(next.front())) right[0] = shape(next);
    static_assert(std::size(year_model::pairs) == std::size(year_model::weights));
    const auto weights = year_model::pairs;
    int score = feature({"bias"}, weights) + feature({"prefix=", std::string_view(prefix, 2)}, weights)
        + context_score(left, 'L', weights, 5) + context_score(right, 'R', weights, 1);
    if (!left[0].empty() && !right[0].empty())
        score += feature({"bridge=", left[0], ":", right[0]}, weights);
    if ((left[0] == "between" || left[0] == "from") && !left[1].empty()) {
        static_assert(std::size(year_model::scope_keys) == std::size(year_model::scope_offsets));
        const auto begin = std::begin(year_model::scope_keys);
        const auto last = std::end(year_model::scope_keys);
        // Match work_frames: pool plural objects only with a learned cue.
        const bool plural = left[0] == "between" && left[1].back() == 's';
        auto selected = feature_hash({"L0:", left[0], ":", left[1]});
        auto term = std::lower_bound(begin, last, selected);
        const bool work = left[0] == "between" && (term == last || *term != selected);
        if (work) {
            selected = feature_hash({"work0:between:", plural ? std::string_view("*s") : left[1]});
            term = std::lower_bound(begin, last, selected);
        }
        if (term != last && *term == selected) {
            const auto prefix = work ? "work:" : "prior:";
            int delta = year_model::scope_offsets[term - begin];
            bool evidence = false;
            for (size_t i = 2; i < 5 && !left[i].empty(); ++i) {
                const auto prior = feature_hash({prefix, left[i]});
                const auto cue = std::lower_bound(begin, last, prior);
                if (cue != last && *cue == prior) {
                    delta += year_model::scope_offsets[cue - begin];
                    evidence = true;
                }
            }
            if (!work || !plural || evidence) score += 4 * delta;
        }
    }
    return score;
}

namespace {
template<size_t N>
int role_weight(const SparseTerms<1, N>& table, uint32_t key) {
    const auto* row = table.find(key);
    return row ? row[0] : 0;
}

constexpr auto editions = split_terms(kEditionTerms);
constexpr auto prose_terms = split_terms(kProseTerms);
constexpr auto narratives = split_terms(kNarrativeTerms);

EditionReading narrative_role(std::u32string_view text, size_t before, size_t end, std::string_view det) {
    const auto previous = token(text, before, true);
    const auto first = token(text, end, false);
    const auto left = shape(previous);
    const bool terminal = first.empty() || (first == U"." && (end == text.size() || space(text[end]))) ||
                          first == U";" || first == U"!" || first == U"?";
    if (!terminal && !letter(first.front()) && first != U",") return EditionReading::unknown;
    if (first == U"," && end < text.size() && digit(text[end])) return EditionReading::unknown;
    const auto next = terminal ? std::u32string_view{} : token(text, end, false);
    const auto word = shape(first);
    const auto right = shape(next);
    const auto weight = [](std::string_view pos, std::string_view term) {
        return role_weight(narratives, feature_hash({pos, term}));
    };
    const auto plural = [](std::string_view w) {
        return w.size() > 3 && w.back() == 's' && w[w.size() - 2] != 's';
    };
    int score = weight("L0=", det) + weight("L1=", left) +
                weight("R0=", word) + weight("R1=", right);
    if (plural(word)) score += weight("R0=", "<plural>");
    if (plural(right)) score += weight("R1=", "<plural>") + (det == "in" ? weight("plural_after=", word) : 0);
    if (det == "in") {
        // A bare negative year score is insufficient to infer a PIN or
        // probability. Require a command or an explicit ratio construction.
        const bool boundary = terminal || first == U",";
        if (left == "type" || left == "key" || left == "typing" || left == "keying" ||
            left == "typed" || left == "keyed") {
            const auto governor = shape(token(text, before, true));
            int infinitive = 0;
            if (governor == "to") {
                // An intervening object pronoun can hide the verb:
                // "taught her to type" versus "asked her to type".
                const auto prior = shape(token(text, before, true));
                infinitive = weight("infinitive=", prior);
                if (prior == "how" || prior == "me" || prior == "you" || prior == "him" || prior == "her" ||
                    prior == "us" || prior == "them") {
                    const auto verb = weight("infinitive=", shape(token(text, before, true)));
                    if (verb) infinitive = verb;
                }
            }
            const auto command = infinitive ? infinitive : weight("L2=", governor.empty() ? "<start>" : governor);
            score += command;
            // Unknown modifiers of a noun ("house key") alone cannot
            // establish a command. Require learned left-context evidence.
            if (command < 0 && score <= -20 && (boundary || word == "to" || word == "then" ||
                word == "please" || word == "now" || word == "before" || word == "after" ||
                word == "using" || word == "on" || word == "with" || word == "into" ||
                word == "for" || word == "instead" || (word == "followed" && right == "by") || (word == "when" && right == "prompted") ||
                (word == "as" && right == "your") ||
                (word == "and" && (right == "press" || right == "tap" || right == "hit" ||
                                   right == "select" || right == "click" || right == "pressed" ||
                                   right == "selected" || right == "clicked" || right == "tapped")))) return EditionReading::digits;
            if (score >= 32 && terminal) return EditionReading::year;
        }
        if (boundary) {
            for (const auto numerator : {"one", "two", "three", "four", "five", "six", "seven",
                                         "eight", "nine", "ten", "#1", "#2", "#3"}) {
                if (left != numerator) continue;
                auto cue = shape(token(text, before, true));
                if (cue == "about" || cue == "roughly" || cue == "approximately" ||
                    cue == "nearly" || cue == "around") cue = shape(token(text, before, true));
                if (cue == "to") {
                    const auto comparison = shape(token(text, before, true));
                    if (comparison != "close" && comparison != "closer" && comparison != "equal" &&
                        comparison != "near" && comparison != "nearer") break;
                    cue = shape(token(text, before, true));
                }
                if (cue == "are" || cue == "is" || cue == "was" || cue == "were" || cue == "of" || cue == "at")
                    cue = shape(token(text, before, true));
                if (cue == "odds" || cue == "chance" || cue == "chances" || cue == "risk" ||
                    cue == "probability" || cue == "ratio" || cue == "rate" || cue == "frequency")
                    return EditionReading::count;
                break;
            }
        }
        // Exclude probabilities, adjacent number fields and measurements.
        if (terminal) return EditionReading::unknown;
        // A plural location or duration after a number usually describes
        // a quantity. Leave abbreviated units to the measurement parser.
        if (score <= -40 && plural(word) && first.front() >= U'a' &&
            role_weight(editions, feature_hash({word})) <= -32) return EditionReading::count;
        if (score <= -40 && plural(right) && weight("R1=", right) < 0 &&
            weight("plural_after=", word) < 0) return EditionReading::count;
        if ((!previous.empty() && digit(previous.front())) || (!next.empty() && digit(next.front())) ||
            (word != "," && !weight("R0=", word))) return EditionReading::unknown;
        return score >= 32 ? EditionReading::year : EditionReading::unknown;
    }
    // Only recover counts missed by the title model. A following verb
    // ending in s ("the 1980 record stands") is not a plural head.
    if (terminal || det == "a" || det == "an" || first.front() < U'a' || word.size() < 3 ||
        (!plural(word) && (next.empty() || next.front() < U'a' ||
            role_weight(editions, feature_hash({right})) > -32))) return EditionReading::unknown;
    return score <= -20 ? EditionReading::count : EditionReading::unknown;
}
// Use the existing calendar score as a frozen prior. The small residual
// sees the two adjacent words on either side and an anonymized author.
bool prose_reading(std::u32string_view text, size_t start, size_t end,
                   const Context& left, const Context& right, int prior) {
    const auto& table = prose_terms;
    const auto& prev = left[0];
    const auto& next = right[0];
    const bool edge = next.empty() || next == "." || next == "," || next == ")" || next == "\"";
    const bool round = text[start] == U'1' && text[end - 2] == U'0' && text[end - 1] == U'0';
    const bool narrative = round && ((edge && (prev == "of" || prev == "was")) ||
        (prev == "by" || prev == "a"));
    const bool temporal = prev == "in" || prev == "during" || prev == "throughout" ||
        prev == "since" || prev == "until";
    if (!narrative && !temporal && !edge) return false;
    if (!round && (prev == "of" || prev == "was" || prev == "by" || prev == "a")) return false;
    if (!narrative && text[start] == U'1' && text[start + 1] < U'5') return false;
    auto score = role_weight(table, feature_hash({"bias"})) + std::clamp(prior, -64, 64) / 4;
    const bool citation = prev == "(" || (next == "," &&
        (right[1] == "p" || right[1] == "pp" || right[1] == "page"));
    bool left_evidence = false;
    auto before = start;
    for (size_t i = 0; i < 2; ++i) {
        const auto raw = token(text, before, true);
        auto word = std::string_view(left[i]);
        auto weight = role_weight(table, feature_hash({i ? "L1=" : "L0=", word}));
        // An isolated capital at sentence start can be an imperative
        // ("Pay 1985"). Only anonymize it when the syntax implies a citation.
        if (!weight && edge && !narrative && (citation || (before && !left[i + 1].empty())) &&
            !raw.empty() && raw[0] >= U'A' && raw[0] <= U'Z' &&
            (i == 0 || prev == "(" || prev == ",") && raw.size() >= (citation ? 2u : 3u))
            weight = role_weight(table, feature_hash({i ? "L1=@" : "L0=@"}));
        left_evidence |= weight >= 24;
        score += weight + role_weight(table, feature_hash({i ? "R1=" : "R0=", right[i]}));
    }
    if (edge && !narrative && !left_evidence) return false;
    return score >= (narrative ? 6 : 26);
}

}  // namespace

// Use only the surrounding words. Keep the original spelling on weak
// evidence, especially when an abbreviated month could be a person's name.
bool calendar_abbreviation(std::u32string_view text, size_t start, size_t end, bool weekday) {
    static constexpr auto table = split_terms(kCalendarNames);
    int margin = -36;
    const auto add = [&](std::string_view slot, std::u32string_view word) {
        if (word.empty() || !letter(word.front())) return;
        if (const auto* weights = table.find(feature_hash({slot, shape(word)})))
            margin += weights[weekday ? 1 : 0];
    };
    const auto adjacent = token(text, start, true);
    auto prior = token(text, start, true);
    // Preserve the source noun across a copula, as in "the letter is
    // from Jan." versus "the exhibition is from Jan. to Mar."
    if (shape(adjacent) == "from" && (shape(prior) == "is" || shape(prior) == "was" ||
        shape(prior) == "are" || shape(prior) == "were")) prior = token(text, start, true);
    add("L0=", adjacent);
    add("L1=", prior);
    add("R0=", token(text, end, false));
    return margin >= 0;
}

// Letter case and local syntax distinguish "in St Agnes" from "on Oak St".
// Keep unknown abbreviations intact when the winning logit is uncertain.
TitleRole classify_title(std::u32string_view text, size_t start, size_t end, bool suffix) {
    static constexpr auto table = split_terms(kTitleTerms);
    std::array<int, 3> scores{};
    const auto add = [&](std::initializer_list<std::string_view> parts) {
        if (const auto* w = table.find(feature_hash(parts)))
            for (size_t i = 0; i < scores.size(); ++i) scores[i] += w[i];
    };
    const std::string_view kind = suffix ? "suffix" : "st";
    add({kind});
    for (const bool left : {true, false}) {
        auto pos = left ? start : end;
        for (unsigned i = 0; i < 2; ++i) {
            auto raw = token(text, pos, left);
            if (suffix && left && !i && raw == U",") raw = token(text, pos, true);
            const auto c = raw.empty() ? U'\0' : raw.front();
            const bool upper = c >= U'A' && c <= U'Z';
            const auto type = raw.empty() ? "end" : upper ? "upper" :
                letter(c) ? "lower" : digit(c) ? "digit" : "mark";
            const auto slot = left ? (i ? ":L1" : ":L0") : (i ? ":R1" : ":R0");
            add({kind, slot, ":", type});
            if (letter(c) && !(upper && !i && left == suffix))
                add({kind, slot, "=", shape(raw)});
        }
    }
    if (scores[0] >= std::max(scores[1], scores[2]) + 32) return TitleRole::literal;
    if (scores[1] >= std::max(scores[0], scores[2]) + 16) return TitleRole::title;
    if (!suffix && scores[2] >= std::max(scores[0], scores[1]) + 16) return TitleRole::street;
    return TitleRole::unknown;
}

// At a sentence opening there is no subject on the left of the dates.
// Use the first clause on the right, including the subject after a comma.
int opening_span_margin(std::u32string_view text, size_t clause) {
    static constexpr auto table = split_terms(kOpeningSpan);
    const int bias = role_weight(table, feature_hash({"bias"}));
    int margin = bias;
    Context words{};
    int head = 0;
    size_t i = 0;
    for (; i < words.size(); ++i) {
        const auto item = token(text, clause, false);
        if (item.empty() || (!letter(item.front()) && !digit(item.front()))) break;
        words[i] = shape(item);
        if (!i) {
            head = role_weight(table, feature_hash({"R0=", words[i]}));
            margin += head;
        }
        if (std::find(words.begin(), words.begin() + i, words[i]) == words.begin() + i)
            margin += role_weight(table, feature_hash({"R=", words[i]}));
    }
    // An immediate plural subject followed by a passive verb counts items.
    if (i >= 2 && words[0].size() > 2 && words[0].back() == 's' &&
        (words[1] == "were" || words[1] == "are")) return -32;
    // A single counted noun can close the sentence ("... and 1924 cars.").
    // Require a known head and a stronger count score than the bias alone.
    if (i == 1 && head != 0 && head < 12 && margin < bias) return margin;
    // A schedule verb alone is not evidence of a count if the clause
    // starts with a likely grammatical subject.
    if (i < 2 || (margin < 0 && head >= 12)) return 0;
    return margin;
}

bool narrative_year_pair(std::u32string_view text, size_t start, size_t end) {
    if (end > text.size() || start >= end || shape(token(text, start, true)) != "in") return false;
    auto head = token(text, start, true);
    std::string place = "-";
    // Phrasal verbs such as "shut down" share the verb's event features.
    if (head == U"down" || head == U"up" || head == U"out" || head == U"off")
        head = token(text, start, true);
    // Allow a short place phrase, including "City, Country". Stop at
    // punctuation or a lower-case word other than a locative preposition.
    if (!head.empty() && head.front() >= U'A' && head.front() <= U'Z') {
        auto cursor = start;
        for (int i = 0; i < 5; ++i) {
            const auto part = token(text, cursor, true);
            if (part == U"," || (!part.empty() && part.front() >= U'A' && part.front() <= U'Z')) continue;
            if (part == U"in" || part == U"near" || part == U"at" || part == U"outside") {
                place = shape(part);
                head = token(text, cursor, true);
            }
            break;
        }
    }
    const auto next = token(text, end, false);
    const auto tail = next.empty() || !letter(next.front()) ? "end" : shape(next);
    const auto weight = [](std::string_view pos, std::string_view word) {
        return role_weight(narratives, feature_hash({pos, word}));
    };
    return weight("pair_head=", shape(head)) + weight("pair_tail=", tail) +
           weight("pair_place=", place) >= 32;
}

// Limit this head to leading titles. Interior dates, quantities and
// references keep their existing context classifiers.
static EditionReading heading_year(std::u32string_view text, size_t end) {
    static constexpr auto table = split_terms(kHeadingTerms);
    int score = role_weight(table, feature_hash({"bias"}));
    std::array<uint32_t, 7> seen{};
    unsigned count = 0;
    bool head = false, counted = false;
    for (unsigned i = 0; i < seen.size(); ++i) {
        const auto raw = token(text, end, false);
        if (raw.empty() || !letter(raw.front())) break;
        const bool capital = raw.front() >= U'A' && raw.front() <= U'Z';
        if (!i && !capital) return EditionReading::unknown;
        const auto word = shape(raw);
        if (word == "on" || word == "in" || word == "for" || word == "of" || word == "at") break;
        const auto key = feature_hash({"R=", word});
        if (std::find(seen.begin(), seen.begin() + count, key) != seen.begin() + count) continue;
        seen[count++] = key;
        const int value = role_weight(table, key);
        if (!capital && value >= 0 && word != "and") break;
        // A negative plural after an event name is evidence for a
        // counted object. A street suffix should defer to the address parser.
        if (head && value < -32 && word.back() == 's') counted = true;
        score += value;
        head |= capital && value >= 60;
    }
    if (head && score >= 16) return EditionReading::year;
    if (counted && score <= -16) return EditionReading::count;
    return EditionReading::unknown;
}

EditionReading classify_edition_year(std::u32string_view text, size_t start, size_t end) {
    if (start >= end || end > text.size()) return EditionReading::unknown;
    if (end - start == 4 && end < text.size() && space(text[end])) {
        auto left = start;
        while (left && space(text[left - 1])) --left;
        if (left < start && left >= 2 && text.substr(left - 2, 2) == U"FY") {
            left -= 2;
            while (left && space(text[left - 1])) --left;
        }
        if (left && (text[left - 1] == U'"' || text[left - 1] == U'“')) --left;
        if (!left) {
            const auto reading = heading_year(text, end);
            if (reading != EditionReading::unknown) return reading;
        }
    }
    if (!start) return EditionReading::unknown;
    const bool joined = text[start - 1] == U'-';
    if (!joined && !space(text[start - 1])) return EditionReading::unknown;
    if (end < text.size() && !space(text[end]) && std::u32string_view(U",.;!?").find(text[end]) == text.npos)
        return EditionReading::unknown;
    auto before = start - joined;
    const auto det = shape(token(text, before, true));
    // The same four digits can follow a time modifier, a product label
    // or a quantity. Mask the number and score the surrounding words.
    if (end - start == 4 && (det == "early" || det == "mid" || det == "late")) {
        const auto left = shape(token(text, before, true));
        auto next = end;
        const auto tail = token(text, next, false);
        const bool edge = tail.empty() ? next == text.size() || text[next] == U'\n' :
            tail.size() == 1 && std::u32string_view(U",.;!?").find(tail.front()) != text.npos &&
            (next == text.size() || !digit(text[next]));
        if (!edge && (tail.empty() || !letter(tail.front()))) return EditionReading::unknown;
        const auto score = role_weight(narratives, feature_hash({"mod:bias"})) +
            role_weight(narratives, feature_hash({"mod:L0=", left})) +
            role_weight(narratives, feature_hash({"mod:R0=", edge ? "end" : shape(tail)}));
        return score >= 24 ? EditionReading::year : EditionReading::unknown;
    }
    if (joined) return EditionReading::unknown;
    if (det == "in") return narrative_role(text, before, end, det);
    if (end == text.size() || !space(text[end])) return EditionReading::unknown;
    if (det != "the" && det != "a" && det != "an" && det != "his" && det != "her" &&
        det != "their" && det != "our" && det != "its" && det != "my" && det != "your") return EditionReading::unknown;
    const auto weight = [](uint32_t key) { return role_weight(editions, key); };
    const auto after = end;
    // A title may contain nationality or genre modifiers. Stop after its
    // first head and check for a count noun, as in "film tickets".
    int score = kEditionBias;
    bool head = false, named = false, capital = false;
    for (unsigned i = 0; i < 6; ++i) {
        const auto raw = token(text, end, false);
        if (raw.empty() || !letter(raw.front())) break;
        const auto word = shape(raw);
        if (word == "in" || word == "of" || word == "at" || word == "on" || word == "from" ||
            word == "for" || word == "and" || word == "the" || word == "was" || word == "is") break;
        const bool title = raw.front() >= U'A' && raw.front() <= U'Z';
        // In "awards ceremony", the plural modifies a singular event.
        auto next = end;
        const bool ceremony = word == "awards" && shape(token(text, next, false)) == "ceremony";
        int value = !i && after - start > 4 ? weight(feature_hash({"pair=", word})) : 0;
        if (!value && (title || ceremony)) value = weight(feature_hash({"^", word}));
        if (!value) value = weight(feature_hash({word}));
        if (head) {
            // A strong count prediction must also override the general
            // number path, which might otherwise read the field digit by digit.
            // A named event remains dated even when it modifies tickets.
            if (value <= -32 && !title && !named) return EditionReading::count;
            if (named) break;
            if (value < 0) score += value;
            break;
        }
        if (!title && !value && word.size() > 2 && word.back() == 's') break;
        score += value;
        if (score < -48) break;
        head = value > 0;
        named = head && capital && title;
        capital = title;
    }
    if (head) return score >= 16 ? EditionReading::year : EditionReading::unknown;
    return narrative_role(text, before, after, det);
}

bool infer_english_year(std::u32string_view text, size_t start, size_t end, bool& prose_count) {
    prose_count = false;
    if (start > end || end > text.size() || end - start != 4) return false;
    if ((start && (letter(text[start - 1]) || digit(text[start - 1]))) ||
        (end < text.size() && (letter(text[end]) || digit(text[end])))) return false;

    auto left_at = start, right_at = end;
    Context left{}, right{};
    bool has_word = false;
    for (size_t i = 0; i < left.size(); ++i) {
        const auto before = token(text, left_at, true);
        const auto after = token(text, right_at, false);
        if (before.empty() && after.empty()) break;
        has_word |= (!before.empty() && letter(before.front())) || (!after.empty() && letter(after.front()));
        left[i] = shape(before);
        right[i] = shape(after);
    }
    if (!has_word || paired_number(left) || paired_number(right)) return false;
    for (const auto word : {"$", "€", "£", "¥", "#", "%", "pin", "code", "sku", "isbn", "id", "serial", "-", "/", ":"})
        if (left[0] == word) return false;
    for (const auto word : {"-", "/", ":", "%", "kg", "mm", "m", "gb", "mb", "ft", "miles", "grams"})
        if (right[0] == word) return false;

    // A crowd of 1732 is a count. Reserve the shorter "seventeen
    // hundred" variant for exact hundreds in the same construction.
    if (((left[0] == "of" && (left[2] == "a" || left[2] == "an")) || left[0] == "was") &&
        (right[0].empty() || right[0] == "." || right[0] == ",") &&
        role_weight(prose_terms, feature_hash({"count=", left[1]})) >= 48) {
        prose_count = true;
        return text[start] == U'1' && text[end - 2] == U'0' && text[end - 1] == U'0';
    }
    // Preserve labels and measurements even when adjacent prose is strongly
    // historical. Some punctuation delimits a year rather than a quantity.
    for (const auto& term : left) {
        for (const auto blocked : {"code", "pin", "password", "identifier", "serial", "port", "extension",
                                   "divided", "multiplied", "subtracted", "added", "number", "version", "model"})
            if (term == blocked) return false;
    }
    // A street suffix after a name identifies a house number even
    // when the address starts a sentence with a temporal preposition.
    for (const auto suffix : {"street", "avenue", "road", "lane", "boulevard", "drive", "square"}) {
        if (right[1] == suffix && !right[0].empty() && letter(right[0][0])) return false;
    }
    const bool construction = date_construction(left, right);
    const auto& prev = left[0];
    const auto& next = right[0];
    const bool temporal = prev == "in" || prev == "during" || prev == "since" || prev == "until";
    if (range_connector(next) && !right[1].empty() && right[1][0] == '#') return false;
    const bool approximate = prev == "about" || prev == "around" || prev == "circa";
    const bool adjunct = temporal || approximate || prev == "after" || prev == "before" || prev == "from";
    if (approximate && (left[1] == "were" || left[1] == "are" || left[1] == "has" ||
        left[1] == "have" || left[1] == "had" || left[1] == "is")) return false;
    const bool leading = prev.empty() && next == "," && !right[1].empty() && right[1][0] != '#';
    const bool parenthetic = prev == "(" && next == ")";
    const bool inserted = prev == "," && (next == "," || next == "." || next.empty());
    // Author-year references and editions of recurring events often have
    // no time preposition. Look at both sides before trusting a high score.
    const bool modern = text[start] == U'2' || text[start + 1] >= U'5';
    // Closing quotes and sentence punctuation carry no calendar meaning.
    // Score a canonical right boundary, retaining the original model for
    // dates embedded within clauses. Exclude arithmetic and measurements.
    // In quantity reports ("... N items in YYYY") keep the established
    // number style. An age followed directly by "in" is still eligible.
    const bool count_report = prev == "in" && !left[2].empty() && left[2][0] == '#' &&
        !left[1].empty() && left[1][0] >= 'a' && left[1][0] <= 'z';
    if (count_report || (inserted && !left[1].empty() && left[1][0] == '#' && left[2] == "and")) return false;
    if (modern && (next.empty() || next == "." || next == "\"" || next == "'" || next == "!" || next == "?") &&
        (temporal || prev == "before" || prev == "after" || prev == "born" || prev == "year" ||
         ((prev == "was" || prev == "is") && (left[1] == "year" || left[1] == "date")))) {
        if ((prev == "was" || prev == "is") && left[1] == "year") return true;
        static_assert(std::size(year_model::terminal) == std::size(year_model::weights));
        const auto weights = year_model::terminal;
        const char prefix[]{static_cast<char>(text[start]), static_cast<char>(text[start + 1])};
        const int margin = feature({"bias"}, weights) + feature({"prefix=", std::string_view(prefix, 2)}, weights) +
            context_score(left, 'L', weights, 3) + feature({"R:boundary"}, weights);
        if (margin >= 32) return true;
    }
    // In narrative dates a verb can start immediately after the year.
    const bool predicate = next == "was" || next == "were" || next == "had" || next == "would" ||
        next == "has" || next == "could" || next == "will" || next == "said" || next == "wrote" ||
        next == "as" || next == "became" || next == "put";
    const bool introductory = temporal && (next == "another" || next == "a" || next == "an" ||
        next == "the" || next == "we" || next == "i" || next == "they" || next == "it");
    const bool as_of = prev == "of" && left[1] == "as";
    const bool final_of = prev == "of" && (next.empty() || next == "." || next == ",");
    if (modern && (introductory || (temporal && predicate) || final_of ||
                   (as_of && (next == "the" || next == "it"))) &&
        calendar_number_margin(text, start, end) >= (as_of ? 1.f : 2.5f)) return true;
    if (modern && prev == "of" && predicate && calendar_noun_margin(text, start, end) >= 1.f) return true;
    const bool citation = modern && (next == "," || next == ")") &&
        (right[1] == "p" || right[1] == "pp" || right[1] == "vol" || right[1] == "isbn");
    const bool event = modern && (prev.empty() || prev == "the" || prev == "and" || prev == "in" || prev == "at") &&
        (((next == "summer" || next == "winter") && right[1] == "olympics") ||
         ((next == "general" || next == "presidential") && (right[1] == "election" || right[1] == "elections")) ||
         (next == "world" && right[1] == "cup"));
    const bool bibliographic = modern && (prev == "since" || prev == "in") &&
        (next == "volume" || next == "retrieved" || next == "that");

    const bool standard = construction || adjunct || leading || inserted || citation || event;
    if (!standard && prev != "throughout" && prev != "by" && prev != "a" &&
        !next.empty() && next != "." && next != "," && next != ")" && next != "\"") return false;
    const char digits[]{static_cast<char>(text[start]), static_cast<char>(text[start + 1])};
    const auto year_prefix = std::string_view(digits, sizeof digits);
    int score = feature({"bias"}) + feature({"prefix=", year_prefix}) +
                context_score(left, 'L') + context_score(right, 'R');
    if (!left.front().empty() && !right.front().empty())
        score += feature({"bridge=", left.front(), ":", right.front()});
    if (prose_reading(text, start, end, left, right, score)) return true;
    if (!standard) return false;
    if ((citation || event || bibliographic) && score >= 35) return true;
    if (!construction) {
        if (leading || inserted) return score >= 75;
        if (approximate && (next == "was" || next == "when" || next == "at" ||
            next == "the" || next == "he" || next == "she")) return score >= 45;
        if (approximate && next.empty() && left[1] == "that") return score >= 65;
        if (next.empty() || next == "," || next == "." || next == "until" || next == "which" ||
            next == "as" || next == "while" || next == "to" || next == "when") return score >= year_model::threshold;
        if (temporal && (next == "for" || next == "under" || next == "in" || next == "may" ||
            next == "had" || next == "has" || next == "would" || next == "could" ||
            next == "are" || next == "can" || next == "shall")) return score >= 35;
        // A capitalized subject can follow an introductory date without
        // an intervening comma ("In 1871 Alice ...").
        auto pos = end;
        while (pos < text.size() && space(text[pos])) ++pos;
        if (!temporal || next.empty()) return false;
        if (pos < text.size() && text[pos] >= U'A' && text[pos] <= U'Z' &&
            (left[1].empty() || next == "mr" || next == "mrs" || next == "dr")) return score >= 85;
        // Past-tense predicates or a new spelled count start the next clause.
        if (next.size() >= 5 && next.compare(next.size() - 2, 2, "ed") == 0 &&
            (right[1] == "the" || right[1] == "a" || right[1] == "an")) return score >= 75;
        for (const auto count : {"one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten"})
            if (next == count && left[1].empty()) return score >= 65;
        return false;
    }
    if (score >= year_model::threshold) return true;
    if ((left[0] == "before" || left[0] == "after") &&
        (left[1] == "closes" || left[1] == "opens" || left[1] == "starts" || left[1] == "ends"))
        return false;
    // This operating point is calibrated after the construction gate. The
    // original unrestricted model threshold remains in the training export.
    constexpr int guarded_threshold = 80;
    if (temporal || parenthetic) return score >= 45;
    return score >= guarded_threshold;
}

}  // namespace spx_g2p
