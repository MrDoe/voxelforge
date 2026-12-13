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

struct ToolResult {
    std::string text;
    bool isError = false;
};

struct Server; // forward decl: quickEditTool dispatches through callTool
ToolResult callTool(Server& srv, const std::string& name, std::string args);
std::string toolSchemas();

struct Server {
    voxel::EditableWorld editable{ voxel::scenery::root() };
    std::string m_worldSig; // mtime+size of world.json + ai_edits.vxw
    std::mutex m_loadMtx; // guards the world/editable reload

    void init();
    void shutdown();
    std::string worldSignature() const;
    void refreshIfChanged();
    ToolResult listLayers();
    ToolResult enableLayer(const std::string& args);
    voxel::LayeredWorld& world();
    ToolResult probe(const std::string& args);
    ToolResult ground(const std::string& args);
    ToolResult surfaceScan(const std::string& args);
    bool resolveAnchor(const std::string& args, glm::ivec3& out, std::string& err);
    ToolResult addShape(const std::string& tool, const std::string& args);
    ToolResult addVoxels(const std::string& args);
    ToolResult writeObject(const std::string& args);
    ToolResult readObject(const std::string& args);
    ToolResult deleteObject(const std::string& args);
    ToolResult clipKey(const std::string& args);
    ToolResult diffShots(const std::string& args);
    bool parseCellArg(const std::string& args, int cell[3], std::string& err) const;
    int materialFilter(const std::string& args) const;
    bool parseSelector(const std::string& args, int matFilter,
                       std::vector<voxel::selector::Spec>& specs,
                       std::string& err) const;

    // Read the persisted store overlay WITHOUT applying it. Only the chunk
    // list and edit AABBs are needed to answer "is this cell store-edited?".
    struct OverlayInfo {
        bool present = false;
        size_t bytes = 0;
        std::vector<std::pair<int, std::array<int, 6>>> chunks;
    };
    OverlayInfo readOverlayInfo() const;
    bool cellStoreEdited(const OverlayInfo& info, const int cell[3]) const;
    ToolResult describeCell(const std::string& args);
    ToolResult paintCells(const std::string& args);
    ToolResult transformLayer(const std::string& args);
    ToolResult placeCopy(const std::string& args);
    ToolResult buildPath(const std::string& args);
    ToolResult buildTree(const std::string& args);
    std::string intentsPath() const;
    std::string resultsPath() const;
    std::string nextIntentId();
    ToolResult postIntent(const char* tool, const std::string& args,
                          int waitMs = 0);
    ToolResult readResult(const char* tool, const std::string& args);
    ToolResult stampTool(const std::string& args);
    ToolResult viewTool(const std::string& tool, const std::string& args);
    ToolResult quickEditTool(const std::string& args);
    ToolResult digCaveTool(const std::string& args);
    ToolResult snapshotLayer(const std::string& args, bool restore);
    ToolResult deleteVoxels(const std::string& args);
    ToolResult deleteEdits(const std::string& args);
    ToolResult importMesh(const std::string& args);
    int findLayerIndex(const std::string& nameOrFile);
    std::string manifestPath() const;
    static bool safeLayerRel(const std::string& rel);
    ToolResult getLayer(const std::string& args);
    ToolResult setLayerTransform(const std::string& args);
    ToolResult setLayerBehaviour(const std::string& args);
    ToolResult listMaterials();
    ToolResult listTextures();
    ToolResult listModels();
    ToolResult listMicro();
    ToolResult worldInfo();
    ToolResult layerStats(const std::string& args);
    ToolResult duplicateLayer(const std::string& args);
    ToolResult renameLayer(const std::string& args);
    ToolResult deleteLayer(const std::string& args);
    ToolResult listLights();
    ToolResult addLight(const std::string& /*args*/);
    ToolResult removeLight(const std::string& args);
    ToolResult setTextureBindingTool(const std::string& args);
    ToolResult getUi();
    ToolResult cameraPoseTool(const std::string& args);
    ToolResult setUi(const std::string& args);
    ToolResult setSun(const std::string& args);
    ToolResult listSceneries();
    ToolResult setScenery(const std::string& args);
    ToolResult recolorLayer(const std::string& args);
    ToolResult updateLight(const std::string& /*args*/);
    void reloadWorld();
    ToolResult reloadWorldTool(const std::string& /*args*/);
    ToolResult captureScreen(const std::string& args);
    ToolResult regionStats(const std::string& args);
    ToolResult willPersist(const std::string& args);
    ToolResult isConnectedToAir(const std::string& args);
    ToolResult renderShot(const std::string& args);
    ToolResult inspectLayer(const std::string& args);
    ToolResult probeRegion(const std::string& args);
    ToolResult inspectRig(const std::string& args);
    ToolResult setPose(const std::string& args);
    ToolResult furStats(const std::string& /*args*/);
};
