#pragma once
// One completion round for a chat surface: provider "opencode" goes through
// the local OpenCode service's RAW generate endpoint (no session/agent/tools
// — the prompt is entirely the caller's, the KonfliktCoach pattern), every
// other provider value goes through the OpenAI-compatible endpoint at `url`
// (llama.cpp/llama-swap/Ollama). Split out of game_chat.cpp so the choices
// (provider, target, wire format) stay reusable and independently testable.
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace vf::ai {

struct ChatLlmResult {
    bool ok = false;
    std::string content;
    std::string error; // human-readable when !ok ("stale" when aborted)
};

// history: (speaker, text) pairs as the UI shows them ("You"/"Sophia").
// stale(): true once the caller has been superseded — checked before the
// (single, bounded) OpenCode request; callers re-check after the call too.
ChatLlmResult chatComplete(const std::string& provider, const std::string& model,
                           const std::string& url,
                           const std::vector<std::pair<std::string, std::string>>& history,
                           const std::string& system,
                           const std::function<bool()>& stale);

} // namespace vf::ai
