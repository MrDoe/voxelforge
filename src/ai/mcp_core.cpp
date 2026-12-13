#include "ai/mcp_server.hpp"
#include "ai/mcp_internal.hpp"

using namespace mcp_detail;


    void Server::init() {
        // No eager warm thread: the mcp_view_check gate requires the FIRST
        // tool call (help) to be instant (<2 s) with no world build. Starting
        // a build at init saturates CPU during the JSON-RPC handshake and
        // made help take 4 s. The field is built lazily on the first tool that
        // actually needs it (positive field-tool list in callTool) - the
        // skip-list is the latency win; the warm thread was a regression.
        editable.load();
    }


    void Server::shutdown() {} // no background thread to join



    // A long-lived vf_mcp process must not answer probe/ground from a world
    // snapshot from before an agent turn or an UNDO. The signature changes
    // whenever the app/agent rewrites authored files; reload both caches.
    std::string Server::worldSignature() const {
        std::ostringstream o;
        for (const char* f : { "world.json", "ai_edits.vxw" }) {
            const std::string p = voxel::scenery::root() + "/" + f;
            std::error_code ec;
            o << std::filesystem::last_write_time(p, ec).time_since_epoch().count()
              << ":" << std::filesystem::file_size(p, ec) << ";";
        }
        return o.str();
    }


    void Server::refreshIfChanged() {
        std::lock_guard<std::mutex> lk(m_loadMtx);
        const std::string sig = worldSignature();
        if (sig == m_worldSig)
            return;
        world().load(voxel::scenery::root() + "/world.json");
        editable.load();
        m_worldSig = sig;
    }



    // Accessor only: refreshIfChanged() owns the single load. Loading here too
    // made the first tool call of a fresh vf_mcp process build LayeredWorld
    // twice (static init + explicit reload), ~7 s instead of ~5 s.
    voxel::LayeredWorld& Server::world() {
        static voxel::LayeredWorld w;
        return w;
    }


std::string toolSchemas()
{
    // hand-written inputSchema objects (JSON Schema subset)
    auto obj = [](const std::string& props) {
        return "{\"type\":\"object\",\"properties\":{" + props + "}}";
    };
    std::string t = R"( {"tools":[)";
    auto entry = [&](const char* name, const char* desc, const std::string& schema,
                     bool last) {
        t += std::string("{\"name\":") + jstr(name) + ",\"description\":" +
             jstr(desc) + ",\"inputSchema\":" + schema + "}" + (last ? "" : ",");
    };
    entry("list_layers", "List all voxelforge layers with enabled state", obj(""), false);
    entry("enable_layer", "Enable/disable a named layer",
          obj(jstr("layer") + ":{\"type\":\"string\"}," + jstr("enabled") +
                  ":{\"type\":\"boolean\"}"),
          false);
    entry("probe", "Signed distance + material at a world point (meters)",
          obj(jstr("x") + ":{\"type\":\"number\"}," + jstr("y") +
                  ":{\"type\":\"number\"}," + jstr("z") + ":{\"type\":\"number\"}"),
          false);
    entry("ground", "Terrain height and suggested anchor cell at [x,z]",
          obj(jstr("x") + ":{\"type\":\"number\"}," + jstr("z") +
                  ":{\"type\":\"number\"}"),
          false);
    std::string anchorSchema = jstr("anchor") +
        ":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
        "\"ground\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
        "\"material\":{\"type\":\"integer\"}";
    entry("add_box", "Add a box; anchor=bottom-center lattice cell or ground=[x,z]; "
                     "size in voxels (10 = 1m)",
          obj(anchorSchema + "," + jstr("size") +
                  ":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}"),
          false);
    entry("add_cylinder",
          "Add a vertical cylinder (radius/height in meters); optional "
          "rgb:[r,g,b] / refl / rough override the palette colour/response.",
          obj(anchorSchema + ",\"radius\":{\"type\":\"number\"},"
              "\"height\":{\"type\":\"number\"}"), false);
    entry("add_ellipsoid",
          "Add an ellipsoid/boulder (radius meters); optional rgb:[r,g,b] / "
          "refl / rough override the palette colour/response.",
          obj(anchorSchema + ",\"radius\":{\"type\":\"array\","
              "\"items\":{\"type\":\"number\"}}"), false);
    entry("add_stamp", "Add literal 0.1m voxel art relative to anchor",
          obj(anchorSchema + ",\"cells\":{\"type\":\"array\"}"), false);
    std::string cellSchema =
        "\"cells\":{\"type\":\"array\",\"items\":{\"type\":\"object\"}}";
    entry("add_voxels",
          "Add an arbitrary voxel shape from explicit cells relative to the "
          "anchor/ground. Each cell: {dx,dy,dz,mat?,r?,g?,b?,refl?,rough?,tex?} "
          "(omit r,g,b to use the material palette; tex = optional texture "
          "atlas layer 1..255 overriding the material's slot). Optional "
          "name/layer writes to a standalone named object layer instead of "
          "ai_edits (addressable + removable).",
          obj(anchorSchema + "," + cellSchema +
                  ",\"name\":{\"type\":\"string\"},"
                  "\"layer\":{\"type\":\"string\"}"),
          false);
    std::string voxSchema =
        "\"voxels\":{\"type\":\"array\",\"items\":{\"type\":\"object\"}}";
    std::string shapeSchema =
        "\"shapes\":{\"type\":\"array\",\"items\":{\"type\":\"object\"}}";
    entry("write_object",
          "Create or overwrite a named standalone object layer (.vxw). Two "
          "ways: (1) composed of primitives via shapes:[{type:\"box|ellipsoid|"
          "cylinder\", at:[dx,dy,dz] relative to anchor/ground, size:[sx,sy,sz] "
          "voxels OR radii:[rx,ry,rz] m OR radius/height m, mat?, rgb?:[r,g,b], "
          "refl?,rough?},...] - the easy path for creatures/structures; (2) raw "
          "absolute voxels:[{x,y,z,mat?,r?,g?,b?,refl?,rough?,tex?}]. Registers "
          "+ enables in world.json so the app hot-reloads. Modify by "
          "read_object -> edit -> write_object.",
          obj(jstr("name") + ":{\"type\":\"string\"}," + anchorSchema + "," +
                  voxSchema + "," + shapeSchema),
          false);
    entry("read_object",
          "Dump an existing object layer's voxels (absolute x,y,z + material + "
          "colour/response) plus an AABB/size summary so proportions can be "
          "checked on the CPU before rendering. The read-modify-write loop for "
          "modifying an object.",
          obj(jstr("name") + ":{\"type\":\"string\"}"), false);
    entry("delete_object",
          "Remove a named object layer file + its manifest entry (never "
          "landscape/packed).",
          obj(jstr("name") + ":{\"type\":\"string\"}"), false);
    entry("delete_voxels",
          "Surgically delete CELLS from an existing layer (one tree, a region, "
          "or a connected component) without deleting the layer file. Select "
          "with box:[x0,y0,z0,x1,y1,z1] inclusive lattice cells (or min/max), "
          "or anchor:[x,y,z] + radius:<metres> / component:true. Optional "
          "mat/from/material filter and connectivity:26. dry_run:true reports "
          "the selection without writing. Refuses landscape/packed/ai_edits "
          "and a selection covering the whole layer; writes atomically but is "
          "NOT undoable.",
          obj(jstr("layer") + ":{\"type\":\"string\"},"
              "\"box\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"min\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"max\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"anchor\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"radius\":{\"type\":\"number\"},"
              "\"component\":{\"type\":\"boolean\"},"
              "\"connectivity\":{\"type\":\"integer\"},"
              "\"mat\":{\"type\":\"integer\"},\"from\":{\"type\":\"integer\"},"
              "\"dry_run\":{\"type\":\"boolean\"}"),
          false);
    entry("import_mesh",
          "Convert an STL or OBJ mesh file into a voxel object layer (solid "
          "fill on the 0.1m lattice; the app hot-reloads it). Args: "
          "\"file\" (path, .stl/.obj; resolved relative to CWD or assets/), "
          "\"name\" (layer to create/overwrite), \"anchor\":[x,y,z] lattice "
          "cells or \"ground\":[x,z] for the bottom-center, then options: "
          "\"scale\" (model units per metre; STL from CAD is usually 0.001) "
          "OR \"fit\" (uniform scale so the longest side = this many metres), "
          "\"rotY\" degrees, \"swapYz\" true for a Z-up model, \"flip\" true "
          "for reversed winding, \"shell\" true for a thin shell instead of "
          "solid fill, \"mat\" palette id 0..20 for STL / untextured faces. "
          "OBJ MTL Kd colours map to the nearest palette material.",
          obj(jstr("file") + ":{\"type\":\"string\"}," + jstr("name") +
                  ":{\"type\":\"string\"}," + anchorSchema +
                  ",\"mat\":{\"type\":\"integer\"},"
                  "\"scale\":{\"type\":\"number\"},"
                  "\"fit\":{\"type\":\"number\"},"
                  "\"rotY\":{\"type\":\"number\"},"
                  "\"swapYz\":{\"type\":\"boolean\"},"
                  "\"flip\":{\"type\":\"boolean\"},"
                  "\"shell\":{\"type\":\"boolean\"}"),
          false);
    entry("clear_edits", "Remove all session edits (clears ai_edits.vxw)", obj(""), false);
    entry("get_layer", "Detailed info about one layer (file, role, name, enabled, pos, rot, scale, behaviour, voxel count)",
          obj(jstr("layer") + ":{\"type\":\"string\"}"), false);
    entry("set_layer_transform",
          "Set a layer's placement: pos:[x,y,z] (metres), rot/rotX/rotZ (degrees, or yaw/pitch/roll), scale. Only provided fields change.",
          obj(jstr("layer") + ":{\"type\":\"string\"}," +
              jstr("pos") + ":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"rot\":{\"type\":\"number\"},\"rotX\":{\"type\":\"number\"},"
              "\"rotZ\":{\"type\":\"number\"},\"scale\":{\"type\":\"number\"},"
              "\"yaw\":{\"type\":\"number\"},\"pitch\":{\"type\":\"number\"},"
              "\"roll\":{\"type\":\"number\"}"), false);
    entry("set_layer_behaviour",
          "Set behaviour (\"\"/\"grazer\") and/or a command (\"walk\"/\"run\"/\"graze\"/\"stop\"/\"auto\") on a micro layer",
          obj(jstr("layer") + ":{\"type\":\"string\"}," + jstr("behaviour") + ":{\"type\":\"string\"}," +
              jstr("command") + ":{\"type\":\"string\"}"),
          false);
    entry("list_materials", "List the palette materials: id, name, rgb, reflectivity, roughness, emissive", obj(""), false);
    entry("list_textures", "List texture files in assets/textures and current material bindings", obj(""), false);
    entry("list_models", "List STL/OBJ mesh files in assets/models", obj(""), false);
    entry("list_micro", "List micro-voxel object layers (role micro) with placement", obj(""), false);
    entry("world_info", "World constants: size, voxel size, water level, grid, materials, max lights", obj(""), false);
    entry("layer_stats", "AABB + voxel count for a layer file",
          obj(jstr("layer") + ":{\"type\":\"string\"}"), false);
    entry("duplicate_layer", "Copy a layer .vxw to a new name (registered, disabled by default)",
          obj(jstr("source") + ":{\"type\":\"string\"}," + jstr("name") + ":{\"type\":\"string\"}"),
          false);
    entry("rename_layer", "Rename a layer (file + manifest entry)",
          obj(jstr("layer") + ":{\"type\":\"string\"}," + jstr("new_name") + ":{\"type\":\"string\"}"),
          false);
    entry("delete_layer", "Delete a non-protected layer (file + manifest entry)",
          obj(jstr("layer") + ":{\"type\":\"string\"}"), false);
    entry("list_lights", "List legacy authored point lights (ignored by the renderer)", obj(""), false);
    entry("add_light", "Disabled: use visible emissive geometry/materials or sun/moon",
          obj(jstr("pos") + ":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"color\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"radius\":{\"type\":\"number\"},\"intensity\":{\"type\":\"number\"},"
              "\"follow\":{\"type\":\"string\"}"), false);
    entry("remove_light", "Remove a point light by index",
          obj(jstr("index") + ":{\"type\":\"integer\"}"), false);
    entry("set_texture", "Bind a texture file to a material (empty file = palette fallback)",
          obj(jstr("mat") + ":{\"type\":\"integer\"}," + jstr("file") + ":{\"type\":\"string\"},"
              "\"scale\":{\"type\":\"number\"},\"emissive\":{\"type\":\"integer\"},"
              "\"emissiveScale\":{\"type\":\"number\"}"), false);
    entry("inspect_layer", "Detailed layer inspection: bbox, voxel count, material histogram",
          obj(jstr("layer") + ":{\"type\":\"string\"}"), false);
    entry("probe_region", "Count solid/air cells + material histogram in a lattice box",
          obj(jstr("min") + ":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              + jstr("max") + ":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"x0\":{\"type\":\"integer\"},\"y0\":{\"type\":\"integer\"},"
              "\"z0\":{\"type\":\"integer\"},\"x1\":{\"type\":\"integer\"},"
              "\"y1\":{\"type\":\"integer\"},\"z1\":{\"type\":\"integer\"}"), false);
    entry("reload_world", "Reload the cached world field from world.json", obj(""), false);
    entry("render_shot",
          "Headless render: camera + resolution -> image path (PPM). Runs the voxelforge binary.",
          obj(jstr("out") + ":{\"type\":\"string\"}," +
              jstr("cam") + ":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"width\":{\"type\":\"integer\"},\"height\":{\"type\":\"integer\"},"
              "\"mode\":{\"type\":\"string\"},\"animtime\":{\"type\":\"number\"},"
              "\"sun\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}}"), false);
    entry("inspect_rig", "Derive and report the skeleton (bones, roles, parents, segments) of a micro layer",
          obj(jstr("layer") + ":{\"type\":\"string\"}"), false);
    entry("set_pose", "Set a static rigged pose on a micro layer: pose:[bone,rx,ry,rz,...] (degrees, flat)",
          obj(jstr("layer") + ":{\"type\":\"string\"}," + jstr("pose") +
              ":{\"type\":\"array\",\"items\":{\"type\":\"number\"}}"), false);
    entry("fur_stats", "Dump fur card counts per micro object (from .opencode/fur_stats.json)", obj(""), false);
    entry("get_ui", "Read persisted UI settings (world.json ui block + authored sun)", obj(""), false);
    entry("camera_pose",
          "Read the LIVE camera from the running app: pos, yaw/pitch (degrees), "
          "forward vector. Inline answer when a live window is present; "
          "otherwise a queued id for edit_result. Use after set_ui(camPos/"
          "camTarget) to prove the view actually landed and where it points.",
          obj(""), false);
    entry("set_ui",
          "Patch sidebar UI settings: any of renderFlags, backend, motionBlur, dof, "
          "linearFx, autoExposure, exposure, tonemapLook, skyHdrGain, ssaoStrength, ssaoRadius, ssaoBlur, "
          "ssaoDebug, splatRadius, edgeBlend, edgeShrink, edgeFill, edgeBridgeSize, cornerFill, "
          "lightBudget, lightK, camSpeed, camPos, camYaw, camPitch, camTarget:[x,y,z] "
          "(look-at POINT in metres; wins over camYaw/camPitch), furEnabled, furPerCell, "
          "furLength, furWidth, furCurl, furCycles, furTilt, furSss, brushMode, brushWidth, "
          "brushDepth, brushMaterial, smoothStrength, falloffCurve, smoothPreserveVolume, scenery. "
          "Raw camYaw/camPitch are DEGREES in the app's convention (yaw 0 = +X, "
          "positive yaw toward +Z) - use camTarget to aim by a point instead. "
          "Only provided keys change; the app hot-applies within ~1 s. "
          "Verify with camera_pose.",
          obj("\"renderFlags\":{\"type\":\"integer\"}," + jstr("backend") +
              ":{\"type\":\"string\"},"
              "\"motionBlur\":{\"type\":\"integer\"},\"dof\":{\"type\":\"integer\"},"
              "\"linearFx\":{\"type\":\"integer\"},\"autoExposure\":{\"type\":\"integer\"},"
              "\"exposure\":{\"type\":\"number\"},\"tonemapLook\":{\"type\":\"integer\"},\"skyHdrGain\":{\"type\":\"number\"},"
              "\"ssaoStrength\":{\"type\":\"number\"},\"ssaoRadius\":{\"type\":\"number\"},"
              "\"ssaoBlur\":{\"type\":\"integer\"},\"ssaoDebug\":{\"type\":\"integer\"},"
              "\"splatRadius\":{\"type\":\"number\"},\"edgeBlend\":{\"type\":\"number\"},"
              "\"edgeShrink\":{\"type\":\"number\"},\"edgeFill\":{\"type\":\"integer\"},"
              "\"edgeBridgeSize\":{\"type\":\"number\"},\"cornerFill\":{\"type\":\"integer\"},"
              "\"lightBudget\":{\"type\":\"integer\"},\"lightK\":{\"type\":\"integer\"},"
              "\"camSpeed\":{\"type\":\"number\"}," + jstr("camPos") +
              ":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"camYaw\":{\"type\":\"number\"},\"camPitch\":{\"type\":\"number\"}," +
              jstr("camTarget") +
              ":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"furEnabled\":{\"type\":\"integer\"},\"furPerCell\":{\"type\":\"integer\"},"
              "\"furLength\":{\"type\":\"number\"},\"furWidth\":{\"type\":\"number\"},"
              "\"furCurl\":{\"type\":\"number\"},\"furCycles\":{\"type\":\"number\"},"
              "\"furTilt\":{\"type\":\"number\"},\"furSss\":{\"type\":\"number\"}," +
              jstr("brushMode") + ":{\"type\":\"string\"},"
              "\"brushWidth\":{\"type\":\"integer\"},\"brushDepth\":{\"type\":\"integer\"},"
              "\"brushMaterial\":{\"type\":\"integer\"},\"smoothStrength\":{\"type\":\"number\"}," +
              jstr("falloffCurve") + ":{\"type\":\"string\"},"
              "\"smoothPreserveVolume\":{\"type\":\"integer\"},"
              "\"uiFontScale\":{\"type\":\"number\"}," + jstr("scenery") +
              ":{\"type\":\"string\"}"),
          false);
    entry("set_sun", "Author the scene sun: elev/azim degrees toward the sun (day 34/238, night -30/96)",
          obj("\"elev\":{\"type\":\"number\"},\"azim\":{\"type\":\"number\"}"), false);
    entry("list_sceneries", "List scenery folders and mark the active one", obj(""), false);
    entry("set_scenery", "Switch the live app to another scenery",
          obj(jstr("scenery") + ":{\"type\":\"string\"}"), false);
    entry("recolor_layer",
          "Alter an existing layer's cells: mat (optional from-filter), r/g/b/refl/rough, and "
          "tex (per-cell atlas slot: 0 clears the override, 1..255 binds a slot). Rewrites the "
          ".vxw; the app hot-reloads.",
          obj(jstr("layer") + ":{\"type\":\"string\"}," + jstr("mat") +
              ":{\"type\":\"integer\"},\"from\":{\"type\":\"integer\"},"
              "\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},"
              "\"b\":{\"type\":\"integer\"},\"refl\":{\"type\":\"integer\"},"
              "\"rough\":{\"type\":\"integer\"},\"tex\":{\"type\":\"integer\"}"), false);
    entry("update_light",
          "Disabled: authored point lights are ignored; use visible emissive geometry/materials or sun/moon",
          obj(jstr("index") + ":{\"type\":\"integer\"}," + jstr("pos") +
              ":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"color\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"radius\":{\"type\":\"number\"},\"intensity\":{\"type\":\"number\"}," +
              jstr("follow") + ":{\"type\":\"string\"}"), false);
    entry("describe",
          "One-call entry point: owner layer / terrain, material, store-edited flag, "
          "component bounds + histogram, and which edit lane to use. Accepts "
          "cell:[x,y,z] or x/y/z in metres.",
          obj(jstr("cell") + ":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},"
              "\"z\":{\"type\":\"number\"}"), false);
    entry("paint",
          "Region-scoped recolor using the shared selector (box / min+max / "
          "anchor+radius / anchor+component, optional mat filter). dry_run prints "
          "bounds + a before/after histogram. Never creates geometry.",
          obj(jstr("layer") + ":{\"type\":\"string\"},"
              "\"box\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"min\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"max\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"anchor\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"radius\":{\"type\":\"number\"},\"component\":{\"type\":\"boolean\"},"
              "\"connectivity\":{\"type\":\"integer\"},\"mat\":{\"type\":\"integer\"},"
              "\"r\":{\"type\":\"integer\"},\"g\":{\"type\":\"integer\"},"
              "\"b\":{\"type\":\"integer\"},\"refl\":{\"type\":\"integer\"},"
              "\"rough\":{\"type\":\"integer\"},\"tex\":{\"type\":\"integer\"},"
              "\"dry_run\":{\"type\":\"boolean\"}"), false);
    entry("stamp",
          "Store-lane edit on terrain OR objects: mode carve|add|delete|paint|smooth "
          "at a cell, with diameter/depth/mat/strength. Posts an intent that the "
          "running app executes through the SAME code path as the GUI brush "
          "(undo+surfels+height/water+overlay for free). Returns an id; use "
          "stamp_result for the engine report.",
          obj(jstr("mode") + ":{\"type\":\"string\"},"
              "\"cell\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},"
              "\"z\":{\"type\":\"number\"},\"diameter\":{\"type\":\"number\"},"
              "\"depth\":{\"type\":\"number\"},\"mat\":{\"type\":\"integer\"},"
              "\"strength\":{\"type\":\"number\"},\"box_scope\":{\"type\":\"array\","
              "\"items\":{\"type\":\"integer\"}}"), false);
    entry("stamp_result", "Fetch the engine's instrument report for a queued stamp id.",
          obj(jstr("id") + ":{\"type\":\"string\"}"), false);
    // ---- view / edit tools: a click into the live view -------------------
    std::string viewTarget = jstr("screen") +
        ":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
        "\"cell\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
        "\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},"
        "\"z\":{\"type\":\"number\"}";
    entry("dig_cave",
          "FAST PATH: dig a natural cave at the selected voxel in ONE call. "
          "Posts a store-lane intent; the running App composes mouth, tunnel, "
          "chamber and optional dripstone through the GUI brush's own paths "
          "as one undoable stroke. No inspection, .vxw rewrite or hot-reload. "
          "Returns the engine cell/chunk report inline; if no app responds "
          "within 2 s the id remains queued for edit_result. Args: target "
          "screen:[x,y] logical pixels / cell:[x,y,z] / x,y,z metres, "
          "radius 0.3..2.5 m (default 1), depth 0.5..10 m (default 3), "
          "style dripstone|plain (default dripstone).",
          obj(viewTarget + ",\"radius\":{\"type\":\"number\"},"
              "\"depth\":{\"type\":\"number\"},\"style\":{\"type\":\"string\"}"),
          false);
    entry("view_pick",
          "Click into the live VIEW at logical window pixels screen:[x,y] (or "
          "a cell/world point) and report what the app's real pick path hits: "
          "cell, world position, material, owning layer and distance. Use a "
          "screenshot from capture_screen/render_shot to choose the pixel. "
          "Returns an id; use edit_result for the report.",
          obj(viewTarget), false);
    entry("view_click",
          "Click into the live VIEW at screen:[x,y] (or cell/xyz) and use an "
          "edit tool directly, through the same paths the GUI brush and Apply "
          "buttons use. mode: carve|add|delete|paint|smooth (cell brushes: "
          "diameter/depth/strength/mat/box_scope), rotate (yaw/pitch/roll "
          "degrees) or move (dx/dy/dz metres) on the object under the click, "
          "select (activate that object), with commit:false to stage a "
          "preview instead of writing the manifest. Returns an id; use "
          "edit_result for the instrument report.",
          obj(viewTarget + "," + jstr("mode") + ":{\"type\":\"string\"},"
              "\"layer\":{\"type\":\"string\"},\"diameter\":{\"type\":\"number\"},"
              "\"depth\":{\"type\":\"number\"},\"strength\":{\"type\":\"number\"},"
              "\"mat\":{\"type\":\"integer\"},\"yaw\":{\"type\":\"number\"},"
              "\"pitch\":{\"type\":\"number\"},\"roll\":{\"type\":\"number\"},"
              "\"dx\":{\"type\":\"number\"},\"dy\":{\"type\":\"number\"},"
              "\"dz\":{\"type\":\"number\"},\"commit\":{\"type\":\"boolean\"},"
              "\"box_scope\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}"),
          false);
    entry("view_undo",
          "Undo the last live-edit stroke in the running app (the same stack "
          "as the sidebar's Undo / Ctrl+Z). Returns an id; use edit_result.",
          obj(""), false);
    entry("view_clear",
          "Clear ALL live edits in the running app, including its overlay file "
          "(the same irreversible action as 'Clear live edits'). Returns an id; "
          "use edit_result.",
          obj(""), false);
    entry("view_box",
          "Set or clear the selection box that scopes every cell brush in the "
          "running app. box:[x0,y0,z0,x1,y1,z1] inclusive lattice cells, or "
          "clear:true. Returns an id; use edit_result.",
          obj("\"box\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"clear\":{\"type\":\"boolean\"}"), false);
    entry("edit_result",
          "Fetch the running app's instrument report for any view_* intent id "
          "(also accepts stamp ids).",
          obj(jstr("id") + ":{\"type\":\"string\"}"), false);
    entry("snapshot",
          "Back up a tracked .vxw layer to a labelled .bak INSIDE the scenery "
          "(never /tmp). Every destructive baked write should be snapshot-backed.",
          obj(jstr("layer") + ":{\"type\":\"string\"}"), false);
    entry("restore_snapshot",
          "Restore a layer from a labelled snapshot via temp+rename; reloads the world.",
          obj(jstr("layer") + ":{\"type\":\"string\"},"
              "\"file\":{\"type\":\"string\"}"), false);
    entry("commit_overlay",
          "Converge the lanes: promote live store additions/paints into ai_edits.vxw "
          "(the authored live layer the baker preserves) and clear the runtime "
          "overlay. Pure deletions are refused — use delete_voxels on the baked "
          "layer instead. Returns an id; use stamp_result for the report.",
          obj(""), false);
    entry("add_path",
          "Server-generated path: samples the heightfield PER CELL across the "
          "width, so a cross-slope ridge lifts the right cells. from/to in "
          "metres; refuses the live_edit keep-out unless allow_keepout:true.",
          obj("\"from\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"to\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"width\":{\"type\":\"number\"},\"step\":{\"type\":\"number\"},"
              "\"mat\":{\"type\":\"integer\"},\"name\":{\"type\":\"string\"},"
              "\"allow_keepout\":{\"type\":\"boolean\"}"), false);
    entry("add_tree",
          "Deterministic seeded tree (trunk + clumped canopy) generated as a "
          "standalone authored layer. Same seed -> byte-identical cells.",
          obj(anchorSchema + ",\"height\":{\"type\":\"number\"},"
              "\"canopy_r\":{\"type\":\"number\"},\"seed\":{\"type\":\"integer\"},"
              "\"name\":{\"type\":\"string\"}"), false);
    entry("place_copy",
          "The per-layer Import button: translate a layer's records so its "
          "bottom-centre lands on the anchor and append only that copy to "
          "ai_edits (the runtime placement path).",
          obj(jstr("layer") + ":{\"type\":\"string\"}," + anchorSchema), false);
    entry("transform",
          "Two-call transform: commit:false previews the exact transformRecords "
          "placement and AABB without writing; commit:true writes world.json "
          "(the panel's Apply). pos in metres, yaw/pitch/roll in degrees.",
          obj(jstr("layer") + ":{\"type\":\"string\"},"
              "\"pos\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"yaw\":{\"type\":\"number\"},\"pitch\":{\"type\":\"number\"},"
              "\"roll\":{\"type\":\"number\"},\"commit\":{\"type\":\"boolean\"}"), false);
    entry("diff_shots",
          "Pixel-diff two headless --shot PPMs: changed-pixel count above a "
          "threshold (default 12) and mean absolute luma delta. The engine's "
          "TAA noise floor is ~1.25 %.",
          obj(jstr("a") + ":{\"type\":\"string\"}," + jstr("b") +
              ":{\"type\":\"string\"},\"threshold\":{\"type\":\"integer\"}"), false);
    entry("clip_key",
          "Author a bone key in a micro .anim clip (the studio's Add bone key "
          "+ ring drag, exposed). Time is quantised to fps; a new key is seeded "
          "from the existing blend via sampleTrackEuler. Creates and registers "
          "the clip if needed.",
          obj(jstr("layer") + ":{\"type\":\"string\"},"
              "\"bone\":{\"type\":\"integer\"},\"time\":{\"type\":\"number\"},"
              "\"rot\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"ease\":{\"type\":\"string\"},\"clip\":{\"type\":\"string\"}"), false);
    entry("surface_scan",
          "One-call surface map over an x/z rectangle: for each column the top "
          "solid world Y and material, sampled through the live field (so "
          "store edits/overlay are reflected). Replaces dozens of probe calls. "
          "Args: box:[x0,z0,x1,z1] metres (or min/max, or x0/z0/x1/z1), "
          "step:metres (default 0.5, grid capped at 2500 columns).",
          obj("\"box\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"min\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"max\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"x0\":{\"type\":\"number\"},\"z0\":{\"type\":\"number\"},"
              "\"x1\":{\"type\":\"number\"},\"z1\":{\"type\":\"number\"},"
              "\"step\":{\"type\":\"number\"}"), false);
    entry("delete_edits",
          "Snapshot-backed cell-level carve of the live ai_edits layer (the "
          "surgical undo for a bad add). Requires confirm:true; call with "
          "dry_run:true first. Same selector grammar as delete_voxels "
          "(box/min+max/anchor+radius/component, optional mat filter). Leaves "
          "a labelled .bak - revert with restore_snapshot(file:<bak>).",
          obj("\"confirm\":{\"type\":\"boolean\"},"
              "\"dry_run\":{\"type\":\"boolean\"},"
              "\"box\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"min\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"max\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"anchor\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"radius\":{\"type\":\"number\"},"
              "\"component\":{\"type\":\"boolean\"},"
              "\"mat\":{\"type\":\"integer\"}"), false);
    entry("help", "Dump the full vf_mcp tool catalogue with exact signatures. "
                  "Use instead of searching for tool names.",
          obj(""), false);
    entry("capture_screen",
          "Capture the LIVE running Voxelforge app window from X11 (HUD + "
          "sidebar included) to a PNG. Unlike render_shot (fresh headless "
          "process reading baked files), this shows the user's ACTUAL current "
          "view - use it to verify a hot-reload really landed. Returns the PNG "
          "path; read it with an image viewer. Args: out/path (default "
          "workspace/screenshots/live_<time>.png).",
          obj("\"out\":{\"type\":\"string\"},\"path\":{\"type\":\"string\"}"), false);
    entry("region_stats",
          "Phase 4: numeric pixel verification of a PNG (no vision captions). "
          "Counts pixels matching mode: lava (red-dominant glowing), bright, "
          "or dark; returns count + bounding box. Use with capture_screen's "
          "path to prove a live-view change with numbers. Optional box:[x0,y0,"
          "x1,y1] pixel region.",
          obj("\"path\":{\"type\":\"string\"},\"mode\":{\"type\":\"string\"},"
              "\"box\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}"), false);
    entry("will_persist",
          "Phase 4: contract-as-query. Answers whether a Delete-brush carve at "
          "cell survives a world reload: air above the heightfield column top "
          "persists; below it is re-solidified by terrain promotion. Accepts "
          "cell:[x,y,z] or x/y/z metres. Use BEFORE digging a cave.",
          obj("\"cell\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"x\":{\"type\":\"number\"},\"y\":{\"type\":\"number\"},"
              "\"z\":{\"type\":\"number\"}"), false);
    entry("is_connected_to_air",
          "Phase 4: contract-as-query. Bounded BFS over the merged field from "
          "cell within box:[x0,y0,z0,x1,y1,z1]; CONNECTED means the air "
          "component reaches outside (a cave stays open), SEALED means "
          "VoxelField will flood-fill it solid. Use BEFORE digging.",
          obj("\"cell\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"box\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}"), false);
    entry("quick_edit",
          "Phase 3: one-call natural-language router. Pass intent:<text> plus "
          "the selection cell:[x,y,z] (or ground/at); it deterministically "
          "dispatches to dig_cave / add_tree / add_path / add_box / add_light "
          "and returns that tool's inline result. Removes LLM deliberation "
          "about which tool to call for a known verb.",
          obj("\"intent\":{\"type\":\"string\"},"
              "\"cell\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},"
              "\"ground\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},"
              "\"at\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}}"), true);
    t += "] } ";
    return t;
}

ToolResult callTool(Server& srv, const std::string& name, std::string args)
{
    // native tools pass through verbatim; anything else goes through the
    // fuzzy normalizer so LLM bridges can send invented names
    static const char* kNative[] = { "list_layers",   "enable_layer", "probe",
                                      "ground",        "clear_edits",  "add_box",
                                      "add_cylinder",  "add_ellipsoid", "add_stamp",
                                      "add_voxels",    "write_object", "read_object",
                                      "delete_object", "delete_voxels", "import_mesh",
                                      "get_layer", "set_layer_transform", "set_layer_behaviour",
                                      "list_materials", "list_textures", "list_models",
                                      "list_micro", "world_info", "layer_stats",
                                      "duplicate_layer", "rename_layer", "delete_layer",
                                      "list_lights", "add_light", "remove_light",
                                      "set_texture", "inspect_layer", "probe_region",
                                      "reload_world", "render_shot", "inspect_rig",
                                      "set_pose", "fur_stats",
                                      "get_ui", "set_ui", "camera_pose", "set_sun",
                                      "list_sceneries", "set_scenery",
                                      "recolor_layer", "update_light",
                                      "describe", "paint", "stamp", "stamp_result",
                                      "snapshot", "restore_snapshot", "commit_overlay",
                                      "add_path", "add_tree", "place_copy", "transform",
                                      "diff_shots", "clip_key",
                                      "surface_scan", "delete_edits", "help",
                                      "capture_screen", "dig_cave",
                                      "view_pick", "view_click", "view_undo",
                                      "view_clear", "view_box", "edit_result",
                                      "region_stats", "will_persist",
                                      "is_connected_to_air", "quick_edit" };
    std::string canonical = name;
    bool native = false;
    for (const char* n : kNative)
        if (name == n) {
            native = true;
            break;
        }
    if (!native) {
        ai::NormalizedCall n = ai::normalizeToolCall(name, args);
        if (!n.ok)
            return { n.error, true };
        static const std::string prefix = "create_";
        canonical = n.name.compare(0, prefix.size(), prefix) == 0
                        ? "add_" + n.name.substr(prefix.size())
                        : n.name;
        args = n.argsJson; // normalized args may carry injected defaults
    }

    // Phase 1 (latency): only tools that actually read the LayeredWorld field
    // need a refresh. Building VoxelField + LayeredWorld is ~5 s cold; doing it
    // for manifest-only / intent / PPM tools made `help` and `stamp_result`
    // look like a frozen chat. This is a POSITIVE list of field-dependent
    // tools - every other tool skips the build entirely.
    static const char* kFieldTools[] = {
        "probe", "ground", "surface_scan", "probe_region", "describe",
        "will_persist", "is_connected_to_air", // Phase 4 validators read the field
        // these resolve anchors via terrainHeightAtWorld (resolveAnchor):
        "add_box", "add_cylinder", "add_ellipsoid", "add_stamp", "add_voxels",
        "write_object", "add_tree", "add_path", "place_copy", "import_mesh"
    };
    bool needsField = false;
    for (const char* f : kFieldTools)
        if (canonical == f) { needsField = true; break; }
    if (needsField) {
        // The world is DATA on disk: re-adopt if the app or an undo changed it
        // since the previous tool call (this server is a long-lived process).
        // The warm thread in init() may already have built it; this is then a
        // cheap signature check (and waits on the mutex if warm is running).
        srv.refreshIfChanged();
    }
    if (canonical == "list_layers")
        return srv.listLayers();
    if (canonical == "enable_layer")
        return srv.enableLayer(args);
    if (canonical == "probe")
        return srv.probe(args);
    if (canonical == "ground")
        return srv.ground(args);
    if (canonical == "surface_scan")
        return srv.surfaceScan(args);
    if (canonical == "help") {
        // Dump the full tool catalogue with exact signatures - removes the
        // discover-by-search overhead that cost several calls per session.
        return { toolSchemas(), false };
    }
    if (canonical == "clear_edits") {
        srv.editable.clear();
        return { "all AI edits cleared; the running app hot-reloads within ~1 s",
                 false };
    }
    if (canonical == "add_voxels")
        return srv.addVoxels(args);
    if (canonical == "write_object")
        return srv.writeObject(args);
    if (canonical == "read_object")
        return srv.readObject(args);
    if (canonical == "delete_object")
        return srv.deleteObject(args);
    if (canonical == "delete_voxels")
        return srv.deleteVoxels(args);
    if (canonical == "delete_edits")
        return srv.deleteEdits(args);
    if (canonical == "import_mesh")
        return srv.importMesh(args);
    if (canonical == "get_layer")
        return srv.getLayer(args);
    if (canonical == "set_layer_transform")
        return srv.setLayerTransform(args);
    if (canonical == "set_layer_behaviour")
        return srv.setLayerBehaviour(args);
    if (canonical == "list_materials")
        return srv.listMaterials();
    if (canonical == "list_textures")
        return srv.listTextures();
    if (canonical == "list_models")
        return srv.listModels();
    if (canonical == "list_micro")
        return srv.listMicro();
    if (canonical == "world_info")
        return srv.worldInfo();
    if (canonical == "layer_stats")
        return srv.layerStats(args);
    if (canonical == "duplicate_layer")
        return srv.duplicateLayer(args);
    if (canonical == "rename_layer")
        return srv.renameLayer(args);
    if (canonical == "delete_layer")
        return srv.deleteLayer(args);
    if (canonical == "list_lights")
        return srv.listLights();
    if (canonical == "add_light")
        return srv.addLight(args);
    if (canonical == "remove_light")
        return srv.removeLight(args);
    if (canonical == "set_texture")
        return srv.setTextureBindingTool(args);
    if (canonical == "inspect_layer")
        return srv.inspectLayer(args);
    if (canonical == "probe_region")
        return srv.probeRegion(args);
    if (canonical == "reload_world")
        return srv.reloadWorldTool(args);
    if (canonical == "render_shot")
        return srv.renderShot(args);
    if (canonical == "capture_screen")
        return srv.captureScreen(args);
    if (canonical == "region_stats")
        return srv.regionStats(args);
    if (canonical == "will_persist")
        return srv.willPersist(args);
    if (canonical == "is_connected_to_air")
        return srv.isConnectedToAir(args);
    if (canonical == "quick_edit")
        return srv.quickEditTool(args);
    if (canonical == "inspect_rig")
        return srv.inspectRig(args);
    if (canonical == "set_pose")
        return srv.setPose(args);
    if (canonical == "fur_stats")
        return srv.furStats(args);
    if (canonical == "get_ui")
        return srv.getUi();
    if (canonical == "camera_pose")
        return srv.cameraPoseTool(args);
    if (canonical == "set_ui")
        return srv.setUi(args);
    if (canonical == "set_sun")
        return srv.setSun(args);
    if (canonical == "list_sceneries")
        return srv.listSceneries();
    if (canonical == "set_scenery")
        return srv.setScenery(args);
    if (canonical == "recolor_layer")
        return srv.recolorLayer(args);
    if (canonical == "update_light")
        return srv.updateLight(args);
    if (canonical == "describe")
        return srv.describeCell(args);
    if (canonical == "paint")
        return srv.paintCells(args);
    if (canonical == "stamp")
        return srv.stampTool(args);
    if (canonical == "dig_cave")
        return srv.digCaveTool(args);
    if (canonical == "stamp_result")
        return srv.readResult("stamp", args);
    if (canonical == "edit_result")
        return srv.readResult("edit", args);
    if (canonical == "view_pick")
        return srv.viewTool("pick", args);
    if (canonical == "view_click")
        return srv.viewTool("click", args);
    if (canonical == "view_undo")
        return srv.viewTool("undo", args);
    if (canonical == "view_clear")
        return srv.viewTool("clear", args);
    if (canonical == "view_box")
        return srv.viewTool("box", args);
    if (canonical == "snapshot")
        return srv.snapshotLayer(args, false);
    if (canonical == "restore_snapshot")
        return srv.snapshotLayer(args, true);
    if (canonical == "commit_overlay")
        return srv.postIntent("commit_overlay", args);
    if (canonical == "add_path")
        return srv.buildPath(args);
    if (canonical == "add_tree")
        return srv.buildTree(args);
    if (canonical == "place_copy")
        return srv.placeCopy(args);
    if (canonical == "transform")
        return srv.transformLayer(args);
    if (canonical == "diff_shots")
        return srv.diffShots(args);
    if (canonical == "clip_key")
        return srv.clipKey(args);
    if (canonical.rfind("add_", 0) == 0)
        return srv.addShape(canonical, args);
    return { "unknown tool: " + name, true };
}


