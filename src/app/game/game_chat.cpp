// Sophia's LIVE conversation: free-form typed chat. Gemma 4 (llama-swap,
// GPU) answers in character from the persona + live game state; Chatterbox
// (GPU, local HTTP server in tools/live_tts_server.py) synthesizes the reply
// in her cloned voice. Text shows as soon as the LLM answers; the voice
// follows when synthesis finishes. Everything runs off-thread (single
// flight); the main thread only consumes results and plays the line, which
// also drives her jaw via the face augmentation (voice:sophia_live).
//
// Env: VF_LIVE_CHAT=0 disables; VF_LLM_URL/VF_LLM_MODEL/VF_LLM_KEY override
// the LLM endpoint (defaults: llama-swap on 8080, gemma-4-12b-uncensored,
// sk-llama-local); VF_TTS_PYTHON/VF_TTS_SERVER/VF_TTS_PORT override the TTS
// server. Scripted runs never open the chat.
#include "app/app.hpp"

#include "ai/chat_llm.hpp"
#include "ai/ollama_client.hpp"
#include "audio/clip.hpp"
#include "game/sophia_intent.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace vf {
namespace app {
namespace {

std::string envOr(const char* name, const std::string& def)
{
    const char* e = std::getenv(name);
    return e && *e ? e : def;
}

std::string trimCopy(std::string s)
{
    const auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    while (!s.empty() && ws(s.front()))
        s.erase(s.begin());
    while (!s.empty() && ws(s.back()))
        s.pop_back();
    return s;
}

int ttsPort()
{
    const char* e = std::getenv("VF_TTS_PORT");
    return e && *e ? std::atoi(e) : 18765;
}

// Per-provider TTS ports (chatterbox keeps the historical VF_TTS_PORT base).
int ttsPortFor(const std::string& provider)
{
    const int base = ttsPort();
    if (provider == "turbo")
        return base + 1;
    if (provider == "phonon")
        return base + 2;
    if (provider == "kokoro")
        return base + 3;
    return base;
}

std::string ttsProviderOr(const std::string& p)
{
    return (p == "turbo" || p == "phonon" || p == "kokoro") ? p : "chatterbox";
}

std::string g_ttsActiveProvider; // guarded by GameRuntime::ttsMtx via ensure/stop

// The TTS server script, found from the working directory or beside the
// executable (../tools/... from build/), so launching from elsewhere works.
std::string ttsScriptPath(const std::string& rel)
{
    if (std::filesystem::exists(rel))
        return rel;
    char exe[4096];
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        const std::filesystem::path cand =
            std::filesystem::path(exe).parent_path().parent_path() / rel;
        if (std::filesystem::exists(cand))
            return cand.string();
    }
    return rel;
}


} // namespace

void App::gameChatOpen()
{
    GameRuntime& g = m_game;
    if (g.chatting)
        return;
    // Scripted runs stay deterministic unless the VF_TEST_CHAT hook drives
    // one exchange headlessly (the whole Gemma+TTS path, like the speak hook).
    static const char* testChat = std::getenv("VF_TEST_CHAT");
    if (g.scripted && !testChat)
        return;
    if (const char* e = std::getenv("VF_LIVE_CHAT"))
        if (e[0] == '0')
            return;
    if (g.data.sophiaChat.system.empty()) {
        gameMessage("She has nothing to say right now.");
        return;
    }
    g.chatting = true;
    gameMessage("Talk freely — type below. Esc to stop.");
    spdlog::info("game: live conversation opened");
    if (testChat && *testChat)
        gameChatSend(testChat);
}

void App::gameChatClose()
{
    GameRuntime& g = m_game;
    g.chatting = false;
    {
        std::lock_guard<std::mutex> lk(g.chatMtx);
        ++g.chatGen; // the in-flight worker aborts silently at its next stage check
        g.chatState = 0;
    }
    spdlog::info("game: live conversation closed");
}

void App::gameChatSend(const std::string& textRaw)
{
    GameRuntime& g = m_game;
    const std::string text = trimCopy(textRaw);
    if (text.empty() || !g.chatting)
        return;
    {
        std::lock_guard<std::mutex> lk(g.chatMtx);
        // Never join a LIVE worker on the main thread (it can be minutes into
        // an LLM/TTS call): ignore the input instead. A finished worker
        // (alive cleared as its last act) joins immediately.
        if (g.chatWorkerAlive || g.chatState == 3)
            return;
        if (g.chatThread.joinable())
            g.chatThread.join();
    }
    g.chatLog.push_back({ "You", text });
    std::vector<std::pair<std::string, std::string>> history;
    const size_t from = g.chatLog.size() > 9 ? g.chatLog.size() - 9 : 0;
    for (size_t i = from; i < g.chatLog.size(); ++i)
        history.push_back(g.chatLog[i]);
    std::string system = g.data.sophiaChat.system +
                         "\n\nCurrent situation: " + sophiaSteerState();
    if (g.sitting)
        system += " The player is sitting beside you by the fire right now.";
    system += sophiaMindPrompt();
    {
        std::lock_guard<std::mutex> lk(g.chatMtx);
        g.chatReply.clear();
        g.chatTextReady = false;
        g.chatReplyLogged = false;
        g.chatAudioReady = false;
        g.chatDone = false;
        g.chatFail.clear();
        g.chatAction = "none";
        g.chatState = 1;
        g.chatWorkerGen = ++g.chatGen;
        g.chatWorkerAlive = true;
    }
    // Captured on the main thread: the worker must not read Settings racing
    // the Options menu (see the provider choice in Options -> Chat).
    const std::string provider = g.settings.llmProvider;
    const std::string model = g.settings.llmModel;
    const std::string url = g.settings.llmUrl;
    spdlog::info("game chat: send via {} model {} ({} chars)", provider, model,
                 text.size());
    g.chatThread = std::thread([this, history, system, provider, model, url]() {
        gameChatWorker(history, system, provider, model, url);
        std::lock_guard<std::mutex> lk(m_game.chatMtx);
        m_game.chatWorkerAlive = false;
    });
}

bool ensureTtsFor(GameRuntime& g, const std::string& providerIn,
                  const std::function<bool()>& stale)
{
    const std::string provider = ttsProviderOr(providerIn);
    std::lock_guard<std::mutex> one(g.ttsMtx);
    if (g.chatTtsPid > 0 && g_ttsActiveProvider != provider) {
        ::kill(g.chatTtsPid, SIGTERM);
        g.chatTtsPid = -1;
        g_ttsActiveProvider.clear();
    }
    if (g.chatTtsPid > 0)
        return true;
    const std::string url =
        "http://127.0.0.1:" + std::to_string(ttsPortFor(provider));
    auto healthy = [&](int timeoutMs) {
        vf::ai::OllamaClient probe(url, "", timeoutMs);
        std::string out, err;
        return probe.postJson("/health", "{}", out, err);
    };
    // Adopt a server an earlier app run left behind instead of spawning a
    // second one that dies on the busy port (and leaks the first).
    if (healthy(2000)) {
        g_ttsActiveProvider = provider;
        spdlog::info("game: TTS server ({}) adopted on port {}", provider,
                     ttsPortFor(provider));
        return true;
    }
    const std::string home = envOr("HOME", "");
    std::string python, script, envPrefix;
    if (provider == "phonon") {
        python = envOr("VF_TTS_PYTHON", home + "/.venvs/phonon/bin/python");
        script = "tools/phonon_tts_server.py";
    } else if (provider == "kokoro") {
        python = envOr("VF_TTS_PYTHON", home + "/.venvs/kokoro/bin/python");
        script = "tools/kokoro_tts_server.py";
    } else {
        python = envOr("VF_TTS_PYTHON", home + "/.venvs/chatterbox/bin/python");
        script = envOr("VF_TTS_SERVER", "tools/live_tts_server.py");
        envPrefix = "LIVE_TTS_MODEL=" +
                    std::string(provider == "turbo" ? "turbo" : "standard") + " ";
    }
    script = ttsScriptPath(script);
    if (!std::filesystem::exists(python)) {
        spdlog::warn("game: TTS python not found: '{}' (provider {})",
                     python, provider);
        return false;
    }
    const std::filesystem::path pidFile =
        std::filesystem::temp_directory_path() / ("vf-live-tts-" + provider + ".pid");
    const std::filesystem::path logFile =
        std::filesystem::temp_directory_path() / ("vf-live-tts-" + provider + ".log");
    // Env assignments must come BEFORE nohup, or nohup tries to execute
    // them as the command name and the server never starts.
    const std::string cmd = envPrefix +
                            "LIVE_TTS_PORT=" + std::to_string(ttsPortFor(provider)) +
                            " nohup " + python + " " + script + " >" + logFile.string() +
                            " 2>&1 & echo $! > " + pidFile.string();
    if (std::system(cmd.c_str()) != 0)
        return false;
    std::ifstream pf(pidFile);
    int pid = -1;
    pf >> pid;
    g.chatTtsPid = pid;
    // Wait for the model load under an overall deadline (~45 s total), and
    // abort promptly when the conversation generation moved on (Close).
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(45);
    while (std::chrono::steady_clock::now() < deadline) {
        if (stale())
            return false;
        if (healthy(5000)) {
            g_ttsActiveProvider = provider;
            spdlog::info("game: TTS server ({}) ready on port {}", provider,
                         ttsPortFor(provider));
            return true;
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    spdlog::warn("game: TTS server ({}) did not come up; see {}", provider,
                 logFile.string());
    return false;
}

static bool isEmbeddingId(const std::string& id)
{
    std::string low = id;
    for (char& c : low)
        c = char(std::tolower((unsigned char)c));
    return low.find("embed") != std::string::npos;
}

// (id, status) pairs from llama-swap's GET /v1/models; status is the
// `status.value` string ("loaded"/"unloaded"), empty when absent.
static std::vector<std::pair<std::string, std::string>> modelStatuses(
    const std::string& json)
{
    std::vector<std::pair<std::string, std::string>> out;
    auto readStr = [&](size_t quote, std::string& s) -> size_t {
        s.clear();
        for (size_t i = quote + 1; i < json.size(); ++i) {
            if (json[i] == '\\' && i + 1 < json.size()) {
                s += json[i + 1];
                ++i;
                continue;
            }
            if (json[i] == '"')
                return i + 1;
            s += json[i];
        }
        return std::string::npos;
    };
    auto valueAfter = [&](const std::string& key, size_t from,
                          size_t limit) -> std::string {
        size_t k = json.find("\"" + key + "\"", from);
        if (k == std::string::npos || k >= limit)
            return "";
        size_t c = json.find(':', k);
        if (c == std::string::npos)
            return "";
        size_t q = json.find('"', c);
        if (q == std::string::npos || q >= limit)
            return "";
        std::string s;
        readStr(q, s);
        return s;
    };
    size_t pos = 0;
    while (true) {
        size_t idp = json.find("\"id\"", pos);
        if (idp == std::string::npos)
            break;
        size_t colon = json.find(':', idp);
        if (colon == std::string::npos)
            break;
        size_t q = json.find('"', colon);
        if (q == std::string::npos)
            break;
        std::string id;
        size_t after = readStr(q, id);
        if (after == std::string::npos)
            break;
        size_t nextId = json.find("\"id\"", after);
        const size_t limit =
            nextId == std::string::npos ? json.size() : nextId;
        std::string status;
        size_t sp = json.find("\"status\"", after);
        if (sp != std::string::npos && sp < limit)
            status = valueAfter("value", sp, limit);
        if (!id.empty())
            out.emplace_back(id, status);
        pos = after;
    }
    return out;
}

App::~App()
{
    gameRestoreEmbeddingModels();
}

void App::gameUnloadEmbeddingModels()
{
    // The embedding group is persistent in llama-swap (never TTL-unloaded)
    // and holds VRAM the game wants for itself — early contention also
    // trips the auto-resolution downstep for the whole run. Unload every
    // embedding model, then guard them: a watchdog re-unloads any embedding
    // model other clients reload during play (llama-swap has no per-model
    // disable; the global /api/models/pause would reject the game's own
    // chat too). On exit the guard stops and the models that were loaded
    // at start are reloaded (gameRestoreEmbeddingModels). VF_EMBED_GUARD=0
    // keeps the one-shot unload without the watchdog.
    GameRuntime& g = m_game;
    std::string url = g.settings.llmUrl.empty()
                          ? "http://127.0.0.1:8080/v1"
                          : g.settings.llmUrl;
    if (!g.settingsFile.empty()) {
        // g.settings is only fully applied once the engine is up (see
        // gameChatPreloadTts), so read a custom llmUrl from the file.
        vf::game::Settings s = g.settings;
        vf::game::loadSettings(g.settingsFile, s);
        if (!s.llmUrl.empty())
            url = s.llmUrl;
    }
    const std::string key = envOr("VF_LLM_KEY", "sk-llama-local");
    vf::ai::OllamaClient client(url, "", 3000);
    client.setBearer(key);
    std::vector<std::string> ids, wasLoaded;
    std::string err, body;
    if (client.getJson("/v1/models", body, err)) {
        for (const auto& [id, status] : modelStatuses(body)) {
            if (!isEmbeddingId(id))
                continue;
            ids.push_back(id);
            if (status == "loaded")
                wasLoaded.push_back(id);
        }
    }
    if (ids.empty()) {
        for (const std::string& id : client.listModels(&err))
            if (isEmbeddingId(id))
                ids.push_back(id);
        if (ids.empty() && !err.empty())
            spdlog::warn("game: could not list models to unload embeddings: {}",
                         err);
    }
    g.embedModels = ids;
    g.embedWasLoaded = wasLoaded;
    g.embedSupervisorUrl = url;
    g.embedSupervisorKey = key;
    for (const std::string& id : ids) {
        std::string out, werr;
        const std::string req =
            "{\"model\":\"" + vf::ai::escapeJsonString(id) + "\"}";
        if (client.postJson("/api/models/unload", req, out, werr))
            spdlog::info("game: unloaded embedding model '{}' for VRAM", id);
        else
            spdlog::warn("game: embedding unload '{}' failed: {}", id, werr);
    }
    if (ids.empty() || g.embedGuardThread.joinable())
        return;
    if (const char* noGuard = std::getenv("VF_EMBED_GUARD"))
        if (noGuard[0] == '0') {
            spdlog::info("game: embedding guard disabled (VF_EMBED_GUARD=0)");
            return;
        }
    g.embedGuardStop.store(false);
    g.embedGuardOn = true;
    g.embedGuardThread = std::thread([this] {
        GameRuntime& gr = m_game;
        vf::ai::OllamaClient c(gr.embedSupervisorUrl, "", 3000);
        c.setBearer(gr.embedSupervisorKey);
        while (!gr.embedGuardStop.load()) {
            for (int i = 0; i < 30 && !gr.embedGuardStop.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (gr.embedGuardStop.load())
                break;
            std::string b, e;
            if (!c.getJson("/v1/models", b, e))
                continue;
            for (const auto& [id, status] : modelStatuses(b)) {
                if (status != "loaded" || !isEmbeddingId(id))
                    continue;
                std::string out, werr;
                const std::string req = "{\"model\":\"" +
                                        vf::ai::escapeJsonString(id) + "\"}";
                if (c.postJson("/api/models/unload", req, out, werr))
                    spdlog::info("game: embedding model '{}' reloaded "
                                 "externally during play; unloaded again",
                                 id);
                else
                    spdlog::warn("game: embedding re-unload '{}' failed: {}",
                                 id, werr);
            }
        }
    });
    spdlog::info("game: embedding guard on ({} model(s)); {} restore on exit",
                 ids.size(), wasLoaded.size());
}

void App::gameRestoreEmbeddingModels()
{
    GameRuntime& g = m_game;
    if (!g.embedGuardOn && !g.embedGuardThread.joinable() &&
        g.embedWasLoaded.empty())
        return; // never started, or already restored
    g.embedGuardStop.store(true);
    if (g.embedGuardThread.joinable())
        g.embedGuardThread.join();
    g.embedGuardOn = false;
    if (g.embedWasLoaded.empty())
        return;
    vf::ai::OllamaClient client(g.embedSupervisorUrl, "", 60000);
    client.setBearer(g.embedSupervisorKey);
    for (const std::string& id : g.embedWasLoaded) {
        std::string out, err;
        const std::string req = "{\"model\":\"" +
                                vf::ai::escapeJsonString(id) +
                                "\",\"input\":\"warm\"}";
        if (client.postJson("/v1/embeddings", req, out, err))
            spdlog::info("game: restored embedding model '{}' on exit", id);
        else
            spdlog::warn("game: could not restore embedding model '{}': {}",
                         id, err);
    }
    g.embedWasLoaded.clear();
}

bool App::gameChatEnsureTtsServer(const std::function<bool()>& stale)
{
    return ensureTtsFor(m_game, m_game.settings.ttsProvider, stale);
}

void App::gameChatStopTtsServer()
{
    GameRuntime& g = m_game;
    std::lock_guard<std::mutex> one(g.ttsMtx); // a worker may just be starting it
    if (g.chatTtsPid > 0) {
        ::kill(g.chatTtsPid, SIGTERM);
        g.chatTtsPid = -1;
    }
    g_ttsActiveProvider.clear();
}

void App::gameChatPreloadTts()
{
    // Eager TTS load (game start / provider switch in Options): spawn the
    // selected provider's server on a detached thread so the first spoken
    // reply does not pay the model-load stall. Scripted runs skip it
    // unless the chat test hook is driving (determinism).
    if (m_game.scripted) {
        static const char* testChat = std::getenv("VF_TEST_CHAT");
        if (!testChat || !*testChat)
            return;
    }
    std::thread([this] {
        // Settings reach g.settings only once the engine is up (after
        // gameLoadAudio triggered this), so read the file directly.
        vf::game::Settings s = m_game.settings;
        vf::game::loadSettings(m_game.settingsFile, s);
        if (ensureTtsFor(m_game, s.ttsProvider, [] { return false; }))
            spdlog::info("game: TTS preload ready ({})", ttsProviderOr(s.ttsProvider));
    }).detach();
}

bool App::sophiaSynthesize(const std::string& text, const std::string& tag,
                           std::string& wavPath, std::string& err,
                           const std::function<bool()>& stale)
{
    // Voice: the TTS provider+voice from Options -> Chat. A failed
    // provider falls back to standard Chatterbox with the Clio reference
    // (the reply text is already shown either way).
    const std::string provider = ttsProviderOr(m_game.settings.ttsProvider);
    const std::string voice =
        m_game.settings.ttsVoice.empty() ? "clio" : m_game.settings.ttsVoice;
    auto synthOnce = [&](const std::string& prov, const std::string& vce,
                         std::string& why) {
        if (!ensureTtsFor(m_game, prov, stale)) {
            why = "TTS server did not start";
            return false;
        }
        vf::ai::OllamaClient tts(
            "http://127.0.0.1:" + std::to_string(ttsPortFor(prov)), "", 60000);
        const std::string body =
            "{\"text\":\"" + vf::ai::escapeJsonString(text) +
            "\",\"voice\":\"" + vf::ai::escapeJsonString(vce) + "\"}";
        std::string wav, w2;
        if (!tts.postJson("/tts", body, wav, w2) || wav.empty() || wav.front() == '{') {
            why = w2;
            return false;
        }
        const std::filesystem::path out =
            std::filesystem::temp_directory_path() /
            ("vf_sophia_" + tag + "_" + std::to_string((long long)::getpid()) + ".wav");
        std::ofstream f(out, std::ios::binary);
        f.write(wav.data(), std::streamsize(wav.size()));
        if (!f) {
            why = "Could not stage her voice";
            return false;
        }
        wavPath = out.string();
        return true;
    };
    std::string why;
    if (synthOnce(provider, voice, why))
        return true;
    if (provider != "chatterbox" || voice != "clio") {
        std::string why2;
        if (synthOnce("chatterbox", "clio", why2)) {
            spdlog::info("game: TTS fallback to chatterbox/clio after {}: {}",
                         provider, why);
            return true;
        }
        why = why2;
    }
    err = "Her voice faltered — but you can read her reply above." +
          (why.empty() ? std::string() : " (" + why + ")");
    return false;
}

void App::gameChatWorker(std::vector<std::pair<std::string, std::string>> history,
                         std::string system, std::string provider, std::string model,
                         std::string url)
{
    GameRuntime& g = m_game;
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lk(g.chatMtx);
        gen = g.chatWorkerGen;
    }
    auto stale = [&]() {
        std::lock_guard<std::mutex> lk(g.chatMtx);
        return g.chatGen != gen;
    };
    auto fail = [&](const std::string& why) {
        std::lock_guard<std::mutex> lk(g.chatMtx);
        if (g.chatGen != gen)
            return; // superseded (closed / resent): abort silently
        g.chatFail = why;
        g.chatState = 0;
        g.chatDone = true;
    };
    // The reply source (Options -> Chat): "openai" = the llama.cpp endpoint;
    // "opencode" = the local OpenCode service's RAW generate endpoint (no
    // session/agent/tools — the prompt is entirely ours, the KonfliktCoach
    // pattern). VF_LLM_* env still wins inside OllamaClient. The transport
    // lives in src/ai/chat_llm.cpp so other surfaces can reuse it.
    const vf::ai::ChatLlmResult llm =
        vf::ai::chatComplete(provider, model, url, history, system, stale);
    if (stale())
        return;
    const std::string content = llm.content;
    const std::string llmErr = llm.error;
    const bool llmOk = llm.ok;
    const std::string asked = history.empty() ? std::string() : history.back().second;
    std::vector<vf::game::SophPhrase> words;
    std::vector<std::string> known;
    for (const vf::game::SophActionDef& a : g.data.sophiaActions) {
        words.push_back({ a.id, a.phrases });
        known.push_back(a.id);
    }
    vf::game::SophReply answer;
    if (llmOk)
        answer = vf::game::parseSophiaReply(content, known);
    else {
        // no model: a plain request is still understood
        answer.action = vf::game::sophiaActionFromRequest(asked, words);
        if (answer.action == "none") {
            fail("Sophia could not think of a reply" +
                 (llmErr.empty() ? std::string() : " (" + llmErr + ")"));
            return;
        }
    }
    std::string reply = answer.say;
    if (reply.empty() && answer.action != "none")
        reply = "All right.";
    if (reply.size() > 320) {
        const size_t cut = reply.find_last_of(".!? ", 320);
        if (cut != std::string::npos && cut > 40)
            reply.resize(cut + 1);
    }
    if (reply.empty()) {
        fail("Sophia drew a blank — try again.");
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g.chatMtx);
        if (g.chatGen != gen)
            return;
        g.chatReply = reply;
        g.chatAction = answer.action;
        g.chatTextReady = true;
        g.chatState = 2;
        spdlog::info("game chat: reply {} chars via {}", reply.size(), provider);
    }
    if (stale())
        return;
    std::string path, err;
    if (!sophiaSynthesize(reply, "live", path, err, stale)) {
        fail(err);
        return;
    }
    if (stale())
        return;
    {
        std::lock_guard<std::mutex> lk(g.chatMtx);
        if (g.chatGen != gen)
            return;
        g.chatPendingPath = path;
        g.chatAudioReady = true;
        g.chatState = 3;
        g.chatDone = true;
    }
}

void App::gameChatUpdate()
{
    GameRuntime& g = m_game;
    if (!g.chatting)
        return;
    bool play = false;
    std::string path, deed = "none";
    {
        std::lock_guard<std::mutex> lk(g.chatMtx);
        if (g.chatTextReady && !g.chatReplyLogged && !g.chatReply.empty()) {
            g.chatLog.push_back({ "Sophia", g.chatReply });
            spdlog::info("game: sophia answers: {} [{}]", g.chatReply, g.chatAction);
            g.chatReplyLogged = true;
            deed = g.chatAction;
        }
        if (g.chatAudioReady) {
            path = g.chatPendingPath;
            g.chatAudioReady = false;
            play = true;
        }
    }
    if (deed != "none")
        sophiaOrder(deed);
    if (play) {
        vf::audio::Clip clip;
        std::string err;
        if (vf::audio::decodeClip(path, 1, clip, err)) {
            g.audio.mixer()->define("voice:sophia_live", { std::move(clip) });
            gameSpeak("sophia_live");
        } else {
            spdlog::warn("game chat: {}", err);
        }
    }
    bool done = false;
    {
        std::lock_guard<std::mutex> lk(g.chatMtx);
        done = g.chatDone;
        if (done && g.chatState == 3 &&
            g.audio.mixer()->speaking().find("sophia_live") == std::string::npos)
            g.chatState = 0;
    }
    if (done && g.chatThread.joinable())
        g.chatThread.join();
}

} // namespace app
} // namespace vf
