#pragma once

// The command line: the render mode, the headless capture modes, and the
// view list a --shotlist run walks under a single world load.

#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace vf {
namespace app {

// One camera view of a headless render. A --shotlist file holds one per line
// ("path x y z tx ty tz"); the app loads the world once and walks the list,
// so a test with N views pays the ~13 s world load a single time.
struct ShotSpec {
    std::string path;
    float camx=0,camy=0,camz=0,tx=0,ty=0,tz=0;
};

struct Args {
    bool selftest = false;
    int smokeFrames = 0;
    int width = 1600, height = 900;
    // Animation studio mode.
    bool anim = false;
    std::string animLayer;   // micro/<name>.vxw
    std::string animClip;    // path to a .anim file
    float animClipTime = -1.f;   // pinned clip time (-1 = live)
    bool animWorld = false;  // open studio over the live hamlet
    std::string animLights;  // studio lamps file (default: next to the layer)
    // Studio reference compare (--anim-ref*): a photograph to compare the
    // target against, its fit camera preset, and how it is composed.
    std::string animRef;        // the reference picture (png/jpg)
    std::string animRefCam;     // fit camera preset name (front/left/right/short)
    std::string animRefCams;    // camera fit JSON (default tools/sophia_face/fit.json)
    std::string animRefMode;    // off | overlay | diff | wipe | match
    float animRefAlpha = -1.f;  // overlay opacity (-1 = leave)
    float animRefWipe = -1.f;   // wipe split fraction
    float animRefMix = -1.f;    // photo projected onto the mesh (0..1)
    float animRefGain = -1.f;   // difference gain
    float animRefScale = -1.f;  // close-up crop scale (picture -> frame pixels)
    glm::vec2 animRefOffset { 0.f }; // close-up crop offset in frame pixels
    bool animRefOffSet = false;
    glm::vec4 animRefRegion { 0.f }; // compare only inside this picture sub-rect
    bool animRefRegionSet = false;
    std::string animRefOut;     // PNG output (implies a headless shot)
    std::string shot;    // dump one frame to PPM and exit
    std::vector<ShotSpec> shots; // --shotlist: one load, N cameras
    float camx=0,camy=0,camz=0,tx=0,ty=0,tz=0;
    bool camSet=false;
    float sunElev=34.0f, sunAzim=238.0f; // golden-hour: long visible shadows
    bool sunSet=false;
    float animTime=0.0f;
    int tonemap = 2;    // AgX look: 0=Default 1=Golden 2=Punchy
    std::string mode = "splat"; // primary renderer: "splat" | "svo" (reference) | "3dgs" | "hybrid"
    bool probeSet=false;
    glm::vec3 probe { 0.f };
    // --probe-surfel X Y Z (LATTICE cell): list the splats that make up that
    // cell with their stable ids and the floating-splat verdict.
    bool probeSurfelSet=false;
    glm::ivec3 probeSurfel { 0, 0, 0 };
    std::string llmUrl = "http://127.0.0.1:11434";
    std::string llmModel = "gemma4:12b";
    // --scenery NAME: run this one launch against that scenery folder.
    // Overrides the last-used pointer WITHOUT writing it (a CLI run is not
    // a switch; the interactive app keeps its own memory).
    std::string scenery;
    // --game: play the scenery's game.json (first person) instead of editing.
    // --new-game: set the current save slot aside and start over (implies
    // --game).
    bool game = false;
    bool newGame = false;
    // --windowed keeps the game in a window; an explicit --width/--height does
    // too.
    bool windowed = false;
};

Args parseArgs(int argc, char** argv);

} // namespace app
} // namespace vf
