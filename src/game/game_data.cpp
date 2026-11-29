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
        else {
            err = "effects of '" + owner + "': unknown effect '" + k + "'";
            return false;
        }
        if (fx.arg.empty() || (fx.kind == Effect::Kind::Sun && fx.arg != "night" &&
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
    for (const ItemDef& i : d.items)
        for (const Effect& e : i.effects)
            if (e.kind == Effect::Kind::Voice && !line(e.arg, i.id))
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
    const auto checkEffects = [&](const std::vector<Effect>& fx, const std::string& owner) {
        for (const Effect& e : fx) {
            if (e.kind == Effect::Kind::Light && !d.region(e.arg)) {
                err = "'" + owner + "': unknown region '" + e.arg + "'";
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
        if (!(q.height > 0.2f && q.radius > 0.05f && q.radius < 1.f && q.eye > 0.f &&
              q.eye <= q.height && q.gravity > 0.f && q.stepHeight >= 0.f)) {
            err = "\"player\": values out of range";
            return false;
        }
    }
    d.reach = number(root, "reach", d.reach);
    if (const Json* dig = root.find("dig"))
        d.digDiameter = number(*dig, "diameter", d.digDiameter);

    if (const Json* c = root.find("clock"); c && c->type == Json::Type::Object) {
        d.clock.enabled = true;
        d.clock.start = timeOfDay(text(*c, "start"));
        d.clock.stop = timeOfDay(text(*c, "stop"));
        d.clock.secondsPerMinute = number(*c, "secondsPerMinute", 3.f);
    }
    for (const Json& o : list(root, "surfaces")) {
        SurfaceDef s;
        s.mat = material(o, "mat");
        s.name = text(o, "name");
        s.sound = text(o, "sound", "stone");
        s.diggable = flagOf(o, "diggable", false);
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
        if (!vec3Of(o, "pos", i.pos)) {
            err = "interactable '" + i.id + "': missing pos";
            return false;
        }
        i.radius = number(o, "radius", i.radius);
        i.needs = strings(o, "needs");
        i.missingVoice = text(o, "missingVoice");
        if (!parseEffects(o, i.id, i.effects, err))
            return false;
        d.interactables.push_back(std::move(i));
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
        ob.hasMarker = vec3Of(o, "marker", ob.marker);
        d.objectives.push_back(std::move(ob));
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
