#pragma once
// File-local helpers shared by the vf_mcp translation units (JSON scraping,
// raw-voxel parsing), split out of mcp_server.cpp.
// vf_mcp: Model Context Protocol server exposing voxelforge world editing
// over stdio (newline-delimited JSON-RPC 2.0, per the MCP stdio transport).
//
// Lets any MCP client (opencode, Claude Desktop-style hosts, gemma bridges)
// inspect and modify the layered voxel world. All edits land in the
// ai_edits.vxw layer via EditableWorld, so they persist and join the manifest.
// The running voxelforge instance watches the layer files and hot-reloads its
// SVO within a second - no external repack step involved.
//
// Tools:
//   list_layers                       -> manifest layers + enabled state
//   enable_layer {layer, enabled}     -> rewrite manifest entry
//   probe {x,y,z}                     -> scene signed distance / material
//   ground {x,z}                      -> terrain height + suggested anchor cell
//   add_box {anchor,[size],[material]}
//   add_cylinder {anchor,radius,height,[material]}
//   add_ellipsoid {anchor,radius:[rx,ry,rz],[material]}
//   add_stamp {anchor,cells:[{dx,dy,dz,mat}...]}
//   clear_edits {}
// Anchors are bottom-center lattice cells [0..1023]^3; alternatively pass
// "ground":[x,z] to snap the anchor onto the terrain surface.
#include "ai/tools.hpp"
#include "ai/builders.hpp"
#include "voxel/selector.hpp"
#include "voxel/chunk_index.hpp"
#include "voxel/common.hpp"
#include "voxel/layered_world.hpp"
#include "voxel/editable_world.hpp"
#include "voxel/heightmap.hpp"
#include "voxel/picking.hpp"
#include "voxel/mesh_import.hpp"
#include "voxel/mesh_voxel.hpp"
#include "voxel/scenery.hpp"
#include "voxel/worldfile.hpp"
#include "voxel/micro_field.hpp"
#include "voxel/micro_rig.hpp"
#include "voxel/micro_clip.hpp"

#include <spdlog/spdlog.h>
#include <spdlog/sinks/ansicolor_sink.h>
#include <memory>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <deque>
#include <thread>
#include <unistd.h>
#include <limits.h>


using namespace vf;

namespace mcp_detail {

inline const char* kMatNames[int(vf::voxel::kPaletteN)] = {
    "grass dark", "grass light", "soil", "sand", "rock", "light rock", "wood",
    "roof shingles", "foliage", "lava", "ember", "glow cyan", "glow green",
    "glow purple", "glow blue", "white-hot", "snow", "bark", "moss", "thatch",
    "plaster", "fleece", "wet soil"};

// The "ui" block is the PERSISTED camera pose. Report the derived aim so an
// agent can see that a pos+target placement means what it thinks it means;
// camera_pose (the live intent) is the authoritative reading of the running
// app, which the user may have moved with WASD since the block was written.
inline std::string cameraPoseFromManifest(const vf::voxel::worldfile::UiSettings& u)
{
    using U = vf::voxel::worldfile::UiSettings;
    constexpr float kPi = 3.14159265358979323846f;
    const auto has = [](float v) {
        return v != U::kUiAbsent && std::isfinite(v);
    };
    if (!(has(u.camX) && has(u.camY) && has(u.camZ)))
        return std::string();
    float yawDeg = has(u.camYaw) ? u.camYaw : 0.f;
    float pitchDeg = has(u.camPitch) ? u.camPitch : 0.f;
    const char* aim = "angles";
    if (has(u.camTargetX) && has(u.camTargetY) && has(u.camTargetZ)) {
        const float dx = u.camTargetX - u.camX;
        const float dy = u.camTargetY - u.camY;
        const float dz = u.camTargetZ - u.camZ;
        const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (len > 1e-4f) {
            yawDeg = 180.f / kPi * std::atan2(dz, dx);
            pitchDeg = 180.f / kPi *
                       std::asin(std::clamp(dy / len, -1.f, 1.f));
            aim = "target";
        }
    }
    const float yaw = yawDeg * kPi / 180.f;
    const float pitch = pitchDeg * kPi / 180.f;
    const float cp = std::cos(pitch);
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "camera: pos=(%.2f,%.2f,%.2f) yaw=%.2f pitch=%.2f "
                  "forward=(%.3f,%.3f,%.3f) aim=%s",
                  u.camX, u.camY, u.camZ, yawDeg, pitchDeg,
                  cp * std::cos(yaw), std::sin(pitch), cp * std::sin(yaw), aim);
    return std::string(buf);
}

// --- tiny JSON writers -------------------------------------------------------
inline std::string jsonEscape(const std::string& s)
{
    std::string o;
    for (char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
                o += buf;
            } else {
                o += c;
            }
        }
    }
    return o;
}
inline std::string jstr(const std::string& s) { return "\"" + jsonEscape(s) + "\""; }

// minimal readers on top of tools.hpp helpers
inline std::string jsonGetString(const std::string& json, const char* key)
{
    std::string pat = std::string("\"") + key + "\"";
    size_t p = json.find(pat);
    if (p == std::string::npos)
        return "";
    size_t c = json.find(':', p);
    if (c == std::string::npos)
        return "";
    size_t q = json.find('"', c);
    if (q == std::string::npos)
        return "";
    size_t e = q + 1;
    while (e < json.size()) {
        if (json[e] == '\\' && e + 1 < json.size()) {
            e += 2;
            continue;
        }
        if (json[e] == '"')
            break;
        ++e;
    }
    return json.substr(q + 1, e - q - 1);
}

// raw TOP-LEVEL id token (number or string) or "" when absent (notification).
// A plain find("\"id\"") matches a nested id inside params.arguments when a
// client serializes `params` before `id` (OpenCode does), echoes the wrong
// JSON-RPC id, and the client closes the connection on "unknown message ID".
inline std::string jsonGetId(const std::string& line)
{
    int depth = 0;
    bool inStr = false, esc = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (inStr) {
            if (esc) esc = false;
            else if (ch == '\\') esc = true;
            else if (ch == '"') inStr = false;
            continue;
        }
        if (ch == '"') {
            const bool topId = depth == 1 && line.compare(i, 4, "\"id\"") == 0;
            inStr = true;
            if (!topId) continue;
            size_t c = i + 4;
            while (c < line.size() && isspace((unsigned char)line[c])) ++c;
            if (c >= line.size() || line[c] != ':') continue;
            ++c;
            while (c < line.size() && isspace((unsigned char)line[c])) ++c;
            size_t s = c, e = s;
            if (s < line.size() && line[s] == '"') {
                ++e;
                while (e < line.size() && line[e] != '"') {
                    if (line[e] == '\\' && e + 1 < line.size()) ++e;
                    ++e;
                }
                if (e < line.size()) ++e;
            } else {
                while (e < line.size() && (isdigit((unsigned char)line[e]) ||
                       line[e] == '-' || line[e] == '+' || line[e] == '.' ||
                       tolower(line[e]) == 'e')) ++e;
            }
            return line.substr(s, e - s);
        }
        if (ch == '{' || ch == '[') ++depth;
        else if (ch == '}' || ch == ']') --depth;
    }
    return "";
}

inline bool jsonHasArray(const std::string& json, const char* key)
{
    std::string pat = std::string("\"") + key + "\"";
    size_t p = json.find(pat);
    if (p == std::string::npos)
        return false;
    size_t a = json.find('[', p);
    return a != std::string::npos;
}

// A fully-specified voxel cell. Colour/response fields default to -1 meaning
// "derive from material palette". Source coordinates may be either relative
// (dx,dy,dz, for add_voxels) or absolute (x,y,z, for write_object); `rel`
// records which form was supplied.
struct RawVox {
    int x = 0, y = 0, z = 0;
    bool rel = false;
    int r = -1, g = -1, b = -1;
    int mat = 6;
    int refl = -1, rough = -1;
    int tex = 0; // per-cell texture override (atlas layer; 0 = material slot)
};

// Parse cells:[{...}] / voxels:[{...}]. Each entry supplies dx/dy/dz OR x/y/z
// plus optional mat,r,g,b,refl,rough. Returns false when absent/empty.
inline bool parseRawVoxels(const std::string& json, const char* key,
                           std::vector<RawVox>& out, size_t maxCells)
{
    out.clear();
    std::string pat = std::string("\"") + key + "\"";
    size_t p = json.find(pat);
    if (p == std::string::npos)
        return false;
    size_t a = json.find('[', p);
    if (a == std::string::npos)
        return false;
    size_t pos = a;
    while (out.size() < maxCells) {
        size_t obj = json.find('{', pos);
        if (obj == std::string::npos)
            break;
        size_t end = json.find('}', obj);
        if (end == std::string::npos)
            break;
        std::string cell = json.substr(obj, end - obj + 1);
        auto grab = [&](const char* k) -> int {
            std::string pat = std::string("\"") + k + "\"";
            size_t q = cell.find(pat);
            if (q == std::string::npos)
                return 0;
            q = cell.find(':', q);
            if (q == std::string::npos)
                return 0;
            return std::atoi(cell.c_str() + q + 1);
        };
        RawVox c;
        bool hasDx = cell.find("\"dx\"") != std::string::npos;
        bool hasX = cell.find("\"x\"") != std::string::npos;
        if (hasDx) {
            c.rel = true;
            c.x = grab("dx"); c.y = grab("dy"); c.z = grab("dz");
        } else if (hasX) {
            c.rel = false;
            c.x = grab("x"); c.y = grab("y"); c.z = grab("z");
        } else {
            pos = end + 1;
            continue; // malformed cell lacking any coordinates
        }
        auto present = [&](const char* k) {
            return cell.find(std::string("\"") + k + "\"") != std::string::npos;
        };
        c.mat = present("mat") ? grab("mat") : 6;
        c.r = present("r") ? grab("r") : -1;
        c.g = present("g") ? grab("g") : -1;
        c.b = present("b") ? grab("b") : -1;
        c.tex = present("tex") ? grab("tex") : 0;
        c.refl = present("refl") ? grab("refl") : -1;
        c.rough = present("rough") ? grab("rough") : -1;
        out.push_back(c);
        pos = end + 1;
    }
    return !out.empty();
}

// Override colour/response on a generated record set (palette-derived by
// default) when the caller supplied explicit values.
inline void applyAppearance(std::vector<voxel::VoxelRecord>& recs, int r, int g,
                            int b, int refl, int rough)
{
    auto cl = [](int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); };
    for (auto& v : recs) {
        if (r >= 0)
            v.r = uint8_t(cl(r));
        if (g >= 0)
            v.g = uint8_t(cl(g));
        if (b >= 0)
            v.b = uint8_t(cl(b));
        if (refl >= 0)
            v.reflectivity = uint8_t(cl(refl));
        if (rough >= 0)
            v.roughness = uint8_t(cl(rough));
    }
}

// A primitive within a composed object. `at` is a relative offset (in voxels)
// from the object's base anchor; type selects the rasterizer.
struct ShapeSpec {
    std::string type;
    int at[3] = { 0, 0, 0 };
    int size[3] = { 4, 4, 4 };       // box, in voxels
    float radii[3] = { 0.5f, 0.5f, 0.5f }; // ellipsoid, in meters
    float radius = 0.35f, height = 0.9f;   // cylinder, in meters
    int mat = 6;
    int rgb[3] = { -1, -1, -1 };
    int refl = -1, rough = -1;
};

// Parse shapes:[{type,at,size|radii|radius+height,mat?,rgb?,refl?,rough?},...]
inline bool parseShapes(const std::string& json, std::vector<ShapeSpec>& out,
                        size_t maxShapes)
{
    out.clear();
    size_t p = json.find("\"shapes\"");
    if (p == std::string::npos)
        return false;
    size_t a = json.find('[', p);
    if (a == std::string::npos)
        return false;
    size_t pos = a;
    while (out.size() < maxShapes) {
        size_t obj = json.find('{', pos);
        if (obj == std::string::npos)
            break;
        size_t end = json.find('}', obj);
        if (end == std::string::npos)
            break;
        std::string s = json.substr(obj, end - obj + 1);
        ShapeSpec sh;
        sh.type = jsonGetString(s, "type");
        std::vector<int> iv;
        if (ai::jsonGetIntArray(s, "at", iv, 3)) {
            sh.at[0] = iv[0];
            sh.at[1] = iv[1];
            sh.at[2] = iv[2];
        }
        if (ai::jsonGetIntArray(s, "size", iv, 3)) {
            sh.size[0] = iv[0];
            sh.size[1] = iv[1];
            sh.size[2] = iv[2];
        }
        if (ai::jsonGetIntArray(s, "rgb", iv, 3)) {
            sh.rgb[0] = iv[0];
            sh.rgb[1] = iv[1];
            sh.rgb[2] = iv[2];
        }
        std::vector<float> fv;
        if (ai::jsonGetFloatArray(s, "radii", fv, 3)) {
            sh.radii[0] = fv[0];
            sh.radii[1] = fv[1];
            sh.radii[2] = fv[2];
        }
        ai::jsonGetFloat(s, "radius", sh.radius);
        ai::jsonGetFloat(s, "height", sh.height);
        ai::jsonGetInt(s, "mat", sh.mat);
        ai::jsonGetInt(s, "refl", sh.refl);
        ai::jsonGetInt(s, "rough", sh.rough);
        out.push_back(sh);
        pos = end + 1;
    }
    return !out.empty();
}

// --- tool implementations ----------------------------------------------------

// end offset (exclusive) of the JSON object opening at `open`, honoring
// string literals so braces inside values cannot derail the depth count
inline size_t jsonObjectEnd(const std::string& s, size_t open)
{
    int depth = 0;
    bool inStr = false;
    for (size_t e = open; e < s.size(); ++e) {
        char c = s[e];
        if (inStr) {
            if (c == '\\')
                ++e;
            else if (c == '"')
                inStr = false;
            continue;
        }
        if (c == '"')
            inStr = true;
        else if (c == '{')
            ++depth;
        else if (c == '}' && --depth == 0)
            return e + 1;
    }
    return std::string::npos;
}


} // namespace mcp_detail
