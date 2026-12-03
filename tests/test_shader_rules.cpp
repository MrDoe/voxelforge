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
