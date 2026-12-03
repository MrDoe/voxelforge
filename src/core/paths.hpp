#pragma once
#include <cstdlib>

// Build-time locations that need a runtime escape hatch. The Android port
// extracts shaders and the shared asset library into app-private storage, a
// path only known once the process starts; it sets these two variables before
// App is constructed. Desktop builds have neither variable set, so they keep
// the compiled-in defaults byte-for-byte.
namespace vf {

inline const char* shaderDir()
{
#ifdef VOXELFORGE_SHADER_DIR
    const char* fallback = VOXELFORGE_SHADER_DIR;
#else
    const char* fallback = "build/shaders";
#endif
    if (const char* e = std::getenv("VOXELFORGE_SHADER_DIR"); e && *e)
        return e;
    return fallback;
}

inline const char* assetDir()
{
#ifdef VOXELFORGE_ASSET_DIR
    const char* fallback = VOXELFORGE_ASSET_DIR;
#else
    const char* fallback = "assets";
#endif
    if (const char* e = std::getenv("VOXELFORGE_ASSET_DIR"); e && *e)
        return e;
    return fallback;
}

} // namespace vf
