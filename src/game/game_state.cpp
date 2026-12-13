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

constexpr int kSaveVersion = 3; // 3: the day of thirst, hunger and the well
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
    // the day holds at its stop; only a called night goes on to the night hour
    const float last = night ? std::max(day.nightAt, day.stop) : day.stop;
    clock = std::clamp(clock + std::max(seconds, 0.f) * rate, day.start, last);
}

bool GameState::strikeRock(const QuarryDef& quarry, int mat)
{
    if (stones >= quarry.need ||
        std::find(quarry.mats.begin(), quarry.mats.end(), mat) == quarry.mats.end())
        return false;
    if (++strikes < quarry.strikes)
        return false;
    strikes = 0;
    if (++stones >= quarry.need)
        flags.insert("done:stones"); // an objective, kept when they are used up
    return true;
}

std::vector<std::string> GameState::tools(const GameData& d) const
{
    std::vector<std::string> out;
    for (const std::string& id : inventory)
        if (const ItemDef* item = d.item(id); item && !item->tool.empty())
            out.push_back(id);
    return out;
}

bool GameState::equip(const GameData& d, const std::string& itemId)
{
    const std::vector<std::string> carried = tools(d);
    if (std::find(carried.begin(), carried.end(), itemId) == carried.end())
        return false;
    equipped = itemId;
    return true;
}

void GameState::cycleTool(const GameData& d, int step)
{
    const std::vector<std::string> carried = tools(d);
    if (carried.empty())
        return;
    const auto at = std::find(carried.begin(), carried.end(), equipped);
    const int n = int(carried.size());
    const int from = at == carried.end() ? (step > 0 ? -1 : 0) : int(at - carried.begin());
    equipped = carried[size_t(((from + step) % n + n) % n)];
}

std::string GameState::heldTool(const GameData& d) const
{
    const ItemDef* item = equipped.empty() ? nullptr : d.item(equipped);
    return item && std::find(inventory.begin(), inventory.end(), equipped) != inventory.end()
               ? item->tool
               : std::string();
}

void GameState::normaliseEquipped(const GameData& d)
{
    const std::vector<std::string> carried = tools(d);
    if (carried.empty())
        equipped.clear();
    else if (equipped.empty() ? !equippedSaved
                              : std::find(carried.begin(), carried.end(), equipped) ==
                                    carried.end())
        equipped = carried.front();
}

bool GameState::chopLog(const ChopDef& chop)
{
    if (!chop.enabled || !can(chop.ability) || wood >= chop.need)
        return false;
    if (++chops < chop.strikes)
        return false;
    chops = 0;
    ++wood;
    flags.insert("done:wood");
    return true;
}

FireResult GameState::layFire(const FireDef& fire)
{
    for (const std::string& need : fire.needs)
        if (!has(need))
            return FireResult::Missing;
    if (wood < fire.logs)
        return FireResult::NoWood;
    wood -= fire.logs;
    fireLeft += 60.f * fire.burnMinutes;
    flags.insert("done:fire");
    flags.insert("fire:lit");
    return FireResult::Laid;
}

bool GameState::advanceFire(float seconds)
{
    if (!(fireLeft > 0.f))
        return false;
    fireLeft = std::max(0.f, fireLeft - seconds);
    if (fireLeft > 0.f)
        return false;
    flags.erase("fire:lit");
    return true;
}

bool GameState::taken(const ItemDef& item) const
{
    if (!item.meal && item.ingredient.empty())
        return has("item:" + item.id);
    return regrow.count(item.id) != 0 ||
           std::find(inventory.begin(), inventory.end(), item.id) != inventory.end();
}

bool GameState::openMeal(const GameData& d, bool atFire, std::string* eaten)
{
    for (auto it = inventory.begin(); it != inventory.end(); ++it) {
        const ItemDef* item = d.item(*it);
        if (!item || !item->meal || !(item->cook ? atFire && fireBurns() : can("pick")))
            continue;
        if (eaten)
            *eaten = item->id;
        regrow[item->id] = 60.f * d.needs.refillMinutes;
        inventory.erase(it);
        eat();
        flags.insert("done:eat");
        return true;
    }
    return false;
}

bool GameState::wellReady(const GameData& d) const
{
    if (!has("done:well"))
        return false;
    return std::all_of(d.well.needs.begin(), d.well.needs.end(),
                       [&](const std::string& f) { return has(f); });
}

bool GameState::fillBottle(const GameData& d)
{
    if (bottleFull || !has("item:bottle") || !wellReady(d))
        return false;
    bottleFull = true;
    return true;
}

BarrelUse GameState::useBarrel()
{
    if (bottleFull && !barrelFull) {
        bottleFull = false;
        barrelFull = true;
        return BarrelUse::Stored;
    }
    if (!bottleFull && barrelFull && has("item:bottle")) {
        barrelFull = false;
        bottleFull = true;
        return BarrelUse::Taken;
    }
    return BarrelUse::Nothing;
}

bool GameState::drinkBottle()
{
    if (!bottleFull)
        return false;
    bottleFull = false;
    drink();
    flags.insert("done:drink");
    return true;
}

void GameState::advanceNeeds(const NeedsDef& needs, float seconds, std::vector<Effect>& out)
{
    if (!needs.enabled || !(seconds > 0.f))
        return;
    for (auto it = regrow.begin(); it != regrow.end();) {
        it->second -= seconds;
        it = it->second <= 0.f ? regrow.erase(it) : std::next(it);
    }
    const auto drain = [&](float& meter, bool had, float first, const char* low,
                           const char* critical, const std::string& voice) {
        const float before = meter;
        meter = std::max(0.f, meter - seconds / (60.f * (had ? needs.refillMinutes : first)));
        const bool bad = before >= 0.1f && meter < 0.1f;
        if (!bad && !(before > 1.f / 3.f && meter <= 1.f / 3.f))
            return;
        out.push_back({ Effect::Kind::Message, bad ? critical : low });
        if (!voice.empty())
            out.push_back({ Effect::Kind::Voice, voice });
    };
    drain(thirst, watered, needs.thirstMinutes, "You are getting thirsty.",
          "You badly need water. You can barely walk.", needs.thirstVoice);
    drain(hunger, fed, needs.hungerMinutes, "You are getting hungry.",
          "You badly need food. You can barely walk.", needs.hungerVoice);
}

void GameState::apply(const std::vector<Effect>& fx)
{
    for (const Effect& e : fx) {
        switch (e.kind) {
        case Effect::Kind::Flag: flags.insert(e.arg); break;
        case Effect::Kind::Light: litRegions.insert(e.arg); break;
        case Effect::Kind::Sun: night = e.arg == "night"; break;
        case Effect::Kind::Win: flags.insert("won"); break;
        case Effect::Kind::Drink: drink(); break;
        case Effect::Kind::Eat: eat(); break;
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
    if (!item || taken(*item))
        return false;
    flags.insert("item:" + itemId);
    inventory.push_back(itemId);
    for (const std::string& a : item->grants)
        abilities.insert(a);
    if (!item->tool.empty())
        equipped = itemId; // a tool just found is taken in hand
    if (item->meal)
        flags.insert("done:picked"); // whichever palm it came from
    if (!item->ingredient.empty()) {
        const auto need = d.recipe.needs.find(item->ingredient);
        if (carried(d, item->ingredient) >= (need == d.recipe.needs.end() ? 1 : need->second))
            flags.insert("have:" + item->ingredient);
    }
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
    if (!it->repeat && has("done:" + id))
        return InteractResult::AlreadyDone;
    for (const std::string& need : it->needs)
        if (!has(need))
            return InteractResult::Missing;
    if (it->dusk && !isDusk(d.clock))
        return InteractResult::TooEarly;
    if (!it->repeat)
        flags.insert("done:" + id);
    apply(it->effects);
    out.insert(out.end(), it->effects.begin(), it->effects.end());
    return InteractResult::Done;
}

int GameState::missionStep(const GameData& d, const std::string& mission) const
{
    for (size_t i = 0; i < d.objectives.size(); ++i)
        if (d.objectives[i].mission == mission && !has(d.objectives[i].until))
            return int(i);
    return int(d.objectives.size());
}

bool GameState::missionOpen(const GameData& d, const MissionDef& m) const
{
    (void)d;
    return m.unlock.empty() || has(m.unlock);
}

bool GameState::missionDone(const GameData& d, const MissionDef& m) const
{
    if (!m.done.empty())
        return has(m.done);
    return missionStep(d, m.id) == int(d.objectives.size());
}

std::string GameState::trackedMission(const GameData& d) const
{
    const auto live = [&](const MissionDef& m) { return missionOpen(d, m) && !missionDone(d, m); };
    if (const MissionDef* m = d.mission(tracked); m && live(*m))
        return m->id;
    for (const MissionDef& m : d.missions)
        if (live(m))
            return m.id;
    return {};
}

int GameState::objectiveIndex(const GameData& d) const
{
    if (d.missions.empty()) {
        for (size_t i = 0; i < d.objectives.size(); ++i)
            if (!has(d.objectives[i].until))
                return int(i);
        return int(d.objectives.size());
    }
    return missionStep(d, trackedMission(d));
}

int GameState::otherObjectiveIndex(const GameData& d) const
{
    const std::string now = trackedMission(d);
    for (const MissionDef& m : d.missions) {
        if (m.id == now || !missionOpen(d, m) || missionDone(d, m))
            continue;
        const int step = missionStep(d, m.id);
        if (step < int(d.objectives.size()))
            return step;
    }
    return -1;
}

int GameState::carried(const GameData& d, const std::string& kind) const
{
    int n = 0;
    for (const std::string& id : inventory)
        if (const ItemDef* item = d.item(id); item && item->ingredient == kind)
            ++n;
    return n;
}

bool GameState::canCook(const GameData& d) const
{
    if (!d.recipe.enabled || !fireBurns() || (d.recipe.water && !bottleFull))
        return false;
    for (const auto& [kind, n] : d.recipe.needs)
        if (carried(d, kind) < n)
            return false;
    return true;
}

bool GameState::cook(const GameData& d)
{
    if (!canCook(d))
        return false;
    for (const auto& [kind, n] : d.recipe.needs) {
        for (int taken = 0; taken < n; ++taken) {
            for (auto it = inventory.begin(); it != inventory.end(); ++it) {
                const ItemDef* item = d.item(*it);
                if (!item || item->ingredient != kind)
                    continue;
                regrow[item->id] =
                    60.f * (item->growMinutes > 0.f ? item->growMinutes : d.needs.refillMinutes);
                inventory.erase(it);
                break;
            }
        }
        flags.erase("have:" + kind);
    }
    if (d.recipe.water)
        bottleFull = false;
    eat();
    flags.insert("done:cooked");
    flags.insert("done:eat");
    return true;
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
    root.set("thirst", Json::makeNumber(thirst));
    root.set("hunger", Json::makeNumber(hunger));
    root.set("watered", Json::makeBool(watered));
    root.set("stones", Json::makeNumber(stones));
    root.set("wood", Json::makeNumber(wood));
    root.set("fire", Json::makeNumber(fireLeft));
    root.set("bottleFull", Json::makeBool(bottleFull));
    root.set("barrelFull", Json::makeBool(barrelFull));
    Json growing = Json::makeObject();
    for (const auto& [id, left] : regrow)
        growing.set(id, Json::makeNumber(left));
    root.set("regrow", std::move(growing));
    if (hasWell) {
        Json w = Json::makeArray();
        for (const int v : { wellCentre.x, wellCentre.y, wellCentre.z, wellBottom, wellTop,
                             wellRings })
            w.push(Json::makeNumber(v));
        root.set("well", std::move(w));
    }
    root.set("fed", Json::makeBool(fed));
    root.set("tracked", Json::makeString(tracked));
    root.set("equipped", Json::makeString(equipped));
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
    if (const Json* v = root.find("thirst"))
        s.thirst = std::clamp(float(v->num(1)), 0.f, 1.f);
    if (const Json* v = root.find("hunger"))
        s.hunger = std::clamp(float(v->num(1)), 0.f, 1.f);
    if (const Json* v = root.find("watered"))
        s.watered = v->boolean(false);
    if (const Json* v = root.find("stones"))
        s.stones = std::max(0, int(v->num(0)));
    if (const Json* v = root.find("wood"))
        s.wood = std::max(0, int(v->num(0)));
    if (const Json* v = root.find("fire"))
        s.fireLeft = std::max(0.f, float(v->num(0)));
    if (s.fireLeft > 0.f)
        s.flags.insert("fire:lit");
    if (const Json* w = root.find("well");
        w && w->type == Json::Type::Array && w->arr.size() == 6) {
        const auto at = [&](size_t i) { return int(w->arr[i].num(0)); };
        s.hasWell = true;
        s.wellCentre = { at(0), at(1), at(2) };
        s.wellBottom = at(3);
        s.wellTop = at(4);
        s.wellRings = at(5);
    }
    if (const Json* g = root.find("regrow"); g && g->type == Json::Type::Object)
        for (size_t i = 0; i < g->keys.size(); ++i)
            s.regrow[g->keys[i]] = float(g->arr[i].num(0));
    if (const Json* v = root.find("barrelFull"))
        s.barrelFull = v->boolean(false);
    if (const Json* v = root.find("bottleFull"))
        s.bottleFull = v->boolean(false);
    if (const Json* v = root.find("equipped"); v && v->type == Json::Type::String) {
        s.equipped = v->s;
        s.equippedSaved = true;
    }
    if (const Json* v = root.find("tracked"); v && v->type == Json::Type::String)
        s.tracked = v->s;
    if (const Json* v = root.find("fed"))
        s.fed = v->boolean(false);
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
