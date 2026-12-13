#define GLM_ENABLE_EXPERIMENTAL
#include "voxel/worldfile.hpp"
#include "voxel/common.hpp"
#include <glm/gtx/quaternion.hpp>
#include <spdlog/spdlog.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <algorithm>
#include <atomic>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

namespace vf::voxel::worldfile {

namespace {

constexpr uint32_t kHeaderBytes = 64;

uint32_t crc32(const uint8_t* d, size_t n)
{
    static uint32_t table[256];
    static bool init = [] {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        return true;
    }();
    (void)init;
    uint32_t c = ~0u;
    for (size_t i = 0; i < n; ++i)
        c = table[(c ^ d[i]) & 255] ^ (c >> 8);
    return c ^ ~0u;
}

void putU32(std::vector<uint8_t>& b, uint32_t v)
{
    b.push_back(uint8_t(v));
    b.push_back(uint8_t(v >> 8));
    b.push_back(uint8_t(v >> 16));
    b.push_back(uint8_t(v >> 24));
}
void putU64(std::vector<uint8_t>& b, uint64_t v)
{
    putU32(b, uint32_t(v));
    putU32(b, uint32_t(v >> 32));
}

struct Reader {
    const uint8_t* p;
    size_t n, off = 0;
    bool get(void* dst, size_t bytes)
    {
        if (off + bytes > n)
            return false;
        std::memcpy(dst, p + off, bytes);
        off += bytes;
        return true;
    }
    template <typename T>
    bool pod(T& v)
    {
        return get(&v, sizeof(T));
    }
};

} // namespace

namespace {

void putRecords(std::vector<uint8_t>& payload, const std::vector<VoxelRecord>& voxels)
{
    putU64(payload, voxels.size());
    payload.reserve(payload.size() + voxels.size() * 16);
    for (const VoxelRecord& v : voxels) {
        payload.push_back(uint8_t(v.x));
        payload.push_back(uint8_t(v.x >> 8));
        payload.push_back(uint8_t(v.y));
        payload.push_back(uint8_t(v.y >> 8));
        payload.push_back(uint8_t(v.z));
        payload.push_back(uint8_t(v.z >> 8));
        payload.push_back(v.r);
        payload.push_back(v.g);
        payload.push_back(v.b);
        payload.push_back(v.a);
        payload.push_back(v.reflectivity);
        payload.push_back(v.roughness);
        payload.push_back(v.materialId);
        payload.push_back(v.reserved);
        payload.push_back(0);
        payload.push_back(0);
    }
}

void putLegacySvo(std::vector<uint8_t>& payload, const WorldFileData& d)
{
    auto words = [&](const auto& v) {
        payload.insert(payload.end(), reinterpret_cast<const uint8_t*>(v.data()),
                       reinterpret_cast<const uint8_t*>(v.data() + v.size()));
    };
    putU64(payload, d.chunkGrid.size());
    words(d.chunkGrid);
    putU64(payload, d.childBase.size());
    words(d.childBase);
    putU64(payload, d.payload.size());
    words(d.payload);
    putU64(payload, d.handles.size());
    words(d.handles);
    putU64(payload, d.bricks.size());
    words(d.bricks);
}

bool readRecords(const uint8_t* p, size_t n, std::vector<VoxelRecord>& out)
{
    Reader r { p, n };
    uint64_t count = 0;
    if (!r.pod(count) || count > n / sizeof(VoxelRecord))
        return false;
    out.resize(size_t(count));
    for (VoxelRecord& v : out) {
        uint16_t xyz[3];
        if (!r.get(xyz, 6))
            return false;
        v.x = xyz[0];
        v.y = xyz[1];
        v.z = xyz[2];
        if (!r.get(&v.r, 6))
            return false; // r g b a refl rough
        uint8_t tail[4];
        if (!r.get(tail, 4))
            return false; // mat reserved pad pad
        v.materialId = tail[0];
        v.reserved = tail[1]; // per-cell texture override (phase 2)
    }
    return true;
}

bool readLegacySvo(Reader& r, WorldFileData& out)
{
    auto vec = [&](std::vector<uint32_t>& v) {
        uint64_t count = 0;
        if (!r.pod(count) || count > uint64_t(r.n - r.off) / 4)
            return false;
        v.resize(size_t(count));
        return r.get(v.data(), size_t(count) * 4);
    };
    uint64_t gridCount = 0;
    if (!r.pod(gridCount) || gridCount > uint64_t(r.n - r.off) / 4)
        return false;
    out.chunkGrid.resize(size_t(gridCount));
    if (!r.get(out.chunkGrid.data(), size_t(gridCount) * 4))
        return false;
    return vec(out.childBase) && vec(out.payload) && vec(out.handles) &&
           vec(out.bricks);
}

} // namespace

std::string tempPathFor(const std::string& path)
{
    static std::atomic<uint64_t> counter{ 0 };
    return path + "." + std::to_string(uint64_t(::getpid())) + "." +
           std::to_string(counter.fetch_add(1)) + ".tmp";
}

bool write(const std::string& path, const WorldFileData& d)
{
    std::vector<uint8_t> payload;
    const bool v2 = !d.sections.empty();
    if (!v2) {
        putLegacySvo(payload, d);
        putRecords(payload, d.voxels);
    } else {
        // tagged sections: legacy SVO + records + caller extras (e.g. the
        // ChunkStore live-edit overlay)
        putU32(payload, uint32_t(d.sections.size()) + 2);
        std::vector<uint8_t> sec;
        putLegacySvo(sec, d);
        putU32(payload, worldfile::kSectionLegacySvo);
        putU64(payload, sec.size());
        payload.insert(payload.end(), sec.begin(), sec.end());
        sec.clear();
        putRecords(sec, d.voxels);
        putU32(payload, worldfile::kSectionRecords);
        putU64(payload, sec.size());
        payload.insert(payload.end(), sec.begin(), sec.end());
        for (const Section& s : d.sections) {
            putU32(payload, s.type);
            putU64(payload, s.data.size());
            payload.insert(payload.end(), s.data.begin(), s.data.end());
        }
    }

    const std::string tmp = tempPathFor(path);
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
        spdlog::error("worldfile: cannot write '{}'", path);
        return false;
    }
    uint8_t hdr[kHeaderBytes];
    std::memset(hdr, 0, sizeof(hdr));
    std::memcpy(hdr, kMagic, 4);
    auto u32at = [&](size_t o, uint32_t v) {
        hdr[o] = uint8_t(v);
        hdr[o + 1] = uint8_t(v >> 8);
        hdr[o + 2] = uint8_t(v >> 16);
        hdr[o + 3] = uint8_t(v >> 24);
    };
    u32at(4, v2 ? worldfile::kVersion2 : worldfile::kVersion);
    float fs[3] = { d.meta.worldSize, d.meta.voxelSize, d.meta.waterLevel };
    for (int i = 0; i < 3; ++i) {
        uint32_t u;
        std::memcpy(&u, &fs[i], 4);
        u32at(8 + 4 * i, u);
    }
    u32at(20, d.meta.gridN);
    u32at(24, d.meta.brickN);
    u32at(28, crc32(payload.data(), payload.size()));

    bool ok = std::fwrite(hdr, 1, kHeaderBytes, f) == kHeaderBytes &&
              std::fwrite(payload.data(), 1, payload.size(), f) == payload.size();
    ok &= std::fclose(f) == 0;
    if (ok && std::rename(tmp.c_str(), path.c_str()) != 0)
        ok = false;
    if (!ok) {
        spdlog::error("worldfile: short write '{}'", path);
        std::remove(tmp.c_str());
    }
    return ok;
}

bool read(const std::string& path, WorldFileData& out)
{
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    std::fseek(f, 0, SEEK_END);
    long fileBytes = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (fileBytes < long(kHeaderBytes)) {
        std::fclose(f);
        return false;
    }
    const size_t total = size_t(fileBytes);
    std::vector<uint8_t> buf(total);
    bool rd = std::fread(buf.data(), 1, buf.size(), f) == buf.size();
    std::fclose(f);
    if (!rd)
        return false;

    Reader r { buf.data(), buf.size() };
    char magic[4];
    uint32_t version = 0;
    if (!r.get(magic, 4) || std::memcmp(magic, kMagic, 4) != 0 || !r.pod(version) ||
        (version != kVersion && version != kVersion2)) {
        spdlog::error("worldfile: '{}' is not a VXW v1/v2 file", path);
        return false;
    }
    Reader h { buf.data(), kHeaderBytes, 8 };
    uint32_t fs[3];
    h.pod(fs[0]);
    h.pod(fs[1]);
    h.pod(fs[2]);
    std::memcpy(&out.meta.worldSize, &fs[0], 4);
    std::memcpy(&out.meta.voxelSize, &fs[1], 4);
    std::memcpy(&out.meta.waterLevel, &fs[2], 4);
    h.pod(out.meta.gridN);
    h.pod(out.meta.brickN);

    r.off = kHeaderBytes;
    uint32_t storedCrc = 0;
    std::memcpy(&storedCrc, buf.data() + 28, 4);
    if (crc32(buf.data() + kHeaderBytes, buf.size() - kHeaderBytes) != storedCrc) {
        spdlog::error("worldfile: '{}' failed CRC check", path);
        return false;
    }

    if (version == kVersion) {
        if (!readLegacySvo(r, out))
            return false;
        uint64_t voxCount = 0;
        if (!r.pod(voxCount) || voxCount > uint64_t(r.n - r.off) / sizeof(VoxelRecord))
            return false;
        out.voxels.resize(size_t(voxCount));
        for (VoxelRecord& v : out.voxels) {
            uint16_t xyz[3];
            if (!r.get(xyz, 6))
                return false;
            v.x = xyz[0];
            v.y = xyz[1];
            v.z = xyz[2];
            if (!r.get(&v.r, 6))
                return false; // r g b a refl rough
            uint8_t tail[4];
            if (!r.get(tail, 4))
                return false; // mat reserved pad pad
            v.materialId = tail[0];
            v.reserved = tail[1]; // per-cell texture override (phase 2)
        }
        return true;
    }

    // ---- v2: tagged-section payload --------------------------------------
    uint32_t sectionCount = 0;
    if (!r.pod(sectionCount) || sectionCount > 256)
        return false;
    for (uint32_t s = 0; s < sectionCount; ++s) {
        uint32_t type = 0;
        uint64_t len = 0;
        if (!r.pod(type) || !r.pod(len) || len > uint64_t(r.n - r.off))
            return false;
        const uint8_t* base = r.p + r.off;
        if (type == kSectionRecords) {
            if (!readRecords(base, size_t(len), out.voxels))
                return false;
        } else if (type == kSectionLegacySvo) {
            Reader sr { base, size_t(len) };
            if (!readLegacySvo(sr, out))
                return false;
        } else {
            // opaque (e.g. the ChunkStore overlay): keep verbatim so a
            // read-modify-write round trip preserves it
            out.sections.push_back(
                { type, std::vector<uint8_t>(base, base + size_t(len)) });
        }
        r.off += size_t(len);
    }
    return true;
}

// --- manifest (assets/world.json) -------------------------------------------
// Minimal JSON reader: just enough for the fixed-shape world manifest.
// Supported values: objects, arrays, strings, numbers, true/false. Comments
// (// to end of line) are tolerated so humans can annotate the file.
namespace {

struct Json {
    const std::string& s;
    size_t i = 0;

    void skipWs()
    {
        while (i < s.size()) {
            if (std::isspace(unsigned(s[i]))) {
                ++i;
            } else if (s[i] == '/' && i + 1 < s.size() && s[i + 1] == '/') {
                while (i < s.size() && s[i] != '\n') ++i;
            } else {
                break;
            }
        }
    }
    bool eat(char c)
    {
        skipWs();
        if (i < s.size() && s[i] == c) {
            ++i;
            return true;
        }
        return false;
    }
    bool peek(char c)
    {
        skipWs();
        return i < s.size() && s[i] == c;
    }
    bool str(std::string& out)
    {
        skipWs();
        if (i >= s.size() || s[i] != '"')
            return false;
        ++i;
        out.clear();
        while (i < s.size() && s[i] != '"') {
            if (s[i] == '\\' && i + 1 < s.size())
                ++i; // naive escape: take next char literally
            out.push_back(s[i++]);
        }
        return i < s.size() && s[i++] == '"';
    }
    bool num(float& v)
    {
        skipWs();
        char* end = nullptr;
        const char* begin = s.c_str() + i;
        v = std::strtof(begin, &end);
        if (end == begin)
            return false;
        i += size_t(end - begin);
        return true;
    }
    bool boolean(bool& v)
    {
        skipWs();
        if (s.compare(i, 4, "true") == 0) {
            i += 4;
            v = true;
            return true;
        }
        if (s.compare(i, 5, "false") == 0) {
            i += 5;
            v = false;
            return true;
        }
        return false;
    }
    // consume any value (string / number / bool / array / object) without
    // interpreting it - keeps unknown keys from derailing the parse
    bool skipValue()
    {
        skipWs();
        if (i >= s.size())
            return false;
        char c = s[i];
        std::string sinkStr;
        float sinkNum = 0.f;
        bool sinkBool = false;
        if (c == '"')
            return str(sinkStr);
        if (c == 't' || c == 'f')
            return boolean(sinkBool);
        if (c == '[' || c == '{') {
            char open = c, close = c == '[' ? ']' : '}';
            int depth = 0;
            while (i < s.size()) {
                char d = s[i++];
                if (d == open)
                    ++depth;
                else if (d == close && --depth == 0)
                    return true;
            }
            return false;
        }
        return num(sinkNum);
    }
};

} // namespace

bool loadManifest(const std::string& path, std::vector<WorldLayer>& out)
{
    out.clear();
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        text.append(buf, n);
    std::fclose(f);

    Json j{ text };
    if (!j.eat('{'))
        return false;
    // top-level: { "layers": [ ... ] } - other keys ignored
    bool foundLayers = false;
    while (!j.peek('}') && j.i < text.size()) {
        std::string key;
        if (!j.str(key))
            return false;
        if (!j.eat(':'))
            return false;
        if (key == "layers" && j.eat('[')) {
            foundLayers = true;
            while (!j.peek(']') && j.i < text.size()) {
                WorldLayer layer;
                if (!j.eat('{'))
                    return false;
                while (!j.peek('}') && j.i < text.size()) {
                    std::string k;
                    if (!j.str(k) || !j.eat(':'))
                        return false;
                    if (k == "file")
                        j.str(layer.file);
                    else if (k == "role")
                        j.str(layer.role);
                    else if (k == "name")
                        j.str(layer.name);
                    else if (k == "rot")
                        j.num(layer.rotDeg);
                    else if (k == "rotX")
                        j.num(layer.rotX);
                    else if (k == "rotZ")
                        j.num(layer.rotZ);
                    else if (k == "enabled")
                        j.boolean(layer.enabled);
                    else if (k == "scale")
                        j.num(layer.scale);
                    else if (k == "behaviour")
                        j.str(layer.behaviour);
                    else if (k == "command")
                        j.str(layer.command);
                    else if (k == "pose" && j.eat('[')) {
                        float v = 0.f;
                        while (j.num(v)) {
                            layer.pose.push_back(v);
                            if (!j.eat(','))
                                break;
                        }
                        j.eat(']');
                    }
                    else if (k == "clips" && j.eat('[')) {
                        std::string v;
                        while (j.str(v)) {
                            layer.clips.push_back(v);
                            if (!j.eat(','))
                                break;
                        }
                        j.eat(']');
                    }
                    else if (k == "meshSource")
                        j.str(layer.meshSource);
                    else if (k == "meshUp")
                        j.str(layer.meshUp);
                    else if (k == "fur")
                        j.str(layer.fur);
                    else if (k == "dry")
                        j.str(layer.dryFile);
                    else if (k == "weathered") {
                        if (!j.num(layer.weathered))
                            return false;
                        layer.weathered = glm::clamp(layer.weathered, 0.f, 1.f);
                    }
                    else if (k == "pos") {
                        if (!j.eat('['))
                            return false;
                        for (int c = 0; c < 3; ++c) {
                            if (!j.num(layer.pos[c]))
                                return false;
                            if (c < 2)
                                j.eat(','); // separators between components
                        }
                        if (!j.eat(']'))
                            return false;
                    } else {
                        j.skipValue(); // unsupported key - skip robustly
                    }
                    if (!j.eat(','))
                        break;
                }
                j.eat('}');
                if (!(layer.scale > 0.f))
                    layer.scale = 1.f; // corrupt/absent -> identity
                if (!layer.file.empty())
                    out.push_back(std::move(layer));
                if (!j.eat(','))
                    break;
            }
            j.eat(']');
        } else {
            j.skipValue(); // unsupported top-level key
        }
        if (!j.eat(','))
            break;
    }
    j.eat('}');
    return foundLayers && !out.empty();
}

// Optional "textures" table from the same manifest (see loadTextureManifest).
// Shares the Json helper above; unknown keys are skipped so the table can grow.
bool loadTextureManifest(const std::string& path, std::vector<TextureBinding>& out)
{
    out.clear();
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        text.append(buf, n);
    std::fclose(f);

    Json j{ text };
    if (!j.eat('{'))
        return false;
    while (!j.peek('}') && j.i < text.size()) {
        std::string key;
        if (!j.str(key) || !j.eat(':'))
            return false;
        if (key == "textures" && j.eat('[')) {
            while (!j.peek(']') && j.i < text.size()) {
                TextureBinding b;
                if (!j.eat('{'))
                    return false;
                while (!j.peek('}') && j.i < text.size()) {
                    std::string k;
                    if (!j.str(k) || !j.eat(':'))
                        return false;
                    if (k == "file")
                        j.str(b.file);
                    else if (k == "mat") {
                        float v = -1.f;
                        j.num(v);
                        b.mat = int(v);
                    } else if (k == "scale") {
                        j.num(b.scale);
                    } else if (k == "emissive") {
                        j.boolean(b.emissive);
                    } else if (k == "emissiveScale") {
                        j.num(b.emissiveScale);
                    } else if (k == "card") {
                        j.str(b.card);
                    } else {
                        j.skipValue();
                    }
                    if (!j.eat(','))
                        break;
                }
                j.eat('}');
                if (!b.file.empty() && b.mat >= 0 && b.mat < int(kPaletteN))
                    out.push_back(std::move(b));
                if (!j.eat(','))
                    break;
            }
            j.eat(']');
        } else {
            j.skipValue();
        }
        if (!j.eat(','))
            break;
    }
    return true;
}

bool loadCardLibraryFull(const std::string& cardsJsonPath,
                        std::vector<CardLibEntry>& out)
{
    out.clear();
    std::string text;
    {
        std::FILE* f = std::fopen(cardsJsonPath.c_str(), "rb");
        if (!f) return false;
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
            text.append(buf, n);
        std::fclose(f);
    }
    Json j{ text };
    if (!j.eat('{')) return false;
    while (!j.peek('}') && j.i < text.size()) {
        std::string key;
        if (!j.str(key) || !j.eat(':')) return false;
        if ((key == "cards" || key == "files") && j.eat('{')) {
            while (!j.peek('}') && j.i < text.size()) {
                std::string name;
                if (!j.str(name) || !j.eat(':')) break;
                if (key == "cards") {
                    float v = -1.f; j.num(v);
                    CardLibEntry* d = nullptr;
                    for (auto& c : out) if (c.name == name) { d = &c; break; }
                    if (!d) { out.push_back(CardLibEntry{}); d = &out.back(); d->name = name; }
                    d->layer = int(v);
                } else {
                    std::string file; j.str(file);
                    CardLibEntry* d = nullptr;
                    for (auto& c : out) if (c.name == name) { d = &c; break; }
                    if (!d) { out.push_back(CardLibEntry{}); d = &out.back(); d->name = name; }
                    d->file = file;
                }
                if (!j.eat(',')) break;
            }
            j.eat('}');
        } else {
            j.skipValue();
        }
        if (!j.eat(',')) break;
    }
    std::vector<CardLibEntry> good;
    for (const auto& c : out)
        if (c.layer >= 0 && !c.file.empty())
            good.push_back(c);
    out = std::move(good);
    return !out.empty();
}

// Photoreal foliage-card bindings: world.json "foliageCards" (mat -> name)
// joined with the shared cards.json (name -> layer + file). No material or card
// is hardcoded here - both sides are authored data files.
bool loadFoliageCardManifest(const std::string& manifestPath,
                             const std::string& cardsJsonPath,
                             std::vector<ResolvedFoliageCard>& out)
{
    out.clear();
    auto readFile = [](const std::string& p, std::string& txt) {
        std::FILE* f = std::fopen(p.c_str(), "rb");
        if (!f) return false;
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) txt.append(buf, n);
        std::fclose(f);
        return true;
    };
    std::string sceneText, cardsText;
    if (!readFile(manifestPath, sceneText) || !readFile(cardsJsonPath, cardsText))
        return false;

    // card name -> (atlas layer, PNG file) from the shared card library
    struct CardDef { std::string name, file; int layer = -1; };
    std::vector<CardDef> lib;
    {
        Json j{ cardsText };
        if (!j.eat('{')) return false;
        while (!j.peek('}') && j.i < cardsText.size()) {
            std::string key;
            if (!j.str(key) || !j.eat(':')) return false;
            if ((key == "cards" || key == "files") && j.eat('{')) {
                while (!j.peek('}') && j.i < cardsText.size()) {
                    std::string name;
                    if (!j.str(name) || !j.eat(':')) return false;
                    if (key == "cards") {
                        float v = -1.f; j.num(v);
                        CardDef* d = nullptr;
                        for (auto& c : lib) if (c.name == name) { d = &c; break; }
                        if (!d) { lib.push_back(CardDef{}); d = &lib.back(); d->name = name; }
                        d->layer = int(v);
                    } else {
                        std::string file; j.str(file);
                        CardDef* d = nullptr;
                        for (auto& c : lib) if (c.name == name) { d = &c; break; }
                        if (!d) { lib.push_back(CardDef{}); d = &lib.back(); d->name = name; }
                        d->file = file;
                    }
                    if (!j.eat(',')) break;
                }
                j.eat('}');
            } else {
                j.skipValue();
            }
            if (!j.eat(',')) break;
        }
    }

    // ground material -> card name from the scenery manifest
    {
        Json j{ sceneText };
        if (!j.eat('{')) return false;
        while (!j.peek('}') && j.i < sceneText.size()) {
            std::string key;
            if (!j.str(key) || !j.eat(':')) return false;
            if (key == "foliageCards" && j.eat('[')) {
                while (!j.peek(']') && j.i < sceneText.size()) {
                    FoliageCardBinding b;
                    if (!j.eat('{')) return false;
                    while (!j.peek('}') && j.i < sceneText.size()) {
                        std::string k;
                        if (!j.str(k) || !j.eat(':')) return false;
                        if (k == "mat") {
                            float v = -1.f; j.num(v); b.mat = int(v);
                        } else if (k == "card") {
                            j.str(b.card);
                        } else {
                            j.skipValue();
                        }
                        if (!j.eat(',')) break;
                    }
                    j.eat('}');
                    for (const auto& c : lib) {
                        if (c.name == b.card && b.mat >= 0 && b.mat < int(kPaletteN) &&
                            c.layer >= 0 && !c.file.empty()) {
                            ResolvedFoliageCard r;
                            r.mat = b.mat;
                            r.layer = c.layer;
                            r.file = c.file;
                            out.push_back(std::move(r));
                            break;
                        }
                    }
                    if (!j.eat(',')) break;
                }
                j.eat(']');
            } else {
                j.skipValue();
            }
            if (!j.eat(',')) break;
        }
    }
    return !out.empty();
}

bool loadFoliageCardBindings(const std::string& manifestPath,
                            std::vector<FoliageCardBinding>& out)
{
    out.clear();
    std::string text;
    {
        std::FILE* f = std::fopen(manifestPath.c_str(), "rb");
        if (!f) return false;
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
            text.append(buf, n);
        std::fclose(f);
    }
    Json j{ text };
    if (!j.eat('{')) return false;
    while (!j.peek('}') && j.i < text.size()) {
        std::string key;
        if (!j.str(key) || !j.eat(':')) return false;
        if (key == "foliageCards" && j.eat('[')) {
            while (!j.peek(']') && j.i < text.size()) {
                FoliageCardBinding b;
                if (!j.eat('{')) break;
                while (!j.peek('}') && j.i < text.size()) {
                    std::string k;
                    if (!j.str(k) || !j.eat(':')) break;
                    if (k == "mat") {
                        float v = -1.f; j.num(v); b.mat = int(v);
                    } else if (k == "card") {
                        j.str(b.card);
                    } else {
                        j.skipValue();
                    }
                    if (!j.eat(',')) break;
                }
                j.eat('}');
                if (b.mat >= 0) out.push_back(b);
                if (!j.eat(',')) break;
            }
            j.eat(']');
        } else {
            j.skipValue();
        }
        if (!j.eat(',')) break;
    }
    return true;
}

bool loadCardLibrary(const std::string& cardsJsonPath,
                     std::vector<std::pair<std::string, std::string>>& out)
{
    out.clear();
    std::string text;
    {
        std::FILE* f = std::fopen(cardsJsonPath.c_str(), "rb");
        if (!f) return false;
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
            text.append(buf, n);
        std::fclose(f);
    }
    // parse "files": { "name": "file.png", ... }
    // reuse Json scanner
    Json j{ text };
    if (!j.eat('{')) return false;
    while (!j.peek('}') && j.i < text.size()) {
        std::string key;
        if (!j.str(key) || !j.eat(':')) return false;
        if (key == "files" && j.eat('{')) {
            while (!j.peek('}') && j.i < text.size()) {
                std::string name, file;
                if (!j.str(name) || !j.eat(':') || !j.str(file)) break;
                out.push_back({ name, file });
                if (!j.eat(',')) break;
            }
            j.eat('}');
        } else {
            j.skipValue();
        }
        if (!j.eat(',')) break;
    }
    return !out.empty();
}

bool loadLightManifest(const std::string& path, std::vector<LightSource>& out)
{
    out.clear();
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        text.append(buf, n);
    std::fclose(f);

    Json j{ text };
    if (!j.eat('{'))
        return false;
    while (!j.peek('}') && j.i < text.size()) {
        std::string key;
        if (!j.str(key) || !j.eat(':'))
            return false;
        if (key == "lights" && j.eat('[')) {
            while (!j.peek(']') && j.i < text.size()) {
                LightSource l;
                if (!j.eat('{'))
                    return false;
                while (!j.peek('}') && j.i < text.size()) {
                    std::string k;
                    if (!j.str(k) || !j.eat(':'))
                        return false;
                    if (k == "pos") {
                        if (!j.eat('['))
                            return false;
                        for (int c = 0; c < 3; ++c) {
                            if (!j.num(l.pos[c]))
                                return false;
                            if (c < 2)
                                j.eat(',');
                        }
                        if (!j.eat(']'))
                            return false;
                    } else if (k == "color") {
                        if (!j.eat('['))
                            return false;
                        for (int c = 0; c < 3; ++c) {
                            if (!j.num(l.color[c]))
                                return false;
                            if (c < 2)
                                j.eat(',');
                        }
                        if (!j.eat(']'))
                            return false;
                    } else if (k == "radius")
                        j.num(l.radius);
                    else if (k == "intensity")
                        j.num(l.intensity);
                    else if (k == "follow") {
                        // Optional layer file this light rides; a non-string
                        // is skipped like any foreign value (same tolerance
                        // class as the documented top-level `null` quirk).
                        if (!j.str(l.follow))
                            j.skipValue();
                    } else
                        j.skipValue();
                    if (!j.eat(','))
                        break;
                }
                j.eat('}');
                if (l.radius > 0.0f && l.intensity > 0.0f)
                    out.push_back(std::move(l));
                if (!j.eat(','))
                    break;
            }
            j.eat(']');
        } else {
            j.skipValue();
        }
        if (!j.eat(','))
            break;
    }
    return true;
}

LampTuning loadLampTuning(const std::string& path)
{
    LampTuning out;
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return out;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        text.append(buf, n);
    std::fclose(f);

    Json j{ text };
    if (!j.eat('{'))
        return out;
    while (!j.peek('}') && j.i < text.size()) {
        std::string key;
        if (!j.str(key) || !j.eat(':'))
            break;
        if (key == "lamps" && j.eat('{')) {
            while (!j.peek('}') && j.i < text.size()) {
                std::string k;
                float v = 0.0f;
                if (!j.str(k) || !j.eat(':'))
                    return out;
                if (k == "reach" && j.num(v) && v > 0.0f)
                    out.reach = std::min(v, 8.0f);
                else if (k == "body" && j.num(v) && v >= 0.0f)
                    out.body = std::min(v, 2.0f);
                else if (k == "day" && j.num(v))
                    out.day = std::clamp(v, 0.0f, 1.0f);
                else if (k == "open" && j.eat('[')) {
                    float m = 0.0f;
                    while (!j.peek(']') && j.num(m)) {
                        out.open.push_back(int(m));
                        if (!j.eat(','))
                            break;
                    }
                    j.eat(']');
                }
                else
                    j.skipValue();
                if (!j.eat(','))
                    break;
            }
            break;
        }
        j.skipValue();
        if (!j.eat(','))
            break;
    }
    return out;
}

std::vector<uint8_t> loadFurMaterials(const std::string& path)
{
    std::vector<uint8_t> out;
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return out;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        text.append(buf, n);
    std::fclose(f);

    Json j{ text };
    if (!j.eat('{'))
        return out;
    while (!j.peek('}') && j.i < text.size()) {
        std::string key;
        if (!j.str(key) || !j.eat(':'))
            break;
        if (key == "furMaterials" && j.eat('[')) {
            float v = 0.0f;
            while (!j.peek(']') && j.num(v)) {
                if (v >= 0.0f && v < float(kPaletteN))
                    out.push_back(uint8_t(v));
                if (!j.eat(','))
                    break;
            }
            break;
        }
        j.skipValue();
        if (!j.eat(','))
            break;
    }
    return out;
}

TreeCardTable loadTreeCardTable(const std::string& path)
{
    TreeCardTable out;
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return out;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        text.append(buf, n);
    std::fclose(f);

    Json j{ text };
    if (!j.eat('{'))
        return out;
    while (!j.peek('}') && j.i < text.size()) {
        std::string key;
        if (!j.str(key) || !j.eat(':'))
            break;
        if (key == "treeCards" && j.eat('{')) {
            while (!j.peek('}') && j.i < text.size()) {
                std::string k;
                if (!j.str(k) || !j.eat(':'))
                    return out;
                if (k == "file") {
                    j.str(out.file);
                } else if (k == "cards" && j.eat('[')) {
                    std::string name;
                    while (j.str(name)) {
                        out.cards.push_back(name);
                        if (!j.eat(','))
                            break;
                    }
                    j.eat(']');
                } else {
                    j.skipValue();
                }
                if (!j.eat(','))
                    break;
            }
            break;
        }
        j.skipValue();
        if (!j.eat(','))
            break;
    }
    return out;
}

WindTuning loadWindTuning(const std::string& path)
{
    WindTuning out;
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return out;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        text.append(buf, n);
    std::fclose(f);

    Json j{ text };
    if (!j.eat('{'))
        return out;
    while (!j.peek('}') && j.i < text.size()) {
        std::string key;
        if (!j.str(key) || !j.eat(':'))
            break;
        if (key == "wind" && j.eat('{')) {
            while (!j.peek('}') && j.i < text.size()) {
                std::string k;
                float v = 0.0f;
                if (!j.str(k) || !j.eat(':'))
                    return out;
                if (k == "strength" && j.num(v))
                    out.strength = std::clamp(v, 0.0f, 2.0f);
                else if (k == "heading" && j.num(v))
                    out.headingDeg = v;
                else
                    j.skipValue();
                if (!j.eat(','))
                    break;
            }
            break;
        }
        j.skipValue();
        if (!j.eat(','))
            break;
    }
    return out;
}

bool loadSunManifest(const std::string& path, float& elev, float& azim)
{
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f)
        return false;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        text.append(buf, n);
    std::fclose(f);

    // A "sun" block is all-or-nothing: both keys are required. A half-written
    // block is an authoring error, not a partial request, and returning true
    // for it would leave the caller's other seed (run.cpp seeds 0/0) in place,
    // parking the sun due north while the "scene sun: .." log still reads as a
    // healthy load. isfinite below only ever catches NaN/inf, never that 0.
    Json j{ text };
    if (!j.eat('{'))
        return false;
    bool gotElev = false, gotAzim = false;
    while (!j.peek('}') && j.i < text.size()) {
        std::string key;
        if (!j.str(key) || !j.eat(':'))
            return false;
        if (key == "sun" && j.eat('{')) {
            while (!j.peek('}') && j.i < text.size()) {
                std::string k;
                if (!j.str(k) || !j.eat(':'))
                    return false;
                if (k == "elev") {
                    if (!j.num(elev))
                        return false;
                    gotElev = true;
                } else if (k == "azim") {
                    if (!j.num(azim))
                        return false;
                    gotAzim = true;
                } else {
                    j.skipValue();
                }
                if (!j.eat(','))
                    break;
            }
            j.eat('}');
            if (gotElev && gotAzim) {
                if (!std::isfinite(elev))
                    elev = 34.0f;
                if (!std::isfinite(azim))
                    azim = 238.0f;
                return true;
            }
            if (gotElev != gotAzim)
                spdlog::warn("world.json: \"sun\" needs both elev and azim - ignoring it");
            return false;
        } else {
            j.skipValue();
        }
        if (!j.eat(','))
            break;
    }
    return false;
}

// One top-level "key": <value> pair of a manifest, value text verbatim.
// Scanning is balanced-brace aware, so nested objects/arrays (and the odd
// comment or trailing comma inside them) survive a rewrite untouched.
struct TopPair {
    std::string key;
    std::string value;
};

// Is `v` a syntactically complete JSON value - a terminated string, a
// balanced {...}/[...], or a bare true/false/null/number?
//
// This exists because the extractor's only depth-0 terminators are ',' and '}'.
// So a MISSING COMMA AFTER A SCALAR makes the value run past its own member:
// `{"a":1 "b":2}` yields raw = `1 "b":2`, which is not a number, so the scan
// reaches the closing brace and reports success while key "b" is silently
// absorbed and lost. Re-emitting then produces a manifest that is either
// missing a key or (worse) not valid JSON at all. Rejecting the value turns
// that silent loss into a loud failure for every "value ran past its member"
// shape, not just this one.
static bool isJsonValue(const std::string& v)
{
    size_t i = 0;
    while (i < v.size() && (v[i] == ' ' || v[i] == '\t' || v[i] == '\n' ||
                            v[i] == '\r'))
        ++i;
    if (i >= v.size())
        return false;
    const char c0 = v[i];
    if (c0 == '"')
        return v.size() >= 2 && v.back() == '"';
    if (c0 != '{' && c0 != '[') {
        std::string t = v.substr(i);
        while (!t.empty() && (t.back() == ' ' || t.back() == '\t' ||
                              t.back() == '\n' || t.back() == '\r'))
            t.pop_back();
        if (t == "true" || t == "false" || t == "null")
            return true;
        size_t k = 0;
        if (k < t.size() && (t[k] == '-' || t[k] == '+'))
            ++k;
        bool digits = false, dot = false, ex = false;
        for (; k < t.size(); ++k) {
            const char c = t[k];
            if (c >= '0' && c <= '9') {
                digits = true;
                continue;
            }
            if (c == '.' && !dot && !ex) {
                dot = true;
                continue;
            }
            if ((c == 'e' || c == 'E') && digits && !ex) {
                ex = true;
                if (k + 1 < t.size() && (t[k + 1] == '-' || t[k + 1] == '+'))
                    ++k;
                continue;
            }
            return false;
        }
        return digits;
    }
    const char close = (c0 == '{') ? '}' : ']';
    if (v.back() != close)
        return false;
    int depth = 0;
    bool inStr = false;
    for (size_t k = i; k < v.size(); ++k) {
        const char c = v[k];
        if (inStr) {
            if (c == '\\') {
                ++k;
                continue;
            }
            if (c == '"')
                inStr = false;
            continue;
        }
        if (c == '"') {
            inStr = true;
            continue;
        }
        if (c == c0)
            ++depth;
        else if (c == close) {
            if (--depth == 0)
                return k + 1 == v.size();
        }
    }
    return false;
}

// Returns false when the text is not a well-formed top-level object: no '{',
// text exhausted before the closing brace, a key with no ':', or a value that
// is not a legal JSON value (which is how a missing comma after a scalar
// silently swallows the next key). On false, `out` holds exactly what today's
// lenient scan collected - every pair is still pushed BEFORE the value check,
// so the two existing callers that ignore this return
// (writeTextureManifest / writeManifest) keep byte-identical behaviour and do
// not start dropping keys.
static bool scanTopLevel(const std::string& text, std::vector<TopPair>& out)
{
    size_t i = 0;
    while (i < text.size() && text[i] != '{')
        ++i;
    if (i == text.size())
        return false;
    ++i; // past the top-level '{'
    for (;;) {
        while (i < text.size() && text[i] != '"' && text[i] != '}')
            ++i;
        if (i >= text.size())
            return false;
        if (text[i] == '}')
            return true;
        std::string key;
        size_t k0 = i + 1;
        for (size_t j = k0; j < text.size(); ++j) {
            if (text[j] == '\\') {
                ++j;
                continue;
            }
            if (text[j] == '"') {
                key = text.substr(k0, j - k0);
                i = j + 1;
                break;
            }
        }
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t'))
            ++i;
        if (i >= text.size() || text[i] != ':')
            return false; // malformed; stop scanning
        ++i;
        size_t v0 = i;
        int depth = 0;
        while (i < text.size()) {
            char c = text[i];
            if (c == '"') {
                ++i;
                while (i < text.size()) {
                    if (text[i] == '\\')
                        ++i;
                    else if (text[i] == '"')
                        break;
                    ++i;
                }
            } else if (c == '{' || c == '[') {
                ++depth;
            } else if (c == '}' || c == ']') {
                if (depth == 0)
                    break; // the manifest's closing brace
                --depth;
                if (depth == 0) {
                    ++i;
                    break;
                }
            } else if (depth == 0 && c == ',') {
                break;
            }
            ++i;
        }
        std::string raw = text.substr(v0, i - v0);
        while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' ||
                                raw.back() == '\n' || raw.back() == '\r'))
            raw.pop_back();
        if (!key.empty())
            out.push_back({ key, raw });
        // Push first, validate second: the pair is already in `out` exactly as
        // the lenient scan would have left it, so a caller ignoring the return
        // sees no change. Only the return value is new.
        if (!isJsonValue(raw))
            return false;
    }
}

static std::string readFileText(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return {};
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

// Re-emit every scanned pair verbatim except the ones the caller replaces.
// `first` tracks whether the caller has already written a member, so the
// separators stay valid whichever keys are skipped.
static void emitPreserved(std::FILE* f, const std::vector<TopPair>& pairs,
                          const char* skipA, const char* skipB, bool& first)
{
    for (const TopPair& p : pairs) {
        if (p.key == skipA || (skipB && p.key == skipB))
            continue;
        std::fprintf(f, "%s\n  \"%s\":%s", first ? "" : ",",
                     p.key.c_str(), p.value.c_str());
        first = false;
    }
}

bool writeTextureManifest(const std::string& path,
                          const std::vector<TextureBinding>& textures)
{
    std::vector<TopPair> pairs;
    scanTopLevel(readFileText(path), pairs);

    // temp+rename, never in place: an fopen("wb") on the live manifest
    // truncates it before the replacement exists, so an interrupted write
    // left a truncated, tracked world.json with no error anywhere.
    const std::string tmp = tempPathFor(path);
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f)
        return false;
    std::fprintf(f, "{");
    bool first = true;
    emitPreserved(f, pairs, "textures", nullptr, first);
    const char* sep = first ? "" : ",";
    if (textures.empty()) {
        std::fprintf(f, "%s\n  \"textures\": []\n}\n", sep);
    } else {
        std::fprintf(f, "%s\n  \"textures\": [\n", sep);
        for (size_t i = 0; i < textures.size(); ++i) {
            const TextureBinding& b = textures[i];
            // emissive travels only when set, card travels only when set: manifests
            // that never used them round-trip byte-identically (same rule as
            // writeManifest's scale). The card is a property of THIS texture
            // binding (its atlas slot), not of the cell material id.
            std::string extras;
            if (b.emissive) {
                char eb[128];
                std::snprintf(eb, sizeof(eb), ", \"emissive\": true, \"emissiveScale\": %.2f",
                              b.emissiveScale);
                extras += eb;
            }
            if (!b.card.empty()) {
                extras += ", \"card\": \"";
                extras += b.card;
                extras += "\"";
            }
            std::fprintf(f,
                         "    { \"file\": \"%s\", \"mat\": %d, \"scale\": %.2f%s }%s\n",
                         b.file.c_str(), b.mat, b.scale, extras.c_str(),
                         i + 1 < textures.size() ? "," : "");
        }
        std::fprintf(f, "  ]\n}\n");
    }
    if (std::fclose(f) != 0 || std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

bool writeFoliageCardManifest(const std::string& path,
                              const std::vector<FoliageCardBinding>& bindings)
{
    std::vector<TopPair> pairs;
    scanTopLevel(readFileText(path), pairs);

    const std::string tmp = tempPathFor(path);
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    std::fprintf(f, "{");
    bool first = true;
    emitPreserved(f, pairs, "foliageCards", nullptr, first);
    const char* sep = first ? "" : ",";
    if (bindings.empty()) {
        std::fprintf(f, "%s\n  \"foliageCards\": []\n}\n", sep);
    } else {
        std::fprintf(f, "%s\n  \"foliageCards\": [\n", sep);
        for (size_t i = 0; i < bindings.size(); ++i) {
            const FoliageCardBinding& b = bindings[i];
            std::fprintf(f, "    { \"mat\": %d, \"card\": \"%s\" }%s\n",
                         b.mat, b.card.c_str(),
                         i + 1 < bindings.size() ? "," : "");
        }
        std::fprintf(f, "  ]\n}\n");
    }
    if (std::fclose(f) != 0 || std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

bool writeManifest(const std::string& path, const std::vector<WorldLayer>& layers)
{
    const std::string prev = readFileText(path);

    // Write to a sibling temp file and RENAME, not in place. The manifest is
    // a TRACKED file that a concurrent reader (another session's visual_check,
    // a running app's poll) can read at any moment, and an in-place
    // fopen("wb") truncates it first: a reader that arrives between the
    // truncate and the close sees a half-written manifest, and an interrupted
    // write leaves it truncated for good. The overlay writer already uses
    // temp+rename for exactly this reason.
    const std::string tmp = tempPathFor(path);
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f)
        return false;
    std::fprintf(f, "{\n  \"version\": 1,\n  \"layers\": [\n");
    for (size_t i = 0; i < layers.size(); ++i) {
        const WorldLayer& l = layers[i];
        std::fprintf(f,
                     "    { \"file\": \"%s\", \"role\": \"%s\", \"name\": \"%s\", "
                     " \"pos\": [%.2f, %.2f, %.2f], \"rot\": %.1f, \"rotX\": %.1f, "
                     " \"rotZ\": %.1f, \"enabled\": %s",
                     l.file.c_str(), l.role.c_str(), l.name.c_str(), l.pos[0], l.pos[1],
                     l.pos[2], l.rotDeg, l.rotX, l.rotZ,
                     l.enabled ? "true" : "false");
        // scale stays absent (identity) for byte-identical manifests
        if (l.scale != 1.0f)
            std::fprintf(f, ", \"scale\": %.3f", l.scale);
        // `behaviour` is LOADED by parseWorldLayer but was not written here, so
        // the app's own rewrite (which builds world.json from this struct)
        // silently erased the alpaca's walker on the next run. Emit it only
        // when set, so manifests that never used the key round-trip unchanged.
        if (!l.behaviour.empty())
            std::fprintf(f, ", \"behaviour\": \"%s\"", l.behaviour.c_str());
        if (!l.command.empty())
            std::fprintf(f, ", \"command\": \"%s\"", l.command.c_str());
        if (!l.pose.empty()) {
            std::fprintf(f, ", \"pose\": [");
            for (size_t i = 0; i < l.pose.size(); ++i)
                std::fprintf(f, "%s%.3f", i ? "," : "", l.pose[i]);
            std::fprintf(f, "]");
        }
        if (!l.clips.empty()) {
            std::fprintf(f, ", \"clips\": [");
            for (size_t i = 0; i < l.clips.size(); ++i)
                std::fprintf(f, "%s\"%s\"", i ? "," : "", l.clips[i].c_str());
            std::fprintf(f, "]");
        }
        if (!l.meshSource.empty())
            std::fprintf(f, ", \"meshSource\": \"%s\"", l.meshSource.c_str());
        if (!l.meshUp.empty())
            std::fprintf(f, ", \"meshUp\": \"%s\"", l.meshUp.c_str());
        if (!l.fur.empty())
            std::fprintf(f, ", \"fur\": \"%s\"", l.fur.c_str());
        // `weathered` is LOADED by parseWorldLayer, so it must be written
        // here too, or one app rewrite silently cleans the survivor back up.
        if (l.weathered > 0.f)
            std::fprintf(f, ", \"weathered\": %.2f", l.weathered);
        if (!l.dryFile.empty())
            std::fprintf(f, ", \"dry\": \"%s\"", l.dryFile.c_str());
        std::fprintf(f, " }%s\n", i + 1 < layers.size() ? "," : "");
    }
    std::fprintf(f, "  ]");
    if (!prev.empty()) {
        std::vector<TopPair> pairs;
        scanTopLevel(prev, pairs);
        bool first = false; // version + layers are already written
        emitPreserved(f, pairs, "version", "layers", first);
    }
    std::fprintf(f, "\n}\n");
    if (std::fclose(f) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    // rename(2) is atomic on POSIX: a reader sees the old file or the new
    // one, never a torn one.
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

bool writeLightManifest(const std::string& path,
                        const std::vector<LightSource>& lights)
{
    const std::string prev = readFileText(path);
    std::vector<TopPair> pairs;
    // Fail CLOSED. temp+rename only protects against a failed write; promoting
    // a partial key set is a successful write of wrong content, which is the
    // one thing temp+rename does not catch. If the top level did not parse,
    // bail before the tmp file exists so the manifest on disk is untouched -
    // a caller that overwrites anyway would drop every key past the malform.
    if (!scanTopLevel(prev, pairs)) {
        spdlog::warn("world.json: malformed top level, refusing to rewrite lights");
        return false;
    }

    // Known limitation, not fixed here: `prev` is read above and the rename
    // happens at the end, so a concurrent writer - the texture picker goes
    // through writeTextureManifest from a different call path - landing inside
    // that window has its key clobbered. Apply-only and rare makes it
    // tolerable; it is written down because three sessions share one manifest.
    //
    // Write to a sibling temp file and rename, NOT in place. writeManifest /
    // writeTextureManifest fopen("wb") the live manifest, which truncates it
    // before the first byte of the replacement exists: an interrupt or a crash
    // mid-write leaves a truncated world.json with no error reported anywhere
    // (return fclose() == 0 cannot see it - fclose succeeds on what it flushed).
    // That is exactly how assets/world_all.json got mangled, and it is the
    // reason the overlay writer uses temp+rename. A manifest already holding
    // someone's uncommitted work is the last place to add that failure mode,
    // so the key-preservation machinery above is reused but its write
    // mechanism deliberately is not.
    const std::string tmp = tempPathFor(path);
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f)
        return false;
    std::fprintf(f, "{");
    bool first = true;
    emitPreserved(f, pairs, "lights", nullptr, first);
    const char* sep = first ? "" : ",";
    // Never emit more than the UBO holds: loadLightManifest drops the excess,
    // so writing 17 would persist a lamp that silently never renders. Warn,
    // because a light that vanishes on save with no message reads as a bug in
    // the app rather than a full buffer.
    const size_t n = std::min<size_t>(lights.size(), size_t(kMaxLights));
    if (lights.size() > n)
        spdlog::warn("world.json: {} lights given, only {} emitted (kMaxLights)",
                     lights.size(), n);
    // Build the array as text first, so the read-back below can compare it
    // EXACTLY instead of re-parsing it. (Routing the check through
    // loadLightManifest was a mistake: that makes "did we write the lights we
    // meant to" depend on the loader tolerating every FOREIGN key in the
    // file, so a manifest containing a legal-but-unsupported `null` would
    // block the edit entirely. Measured: `{"a": null}` + a lights array
    // loads 0 lights, because the loader's top-level skip cannot step over a
    // bare word.)
    std::string lightsJson = "[";
    for (size_t i = 0; i < n; ++i) {
        const LightSource& l = lights[i];
        // Filenames are loader-controlled, but a quote in one must not break
        // the array: escape the two JSON-significant chars (the loader's
        // naive unescape reads them back literally, so this round-trips).
        std::string followEsc;
        for (char c : l.follow) {
            if (c == '"' || c == '\\')
                followEsc.push_back('\\');
            followEsc.push_back(c);
        }
        char buf[384];
        std::snprintf(buf, sizeof(buf),
                      "%s{ \"pos\": [%.3f, %.3f, %.3f], "
                      "\"color\": [%.3f, %.3f, %.3f], "
                      "\"radius\": %.2f, \"intensity\": %.2f%s%s%s }",
                      i ? "," : "", l.pos.x, l.pos.y, l.pos.z, l.color.x,
                      l.color.y, l.color.z, l.radius, l.intensity,
                      followEsc.empty() ? "" : ", \"follow\": \"",
                      followEsc.c_str(),
                      followEsc.empty() ? "" : "\"");
        lightsJson += buf;
    }
    lightsJson += "]";
    // No space after the colon: emitPreserved writes "%s":%s with none either,
    // and the extractor only trims TRAILING whitespace from a value, so a
    // leading space here would make the read-back compare against a different
    // string than the one written.
    std::fprintf(f, "%s\n  \"lights\":%s\n}\n", sep, lightsJson.c_str());
    // fclose is the only durability barrier: it is where the buffered bytes
    // are actually handed to the OS. A failed flush must abort BEFORE the
    // rename, otherwise a partial temp file gets promoted over a good
    // manifest - trading a truncated file for a different truncated file.
    // There is deliberately NO fsync: rename is atomic with respect to content,
    // and a power loss losing one interactive edit is acceptable. Do not "fix"
    // the missing fsync by writing in place - that reintroduces truncation.
    if (std::fclose(f) != 0) {
        std::remove(tmp.c_str());
        return false;
    }

    // ---- read the tmp back and PROVE it before promoting it ----------------
    // temp+rename protects against a failed WRITE. It cannot distinguish a
    // successful write of correct content from a successful write of WRONG
    // content, and the concrete case is not exotic: scanTopLevel's depth-0
    // terminators are ',' and '}' ONLY, so a manifest missing the comma
    // between two members scans "cleanly" - the first value absorbs the rest
    // ({"a":1 "b":2} yields ONE pair, "a" = `1 "b":2`), the scan reaches the
    // closing brace and reports success, and key "b" is silently dropped.
    // Chasing malformed shapes one fixture at a time does not close that
    // class, so the guard is general instead: rescan what we actually wrote,
    // and require the key set and every preserved value to be exactly what we
    // promised. One read of a small file, on an Apply-only path.
    auto selfCheckFail = [&](const char* why) {
        spdlog::warn("world.json: lights rewrite rejected by self-check ({}), "
                     "manifest left untouched", why);
        std::remove(tmp.c_str());
        return false;
    };
    std::vector<TopPair> got;
    if (!scanTopLevel(readFileText(tmp), got))
        return selfCheckFail("tmp does not re-parse");

    size_t preserved = 0;
    for (const TopPair& p : pairs)
        if (p.key != "lights")
            ++preserved;
    if (got.size() != preserved + 1)
        return selfCheckFail("top-level key count changed");
    // No key may appear twice. A missing comma after a SCALAR is the shape
    // that loses data: the value scanner has no depth-0 terminator before the
    // next key, so it absorbs `"lights": []` into the previous value and the
    // scan still succeeds - re-emitting then writes "lights" a SECOND time.
    // Same count, same per-key values, so only an explicit duplicate check
    // sees it. (A missing comma after a self-terminating value like `]` or `}`
    // is harmless: the scan stops there and finds the next key normally.)
    for (size_t i = 0; i < got.size(); ++i)
        for (size_t j = i + 1; j < got.size(); ++j)
            if (got[i].key == got[j].key)
                return selfCheckFail("duplicate top-level key after rewrite");
    for (const TopPair& want : pairs) {
        if (want.key == "lights")
            continue;
        const TopPair* found = nullptr;
        for (const TopPair& g : got)
            if (g.key == want.key) {
                found = &g;
                break;
            }
        if (!found)
            return selfCheckFail("a preserved key vanished");
        if (found->value != want.value)
            return selfCheckFail("a preserved value was altered");
    }

    // The key we own must come back byte-for-byte as we wrote it. Comparing
    // the text (rather than re-loading it) keeps the check self-contained: it
    // verifies THIS function's output without depending on how tolerant
    // loadLightManifest is about foreign keys elsewhere in the manifest.
    const TopPair* mine = nullptr;
    for (const TopPair& g : got)
        if (g.key == "lights")
            mine = &g;
    if (!mine)
        return selfCheckFail("the lights key is absent from the rewrite");
    if (mine->value != lightsJson)
        return selfCheckFail("the emitted lights array does not match");

    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

// ---- atomic single-key rewrite (owned by vf_mcp's UI settings) --------------
// The writeLightManifest discipline (fail-closed scan, temp+rename, read-back
// proving preserved keys + the owned value byte-exact), factored for the
// "sun"/"ui" keys. The dangling-comma shape guard exists because the byte-
// equality self-check happily persisted a leading-comma bug once: `{ , "x":1 }`
// round-trips byte-identically but is not JSON.
static bool writeOwnedTopKey(const std::string& path, const char* ownedKey,
                             const std::string& valueJson)
{
    if (valueJson.find("{ ,") != std::string::npos ||
        valueJson.find("{,") != std::string::npos ||
        valueJson.find(", }") != std::string::npos ||
        valueJson.find(",}") != std::string::npos ||
        valueJson.find(",,") != std::string::npos) {
        spdlog::warn("world.json: refusing to write a malformed {} block", ownedKey);
        return false;
    }
    const std::string prev = readFileText(path);
    std::vector<TopPair> pairs;
    if (!scanTopLevel(prev, pairs)) {
        spdlog::warn("world.json: malformed top level, refusing to rewrite {}", ownedKey);
        return false;
    }
    const std::string tmp = tempPathFor(path);
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f)
        return false;
    std::fprintf(f, "{");
    bool first = true;
    emitPreserved(f, pairs, ownedKey, nullptr, first);
    std::fprintf(f, "%s\n  \"%s\":%s\n}\n", first ? "" : ",", ownedKey,
                 valueJson.c_str());
    auto fail = [&](const char* why) {
        spdlog::warn("world.json: {} rewrite rejected by self-check ({}) - manifest left untouched",
                     ownedKey, why);
        std::fclose(f);
        std::remove(tmp.c_str());
        return false;
    };
    if (std::fclose(f) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    std::vector<TopPair> got;
    if (!scanTopLevel(readFileText(tmp), got))
        return fail("tmp does not re-parse");
    size_t preserved = 0;
    for (const TopPair& p : pairs)
        if (p.key != ownedKey)
            ++preserved;
    if (got.size() != preserved + 1)
        return fail("top-level key count changed");
    for (size_t i = 0; i < got.size(); ++i)
        for (size_t j = i + 1; j < got.size(); ++j)
            if (got[i].key == got[j].key)
                return fail("duplicate top-level key after rewrite");
    for (const TopPair& want : pairs) {
        if (want.key == ownedKey)
            continue;
        const TopPair* found = nullptr;
        for (const TopPair& g : got)
            if (g.key == want.key) { found = &g; break; }
        if (!found)
            return fail("a preserved key vanished");
        if (found->value != want.value)
            return fail("a preserved value was altered");
    }
    const TopPair* mine = nullptr;
    for (const TopPair& g : got)
        if (g.key == ownedKey) mine = &g;
    if (!mine)
        return fail("the owned key is absent from the rewrite");
    if (mine->value != valueJson)
        return fail("the emitted value does not match");
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

bool writeSunManifest(const std::string& path, float elev, float azim)
{
    char buf[96];
    std::snprintf(buf, sizeof(buf), "{ \"elev\": %.4f, \"azim\": %.4f }", elev, azim);
    return writeOwnedTopKey(path, "sun", buf);
}

// ---- UI settings ("ui" top-level object) -------------------------------------
namespace {
inline bool uiHas(float v) { return v != UiSettings::kUiAbsent && std::isfinite(v); }
inline void uiNum(std::string& o, const char* key, float v)
{
    if (!uiHas(v)) return;
    char buf[64];
    if (v == std::floor(v) && std::fabs(v) < 1e15f)
        std::snprintf(buf, sizeof(buf), "%.0f", v);
    else
        std::snprintf(buf, sizeof(buf), "%.6g", v);
    o += o.empty() ? "" : ", ";
    o += "\"" + std::string(key) + "\": " + buf;
}
inline void uiStr(std::string& o, const char* key, const std::string& v)
{
    if (v.empty()) return;
    o += o.empty() ? "" : ", ";
    o += "\"" + std::string(key) + "\": \"";
    for (char c : v) {
        if (c == '"' || c == '\\') o.push_back('\\');
        o.push_back(c);
    }
    o += "\"";
}
} // namespace

std::string uiSettingsToJson(const UiSettings& u)
{
    // Body FIRST: seeding the accumulator with "{ " made the first field get
    // a leading comma (`{ , "x":1 }`) - a real bug the byte-equality guard
    // could not see. Wrap only after all fields are emitted.
    std::string b;
    uiNum(b, "renderFlags", u.renderFlags);
    uiStr(b, "backend", u.backend);
    uiNum(b, "motionBlur", u.motionBlur);
    uiNum(b, "dof", u.dof);
    uiNum(b, "linearFx", u.linearFx);
    uiNum(b, "autoExposure", u.autoExposure);
    uiNum(b, "exposure", u.exposure);
    uiNum(b, "tonemapLook", u.tonemapLook);
    uiNum(b, "skyHdrGain", u.skyHdrGain);
    uiNum(b, "ssaoStrength", u.ssaoStrength);
    uiNum(b, "ssaoRadius", u.ssaoRadius);
    uiNum(b, "ssaoBlur", u.ssaoBlur);
    uiNum(b, "ssaoDebug", u.ssaoDebug);
    uiNum(b, "splatRadius", u.splatRadius);
    uiNum(b, "edgeBlend", u.edgeBlend);
    uiNum(b, "edgeShrink", u.edgeShrink);
    uiNum(b, "edgeFill", u.edgeFill);
    uiNum(b, "edgeBridgeSize", u.edgeBridgeSize);
    uiNum(b, "cornerFill", u.cornerFill);
    uiNum(b, "lightBudget", u.lightBudget);
    uiNum(b, "lightK", u.lightK);
    uiNum(b, "camSpeed", u.camSpeed);
    uiNum(b, "camX", u.camX);
    uiNum(b, "camY", u.camY);
    uiNum(b, "camZ", u.camZ);
    uiNum(b, "camYaw", u.camYaw);
    uiNum(b, "camPitch", u.camPitch);
    uiNum(b, "camTargetX", u.camTargetX);
    uiNum(b, "camTargetY", u.camTargetY);
    uiNum(b, "camTargetZ", u.camTargetZ);
    uiNum(b, "furEnabled", u.furEnabled);
    uiNum(b, "furPerCell", u.furPerCell);
    uiNum(b, "furLength", u.furLength);
    uiNum(b, "furWidth", u.furWidth);
    uiNum(b, "furCurl", u.furCurl);
    uiNum(b, "furCycles", u.furCycles);
    uiNum(b, "furTilt", u.furTilt);
    uiNum(b, "furSss", u.furSss);
    uiStr(b, "brushMode", u.brushMode);
    uiNum(b, "brushWidth", u.brushWidth);
    uiNum(b, "brushDepth", u.brushDepth);
    uiNum(b, "brushMaterial", u.brushMaterial);
    uiNum(b, "smoothStrength", u.smoothStrength);
    uiStr(b, "falloffCurve", u.falloffCurve);
    uiNum(b, "smoothPreserveVolume", u.smoothPreserveVolume);
    uiNum(b, "uiFontScale", u.uiFontScale);
    uiStr(b, "scenery", u.scenery);
    return b.empty() ? "{}" : "{ " + b + " }";
}

bool loadUiManifest(const std::string& path, UiSettings& out)
{
    out = UiSettings();
    // Locate via scanTopLevel (quote-aware), NOT a Json top-level walk:
    // Json::skipValue's depth skip ignores strings, so a `}` inside a string
    // value of an earlier key desynchronises it and later keys disappear.
    const std::string text = readFileText(path);
    std::vector<TopPair> pairs;
    if (!scanTopLevel(text, pairs))
        return false;
    const std::string* raw = nullptr;
    for (const TopPair& p : pairs)
        if (p.key == "ui") { raw = &p.value; break; }
    if (!raw)
        return false;

    Json j{ *raw };
    if (!j.eat('{'))
        return false;
    auto skipVal = [&]() {
        j.skipWs();
        if (j.i >= raw->size()) return;
        const char c = (*raw)[j.i];
        if (c == '{' || c == '[') {
            const char open = c, close = c == '[' ? ']' : '}';
            int depth = 0;
            bool inStr = false, esc = false;
            for (; j.i < raw->size(); ++j.i) {
                const char d = (*raw)[j.i];
                if (inStr) {
                    if (esc) esc = false;
                    else if (d == '\\') esc = true;
                    else if (d == '"') inStr = false;
                    continue;
                }
                if (d == '"') inStr = true;
                else if (d == open) ++depth;
                else if (d == close && --depth == 0) { ++j.i; return; }
            }
            return;
        }
        std::string sinkS;
        float sinkN = 0.f;
        bool sinkB = false;
        if (c == '"' || c == 't' || c == 'f') {
            if (!j.str(sinkS) && !j.boolean(sinkB)) j.num(sinkN);
            return;
        }
        j.num(sinkN);
    };
    while (!j.peek('}') && j.i < raw->size()) {
        std::string k;
        if (!j.str(k) || !j.eat(':'))
            return false;
        float v = UiSettings::kUiAbsent;
        bool b = false;
        std::string s;
        bool consumed = false;
        auto field = [&](const char* name, float& dst) -> bool {
            if (k != name) return false;
            consumed = true;
            if (j.num(v)) dst = v;
            else if (j.boolean(b)) dst = b ? 1.f : 0.f;
            else skipVal();
            return true;
        };
        if (field("renderFlags", out.renderFlags) ||
            field("motionBlur", out.motionBlur) || field("dof", out.dof) ||
            field("linearFx", out.linearFx) || field("autoExposure", out.autoExposure) ||
            field("exposure", out.exposure) || field("tonemapLook", out.tonemapLook) ||
            field("skyHdrGain", out.skyHdrGain) ||
            field("ssaoStrength", out.ssaoStrength) || field("ssaoRadius", out.ssaoRadius) ||
            field("ssaoBlur", out.ssaoBlur) || field("ssaoDebug", out.ssaoDebug) ||
            field("splatRadius", out.splatRadius) || field("edgeBlend", out.edgeBlend) ||
            field("edgeShrink", out.edgeShrink) || field("edgeFill", out.edgeFill) ||
            field("edgeBridgeSize", out.edgeBridgeSize) || field("cornerFill", out.cornerFill) ||
            field("lightBudget", out.lightBudget) || field("lightK", out.lightK) ||
            field("camSpeed", out.camSpeed) || field("camX", out.camX) ||
            field("camY", out.camY) || field("camZ", out.camZ) ||
            field("camYaw", out.camYaw) || field("camPitch", out.camPitch) ||
            field("camTargetX", out.camTargetX) ||
            field("camTargetY", out.camTargetY) ||
            field("camTargetZ", out.camTargetZ) ||
            field("furEnabled", out.furEnabled) || field("furPerCell", out.furPerCell) ||
            field("furLength", out.furLength) || field("furWidth", out.furWidth) ||
            field("furCurl", out.furCurl) || field("furCycles", out.furCycles) ||
            field("furTilt", out.furTilt) || field("furSss", out.furSss) ||
            field("brushWidth", out.brushWidth) || field("brushDepth", out.brushDepth) ||
            field("brushMaterial", out.brushMaterial) ||
            field("smoothStrength", out.smoothStrength) ||
            field("smoothPreserveVolume", out.smoothPreserveVolume) ||
            field("uiFontScale", out.uiFontScale)) {
        } else if (k == "backend" && (consumed = true, j.str(s)))
            out.backend = s;
        else if (k == "brushMode" && (consumed = true, j.str(s)))
            out.brushMode = s;
        else if (k == "falloffCurve" && (consumed = true, j.str(s)))
            out.falloffCurve = s;
        else if (k == "scenery" && (consumed = true, j.str(s)))
            out.scenery = s;
        if (!consumed) skipVal();
        if (!j.eat(',')) break;
    }
    return true;
}

bool writeUiManifest(const std::string& path, const UiSettings& ui)
{
    return writeOwnedTopKey(path, "ui", uiSettingsToJson(ui));
}

bool mergeUiManifest(const std::string& path, const UiSettings& patch)
{
    UiSettings cur;
    loadUiManifest(path, cur);
    auto num = [](float p, float& dst) {
        if (p != UiSettings::kUiAbsent) dst = p;
    };
    auto str = [](const std::string& p, std::string& dst) {
        if (!p.empty()) dst = p;
    };
    num(patch.renderFlags, cur.renderFlags); str(patch.backend, cur.backend);
    num(patch.motionBlur, cur.motionBlur); num(patch.dof, cur.dof);
    num(patch.linearFx, cur.linearFx); num(patch.autoExposure, cur.autoExposure);
    num(patch.exposure, cur.exposure); num(patch.tonemapLook, cur.tonemapLook);
    num(patch.skyHdrGain, cur.skyHdrGain);
    num(patch.ssaoStrength, cur.ssaoStrength); num(patch.ssaoRadius, cur.ssaoRadius);
    num(patch.ssaoBlur, cur.ssaoBlur); num(patch.ssaoDebug, cur.ssaoDebug);
    num(patch.splatRadius, cur.splatRadius); num(patch.edgeBlend, cur.edgeBlend);
    num(patch.edgeShrink, cur.edgeShrink); num(patch.edgeFill, cur.edgeFill);
    num(patch.edgeBridgeSize, cur.edgeBridgeSize); num(patch.cornerFill, cur.cornerFill);
    num(patch.lightBudget, cur.lightBudget); num(patch.lightK, cur.lightK);
    num(patch.camSpeed, cur.camSpeed); num(patch.camX, cur.camX);
    num(patch.camY, cur.camY); num(patch.camZ, cur.camZ);
    num(patch.camYaw, cur.camYaw); num(patch.camPitch, cur.camPitch);
    num(patch.camTargetX, cur.camTargetX); num(patch.camTargetY, cur.camTargetY);
    num(patch.camTargetZ, cur.camTargetZ);
    num(patch.furEnabled, cur.furEnabled); num(patch.furPerCell, cur.furPerCell);
    num(patch.furLength, cur.furLength); num(patch.furWidth, cur.furWidth);
    num(patch.furCurl, cur.furCurl); num(patch.furCycles, cur.furCycles);
    num(patch.furTilt, cur.furTilt); num(patch.furSss, cur.furSss);
    str(patch.brushMode, cur.brushMode); num(patch.brushWidth, cur.brushWidth);
    num(patch.brushDepth, cur.brushDepth); num(patch.brushMaterial, cur.brushMaterial);
    num(patch.smoothStrength, cur.smoothStrength);
    str(patch.falloffCurve, cur.falloffCurve);
    num(patch.smoothPreserveVolume, cur.smoothPreserveVolume);
    num(patch.uiFontScale, cur.uiFontScale);
    str(patch.scenery, cur.scenery);
    return writeUiManifest(path, cur);
}

bool readLayered(const std::string& manifestPath, const WorldFileMeta& expected,
                 std::vector<VoxelRecord>& out)
{
    std::vector<WorldLayer> layers;
    if (!loadManifest(manifestPath, layers))
        return false;
    std::string dir = manifestPath;
    size_t slash = dir.find_last_of("/\\");
    dir = slash == std::string::npos ? std::string() : dir.substr(0, slash + 1);

    out.clear();
    std::unordered_set<uint32_t> claimed; // x<<20 | y<<10 | z of first claimant
    for (const WorldLayer& l : layers) {
        if (l.role == "packed")
            continue; // merged cache - renderers read the live layers instead
        if (!l.enabled)
            continue; // GUI-excluded: file stays on disk, out of merges
        WorldFileData data;
        if (!read(dir + l.file, data))
            return false;
        const bool isPlaceable = l.role == "object" || l.role == "scatter";
        const bool metaMatch =
            data.meta.worldSize == expected.worldSize &&
            data.meta.voxelSize == expected.voxelSize &&
            data.meta.gridN == expected.gridN;
        if (!metaMatch && !isPlaceable) {
            spdlog::warn("worldfile: layer '{}' meta mismatch (rejected)", l.file);
            return false;
        }
        const std::vector<VoxelRecord>* vox = &data.voxels;
        std::vector<VoxelRecord> placed;
        if (isPlaceable && (!metaMatch || l.scale != 1.f)) {
            // fine/coarse-authored or scaled object: resample onto the world
            // lattice about its bottom-center pivot, then place as usual
            resampleRecords(data.voxels, data.meta, expected, l.scale, placed);
            vox = &placed;
        }
        std::vector<VoxelRecord> placed2;
        if (isPlaceable &&
            (l.pos[0] != 0.f || l.pos[1] != 0.f || l.pos[2] != 0.f ||
             l.rotDeg != 0.f || l.rotX != 0.f || l.rotZ != 0.f)) {
            const std::vector<VoxelRecord>& base = *vox;
            transformRecords(base, expected,
                             glm::vec3(l.pos[0], l.pos[1], l.pos[2]),
                             l.rotDeg, l.rotX, l.rotZ, placed2);
            vox = &placed2;
        }
        for (const VoxelRecord& v : *vox) {
            uint32_t key = (uint32_t(v.x) << 20) | (uint32_t(v.y) << 10) | uint32_t(v.z);
            if (claimed.insert(key).second)
                out.push_back(v);
        }
    }
    return true;
}

glm::mat3 placementRotation(float yawDeg, float pitchDeg, float rollDeg)
{
    return glm::mat3(glm::rotate(glm::mat4(1.f), glm::radians(yawDeg),
                                 glm::vec3(0.f, 1.f, 0.f))) *
           glm::mat3(glm::rotate(glm::mat4(1.f), glm::radians(pitchDeg),
                                 glm::vec3(1.f, 0.f, 0.f))) *
           glm::mat3(glm::rotate(glm::mat4(1.f), glm::radians(rollDeg),
                                 glm::vec3(0.f, 0.f, 1.f)));
}

glm::vec3 placementEuler(const glm::mat3& rotation)
{
    // Inverse of placementRotation() for R = Ry(yaw) Rx(pitch) Rz(roll).
    // GLM's mat3 indexing is column-major: [column][row].
    const float sp = std::clamp(-rotation[2][1], -1.0f, 1.0f);
    const float pitch = std::asin(sp);
    const float cp = std::cos(pitch);
    float yaw = 0.0f;
    float roll = 0.0f;
    if (std::abs(cp) > 1e-5f) {
        roll = std::atan2(rotation[0][1], rotation[1][1]);
        yaw = std::atan2(rotation[2][0], rotation[2][2]);
    } else {
        // At the gimbal-lock pole choose roll = 0 and fold the remaining
        // rotation into yaw; any equivalent Euler triple is valid there.
        roll = 0.0f;
        yaw = std::atan2(-rotation[2][0], rotation[0][0]);
    }
    return glm::degrees(glm::vec3(yaw, pitch, roll));
}

glm::mat3 rotatePlacementLocal(const glm::mat3& current,
                               PlacementAxis axis, float degrees)
{
    const glm::vec3 v = axis == PlacementAxis::X   ? glm::vec3(1, 0, 0)
                      : axis == PlacementAxis::Y   ? glm::vec3(0, 1, 0)
                                                   : glm::vec3(0, 0, 1);
    const glm::mat3 local = glm::mat3(glm::rotate(
        glm::mat4(1.0f), glm::radians(degrees), v));
    return current * local;
}

glm::mat3 relativePlacementRotation(float oldYawDeg, float oldPitchDeg,
                                    float oldRollDeg,
                                    float newYawDeg, float newPitchDeg,
                                    float newRollDeg)
{
    const glm::mat3 oldR = placementRotation(oldYawDeg, oldPitchDeg, oldRollDeg);
    const glm::mat3 newR = placementRotation(newYawDeg, newPitchDeg, newRollDeg);
    return newR * glm::transpose(oldR);
}

bool recordBottomCenter(const std::vector<VoxelRecord>& src,
                        const WorldFileMeta& meta, glm::vec3& out)
{
    if (src.empty())
        return false;
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (const VoxelRecord& v : src) {
        const glm::vec3 p = v.position(meta);
        lo = glm::min(lo, p);
        hi = glm::max(hi, p);
    }
    out = glm::vec3(0.5f * (lo.x + hi.x), lo.y, 0.5f * (lo.z + hi.z));
    return true;
}

void transformRecords(const std::vector<VoxelRecord>& src,
                      const WorldFileMeta& meta,
                      const glm::vec3& offset,
                      float rotDeg, float rotX, float rotZ,
                      std::vector<VoxelRecord>& out)
{
    out.clear();
    if (src.empty())
        return;
    const float vox = meta.voxelSize;
    const float half = 0.5f * meta.worldSize;
    // the lattice extent: gridN is the CHUNK grid, the record lattice spans
    // worldSize/voxelSize cells (e.g. 1024 at VOXEL=0.1 over WORLD=102.4)
    const int grid = int(std::lround(meta.worldSize / meta.voxelSize));
    const auto toWorld = [&](const VoxelRecord& v) -> glm::vec3 {
        return { -half + (float(v.x) + 0.5f) * vox,
                 -half + (float(v.y) + 0.5f) * vox,
                 -half + (float(v.z) + 0.5f) * vox };
    };
    const auto toCell = [&](const glm::vec3& p) -> glm::ivec3 {
        return { int(std::floor((p.x + half) / vox)),
                 int(std::floor((p.y + half) / vox)),
                 int(std::floor((p.z + half) / vox)) };
    };
    const auto inBounds = [&](const glm::ivec3& c) -> bool {
        return c.x >= 0 && c.y >= 0 && c.z >= 0 && c.x < grid && c.y < grid && c.z < grid;
    };
    const auto keyOf = [](uint16_t x, uint16_t y, uint16_t z) -> uint32_t {
        return (uint32_t(x) << 20) | (uint32_t(y) << 10) | uint32_t(z);
    };
    const bool noRot = rotDeg == 0.f && rotX == 0.f && rotZ == 0.f;
    const bool noOff = offset.x == 0.f && offset.y == 0.f && offset.z == 0.f;
    if (noRot && noOff) {
        out = src; // identity: byte-identical to the unplaced merge
        return;
    }
    if (noRot) {
        // pure translation: the offset is an exact cell delta (toCell/toWorld
        // are exact inverses on a record's centre)
        const glm::ivec3 d = toCell(toWorld(src.front()) + offset) -
                             glm::ivec3(src.front().x, src.front().y, src.front().z);
        out.reserve(src.size());
        for (const VoxelRecord& v : src) {
            const glm::ivec3 c(int(v.x) + d.x, int(v.y) + d.y, int(v.z) + d.z);
            if (!inBounds(c))
                continue;
            VoxelRecord t = v;
            t.x = uint16_t(c.x);
            t.y = uint16_t(c.y);
            t.z = uint16_t(c.z);
            out.push_back(t);
        }
        return;
    }
    // rotation: destination-driven inverse map over the rotated AABB.
    // Every destination cell queries its pre-image, so the rotated shell
    // covers its whole footprint - holes can only come from the source
    // itself - and a 90-degree step (pivot at a cell centre or edge) maps
    // cell centres to cell centres exactly.
    std::unordered_map<uint32_t, const VoxelRecord*> srcCell;
    srcCell.reserve(src.size() * 2);
    for (const VoxelRecord& v : src)
        srcCell.emplace(keyOf(v.x, v.y, v.z), &v);
    glm::vec3 pivot;
    if (!recordBottomCenter(src, meta, pivot))
        return;
    // Composite Euler rotation about that canonical pivot. The destination-
    // driven loop queries each cell through R^-1, so the rotated shell covers
    // its whole footprint (holes can only come from the source itself).
    const glm::mat3 R = placementRotation(rotDeg, rotX, rotZ);
    const glm::mat3 Rinv = glm::transpose(R);
    const auto fwd = [&](const glm::vec3& p) -> glm::vec3 {
        return pivot + R * (p - pivot) + offset;
    };
    const auto inv = [&](const glm::vec3& q) -> glm::vec3 {
        return pivot + Rinv * (q - offset - pivot);
    };
    glm::vec3 dmn(1e9f), dmx(-1e9f);
    for (const VoxelRecord& v : src) {
        const glm::vec3 q = fwd(v.position(meta));
        dmn = glm::min(dmn, q);
        dmx = glm::max(dmx, q);
    }
    const glm::ivec3 c0 = toCell(dmn) - glm::ivec3(1);
    const glm::ivec3 c1 = toCell(dmx) + glm::ivec3(1);
    out.reserve(src.size());
    for (int y = std::max(0, c0.y); y <= std::min(grid - 1, c1.y); ++y)
        for (int z = std::max(0, c0.z); z <= std::min(grid - 1, c1.z); ++z)
            for (int x = std::max(0, c0.x); x <= std::min(grid - 1, c1.x); ++x) {
                VoxelRecord q;
                q.x = uint16_t(x);
                q.y = uint16_t(y);
                q.z = uint16_t(z);
                const glm::ivec3 s = toCell(inv(toWorld(q)));
                if (!inBounds(s))
                    continue;
                const auto it = srcCell.find(keyOf(uint16_t(s.x), uint16_t(s.y), uint16_t(s.z)));
                if (it == srcCell.end())
                    continue;
                VoxelRecord t = *it->second;
                t.x = uint16_t(x);
                t.y = uint16_t(y);
                t.z = uint16_t(z);
                out.push_back(t);
            }
}

void resampleRecords(const std::vector<VoxelRecord>& src,
                     const WorldFileMeta& srcMeta,
                     const WorldFileMeta& dstMeta,
                     float scale,
                     std::vector<VoxelRecord>& out)
{
    out.clear();
    if (src.empty() || !(scale > 0.f))
        return;
    glm::vec3 pivot;
    if (!recordBottomCenter(src, srcMeta, pivot))
        return;
    const float half = 0.5f * dstMeta.worldSize;
    const float voxD = dstMeta.voxelSize;
    const int grid = int(std::lround(dstMeta.worldSize / voxD));
    const float srcHalf = 0.5f * scale * srcMeta.voxelSize;
    if (srcHalf <= 0.f)
        return;
    auto keyOf = [](int x, int y, int z) {
        return (uint32_t(x) << 20) | (uint32_t(y) << 10) | uint32_t(z);
    };
    struct Vote {
        float vol = 0.f;
        VoxelRecord rec;
    };
    std::unordered_map<uint32_t, Vote> best;
    best.reserve(src.size() * 2);
    for (const VoxelRecord& v : src) {
        glm::vec3 c = v.position(srcMeta);
        c = pivot + scale * (c - pivot);
        const glm::vec3 lo = c - srcHalf;
        const glm::vec3 hi = c + srcHalf;
        const glm::ivec3 i0(int(std::floor((lo.x + half) / voxD)),
                            int(std::floor((lo.y + half) / voxD)),
                            int(std::floor((lo.z + half) / voxD)));
        const glm::ivec3 i1(int(std::floor((hi.x + half) / voxD)),
                            int(std::floor((hi.y + half) / voxD)),
                            int(std::floor((hi.z + half) / voxD)));
        for (int z = i0.z; z <= i1.z; ++z)
            for (int y = i0.y; y <= i1.y; ++y)
                for (int x = i0.x; x <= i1.x; ++x) {
                    if (x < 0 || y < 0 || z < 0 || x >= grid || y >= grid || z >= grid)
                        continue;
                    const float cx0 = -half + float(x) * voxD;
                    const float cy0 = -half + float(y) * voxD;
                    const float cz0 = -half + float(z) * voxD;
                    const float ox = std::min(hi.x, cx0 + voxD) - std::max(lo.x, cx0);
                    const float oy = std::min(hi.y, cy0 + voxD) - std::max(lo.y, cy0);
                    const float oz = std::min(hi.z, cz0 + voxD) - std::max(lo.z, cz0);
                    if (ox <= 0.f || oy <= 0.f || oz <= 0.f)
                        continue;
                    const float vol = ox * oy * oz;
                    Vote& vt = best[keyOf(x, y, z)];
                    if (vol > vt.vol) {
                        vt.vol = vol;
                        vt.rec = v;
                    }
                }
    }
    std::vector<uint32_t> keys;
    keys.reserve(best.size());
    for (const auto& kv : best)
        keys.push_back(kv.first);
    std::sort(keys.begin(), keys.end());
    out.reserve(keys.size());
    for (uint32_t k : keys) {
        VoxelRecord t = best[k].rec;
        t.x = uint16_t(k >> 20);
        t.y = uint16_t((k >> 10) & 0x3FF);
        t.z = uint16_t(k & 0x3FF);
        out.push_back(t);
    }
}
} // namespace vf::voxel::worldfile
