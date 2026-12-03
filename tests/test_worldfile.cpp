#include "voxel/world.hpp"
#include "voxel/worldfile.hpp"
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <cstddef>
#include <iterator>
#include <set>

using namespace vf::voxel;

namespace {
std::string tmpPath()
{
    return (std::filesystem::temp_directory_path() / "vf_test_world.vxw").string();
}

WorldFileData sampleData()
{
    WorldFileData d;
    d.meta = { WORLD, VOXEL, WATER_LEVEL, uint32_t(GRID_N), 8 };
    d.chunkGrid = { -1, 5, 9, -1 };
    d.childBase = { 0u, 8u };
    d.payload = { 0xFFu, 0x1Fu };
    d.handles = { 0xFFFFFFFFu, 4u, kSolidHandle, 6u, 8u, 10u, 12u, 14u,
                  16u, kEmptyHandle, 20u, 22u, 24u, 26u, 28u, 30u };
    // two voxels worth of brick words: rgb+sdf | a+refl+rough+mat
    d.bricks = { 0x40C02880u, 0x03E628FFu, 0x60C00020u, 0x018732FFu };
    for (int i = 0; i < 3; ++i) {
        VoxelRecord v;
        v.x = uint16_t(10 + i);
        v.y = uint16_t(500);
        v.z = uint16_t(1000 - i);
        v.r = uint8_t(30 + i);
        v.g = uint8_t(120);
        v.b = uint8_t(60);
        v.a = 255;
        v.reflectivity = uint8_t(35 * (i + 1));
        v.roughness = uint8_t(200);
        v.materialId = uint8_t(i);
        d.voxels.push_back(v);
    }
    return d;
}
} // namespace

TEST_CASE("worldfile roundtrip preserves all data")
{
    WorldFileData src = sampleData();
    std::string path = tmpPath();
    REQUIRE(worldfile::write(path, src));

    WorldFileData out;
    REQUIRE(worldfile::read(path, out));
    CHECK(out.meta.worldSize == src.meta.worldSize);
    CHECK(out.meta.voxelSize == src.meta.voxelSize);
    CHECK(out.meta.waterLevel == src.meta.waterLevel);
    CHECK(out.meta.gridN == src.meta.gridN);
    CHECK(out.chunkGrid == src.chunkGrid);
    CHECK(out.childBase == src.childBase);
    CHECK(out.payload == src.payload);
    CHECK(out.handles == src.handles);
    CHECK(out.bricks == src.bricks);
    REQUIRE(out.voxels.size() == src.voxels.size());
    for (size_t i = 0; i < src.voxels.size(); ++i) {
        const VoxelRecord& a = src.voxels[i];
        const VoxelRecord& b = out.voxels[i];
        CHECK(b.x == a.x);
        CHECK(b.y == a.y);
        CHECK(b.z == a.z);
        CHECK(b.r == a.r);
        CHECK(b.reflectivity == a.reflectivity);
        CHECK(b.roughness == a.roughness);
        CHECK(b.materialId == a.materialId);
    }
    glm::vec3 p = out.voxels[0].position(out.meta);
    CHECK(p.x > -0.5f * WORLD);
    CHECK(p.x < 0.0f);
    std::remove(path.c_str());
}

TEST_CASE("worldfile v2 sections: store overlay round trip + opaque preservation")
{
    WorldFileData src = sampleData();
    // one overlay section with arbitrary opaque bytes
    Section overlay;
    overlay.type = worldfile::kSectionStoreChunks;
    for (uint8_t i = 0; i < 64; ++i)
        overlay.data.push_back(uint8_t(i * 7 + 3));
    src.sections.push_back(overlay);

    std::string path = tmpPath();
    REQUIRE(worldfile::write(path, src));

    // v2 header round trip: records + legacy arrays + the opaque section
    WorldFileData out;
    REQUIRE(worldfile::read(path, out));
    CHECK(out.chunkGrid == src.chunkGrid);
    CHECK(out.handles == src.handles);
    CHECK(out.bricks == src.bricks);
    REQUIRE(out.voxels.size() == src.voxels.size());
    CHECK(out.voxels[1].materialId == 1);
    REQUIRE(out.sections.size() == 1);
    CHECK(out.sections[0].type == worldfile::kSectionStoreChunks);
    CHECK(out.sections[0].data == overlay.data);

    // a read-modify-write preserves the opaque section (forward compat)
    WorldFileData again = out;
    REQUIRE(worldfile::write(path, again));
    WorldFileData out2;
    REQUIRE(worldfile::read(path, out2));
    REQUIRE(out2.sections.size() == 1);
    CHECK(out2.sections[0].data == overlay.data);

    // CRC still guards v2 payloads
    {
        std::FILE* f = std::fopen(path.c_str(), "r+b");
        REQUIRE(f);
        std::fseek(f, 0, SEEK_END);
        long n = std::ftell(f);
        std::fseek(f, n - 1, SEEK_SET);
        int c = std::fgetc(f);
        std::fseek(f, n - 1, SEEK_SET);
        std::fputc(c ^ 0x5A, f);
        std::fclose(f);
        WorldFileData bad;
        CHECK_FALSE(worldfile::read(path, bad));
    }
    std::remove(path.c_str());
}

TEST_CASE("worldfile rejects corrupted payloads")
{
    WorldFileData src = sampleData();
    std::string path = tmpPath();
    REQUIRE(worldfile::write(path, src));

    FILE* f = fopen(path.c_str(), "r+b");
    REQUIRE(f != nullptr);
    fseek(f, -10, SEEK_END); // flip a byte inside the record region
    int c = fgetc(f);
    fseek(f, -1, SEEK_CUR);
    fputc(c ^ 0xFF, f);
    fclose(f);

    WorldFileData out;
    CHECK_FALSE(worldfile::read(path, out));
    std::remove(path.c_str());
}

TEST_CASE("worldfile rejects wrong magic")
{
    WorldFileData src = sampleData();
    std::string path = tmpPath();
    REQUIRE(worldfile::write(path, src));
    FILE* f = fopen(path.c_str(), "r+b");
    REQUIRE(f != nullptr);
    fseek(f, 0, SEEK_SET);
    fputc('X', f);
    fclose(f);
    WorldFileData out;
    CHECK_FALSE(worldfile::read(path, out));
    std::remove(path.c_str());
}

TEST_CASE("manifest roundtrip and layered dedupe")
{
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "vf_layers_test";
    std::filesystem::create_directories(dir);

    // two record-only layers sharing one cell: first layer must win
    auto mk = [&](uint16_t x, uint8_t mat) {
        VoxelRecord v;
        v.x = x;
        v.y = 512;
        v.z = 512;
        v.materialId = mat;
        return v;
    };
    worldfile::WorldLayer a{ "a.vxw", "object", "a", {}, 0.f };
    worldfile::WorldLayer b{ "b.vxw", "object", "b", {}, 0.f };
    b.enabled = false; // disabled layers stay on disk but leave the merge
    // placement roundtrips through the manifest; c stays disabled so its
    // pos/rot are parsed but never merged (a merge would move its records)
    worldfile::WorldLayer c{ "c.vxw", "object", "c", { 1.f, 2.f, 3.f }, 45.f };
    c.enabled = false;
    CHECK(worldfile::writeManifest((dir / "world.json").string(), { a, b, c }));

    std::vector<worldfile::WorldLayer> loaded;
    REQUIRE(worldfile::loadManifest((dir / "world.json").string(), loaded));
    REQUIRE(loaded.size() == 3);
    CHECK(loaded[0].file == "a.vxw");
    CHECK(loaded[0].role == "object");
    CHECK(loaded[0].name == "a");
    CHECK(loaded[1].enabled == false); // bool literal parsed back
    CHECK(loaded[2].pos[0] == doctest::Approx(1.f));
    CHECK(loaded[2].rotDeg == doctest::Approx(45.f));
    CHECK(loaded[2].enabled == false);

    // 3-axis placement roundtrips: pitch and roll are first-class manifest
    // fields now (the trackball writes all three)
    worldfile::WorldLayer d{ "d.vxw", "object", "d", { 2.f, -1.f, 4.f }, 30.f };
    d.rotX = 15.f;
    d.rotZ = -25.f;
    CHECK(worldfile::writeManifest((dir / "world2.json").string(), { d }));
    std::vector<worldfile::WorldLayer> loaded2;
    REQUIRE(worldfile::loadManifest((dir / "world2.json").string(), loaded2));
    REQUIRE(loaded2.size() == 1);
    CHECK(loaded2[0].pos[1] == doctest::Approx(-1.f));
    CHECK(loaded2[0].pos[2] == doctest::Approx(4.f));
    CHECK(loaded2[0].rotDeg == doctest::Approx(30.f));
    CHECK(loaded2[0].rotX == doctest::Approx(15.f));
    CHECK(loaded2[0].rotZ == doctest::Approx(-25.f));
    std::filesystem::remove(dir / "world2.json");

    WorldFileData da, db;
    da.meta = db.meta = { WORLD, VOXEL, WATER_LEVEL, uint32_t(GRID_N), 8 };
    da.voxels = { mk(100, 6), mk(101, 6) };
    db.voxels = { mk(101, 2), mk(102, 2) }; // 101 overlaps -> b loses there
    REQUIRE(worldfile::write((dir / "a.vxw").string(), da));
    REQUIRE(worldfile::write((dir / "b.vxw").string(), db));

    std::vector<VoxelRecord> merged;
    WorldFileMeta expected{ WORLD, VOXEL, WATER_LEVEL, uint32_t(GRID_N), 8 };
    REQUIRE(worldfile::readLayered((dir / "world.json").string(), expected, merged));
    REQUIRE(merged.size() == 2); // only a - b is disabled
    CHECK(merged[0].materialId == 6);
    CHECK(merged[1].materialId == 6);

    // re-enable b: overlap cell must go to a (earlier layer wins)
    loaded[1].enabled = true;
    CHECK(worldfile::writeManifest((dir / "world.json").string(), loaded));
    REQUIRE(worldfile::readLayered((dir / "world.json").string(), expected, merged));
    REQUIRE(merged.size() == 3);
    CHECK(merged[1].materialId == 6);
    CHECK(merged[2].materialId == 2);

    // meta mismatch must still be rejected for non-object roles (object
    // layers are resampled instead - covered by the resample test case)
    {
        WorldFileData land;
        land.meta = { WORLD, VOXEL, WATER_LEVEL, uint32_t(GRID_N), 8 };
        land.voxels = { mk(500, 3) };
        REQUIRE(worldfile::write((dir / "land.vxw").string(), land));
        worldfile::WorldLayer ll{ "land.vxw", "landscape", "land", {}, 0.f };
        REQUIRE(worldfile::writeManifest((dir / "land.json").string(), { ll }));
        WorldFileMeta bad = expected;
        bad.voxelSize = 0.5f;
        CHECK_FALSE(worldfile::readLayered((dir / "land.json").string(), bad, merged));
        std::filesystem::remove(dir / "land.json");
        std::filesystem::remove(dir / "land.vxw");
    }

    std::filesystem::remove_all(dir);
}

TEST_CASE("writeManifest preserves the textures table and unknown keys")
{
    // vf_mcp only knows about layers; a manifest rewrite must not silently
    // drop the top-level "textures" array (or any other key it does not own)
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "vf_manifest_keep";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string p = (dir / "world.json").string();
    {
        const std::string src =
            "{\n  \"version\": 1,\n  \"layers\": [\n"
            "    { \"file\": \"a.vxw\", \"role\": \"object\", \"name\": \"a\",\n"
            "      \"pos\": [0.0, 0.0, 0.0], \"rot\": 0.0, \"enabled\": true }\n"
            "  ],\n"
            "  \"textures\": [\n"
            "    { \"file\": \"wood.png\", \"mat\": 6, \"scale\": 0.5 }\n"
            "  ],\n"
            "  \"notes\": \"hand-authored scene\"\n"
            "}\n";
        std::ofstream(p) << src;
    }
    std::vector<worldfile::WorldLayer> layers = {
        { "b.vxw", "object", "b", { 0.f, 0.f, 0.f }, 0.f, true, true },
    };
    REQUIRE(worldfile::writeManifest(p, layers));

    std::vector<worldfile::WorldLayer> back;
    REQUIRE(worldfile::loadManifest(p, back));
    REQUIRE(back.size() == 1);
    CHECK(back[0].file == "b.vxw");

    std::ifstream in(p);
    const std::string text((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    CHECK(text.find("\"textures\"") != std::string::npos);
    CHECK(text.find("wood.png") != std::string::npos);
    CHECK(text.find("\"notes\"") != std::string::npos);
    CHECK(text.find("hand-authored scene") != std::string::npos);
    // the replaced layers array must not keep the stale entry
    CHECK(text.find("\"a.vxw\"") == std::string::npos);
    fs::remove_all(dir);
}

TEST_CASE("writeLightManifest refuses a malformed manifest and leaves it untouched")
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "vf_light_malformed_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path p = dir / "world.json";

    // A truncated top level: the object never closes. scanTopLevel stops with
    // whatever it collected, so "every other key survives" would quietly become
    // "every other key that happened to be scannable". temp+rename protects
    // against a failed WRITE; promoting a partial key set is a successful write
    // of WRONG CONTENT, which is the one thing temp+rename does not catch. This
    // is the case it earns its keep on.
    //
    // Note the fixture is a TRUNCATION, not a missing comma: a manifest missing
    // the comma between two members still scans cleanly (the value scanner just
    // finds the next key), so the writer repairs the comma silently. That is
    // tolerated deliberately - it is a recoverable authoring slip, and
    // refusing to save would be worse than normalising it.
    const std::string broken =
        R"({ "version": 1, "layers": [ { "file": "landscape.vxw" } ] )";
    {
        std::ofstream out(p);
        out << broken;
    }

    worldfile::LightSource l;
    l.pos = glm::vec3(1.0f, 2.0f, 3.0f);
    l.radius = 5.0f;
    l.intensity = 3.0f;
    CHECK_FALSE(worldfile::writeLightManifest(p.string(), { l }));

    // Byte-identical: nothing was renamed over it.
    std::ifstream in(p, std::ios::binary);
    const std::string after((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    CHECK(after == broken);

    // And no temp file was even created - the bail happens before the fopen.
    CHECK_FALSE(fs::exists(fs::path(p.string() + ".tmp")));

    // A key with no ':' after it is the other bail path.
    const std::string noColon = R"({ "version" 1, "layers": [] })";
    {
        std::ofstream out(p);
        out << noColon;
    }
    CHECK_FALSE(worldfile::writeLightManifest(p.string(), { l }));
    std::ifstream in2(p, std::ios::binary);
    const std::string after2((std::istreambuf_iterator<char>(in2)),
                             std::istreambuf_iterator<char>());
    CHECK(after2 == noColon);
    CHECK_FALSE(fs::exists(fs::path(p.string() + ".tmp")));

    // A manifest with no top-level object at all is equally unrewritable.
    {
        std::ofstream out(p);
        out << R"(not json at all)";
    }
    CHECK_FALSE(worldfile::writeLightManifest(p.string(), { l }));
    std::ifstream in3(p, std::ios::binary);
    const std::string after3((std::istreambuf_iterator<char>(in3)),
                             std::istreambuf_iterator<char>());
    CHECK(after3 == "not json at all");
    CHECK_FALSE(fs::exists(fs::path(p.string() + ".tmp")));

    // A well-formed manifest still works, so the guard is not simply refusing
    // everything: scanTopLevel's success exit is the closing '}'.
    {
        std::ofstream out(p);
        out << R"({ "version": 1, "layers": [], "textures": [] })";
    }
    CHECK(worldfile::writeLightManifest(p.string(), { l }));
    std::vector<worldfile::LightSource> back;
    REQUIRE(worldfile::loadLightManifest(p.string(), back));
    REQUIRE(back.size() == 1);
    CHECK(back[0].pos.z == doctest::Approx(3.0f));

    fs::remove_all(dir);
}

