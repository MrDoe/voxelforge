#include "game/game_data.hpp"

#include "audio/synth.hpp"
#include "game/json.hpp"
#include "voxel/common.hpp"

#include <algorithm>
#include <cstdio>
#include <set>

namespace vf::game {

namespace {

template <class T>
const T* findById(const std::vector<T>& v, const std::string& id)
{
    for (const T& e : v)
        if (e.id == id)
            return &e;
    return nullptr;
}

std::string text(const Json& o, const char* key, const std::string& def = {})
{
    const Json* v = o.find(key);
    return v ? v->str(def) : def;
}

float number(const Json& o, const char* key, float def)
{
    const Json* v = o.find(key);
    return v ? float(v->num(def)) : def;
}

bool flagOf(const Json& o, const char* key, bool def)
{
    const Json* v = o.find(key);
    return v ? v->boolean(def) : def;
}

int material(const Json& o, const char* key)
{
    const Json* v = o.find(key);
    const double m = v ? v->num(-1) : -1;
    return (m >= 0 && m < vf::voxel::kPaletteN) ? int(m) : -1;
}

bool vec3Of(const Json& o, const char* key, glm::vec3& out)
{
    const Json* v = o.find(key);
    if (!v || v->type != Json::Type::Array || v->arr.size() != 3)
        return false;
    for (int c = 0; c < 3; ++c) {
        if (v->arr[size_t(c)].type != Json::Type::Number)
            return false;
        out[c] = float(v->arr[size_t(c)].n);
    }
    return true;
}

std::vector<std::string> strings(const Json& o, const char* key)
{
    std::vector<std::string> out;
    if (const Json* v = o.find(key); v && v->type == Json::Type::Array)
        for (const Json& e : v->arr)
            out.push_back(e.str());
    return out;
}

// The entries of a top-level list; an absent key is an empty list.
const std::vector<Json>& list(const Json& root, const char* key)
{
    static const std::vector<Json> kNone;
    const Json* v = root.find(key);
    return (v && v->type == Json::Type::Array) ? v->arr : kNone;
}

bool parseEffects(const Json& o, const std::string& owner, std::vector<Effect>& out,
                  std::string& err)
{
    for (const Json& e : list(o, "effects")) {
        if (e.type != Json::Type::Object || e.keys.size() != 1) {
            err = "effects of '" + owner + "': each effect is a one-key object";
            return false;
        }
        const std::string& k = e.keys[0];
        Effect fx;
        fx.arg = e.arr[0].str();
        if (k == "flag")
            fx.kind = Effect::Kind::Flag;
        else if (k == "light")
            fx.kind = Effect::Kind::Light;
        else if (k == "sun")
            fx.kind = Effect::Kind::Sun;
        else if (k == "sound")
            fx.kind = Effect::Kind::Sound;
        else if (k == "message")
            fx.kind = Effect::Kind::Message;
        else if (k == "win")
            fx.kind = Effect::Kind::Win;
        else if (k == "voice")
            fx.kind = Effect::Kind::Voice;
        else if (k == "drink")
            fx.kind = Effect::Kind::Drink;
        else if (k == "eat")
            fx.kind = Effect::Kind::Eat;
        else if (k == "stage")
            fx.kind = Effect::Kind::Stage;
        else {
            err = "effects of '" + owner + "': unknown effect '" + k + "'";
            return false;
        }
        const bool bare = fx.kind == Effect::Kind::Drink || fx.kind == Effect::Kind::Eat;
        if ((fx.arg.empty() && !bare) || (fx.kind == Effect::Kind::Sun && fx.arg != "night" &&
                               fx.arg != "day")) {
            err = "effects of '" + owner + "': bad value for '" + k + "'";
            return false;
        }
        out.push_back(std::move(fx));
    }
    return true;
}

void parseAudio(const Json& a, AudioDef& out)
{
    const auto members = [&](const char* key, const auto& fn) {
        if (const Json* o = a.find(key); o && o->type == Json::Type::Object)
            for (size_t i = 0; i < o->keys.size(); ++i)
                fn(o->keys[i], o->arr[i]);
    };
    members("sounds", [&](const std::string& name, const Json& v) {
        std::vector<std::string>& files = out.sounds[name];
        for (const Json& f : v.arr)
            files.push_back(f.str());
    });
    members("music", [&](const std::string& role, const Json& v) {
        out.music[role] = v.str();
    });
    members("voices", [&](const std::string& id, const Json& v) {
        out.voices[id] = v.str();
    });
    out.intro = text(a, "intro");
    members("say", [&](const std::string& event, const Json& v) {
        std::vector<std::string>& ids = out.say[event];
        if (v.type == Json::Type::Array)
            for (const Json& id : v.arr)
                ids.push_back(id.str());
        else
            ids.push_back(v.str());
    });
    for (const Json& o : list(a, "emitters")) {
        EmitterDef e;
        e.sound = text(o, "sound");
        e.layer = text(o, "layer");
        const bool point = vec3Of(o, "pos", e.pos);
        if (!e.layer.empty() == point)
            e.layer = "?"; // refused by the check: exactly one of the two
        e.loop = flagOf(o, "loop", false);
        const std::vector<Json>& every = list(o, "every");
        if (every.size() == 2) {
            e.everyMin = float(every[0].num(0));
            e.everyMax = float(every[1].num(0));
        }
        e.nearDist = number(o, "near", e.nearDist);
        e.farDist = number(o, "far", e.farDist);
        e.gain = number(o, "gain", e.gain);
        e.when = text(o, "when");
        out.emitters.push_back(std::move(e));
    }
}

bool insideScenery(const std::string& file)
{
    return !file.empty() && file.front() != '/' && file.find("..") == std::string::npos;
}

bool checkAudio(const GameData& d, const std::set<std::string>& flags, std::string& err)
{
    const AudioDef& a = d.audio;
    for (const auto& [name, files] : a.sounds) {
        if (files.empty() || !std::all_of(files.begin(), files.end(), insideScenery)) {
            err = "audio: sound '" + name + "' needs files inside the scenery folder";
            return false;
        }
    }
    for (const auto& [role, file] : a.music) {
        if ((role != "title" && role != "explore" && role != "win") ||
            !insideScenery(file)) {
            err = "audio: music '" + role + "' (use title, explore or win; a file inside "
                  "the scenery folder)";
            return false;
        }
    }
    for (const auto& [id, file] : a.voices) {
        if (!insideScenery(file)) {
            err = "audio: voice '" + id + "' needs a file inside the scenery folder";
            return false;
        }
    }
    const auto line = [&](const std::string& id, const std::string& owner) {
        if (id.empty() || a.voices.count(id))
            return true;
        err = "'" + owner + "': unknown voice '" + id + "'";
        return false;
    };
    if (!line(a.intro, "audio intro"))
        return false;
    for (const auto& [event, ids] : a.say) {
        if (ids.empty()) {
            err = "audio: 'say' event '" + event + "' needs at least one line";
            return false;
        }
        for (const std::string& id : ids)
            if (id.empty() || !line(id, "say " + event))
                return false;
    }
    for (const ItemDef& i : d.items)
        for (const Effect& e : i.effects)
            if (e.kind == Effect::Kind::Voice && !line(e.arg, i.id))
                return false;
    if (!line(d.needs.thirstVoice, "needs") || !line(d.needs.hungerVoice, "needs") ||
        !line(d.well.voice, "well") || !line(d.well.missingVoice, "well"))
        return false;
    for (const InteractDef& i : d.interactables) {
        if (!line(i.missingVoice, i.id))
            return false;
        for (const Effect& e : i.effects)
            if (e.kind == Effect::Kind::Voice && !line(e.arg, i.id))
                return false;
    }
    const std::vector<std::string> synth = vf::audio::soundNames();
    for (const EmitterDef& e : a.emitters) {
        const std::string who =
            "emitter '" + (e.layer.empty() || e.layer == "?" ? e.sound : e.layer) + "'";
        if (e.layer == "?") {
            err = who + ": needs either a layer or a pos";
        } else if (!a.sounds.count(e.sound) &&
                   std::find(synth.begin(), synth.end(), e.sound) == synth.end()) {
            err = who + ": unknown sound '" + e.sound + "'";
        } else if (!e.loop && !(e.everyMin > 0.f && e.everyMax >= e.everyMin)) {
            err = who + ": needs \"loop\": true or \"every\": [min, max] seconds";
        } else if (!(e.nearDist >= 0.f && e.farDist > e.nearDist && e.gain >= 0.f)) {
            err = who + ": \"far\" must exceed \"near\", \"gain\" must not be negative";
        } else if (!e.when.empty() && !flags.count(e.when)) {
            err = who + " waits for unknown flag '" + e.when + "'";
        } else {
            continue;
        }
        return false;
    }
    return true;
}

// A non-empty, unique id for every entry of one category.
template <class T>
bool uniqueIds(const std::vector<T>& v, const char* what, std::string& err)
{
    std::set<std::string> seen;
    for (const T& e : v) {
        if (e.id.empty() || !seen.insert(e.id).second) {
            err = std::string(what) + ": missing or duplicate id '" + e.id + "'";
            return false;
        }
    }
    return true;
}

// "HH:MM" -> hours; -1 for anything else.
float timeOfDay(const std::string& s)
{
    int h = -1, m = -1;
    char extra = 0;
    if (std::sscanf(s.c_str(), "%d:%d%c", &h, &m, &extra) != 2 || h < 0 || h > 23 ||
        m < 0 || m > 59)
        return -1.f;
    return float(h) + float(m) / 60.f;
}

bool crossCheck(const GameData& d, std::string& err)
{
    if (d.clock.enabled && (d.clock.start < 0.f || d.clock.stop < d.clock.start ||
                            d.clock.nightAt < d.clock.stop ||
                            !(d.clock.secondsPerMinute > 0.f))) {
        err = "clock: needs \"start\" and \"stop\" as HH:MM (stop later) and "
              "\"secondsPerMinute\" above zero";
        return false;
    }
    if (!uniqueIds(d.props, "props", err) || !uniqueIds(d.items, "items", err) ||
        !uniqueIds(d.interactables, "interactables", err) ||
        !uniqueIds(d.regions, "regions", err))
        return false;
    for (const PropDef& p : d.props) {
        if (p.file.empty() || p.file.front() == '/' || p.file.find("..") != std::string::npos) {
            err = "prop '" + p.id + "': file must be a path inside the scenery folder";
            return false;
        }
        if (!(p.scale > 0.f)) {
            err = "prop '" + p.id + "': scale must be above zero";
            return false;
        }
    }
    std::set<std::string> usedProps;
    for (const ItemDef& i : d.items) {
        if (!d.prop(i.prop) || !usedProps.insert(i.prop).second) {
            err = "item '" + i.id + "': unknown or already used prop '" + i.prop + "'";
            return false;
        }
    }
    for (const SurfaceDef& s : d.surfaces) {
        if (s.mat < 0) {
            err = "surface '" + s.name + "': material id out of range";
            return false;
        }
    }
    for (const RegionDef& r : d.regions) {
        if (r.lit < 0 || r.unlit < 0 || r.lit == r.unlit || r.min.x > r.max.x ||
            r.min.y > r.max.y || r.min.z > r.max.z) {
            err = "region '" + r.id + "': bad box or material ids";
            return false;
        }
    }
    for (const MarkDef& m : d.marks) {
        if (m.mat < 0 || !(m.half > 0.f)) {
            err = "marks: bad material or size";
            return false;
        }
    }
    if (d.chop.enabled) {
        const bool granted = std::any_of(d.items.begin(), d.items.end(), [&](const ItemDef& i) {
            return std::find(i.grants.begin(), i.grants.end(), d.chop.ability) != i.grants.end();
        });
        if (!granted) {
            err = "\"chop\": no item grants the ability '" + d.chop.ability + "'";
            return false;
        }
    }
    if (d.fire.enabled && !d.region(d.fire.region)) {
        err = "\"fire\": unknown region '" + d.fire.region + "'";
        return false;
    }
    for (const ItemDef& i : d.items) {
        if (i.cook && (!i.meal || !d.fire.enabled)) {
            err = "item '" + i.id + "': \"cook\" needs \"meal\" and a \"fire\" block";
            return false;
        }
    }
    for (const ItemDef& i : d.items) {
        if (i.tool.empty())
            continue;
        if (std::find(i.grants.begin(), i.grants.end(), i.tool) == i.grants.end()) {
            err = "item '" + i.id + "': tool '" + i.tool + "' is not an ability the item grants";
            return false;
        }
        if (!i.held.empty() && (i.held.front() == '/' || i.held.find("..") != std::string::npos)) {
            err = "item '" + i.id + "': \"held\" must be a file inside the scenery folder";
            return false;
        }
    }
    // Flags a requirement or objective may wait for: pickups, finished
    // interactions and anything some effect sets.
    std::set<std::string> flags;
    for (const ItemDef& i : d.items) {
        flags.insert("item:" + i.id);
        for (const Effect& e : i.effects)
            if (e.kind == Effect::Kind::Flag)
                flags.insert(e.arg);
    }
    for (const InteractDef& i : d.interactables) {
        flags.insert("done:" + i.id);
        for (const Effect& e : i.effects)
            if (e.kind == Effect::Kind::Flag)
                flags.insert(e.arg);
    }
    // ...and the ones the survival rules set themselves (game_state.cpp)
    if (d.well.enabled)
        flags.insert({ "done:wellsite", "done:well", "done:drink" });
    if (!d.quarry.mats.empty())
        flags.insert("done:stones");
    if (d.chop.enabled)
        flags.insert("done:wood");
    if (d.fire.enabled)
        flags.insert({ "done:fire", "fire:lit" });
    // ingredients: "have:<kind>" while enough are carried for the recipe
    for (const ItemDef& i : d.items)
        if (!i.ingredient.empty())
            flags.insert("have:" + i.ingredient);
    if (d.recipe.enabled) {
        flags.insert("done:cooked");
        for (const auto& [kind, n] : d.recipe.needs) {
            const bool known = std::any_of(d.items.begin(), d.items.end(), [&](const ItemDef& i) {
                return i.ingredient == kind;
            });
            if (!known || n < 1) {
                err = "\"recipe\": no item is an ingredient of kind '" + kind + "'";
                return false;
            }
        }
    }
    for (const MissionDef& m : d.missions)
        for (const std::string& f : { m.unlock, m.done })
            if (!f.empty() && !flags.count(f)) {
                err = "mission '" + m.id + "' waits for unknown flag '" + f + "'";
                return false;
            }
    for (const ObjectiveDef& o : d.objectives)
        if (!d.missions.empty() && !d.mission(o.mission)) {
            err = "objective '" + o.text + "' belongs to unknown mission '" + o.mission + "'";
            return false;
        }
    for (const ItemDef& i : d.items)
        if (i.meal)
            flags.insert({ "done:picked", "done:eat" });
    if (!d.sophiaAffinity.empty())
        flags.insert({ "love:warm", "love:close", "love:inlove",
                       "sophia_evening_ready" });
    const auto checkEffects = [&](const std::vector<Effect>& fx, const std::string& owner) {
        for (const Effect& e : fx) {
            if (e.kind == Effect::Kind::Light && !d.region(e.arg)) {
                err = "'" + owner + "': unknown region '" + e.arg + "'";
                return false;
            }
            if (e.kind == Effect::Kind::Stage && e.arg != "kiss" &&
                e.arg != "stand") {
                err = "'" + owner + "': unknown staging '" + e.arg + "'";
                return false;
            }
        }
        return true;
    };
    for (const ItemDef& i : d.items)
        if (!checkEffects(i.effects, i.id))
            return false;
    for (const InteractDef& i : d.interactables) {
        if (!checkEffects(i.effects, i.id))
            return false;
        for (const std::string& f : i.needs) {
            if (!flags.count(f)) {
                err = "interactable '" + i.id + "' needs unknown flag '" + f + "'";
                return false;
            }
        }
    }
    for (const SophWorkDef& w : d.sophiaWork) {
        if (!w.item.empty() && !d.item(w.item)) {
            err = "sophia work '" + w.id + "' grants unknown item '" + w.item + "'";
            return false;
        }
        if (!w.line.empty() && !d.audio.voices.count(w.line)) {
            err = "sophia work '" + w.id + "' speaks unknown voice '" + w.line + "'";
            return false;
        }
        for (const std::string& f : w.needs)
            if (!flags.count(f)) {
                err = "sophia work '" + w.id + "' needs unknown flag '" + f + "'";
                return false;
            }
    }
    for (const SophAffinityDef& a : d.sophiaAffinity)
        if (!flags.count(a.flag)) {
            err = "sophia affinity waits for unknown flag '" + a.flag + "'";
            return false;
        }
    for (const SophTopicDef& t : d.sophiaTopics)
        if (!d.interactable(t.id)) {
            err = "sophia topic '" + t.id + "' is not an interactable";
            return false;
        }
    for (const auto& [owner, needs] : { std::pair<const char*, const std::vector<std::string>*> {
                                            "well", &d.well.needs },
                                        { "fire", &d.fire.needs } })
        for (const std::string& f : *needs)
            if (!flags.count(f)) {
                err = std::string("\"") + owner + "\" needs unknown flag '" + f + "'";
                return false;
            }
    for (const MachineDef& m : d.machines) {
        if (m.layer.empty() || m.brokenFile.empty() || m.brokenFile.front() == '/' ||
            m.brokenFile.find("..") != std::string::npos) {
            err = "machine '" + m.layer + "': needs a layer and a brokenFile in the scenery";
            return false;
        }
        if (!flags.count(m.runsWhen)) {
            err = "machine '" + m.layer + "' waits for unknown flag '" + m.runsWhen + "'";
            return false;
        }
    }
    for (const ObjectiveDef& o : d.objectives) {
        if (!flags.count(o.until)) {
            err = "objective '" + o.text + "' waits for unknown flag '" + o.until + "'";
            return false;
        }
    }
    return checkAudio(d, flags, err);
}

} // namespace

const ItemDef* GameData::item(const std::string& id) const { return findById(items, id); }
const PropDef* GameData::prop(const std::string& id) const { return findById(props, id); }
const InteractDef* GameData::interactable(const std::string& id) const
{
    return findById(interactables, id);
}
const RegionDef* GameData::region(const std::string& id) const
{
    return findById(regions, id);
}

const ItemDef* GameData::itemForProp(const std::string& propId) const
{
    for (const ItemDef& i : items)
        if (i.prop == propId)
            return &i;
    return nullptr;
}

const MissionDef* GameData::mission(const std::string& id) const
{
    for (const MissionDef& m : missions)
        if (m.id == id)
            return &m;
    return nullptr;
}

const SurfaceDef* GameData::surface(int mat) const
{
    for (const SurfaceDef& s : surfaces)
        if (s.mat == mat)
            return &s;
    return nullptr;
}

bool parseGameData(const std::string& src, GameData& out, std::string& err)
{
    Json root;
    if (!Json::parse(src, root, err))
        return false;
    if (root.type != Json::Type::Object) {
        err = "game data must be a JSON object";
        return false;
    }
    GameData d;
    d.title = text(root, "title", d.title);
    d.intro = text(root, "intro");
    const Json* spawn = root.find("spawn");
    if (!spawn || !vec3Of(*spawn, "pos", d.spawn)) {
        err = "missing \"spawn\": { \"pos\": [x, y, z] }";
        return false;
    }
    d.spawnYawDeg = number(*spawn, "yaw", 0.f);
    if (const Json* c = root.find("chopping")) {
        d.chopping.blockTop = number(*c, "blockTop", 0.f);
        d.chopping.round = text(*c, "round");
        d.chopping.roundHalf = text(*c, "roundHalf");
        d.chopping.coconut = text(*c, "coconut");
        d.chopping.coconutHalf = text(*c, "coconutHalf");
    }
    if (const Json* open = root.find("opening")) {
        const auto& seat = list(*open, "seat");
        if (seat.size() == 2) {
            d.openingSits = true;
            d.openingSeat = { float(seat[0].n), float(seat[1].n) };
        }
        d.openingYawDeg = number(*open, "yaw", d.spawnYawDeg);
        d.openingTalkAfter = number(*open, "talkAfter", d.openingTalkAfter);
    }
    if (const Json* p = root.find("player")) {
        PlayerParams& q = d.player;
        q.height = number(*p, "height", q.height);
        q.radius = number(*p, "radius", q.radius);
        q.eye = number(*p, "eye", q.eye);
        q.walkSpeed = number(*p, "walkSpeed", q.walkSpeed);
        q.runSpeed = number(*p, "runSpeed", q.runSpeed);
        q.jumpSpeed = number(*p, "jumpSpeed", q.jumpSpeed);
        q.gravity = number(*p, "gravity", q.gravity);
        q.stepHeight = number(*p, "stepHeight", q.stepHeight);
        q.waterLevel = number(*p, "waterLevel", q.waterLevel);
        q.maxDive = number(*p, "maxDive", q.maxDive);
        q.swimLimit = number(*p, "swimLimit", q.swimLimit);
        if (!(q.height > 0.2f && q.radius > 0.05f && q.radius < 1.f && q.eye > 0.f &&
              q.eye <= q.height && q.gravity > 0.f && q.stepHeight >= 0.f)) {
            err = "\"player\": values out of range";
            return false;
        }
    }
    d.reach = number(root, "reach", d.reach);
    if (const Json* dig = root.find("dig")) {
        d.digDiameter = number(*dig, "diameter", d.digDiameter);
        d.pickDiameter = number(*dig, "pickDiameter", d.pickDiameter);
        d.animalRefusal = text(*dig, "animalRefusal", d.animalRefusal);
    }

    if (const Json* c = root.find("clock"); c && c->type == Json::Type::Object) {
        d.clock.enabled = true;
        d.clock.start = timeOfDay(text(*c, "start"));
        d.clock.stop = timeOfDay(text(*c, "stop"));
        d.clock.secondsPerMinute = number(*c, "secondsPerMinute", 3.f);
        const std::string night = text(*c, "night");
        d.clock.nightAt = night.empty() ? d.clock.stop : timeOfDay(night);
    }
    if (const Json* n = root.find("needs"); n && n->type == Json::Type::Object) {
        d.needs.enabled = true;
        d.needs.thirstMinutes = number(*n, "thirstMinutes", d.needs.thirstMinutes);
        d.needs.hungerMinutes = number(*n, "hungerMinutes", d.needs.hungerMinutes);
        d.needs.refillMinutes = number(*n, "refillMinutes", d.needs.refillMinutes);
        d.needs.thirstVoice = text(*n, "thirstVoice");
        d.needs.hungerVoice = text(*n, "hungerVoice");
        if (!(d.needs.thirstMinutes > 0.f && d.needs.hungerMinutes > 0.f &&
              d.needs.refillMinutes > 0.f)) {
            err = "\"needs\": the minutes must be more than zero";
            return false;
        }
    }
    if (const Json* v = root.find("dive"); v && v->type == Json::Type::Object) {
        d.dive.enabled = true;
        d.dive.airSeconds = number(*v, "airSeconds", d.dive.airSeconds);
        d.dive.recoverSeconds = number(*v, "recoverSeconds", d.dive.recoverSeconds);
        if (!(d.dive.airSeconds > 1.f && d.dive.recoverSeconds > 0.f)) {
            err = "\"dive\": airSeconds must be more than one and recoverSeconds more than zero";
            return false;
        }
    }
    if (const Json* q = root.find("quarry"); q && q->type == Json::Type::Object) {
        for (const Json& m : list(*q, "mats"))
            d.quarry.mats.push_back(int(m.num(-1)));
        d.quarry.strikes = int(number(*q, "strikes", float(d.quarry.strikes)));
        d.quarry.need = int(number(*q, "need", float(d.quarry.need)));
        if (d.quarry.mats.empty() || d.quarry.strikes < 1 || d.quarry.need < 1) {
            err = "\"quarry\": needs \"mats\", and strikes and need of at least 1";
            return false;
        }
    }
    if (const Json* w = root.find("well"); w && w->type == Json::Type::Object) {
        d.well.enabled = true;
        d.well.voice = text(*w, "voice");
        const auto mats = [&](const char* key, std::vector<int>& into) {
            if (w->find(key)) {
                into.clear();
                for (const Json& m : list(*w, key))
                    into.push_back(int(m.num(-1)));
            }
        };
        mats("ground", d.well.ground);
        mats("sand", d.well.sand);
        d.well.radius = number(*w, "radius", d.well.radius);
        d.well.stone = int(number(*w, "stone", float(d.well.stone)));
        d.well.waterLevel = number(*w, "waterLevel", d.well.waterLevel);
        d.well.rings = int(number(*w, "rings", float(d.well.rings)));
        d.well.needs = strings(*w, "needs");
        d.well.missing = text(*w, "missing", "Something is missing.");
        d.well.missingVoice = text(*w, "missingVoice");
        if (!(d.well.radius > 0.1f && d.well.radius < 0.5f) || d.well.rings < 1) {
            err = "\"well\": radius 0.1 to 0.5 and at least one ring";
            return false;
        }
    }
    for (const auto& [key, spot] :
         { std::pair<const char*, SpotDef*> { "table", &d.table }, { "barrel", &d.barrel } }) {
        const Json* o = root.find(key);
        if (!o || o->type != Json::Type::Object)
            continue;
        if (!vec3Of(*o, "pos", spot->pos)) {
            err = std::string("\"") + key + "\": missing pos";
            return false;
        }
        spot->radius = number(*o, "radius", spot->radius);
        spot->enabled = true;
    }
    if (const Json* c = root.find("chop"); c && c->type == Json::Type::Object) {
        d.chop.enabled = true;
        d.chop.ability = text(*c, "ability", d.chop.ability);
        d.chop.strikes = int(number(*c, "strikes", float(d.chop.strikes)));
        d.chop.need = int(number(*c, "need", float(d.chop.need)));
        for (const Json& b : list(*c, "blocks")) {
            SpotDef spot;
            if (!vec3Of(b, "pos", spot.pos)) {
                err = "\"chop\": each block needs a pos";
                return false;
            }
            spot.radius = number(b, "radius", spot.radius);
            spot.enabled = true;
            d.chop.blocks.push_back(spot);
        }
        if (d.chop.blocks.empty() || d.chop.strikes < 1 || d.chop.need < 1) {
            err = "\"chop\": needs \"blocks\", and strikes and need of at least 1";
            return false;
        }
    }
    if (const Json* f = root.find("fire"); f && f->type == Json::Type::Object) {
        d.fire.enabled = true;
        if (!vec3Of(*f, "pos", d.fire.pos)) {
            err = "\"fire\": missing pos";
            return false;
        }
        d.fire.radius = number(*f, "radius", d.fire.radius);
        d.fire.seatY = number(*f, "seatY", 0.f);
        d.fire.seatTop = number(*f, "seatTop", 0.f);
        d.fire.drySeconds = number(*f, "drySeconds", 0.f);
        d.fire.dryMessage = text(*f, "dryMessage");
        if (const auto& dir = list(*f, "seatDir"); dir.size() == 2) {
            const glm::vec2 v(float(dir[0].n), float(dir[1].n));
            if (glm::length(v) > 1e-3f)
                d.fire.seatDir = glm::normalize(v);
        }
        d.fire.logs = int(number(*f, "logs", float(d.fire.logs)));
        d.fire.burnMinutes = number(*f, "burnMinutes", d.fire.burnMinutes);
        d.fire.needs = strings(*f, "needs");
        d.fire.missing = text(*f, "missing", "Something is missing.");
        d.fire.region = text(*f, "region");
        if (d.fire.logs < 1 || !(d.fire.burnMinutes > 0.f) || !(d.fire.radius > 0.f)) {
            err = "\"fire\": logs of at least 1, burnMinutes and radius above zero";
            return false;
        }
    }
    for (const Json& o : list(root, "climbables")) {
        Climbable c;
        if (!vec3Of(o, "base", c.base)) {
            err = "\"climbables\": each needs a base";
            return false;
        }
        c.height = number(o, "height", c.height);
        c.radius = number(o, "radius", c.radius);
        if (!(c.height > 1.5f && c.radius > 0.f)) {
            err = "\"climbables\": height over 1.5 and a radius";
            return false;
        }
        d.climbables.push_back(c);
    }
    for (const Json& o : list(root, "surfaces")) {
        SurfaceDef s;
        s.mat = material(o, "mat");
        s.name = text(o, "name");
        s.sound = text(o, "sound", "stone");
        s.diggable = flagOf(o, "diggable", false);
        s.hard = flagOf(o, "hard", false);
        d.surfaces.push_back(std::move(s));
    }
    for (const Json& o : list(root, "props")) {
        PropDef p;
        p.id = text(o, "id");
        p.file = text(o, "file");
        vec3Of(o, "pos", p.pos);
        p.yawDeg = number(o, "yaw", 0.f);
        p.tiltDeg = number(o, "tilt", 0.f);
        p.scale = number(o, "scale", 1.f);
        d.props.push_back(std::move(p));
    }
    for (const Json& o : list(root, "machines")) {
        MachineDef m;
        m.layer = text(o, "layer");
        m.runsWhen = text(o, "runsWhen");
        m.brokenFile = text(o, "brokenFile");
        d.machines.push_back(std::move(m));
    }
    for (const Json& o : list(root, "items")) {
        ItemDef i;
        i.id = text(o, "id");
        i.name = text(o, "name", i.id);
        i.prop = text(o, "prop");
        i.prompt = text(o, "prompt", "Pick up " + i.name);
        i.message = text(o, "message");
        i.grants = strings(o, "grants");
        i.buried = flagOf(o, "buried", false);
        i.note = text(o, "note");
        i.meal = flagOf(o, "meal", false);
        i.cook = flagOf(o, "cook", false);
        i.icon = text(o, "icon");
        i.ingredient = text(o, "ingredient");
        i.growMinutes = number(o, "growMinutes", 0.f);
        i.tool = text(o, "tool");
        i.toolName = text(o, "toolName", i.name);
        i.held = text(o, "held");
        i.eatMessage = text(o, "eat");
        if (!parseEffects(o, i.id, i.effects, err))
            return false;
        if (const std::string voice = text(o, "voice"); !voice.empty())
            i.effects.insert(i.effects.begin(), { Effect::Kind::Voice, voice });
        d.items.push_back(std::move(i));
    }
    for (const Json& o : list(root, "interactables")) {
        InteractDef i;
        i.id = text(o, "id");
        i.prompt = text(o, "prompt", "Use");
        i.missing = text(o, "missing", "Something is missing.");
        i.layer = text(o, "layer");
        if (i.layer.empty() && !vec3Of(o, "pos", i.pos)) {
            err = "interactable '" + i.id + "': missing pos";
            return false;
        }
        if (!i.layer.empty() && !vec3Of(o, "pos", i.pos))
            i.pos = glm::vec3(0.f); // optional home; the layer is followed
        i.radius = number(o, "radius", i.radius);
        i.needs = strings(o, "needs");
        i.missingVoice = text(o, "missingVoice");
        i.dusk = flagOf(o, "dusk", false);
        i.enabled = flagOf(o, "enabled", true);
        i.repeat = flagOf(o, "repeat", false);
        if (!parseEffects(o, i.id, i.effects, err))
            return false;
        d.interactables.push_back(std::move(i));
    }
    if (const Json* soph = root.find("sophia")) {
        for (const Json& o : list(*soph, "work")) {
            SophWorkDef w;
            w.id = text(o, "id");
            w.everyLo = float(number(o, "everyLo", 0.1));
            w.everyHi = float(number(o, "everyHi", w.everyLo));
            w.needs = strings(o, "needs");
            w.wood = int(number(o, "wood", 0.f));
            w.item = text(o, "item");
            w.water = flagOf(o, "water", false);
            w.fuel = float(number(o, "fuel", 0.f));
            w.line = text(o, "line");
            w.message = text(o, "message");
            d.sophiaWork.push_back(std::move(w));
        }
        if (const Json* aff = soph->find("affinity")) {
            d.sophiaWarmAt = int(number(*aff, "warm", d.sophiaWarmAt));
            d.sophiaCloseAt = int(number(*aff, "close", d.sophiaCloseAt));
            d.sophiaLoveAt = int(number(*aff, "inlove", d.sophiaLoveAt));
            for (const Json& o : list(*aff, "points")) {
                SophAffinityDef a;
                a.flag = text(o, "flag");
                a.points = int(number(o, "points", 0.f));
                d.sophiaAffinity.push_back(std::move(a));
            }
        }
        for (const Json& o : list(*soph, "topics")) {
            SophTopicDef t;
            t.id = text(o, "id");
            t.when = text(o, "when");
            d.sophiaTopics.push_back(std::move(t));
        }
        if (const Json* chat = soph->find("chat"))
            d.sophiaChat.system = text(*chat, "system");
        for (const Json& o : list(*soph, "actions")) {
            SophActionDef a;
            a.id = text(o, "id");
            a.hint = text(o, "hint");
            a.phrases = strings(o, "phrases");
            const auto pair = [&](const char* key, glm::vec2& out) {
                const auto& v = list(o, key);
                if (v.size() != 2)
                    return false;
                size_t k = 0;
                for (const Json& n : v)
                    out[int(k++)] = float(n.n);
                return true;
            };
            a.hasSpot = pair("spot", a.spot);
            if (!pair("face", a.face))
                a.face = a.spot;
            a.seconds = float(number(o, "seconds", 6.0));
            a.clip = text(o, "clip");
            a.tool = text(o, "tool");
            a.carry = text(o, "carry");
            a.needs = strings(o, "needs");
            a.wood = int(number(o, "wood", 0.f));
            a.item = text(o, "item");
            a.water = flagOf(o, "water", false);
            a.fuel = float(number(o, "fuel", 0.f));
            a.line = text(o, "line");
            a.message = text(o, "message");
            d.sophiaActions.push_back(std::move(a));
        }
        if (const Json* init = soph->find("initiative")) {
            d.sophiaTalkMin = float(number(*init, "minSeconds", d.sophiaTalkMin));
            d.sophiaTalkMax = float(number(*init, "maxSeconds", d.sophiaTalkMax));
            d.sophiaTalkNear = float(number(*init, "near", d.sophiaTalkNear));
            d.sophiaMoods = strings(*init, "moods");
            if (const Json* sat = init->find("seated")) {
                d.sophiaSeatedMin = float(number(*sat, "minSeconds", d.sophiaSeatedMin));
                d.sophiaSeatedMax = float(number(*sat, "maxSeconds", d.sophiaSeatedMax));
                d.sophiaSeatedMoods = strings(*sat, "moods");
            }
        }
    }
    for (const Json& o : list(root, "regions")) {
        RegionDef r;
        r.id = text(o, "id");
        if (!vec3Of(o, "min", r.min) || !vec3Of(o, "max", r.max)) {
            err = "region '" + r.id + "': missing min/max";
            return false;
        }
        r.lit = material(o, "lit");
        r.unlit = material(o, "unlit");
        d.regions.push_back(std::move(r));
    }
    for (const Json& o : list(root, "marks")) {
        MarkDef m;
        if (!vec3Of(o, "center", m.center)) {
            err = "marks: missing center";
            return false;
        }
        m.half = number(o, "half", m.half);
        m.width = number(o, "width", m.width);
        const std::string shape = text(o, "shape", "cross");
        if (shape != "cross" && shape != "disk") {
            err = "marks: unknown shape '" + shape + "'";
            return false;
        }
        m.shape = shape == "disk" ? MarkDef::Shape::Disk : MarkDef::Shape::Cross;
        m.mat = material(o, "mat");
        d.marks.push_back(m);
    }
    if (const Json* a = root.find("audio"))
        parseAudio(*a, d.audio);
    for (const Json& o : list(root, "objectives")) {
        ObjectiveDef ob;
        ob.text = text(o, "text");
        ob.until = text(o, "until");
        ob.mission = text(o, "mission", "main");
        ob.hasMarker = vec3Of(o, "marker", ob.marker);
        d.objectives.push_back(std::move(ob));
    }
    for (const Json& o : list(root, "missions")) {
        MissionDef m;
        m.id = text(o, "id");
        m.title = text(o, "title", m.id);
        m.text = text(o, "text");
        m.unlock = text(o, "unlock");
        m.done = text(o, "done");
        d.missions.push_back(std::move(m));
    }
    if (const Json* r = root.find("recipe"); r && r->type == Json::Type::Object) {
        d.recipe.enabled = true;
        d.recipe.name = text(*r, "name", "a meal");
        d.recipe.water = flagOf(*r, "water", false);
        d.recipe.message = text(*r, "message");
        d.recipe.voice = text(*r, "voice");
        if (const Json* n = r->find("needs"); n && n->type == Json::Type::Object)
            for (size_t i = 0; i < n->keys.size(); ++i)
                d.recipe.needs[n->keys[i]] = int(n->arr[i].num(0));
        if (d.recipe.needs.empty()) {
            err = "\"recipe\": needs at least one ingredient";
            return false;
        }
    }
    if (!crossCheck(d, err))
        return false;
    out = std::move(d);
    return true;
}

bool loadGameData(const std::string& path, GameData& out, std::string& err)
{
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        err = "cannot open '" + path + "'";
        return false;
    }
    std::string src;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        src.append(buf, n);
    std::fclose(f);
    if (parseGameData(src, out, err))
        return true;
    err = path + ": " + err;
    return false;
}

} // namespace vf::game
