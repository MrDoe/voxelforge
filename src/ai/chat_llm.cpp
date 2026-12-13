#include "ai/chat_llm.hpp"

#include "ai/opencode_client.hpp"
#include "ai/ollama_client.hpp"

#include <cstdlib>

namespace vf::ai {

namespace {

std::string envOr(const char* name, const std::string& def)
{
    const char* e = std::getenv(name);
    return e && *e ? e : def;
}

// The "text" string field of a raw-generate response ({"data":{"text":...}}),
// with JSON string escapes decoded. "" when absent.
std::string jsonTextField(const std::string& json)
{
    const size_t key = json.find("\"text\"");
    if (key == std::string::npos)
        return "";
    size_t i = json.find(':', key);
    if (i == std::string::npos)
        return "";
    i = json.find('"', i);
    if (i == std::string::npos)
        return "";
    std::string out;
    for (++i; i < json.size(); ++i) {
        const char c = json[i];
        if (c == '"')
            break;
        if (c != '\\') {
            out += c;
            continue;
        }
        if (++i >= json.size())
            break;
        switch (json[i]) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'u': {
            unsigned cp = 0;
            for (int k = 0; k < 4 && i + 1 < json.size(); ++k) {
                const char h = json[++i];
                cp = cp * 16 + (h >= '0' && h <= '9' ? unsigned(h - '0')
                                : h >= 'a' && h <= 'f' ? unsigned(h - 'a' + 10)
                                : h >= 'A' && h <= 'F' ? unsigned(h - 'A' + 10) : 0);
            }
            if (cp < 0x80)
                out += char(cp);
            else if (cp < 0x800) {
                out += char(0xC0 | (cp >> 6));
                out += char(0x80 | (cp & 0x3F));
            } else {
                out += char(0xE0 | (cp >> 12));
                out += char(0x80 | ((cp >> 6) & 0x3F));
                out += char(0x80 | (cp & 0x3F));
            }
            break;
        }
        default: out += json[i]; break;
        }
    }
    return out;
}

} // namespace

ChatLlmResult chatComplete(const std::string& provider, const std::string& model,
                           const std::string& url,
                           const std::vector<std::pair<std::string, std::string>>& history,
                           const std::string& system,
                           const std::function<bool()>& stale)
{
    ChatLlmResult out;
    if (provider == "opencode") {
        std::string pid = "opencode-go", mid = model;
        if (const size_t slash = model.find('/'); slash != std::string::npos &&
            slash > 0 && slash + 1 < model.size()) {
            pid = model.substr(0, slash);
            mid = model.substr(slash + 1);
        }
        if (mid.empty())
            mid = "beam-free";
        std::string prompt = system + "\n\nConversation:\n";
        for (const auto& [who, txt] : history)
            prompt += who + ": " + txt + "\n";
        prompt += "Sophia (reply in character only, plain text, no tool calls):";
        OpenCodeClient oc([](const OpenCodeEvent&) {});
        std::string err;
        if (!oc.connect(&err)) {
            out.error = "OpenCode unreachable (" + err + ")";
            return out;
        }
        if (stale && stale()) {
            out.error = "stale";
            return out;
        }
        const std::string body =
            "{\"prompt\":\"" + escapeJsonString(prompt) +
            "\",\"model\":{\"id\":\"" + escapeJsonString(mid) +
            "\",\"providerID\":\"" + escapeJsonString(pid) + "\"}}";
        const std::string resp =
            oc.request("POST", "/api/experimental/generate/text", body, &err, 60);
        oc.stop();
        out.content = jsonTextField(resp);
        out.ok = !out.content.empty();
        if (!out.ok)
            out.error = "OpenCode generate failed (" + err + ")";
        return out;
    }
    OllamaClient client(url.empty() ? envOr("VF_LLM_URL", "http://127.0.0.1:8080/v1") : url,
                        model.empty() ? std::string("gemma-4-12b-uncensored") : model, 60000);
    client.setBearer(envOr("VF_LLM_KEY", "sk-llama-local"));
    std::vector<ChatMessage> msgs;
    for (const auto& [who, txt] : history)
        msgs.push_back({ who == "You" ? "user" : "assistant", txt });
    const ChatResult res = client.chat(msgs, system, false);
    out.content = res.content;
    out.error = res.error;
    out.ok = res.ok;
    return out;
}

} // namespace vf::ai
