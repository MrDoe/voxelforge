#include "game/game_state.hpp"

#include "game/json.hpp"
#include "voxel/worldfile.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>

namespace fs = std::filesystem;

namespace vf::game {

namespace {

constexpr int kSaveVersion = 2;
constexpr float kRushHoursPerSecond = 1.0f;

template <class C>
Json stringList(const C& c)
{
    Json a = Json::makeArray();
    for (const std::string& s : c)
        a.push(Json::makeString(s));
    return a;
}

std::vector<std::string> readList(const Json& root, const char* key)
{
    std::vector<std::string> out;
    if (const Json* v = root.find(key); v && v->type == Json::Type::Array)
        for (const Json& e : v->arr)
            if (e.type == Json::Type::String)
                out.push_back(e.s);
    return out;
}

} // namespace

GameState GameState::newGame(const GameData& d)
{
    GameState s;
    s.pos = d.spawn;
    s.yaw = glm::radians(d.spawnYawDeg);
    s.clock = d.clock.start;
    return s;
}

void GameState::advanceClock(const ClockDef& day, float seconds)
{
    if (!day.enabled)
        return;
    const float rate = night ? kRushHoursPerSecond
                             : 1.f / (60.f * day.secondsPerMinute);
    clock = std::clamp(clock + std::max(seconds, 0.f) * rate, day.start, day.stop);
}

void GameState::apply(const std::vector<Effect>& fx)
{
    for (const Effect& e : fx) {
        switch (e.kind) {
        case Effect::Kind::Flag: flags.insert(e.arg); break;
        case Effect::Kind::Light: litRegions.insert(e.arg); break;
        case Effect::Kind::Sun: night = e.arg == "night"; break;
        case Effect::Kind::Win: flags.insert("won"); break;
        case Effect::Kind::Voice:
        case Effect::Kind::Sound:
        case Effect::Kind::Message: break;
        }
    }
}

bool GameState::collect(const GameData& d, const std::string& itemId,
                        std::vector<Effect>& out)
{
    const ItemDef* item = d.item(itemId);
    if (!item || has("item:" + itemId))
        return false;
    flags.insert("item:" + itemId);
    inventory.push_back(itemId);
    for (const std::string& a : item->grants)
        abilities.insert(a);
    std::vector<Effect> fx { { Effect::Kind::Sound, "pickup" } };
    if (!item->message.empty())
        fx.push_back({ Effect::Kind::Message, item->message });
    fx.insert(fx.end(), item->effects.begin(), item->effects.end());
    apply(fx);
    out.insert(out.end(), fx.begin(), fx.end());
    return true;
}

InteractResult GameState::interact(const GameData& d, const std::string& id,
                                   std::vector<Effect>& out)
{
    const InteractDef* it = d.interactable(id);
    if (!it)
        return InteractResult::Unknown;
    if (has("done:" + id))
        return InteractResult::AlreadyDone;
    for (const std::string& need : it->needs)
        if (!has(need))
            return InteractResult::Missing;
    flags.insert("done:" + id);
    apply(it->effects);
    out.insert(out.end(), it->effects.begin(), it->effects.end());
    return InteractResult::Done;
}

int GameState::objectiveIndex(const GameData& d) const
{
    for (size_t i = 0; i < d.objectives.size(); ++i)
        if (!has(d.objectives[i].until))
            return int(i);
    return int(d.objectives.size());
}

std::string GameState::toJson() const
{
    Json root = Json::makeObject();
    root.set("version", Json::makeNumber(kSaveVersion));
    root.set("flags", stringList(flags));
    root.set("inventory", stringList(inventory));
    root.set("abilities", stringList(abilities));
    root.set("lit", stringList(litRegions));
    Json res = Json::makeObject();
    for (const auto& [name, n] : resources)
        res.set(name, Json::makeNumber(n));
    root.set("resources", std::move(res));
    root.set("torch", Json::makeBool(torchOn));
    root.set("night", Json::makeBool(night));
    root.set("clock", Json::makeNumber(clock));
    Json p = Json::makeArray();
    for (int c = 0; c < 3; ++c)
        p.push(Json::makeNumber(pos[c]));
    root.set("pos", std::move(p));
    root.set("yaw", Json::makeNumber(yaw));
    root.set("pitch", Json::makeNumber(pitch));
    return root.dump();
}

bool GameState::fromJson(const std::string& text)
{
    Json root;
    std::string err;
    if (!Json::parse(text, root, err) || root.type != Json::Type::Object)
        return false;
    const Json* version = root.find("version");
    const Json* p = root.find("pos");
    if (!version || int(version->num(0)) != kSaveVersion || !p ||
        p->type != Json::Type::Array || p->arr.size() != 3)
        return false;
    GameState s;
    for (int c = 0; c < 3; ++c) {
        if (p->arr[size_t(c)].type != Json::Type::Number)
            return false;
        s.pos[c] = float(p->arr[size_t(c)].n);
    }
    for (const std::string& f : readList(root, "flags"))
        s.flags.insert(f);
    s.inventory = readList(root, "inventory");
    for (const std::string& a : readList(root, "abilities"))
        s.abilities.insert(a);
    for (const std::string& a : readList(root, "lit"))
        s.litRegions.insert(a);
    if (const Json* res = root.find("resources"); res && res->type == Json::Type::Object)
        for (size_t i = 0; i < res->keys.size(); ++i)
            s.resources[res->keys[i]] = int(res->arr[i].num(0));
    if (const Json* v = root.find("torch"))
        s.torchOn = v->boolean(false);
    if (const Json* v = root.find("night"))
        s.night = v->boolean(false);
    if (const Json* v = root.find("clock"))
        s.clock = float(v->num(0));
    if (const Json* v = root.find("yaw"))
        s.yaw = float(v->num(0));
    if (const Json* v = root.find("pitch"))
        s.pitch = float(v->num(0));
    *this = std::move(s);
    return true;
}

bool saveGame(const std::string& dir, const GameState& s)
{
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string path = (fs::path(dir) / kSaveFile).string();
    const std::string tmp = vf::voxel::worldfile::tempPathFor(path);
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
        spdlog::error("game: cannot write '{}'", tmp);
        return false;
    }
    const std::string text = s.toJson();
    bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    ok = (std::fclose(f) == 0) && ok;
    if (ok)
        fs::rename(tmp, path, ec);
    if (!ok || ec) {
        spdlog::error("game: saving '{}' failed", path);
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

LoadResult loadGame(const std::string& dir, GameState& s)
{
    const fs::path path = fs::path(dir) / kSaveFile;
    std::error_code ec;
    if (!fs::exists(path, ec))
        return LoadResult::None;
    std::FILE* f = std::fopen(path.string().c_str(), "rb");
    if (!f)
        return LoadResult::Corrupt;
    std::string text;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        text.append(buf, n);
    std::fclose(f);
    if (s.fromJson(text))
        return LoadResult::Loaded;
    Json root;
    std::string err;
    if (Json::parse(text, root, err) && root.type == Json::Type::Object) {
        const Json* v = root.find("version");
        if (v && int(v->num(0)) > 0 && int(v->num(0)) < kSaveVersion)
            return LoadResult::Outdated;
    }
    return LoadResult::Corrupt;
}

bool retireSave(const std::string& dir, const char* tag)
{
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
    bool ok = true;
    for (const char* name : { kSaveFile, kEditsFile }) {
        const fs::path src = fs::path(dir) / name;
        std::error_code ec;
        if (!fs::exists(src, ec))
            continue;
        const std::string base =
            src.string() + "." + tag + "-" + std::to_string(secs);
        std::string dst = base;
        for (int i = 1; fs::exists(dst, ec); ++i)
            dst = base + "-" + std::to_string(i);
        fs::rename(src, dst, ec);
        if (ec) {
            spdlog::error("game: cannot move '{}' aside: {}", src.string(), ec.message());
            ok = false;
        }
    }
    return ok;
}

} // namespace vf::game
