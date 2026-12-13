// Sophia's dialogue steering: a small decision model (Clef-Flash via
// llama-swap's /v1/systemone) picks which of her available topics to offer
// from the live game state. Authored lines only - the model routes, it
// never writes dialogue. Async single-flight with a cached result; any
// failure (or VF_SOPHIA_AI=0, or a scripted run) falls back to the
// deterministic prompt order. See [[concepts/sophia-arc-plan]] Track C.
#include "app/app.hpp"

#include "ai/ollama_client.hpp"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>

namespace vf {
namespace app {
namespace {

std::string fnvHex(const std::string& s)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)h);
    return buf;
}

std::string extractChoice(const std::string& json)
{
    // Anchor on the KEY ("choice":"..."), not the bare word - the response
    // also carries "type":"choice", which a naive search matches first and
    // returns the literal string "choice".
    const size_t k = json.find("\"choice\":\"");
    if (k == std::string::npos)
        return {};
    const size_t q1 = k + 10;
    const size_t q2 = json.find('"', q1);
    if (q2 == std::string::npos)
        return {};
    return json.substr(q1, q2 - q1);
}

} // namespace

std::string App::sophiaSteerState()
{
    GameRuntime& g = m_game;
    auto band = [](float v) {
        return v > 0.6f ? "fine" : v > 0.25f ? "low" : "desperate";
    };
    std::string s = "Sophia is with the player on a desert island. ";
    s += "Time of day " + std::to_string(int(g.state.clock)) + ":00. ";
    s += "Player thirst " + std::string(band(g.state.thirst)) + ", hunger " +
         band(g.state.hunger) + ". ";
    s += g.state.bottleFull ? "His bottle is full. " : "His bottle is empty. ";
    s += g.state.fireBurns() ? "The fire is burning. " : "The fire is out. ";
    s += "He carries " + std::to_string(g.state.wood) + " logs. ";
    s += "Inventory:";
    for (const std::string& id : g.state.inventory)
        s += " " + id;
    s += ". Story so far:";
    for (const char* f : { "done:sophia_talk", "done:sophia_plan", "done:sophia_water",
                           "done:sophia_keeper", "done:sophia_lamp", "done:cooked",
                           "done:radio", "done:windmill", "done:generator" })
        if (g.state.has(f))
            s += " " + std::string(f);
    s += ". ";
    s += g.state.has("love:inlove")   ? "She is in love with him."
         : g.state.has("love:close") ? "She is close to him."
         : g.state.has("love:warm")  ? "She is warming to him."
                                     : "They have only just met.";
    return s;
}

std::string App::sophiaSteerChoice()
{
    GameRuntime& g = m_game;
    static const bool forced = getenv("VF_SOPHIA_AI_FORCE") != nullptr;
    if ((g.scripted && !forced) || g.data.sophiaTopics.empty())
        return {};
    std::lock_guard<std::mutex> lk(g.sophiaSteerMtx);
    return g.sophiaSteerAge < 60.f ? g.sophiaSteerId : std::string();
}

void App::sophiaSteerKick()
{
    GameRuntime& g = m_game;
    // Scripted runs stay deterministic unless a test forces steering on.
    static const bool forced = getenv("VF_SOPHIA_AI_FORCE") != nullptr;
    if ((g.scripted && !forced) || g.data.sophiaTopics.empty())
        return;
    if (const char* e = getenv("VF_SOPHIA_AI"))
        if (e[0] == '0')
            return;
    const std::string state = sophiaSteerState();
    const std::string hash = fnvHex(state);
    {
        std::lock_guard<std::mutex> lk(g.sophiaSteerMtx);
        if (g.sophiaSteerBusy)
            return;
        if (hash == g.sophiaSteerHash && g.sophiaSteerAge < 30.f)
            return;
        g.sophiaSteerBusy = true;
        g.sophiaSteerHash = hash;
    }
    if (g.sophiaSteerThread.joinable())
        g.sophiaSteerThread.join();
    if (!g.sophiaClient) {
        const char* url = getenv("VF_CLEF_URL");
        const char* key = getenv("VF_CLEF_KEY");
        g.sophiaClient = std::make_shared<vf::ai::OllamaClient>(
            url && *url ? url : "http://127.0.0.1:8080", "Clef-Flash", 2500);
        g.sophiaClient->setBearer(key && *key ? key : "sk-llama-local");
    }
    vf::ai::OllamaClient* client = g.sophiaClient.get();
    std::string body = "{\"model\":\"Clef-Flash\",\"state\":\"" + vf::ai::escapeJsonString(state) +
                       "\",\"questions\":{\"topic\":{\"type\":\"choice\","
                       "\"instructions\":\"Which topic should Sophia bring up with "
                       "the player right now?\",\"criteria\":{";
    bool first = true;
    for (const vf::game::SophTopicDef& t : g.data.sophiaTopics) {
        if (!first)
            body += ",";
        first = false;
        body += "\"" + vf::ai::escapeJsonString(t.id) + "\":\"" + vf::ai::escapeJsonString(t.when) + "\"";
    }
    body += "}}}}";
    g.sophiaSteerThread = std::thread([this, client, body]() {
        std::string out, err;
        const bool ok = client->postJson("/v1/systemone", body, out, err);
        std::string choice = ok ? extractChoice(out) : std::string();
        if (!choice.empty()) {
            bool known = false;
            for (const vf::game::SophTopicDef& t : m_game.data.sophiaTopics)
                if (t.id == choice)
                    known = true;
            if (!known)
                choice.clear();
        }
        GameRuntime& gg = m_game;
        std::lock_guard<std::mutex> lk(gg.sophiaSteerMtx);
        if (ok && !choice.empty()) {
            gg.sophiaSteerId = choice;
            spdlog::info("game: sophia steering -> {}", choice);
        } else if (!err.empty()) {
            spdlog::warn("game: sophia steering unavailable ({}) - deterministic fallback",
                         err);
        }
        gg.sophiaSteerBusy = false;
        gg.sophiaSteerAge = 0.f;
    });
}

} // namespace app
} // namespace vf
