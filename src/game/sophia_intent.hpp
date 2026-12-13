#pragma once
// What Sophia says and what she then does: the pure half of her mind (no
// device, no network), so it is tested on strings.
#include <string>
#include <vector>

namespace vf::game {

struct SophReply {
    std::string say;            // the spoken sentence ("" = stays quiet)
    std::string action = "none"; // one of the known ids, else "none"
};

// Read a model's answer: the first {...} object holding "say"/"action" (code
// fences and chatter around it are ignored). Text without such an object is
// all speech. An action outside `known` counts as "none".
SophReply parseSophiaReply(const std::string& text, const std::vector<std::string>& known);

// The plain reading of a request, for when the model is away or names no
// action: the first of `words` (action id, phrases) with a phrase in `text`.
struct SophPhrase {
    std::string action;
    std::vector<std::string> phrases; // lower case, matched as substrings
};
std::string sophiaActionFromRequest(const std::string& text,
                                    const std::vector<SophPhrase>& words);

} // namespace vf::game
