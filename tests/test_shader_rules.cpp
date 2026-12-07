// Rules the shaders must keep because desktop drivers hide the breakage.
#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <regex>
#include <string>

TEST_CASE("shaders: no large constant table at file scope")
{
    // A phone GPU compiler (Adreno 810) copies such a table into per-pixel
    // memory on every indexed read: the material palette cost 60 ms a frame.
    // Put tables in a uniform buffer instead.
    const std::regex table(R"(^const\s+\w+\s+\w+\[(\d+)\])");
    int files = 0;
    for (const auto& e : std::filesystem::directory_iterator(VF_SOURCE_DIR "/shaders")) {
        std::ifstream in(e.path());
        std::string line;
        std::smatch m;
        ++files;
        while (std::getline(in, line))
            if (std::regex_search(line, m, table))
                CHECK_MESSAGE(std::stoi(m[1]) < 8,
                              e.path().filename().string() << ": " << line);
    }
    CHECK(files > 10);
}

TEST_CASE("shaders: the relight pass leaves the camera fields of the voxel walk at zero")
{
    // common_svo.glsl merges far octree nodes into solid blocks according to
    // pc.a (field of view over screen height). A compute pass that borrows pc.a
    // for something else turns every sun ray into a hit.
    auto text = [](const char* path) {
        std::ifstream in(path);
        REQUIRE(in.good());
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const std::string pass = text(VF_SOURCE_DIR "/src/render/relight_pass.cpp");
    const std::string shader = text(VF_SOURCE_DIR "/shaders/sun_relight.comp");
    CHECK(pass.find("p.a = glm::vec4(0.f);") != std::string::npos);
    CHECK(shader.find("pc.a.") == std::string::npos);
}

TEST_CASE("shaders: the relight pass stores a mesh corner's sun as the CPU does")
{
    // micro_mesh.hpp meshVertexSun: 1 + 0..254 in the top byte, 0 = none baked.
    // Corners without a baked sun (animals) must stay without one.
    std::ifstream in(VF_SOURCE_DIR "/shaders/sun_relight.comp");
    const std::string shader(std::istreambuf_iterator<char>(in), {});
    CHECK(shader.find("if ((word >> 24) == 0u)") != std::string::npos);
    CHECK(shader.find("1u + uint(clamp(lit, 0.0, 1.0) * 254.0 + 0.5)") != std::string::npos);
}

TEST_CASE("shaders: the micro world limit agrees across the pass, the table and the world mask")
{
    // A world number past the end of the bit mask in micro_shade.glsl indexes
    // out of bounds, which a desktop driver does not report.
    auto text = [](const char* path) {
        std::ifstream in(path);
        REQUIRE(in.good());
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    std::smatch m;
    const std::string pass = text(VF_SOURCE_DIR "/src/render/micro_svo_pass.cpp");
    const std::string rig = text(VF_SOURCE_DIR "/shaders/micro_rig.glsl");
    const std::string shade = text(VF_SOURCE_DIR "/shaders/micro_shade.glsl");
    REQUIRE(std::regex_search(pass, m, std::regex(R"(kMicroMaxWorlds = (\d+);)")));
    const int worlds = std::stoi(m[1]);
    REQUIRE(std::regex_search(rig, m, std::regex(R"(MAX_MICRO_WORLDS = (\d+);)")));
    CHECK(std::stoi(m[1]) == worlds);
    REQUIRE(std::regex_search(rig, m, std::regex(R"(MicroWorld uWorlds\[(\d+)\])")));
    CHECK(std::stoi(m[1]) == worlds);
    REQUIRE(std::regex_search(shade, m, std::regex(R"(uint gMicroMask\[(\d+)\])")));
    CHECK(std::stoi(m[1]) * 32 >= worlds);
}

TEST_CASE("shaders: a micro object's place in the dense field travels as bits, not as a float")
{
    // 112 million cells on the island: a float counts in steps of 8 there, and the
    // objects at the back of the list read their distance field shifted.
    auto text = [](const char* path) {
        std::ifstream in(path);
        REQUIRE(in.good());
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const std::string pass = text(VF_SOURCE_DIR "/src/render/micro_svo_pass.cpp");
    const std::string shade = text(VF_SOURCE_DIR "/shaders/micro_shade.glsl");
    CHECK(pass.find("row.lo[3] = std::bit_cast<float>(uint32_t(field.size()) + 0x40000000u);") !=
          std::string::npos);
    CHECK(shade.find("floatBitsToUint(wt.uWorlds[w].lo.w) - 0x40000000u") != std::string::npos);
}
