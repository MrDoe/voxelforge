#include "ai/mcp_server.hpp"
#include "ai/mcp_internal.hpp"

using namespace mcp_detail;


    // bottom-center lattice anchor from "anchor":[x,y,z] (cells),
    // "at":[x,y,z] (world metres) or "ground":[x,z]
    bool Server::resolveAnchor(const std::string& args, glm::ivec3& out, std::string& err) {
        std::vector<int> anc;
        if (ai::jsonGetIntArray(args, "anchor", anc, 3)) {
            out = { anc[0], anc[1], anc[2] };
        } else if (jsonHasArray(args, "at")) {
            std::vector<float> w;
            if (!ai::jsonGetFloatArray(args, "at", w, 3)) {
                err = "at must be [x,y,z] world metres";
                return false;
            }
            for (int a = 0; a < 3; ++a)
                out[a] = int(std::floor((w[a] + 0.5f * voxel::WORLD) / voxel::VOXEL));
        } else if (jsonHasArray(args, "ground")) {
            std::vector<float> g;
            if (!ai::jsonGetFloatArray(args, "ground", g, 2)) {
                err = "ground must be [x,z]";
                return false;
            }
            float H = world().field().terrainHeightAtWorld(g[0], g[1]);
            out = { int((g[0] + 0.5f * voxel::WORLD) / voxel::VOXEL),
                    int((H + 0.5f * voxel::WORLD) / voxel::VOXEL),
                    int((g[1] + 0.5f * voxel::WORLD) / voxel::VOXEL) };
        } else {
            err = "provide \"anchor\":[x,y,z] (lattice cells) or \"ground\":[x,z]";
            return false;
        }
        out.x = std::clamp(out.x, 0, 1023);
        out.y = std::clamp(out.y, 0, 1023);
        out.z = std::clamp(out.z, 0, 1023);
        return true;
    }



    // ----- shared v2 helpers ------------------------------------------------
    // A cell may be given as a lattice triple or as world metres. Normalising
    // here kills the -51.2 m offset trap: everything downstream uses cells.
    bool Server::parseCellArg(const std::string& args, int cell[3], std::string& err) const {
        std::vector<int> c;
        if (ai::jsonGetIntArray(args, "cell", c, 3) ||
            ai::jsonGetIntArray(args, "at", c, 3) ||
            ai::jsonGetIntArray(args, "anchor", c, 3)) {
            for (int i = 0; i < 3; ++i) cell[i] = c[i];
            return true;
        }
        float x = 0.f, y = 0.f, z = 0.f;
        if (ai::jsonGetFloat(args, "x", x) && ai::jsonGetFloat(args, "y", y) &&
            ai::jsonGetFloat(args, "z", z)) {
            const glm::ivec3 v = voxel::worldToVoxel({ x, y, z });
            for (int i = 0; i < 3; ++i) cell[i] = v[i];
            return true;
        }
        err = "needs cell:[x,y,z] (lattice) or x/y/z (metres)";
        return false;
    }



    // The FILTER is `from` only. `mat` is the TARGET colour in paint /
    // recolor_layer — treating it as a filter selects zero cells and reads
    // like a silent no-op (measured 2026-11-20).
    int Server::materialFilter(const std::string& args) const {
        int mat = -1;
        ai::jsonGetInt(args, "from", mat);
        return mat;
    }



    // Parse the shared selector grammar. `mat` applies to every spec unless a
    // spec carries its own filter (none do yet, so this is simple).
    bool Server::parseSelector(const std::string& args, int matFilter,
                       std::vector<voxel::selector::Spec>& specs,
                       std::string& err) const {
        using Spec = voxel::selector::Spec;
        std::vector<int> box, lo, hi, anc;
        if (ai::jsonGetIntArray(args, "box", box, 6)) {
            Spec s; s.kind = Spec::Kind::Box; s.mat = matFilter;
            for (int i = 0; i < 6; ++i) s.box[i] = box[i];
            specs.push_back(s);
        } else if (ai::jsonGetIntArray(args, "min", lo, 3) &&
                   ai::jsonGetIntArray(args, "max", hi, 3)) {
            Spec s; s.kind = Spec::Kind::Box; s.mat = matFilter;
            for (int i = 0; i < 3; ++i) { s.box[i] = lo[i]; s.box[i + 3] = hi[i]; }
            specs.push_back(s);
        }
        const bool hasAnchor = ai::jsonGetIntArray(args, "anchor", anc, 3) ||
                               ai::jsonGetIntArray(args, "cell", anc, 3);
        float radius = -1.f;
        ai::jsonGetFloat(args, "radius", radius);
        int component = 0, conn = 6;
        ai::jsonGetInt(args, "component", component);
        ai::jsonGetInt(args, "connectivity", conn);
        if (hasAnchor && radius > 0.f) {
            Spec s; s.kind = Spec::Kind::Sphere; s.mat = matFilter;
            for (int i = 0; i < 3; ++i) s.anchor[i] = anc[i];
            s.radiusM = radius;
            specs.push_back(s);
        }
        if (hasAnchor && component) {
            Spec s; s.kind = Spec::Kind::Component; s.mat = matFilter;
            for (int i = 0; i < 3; ++i) s.anchor[i] = anc[i];
            s.connectivity = conn;
            specs.push_back(s);
        }
        if (!hasAnchor && (radius > 0.f || component)) {
            err = "anchor:[x,y,z] is required with radius or component";
            return false;
        }
        if (specs.empty() && matFilter >= 0) {
            Spec s; s.kind = Spec::Kind::Mat; s.mat = matFilter;
            specs.push_back(s);
        }
        if (specs.empty()) {
            err = "needs box:[x0,y0,z0,x1,y1,z1] (or min/max), anchor+radius, "
                  "anchor+component, or mat";
            return false;
        }
        return true;
    }



    // ----- intent queue: the only bridge into the App's live store lane ------
    std::string Server::intentsPath() const {
        return voxel::scenery::root() + "/mcp_intents.jsonl";
    }


    std::string Server::resultsPath() const {
        return voxel::scenery::root() + "/mcp_results.jsonl";
    }


    std::string Server::nextIntentId() {
        static unsigned long long counter = 0;
        return "mcp" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()) +
            "_" + std::to_string(++counter);
    }


    ToolResult Server::postIntent(const char* tool, const std::string& args,
                          int waitMs) {
        const std::string id = nextIntentId();
        std::ofstream f(intentsPath(), std::ios::app);
        if (!f) return { "cannot open intent queue: " + intentsPath(), true };
        f << "{\"id\":" << jstr(id) << ",\"tool\":" << jstr(tool)
          << ",\"args\":" << (args.empty() ? std::string("{}") : args) << "}\n";
        f.flush();

        // The one-shot builders return the engine report INLINE. The app
        // consumes intents every frame, so a healthy live window answers in
        // milliseconds; waiting here removes a second model->tool round trip.
        // No app is a normal failure mode: keep the queued id and say so
        // rather than blocking the stdio server indefinitely.
        if (waitMs > 0) {
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(waitMs);
            for (;;) {
                std::ifstream rf(resultsPath());
                std::string line;
                while (std::getline(rf, line)) {
                    if (line.find("\"id\":\"" + id + "\"") != std::string::npos ||
                        line.find("\"id\": \"" + id + "\"") != std::string::npos)
                        return { line, line.find("\"ok\":false") != std::string::npos ||
                                         line.find("\"ok\": false") != std::string::npos };
                }
                if (std::chrono::steady_clock::now() >= deadline)
                    return { std::string("queued ") + tool + " id=" + id +
                             "; no running app responded within " +
                             std::to_string(waitMs) +
                             " ms (pending; call edit_result later)", true };
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        return { std::string("queued ") + tool + " id=" + id +
                 "; call stamp_result / commit_result for the engine report", false };
    }


    ToolResult Server::readResult(const char* tool, const std::string& args) {
        std::string id = jsonGetString(args, "id");
        std::ifstream f(resultsPath());
        std::string line;
        while (std::getline(f, line)) {
            if (line.find("\"id\":\"" + id + "\"") == std::string::npos &&
                line.find("\"id\": \"" + id + "\"") == std::string::npos)
                continue;
            return { line, false };
        }
        return { std::string(tool) + " " + id + ": pending or no result", true };
    }



    // View/edit intents. Validation lives here (so an agent gets an instant
    // argument error); the actual pick, edit and commit live in the App, which
    // owns the camera, the ChunkStore and the undo stack. "screen" is a click
    // in the VIEW at logical window pixels - pickAtWindowPos runs the same
    // screen->ray + store/micro competition the mouse uses.
    ToolResult Server::viewTool(const std::string& tool, const std::string& args) {
        // Phase 2: optional inline report (default 0 = queued, matching the gate).
        int waitMs = 0;
        ai::jsonGetInt(args, "wait_ms", waitMs);
        const int inlineWait = std::clamp(waitMs, 0, 3000);
        auto boolArg = [&](const char* key, bool fallback) {
            const std::string pat = std::string("\"") + key + "\"";
            size_t p = args.find(pat);
            if (p == std::string::npos) return fallback;
            p = args.find(':', p + pat.size());
            if (p == std::string::npos) return fallback;
            ++p;
            while (p < args.size() && std::isspace(static_cast<unsigned char>(args[p]))) ++p;
            if (args.compare(p, 4, "true") == 0) return true;
            if (args.compare(p, 5, "false") == 0) return false;
            return fallback;
        };

        if (tool == "undo" || tool == "clear")
            return postIntent(tool.c_str(), "{}", inlineWait);
        if (tool == "box") {
            std::vector<int> box;
            const bool clear = boolArg("clear", false);
            if (!clear && !ai::jsonGetIntArray(args, "box", box, 6))
                return { "view_box needs box:[x0,y0,z0,x1,y1,z1] or clear:true", true };
            return postIntent("box", args, inlineWait);
        }

        std::vector<float> scr;
        const bool hasScreen = ai::jsonGetFloatArray(args, "screen", scr, 2) ||
                               ai::jsonGetFloatArray(args, "pixel", scr, 2);
        int cell[3] = {};
        std::string err;
        const bool hasCell = parseCellArg(args, cell, err);
        if (!hasScreen && !hasCell)
            return { tool + " needs screen:[x,y] (a click in the view), "
                            "cell:[x,y,z], or x/y/z in metres", true };
        if (hasScreen && (std::abs(scr[0]) > 100000.f || std::abs(scr[1]) > 100000.f))
            return { "screen coordinates are logical window pixels; got "
                     + std::to_string(scr[0]) + "," + std::to_string(scr[1]), true };

        if (tool == "click") {
            std::string mode = jsonGetString(args, "mode");
            if (mode.empty()) mode = jsonGetString(args, "brush");
            static const char* kModes[] = { "carve", "add", "delete", "paint",
                                            "smooth", "rotate", "move", "select" };
            bool ok = false;
            for (const char* m : kModes) if (mode == m) ok = true;
            if (!ok)
                return { "view_click needs mode: carve|add|delete|paint|smooth|"
                         "rotate|move|select", true };
            float diameter = 2.f, depth = 1.5f, strength = 0.65f;
            ai::jsonGetFloat(args, "diameter", diameter);
            ai::jsonGetFloat(args, "depth", depth);
            ai::jsonGetFloat(args, "strength", strength);
            int mat = -1;
            ai::jsonGetInt(args, "mat", mat);
            if (diameter < 0.1f || diameter > 32.f || depth < 0.1f || depth > 12.f ||
                strength < 0.f || strength > 1.f || mat >= int(voxel::kPaletteN))
                return { "view_click: diameter 0.1..32, depth 0.1..12, "
                         "strength 0..1, mat 0.." +
                         std::to_string(voxel::kPaletteN - 1), true };
            if (mode == "rotate") {
                float y = 0.f, p = 0.f, r = 0.f;
                ai::jsonGetFloat(args, "yaw", y) || ai::jsonGetFloat(args, "rot", y);
                ai::jsonGetFloat(args, "pitch", p) || ai::jsonGetFloat(args, "rotX", p);
                ai::jsonGetFloat(args, "roll", r) || ai::jsonGetFloat(args, "rotZ", r);
                if (std::abs(y) > 3600.f || std::abs(p) > 3600.f ||
                    std::abs(r) > 3600.f)
                    return { "view_click rotate: yaw/pitch/roll within +-3600 deg", true };
            }
            if (mode == "move") {
                float dx = 0.f, dy = 0.f, dz = 0.f;
                ai::jsonGetFloat(args, "dx", dx);
                ai::jsonGetFloat(args, "dy", dy);
                ai::jsonGetFloat(args, "dz", dz);
                if (std::abs(dx) > 100.f || std::abs(dy) > 100.f || std::abs(dz) > 100.f)
                    return { "view_click move: dx/dy/dz within +-100 m", true };
            }
        }
        return postIntent(tool.c_str(), args, inlineWait);
    }



    // Phase 3: deterministic intent router. Maps a natural-language intent to
    // the right builder/edit path without LLM deliberation or discovery calls.
    // "dig a cave here" -> dig_cave, "add a tree here" -> add_tree, etc. The
    // selection cell is passed straight through; the chosen tool's own result
    // (inline report where available) is returned to the caller.
    ToolResult Server::quickEditTool(const std::string& args) {
        std::string intent = jsonGetString(args, "intent");
        if (intent.empty()) intent = jsonGetString(args, "text");
        if (intent.empty())
            return { "quick_edit needs intent:<text> (e.g. \"dig a cave here\")", true };
        std::string low = intent;
        for (char& c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
        // Selection cell / target, forwarded verbatim to the chosen tool.
        std::vector<int> cell;
        bool haveCell = ai::jsonGetIntArray(args, "cell", cell, 3);
        std::vector<float> xyz;
        bool haveXyz = ai::jsonGetFloatArray(args, "at", xyz, 3);
        std::vector<float> ground;
        bool haveGround = ai::jsonGetFloatArray(args, "ground", ground, 2);

        auto forward = [&](const std::string& tool, std::string a) -> ToolResult {
            if (haveCell)
                a += ",\"cell\":[" + std::to_string(cell[0]) + "," +
                     std::to_string(cell[1]) + "," + std::to_string(cell[2]) + "]";
            else if (haveXyz)
                a += ",\"at\":[" + std::to_string(xyz[0]) + "," +
                     std::to_string(xyz[1]) + "," + std::to_string(xyz[2]) + "]";
            else if (haveGround)
                a += ",\"ground\":[" + std::to_string(ground[0]) + "," +
                     std::to_string(ground[1]) + "]";
            // wrap into an object if the caller passed extra args as bare pairs
            if (a.empty() || a[0] != '{') a = "{" + (a.empty() ? std::string() : a.substr(a[0] == ',' ? 1 : 0)) + "}";
            ToolResult r = callTool(*this, tool, a);
            return { "quick_edit -> " + tool + ": " + r.text, r.isError };
        };

        if (low.find("cave") != std::string::npos || low.find("tunnel") != std::string::npos)
            return forward("dig_cave", std::string());
        if (low.find("tree") != std::string::npos || low.find("palm") != std::string::npos)
            return forward("add_tree", std::string());
        if (low.find("path") != std::string::npos || low.find("road") != std::string::npos)
            return forward("add_path", std::string());
        if (low.find("gravel") != std::string::npos || low.find("rock") != std::string::npos)
            return forward("add_box", std::string("\"material\":4"));
        if (low.find("light") != std::string::npos || low.find("lamp") != std::string::npos)
            return forward("add_light", std::string());
        return { "quick_edit: no deterministic rule for intent '" + intent +
                 "' - choose a tool explicitly (dig_cave/add_tree/add_path/...)", true };
    }



    // The selection-driven fast path. Validation is deliberately cheap: no
    // LayeredWorld/VoxelField build, no inspection calls. The App resolves the
    // target and composes the cave from its own brush rasterizers.
    ToolResult Server::digCaveTool(const std::string& args) {
        std::vector<float> scr;
        const bool hasScreen = ai::jsonGetFloatArray(args, "screen", scr, 2) ||
                               ai::jsonGetFloatArray(args, "pixel", scr, 2);
        int cell[3] = {};
        std::string err;
        const bool hasCell = parseCellArg(args, cell, err);
        if (!hasScreen && !hasCell)
            return { "dig_cave needs screen:[x,y], cell:[x,y,z], or x/y/z in metres", true };
        if (hasScreen && (!std::isfinite(scr[0]) || !std::isfinite(scr[1]) ||
                          std::abs(scr[0]) > 100000.f || std::abs(scr[1]) > 100000.f))
            return { "dig_cave screen coordinates are logical window pixels", true };

        float radius = 1.0f, depth = 3.0f;
        ai::jsonGetFloat(args, "radius", radius);
        ai::jsonGetFloat(args, "depth", depth);
        if (!std::isfinite(radius) || !std::isfinite(depth) ||
            radius < 0.3f || radius > 2.5f || depth < 0.5f || depth > 10.f)
            return { "dig_cave: radius 0.3..2.5 m, depth 0.5..10 m", true };
        std::string style = jsonGetString(args, "style");
        if (style.empty()) style = "dripstone";
        if (style == "simple") style = "plain";
        if (style != "dripstone" && style != "plain")
            return { "dig_cave: style dripstone|plain", true };
        return postIntent("dig_cave", args, 2000);
    }



    // ----- query helpers -----------------------------------------------------
    // Find a layer entry by name or file; returns index or -1.
    int Server::findLayerIndex(const std::string& nameOrFile) {
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (!voxel::worldfile::loadManifest(manifestPath(), layers))
            return -1;
        for (size_t i = 0; i < layers.size(); ++i)
            if (layers[i].name == nameOrFile || layers[i].file == nameOrFile)
                return int(i);
        return -1;
    }



    std::string Server::manifestPath() const { return voxel::scenery::root() + "/world.json"; }


    // A layer file a tool caller names must stay INSIDE the active scenery.
    // A name missing from the manifest used to be joined raw onto root(), so
    // `../x` read and WROTE files outside it, and `../<scenery>/landscape`
    // slipped past the protected-layer check (which only matches manifest
    // entries). No absolute path, no `..` component, no backslash.
    bool Server::safeLayerRel(const std::string& rel) {
        if (rel.empty() || rel[0] == '/' || rel.find('\\') != std::string::npos)
            return false;
        for (const auto& part : std::filesystem::path(rel))
            if (part == "..")
                return false;
        return true;
    }



    ToolResult Server::listLights() {
        std::vector<voxel::worldfile::LightSource> lights;
        voxel::worldfile::loadLightManifest(manifestPath(), lights);
        std::ostringstream o;
        for (size_t i = 0; i < lights.size(); ++i) {
            const auto& l = lights[i];
            o << i << ": pos=[" << l.pos.x << "," << l.pos.y << "," << l.pos.z
              << "] color=[" << l.color.x << "," << l.color.y << "," << l.color.z
              << "] radius=" << l.radius << " intensity=" << l.intensity;
            if (!l.follow.empty())
                o << " follow=" << l.follow;
            o << "\\n";
        }
        o << lights.size() << " legacy authored lights (ignored by the renderer)";
        return { o.str(), false };
    }



    ToolResult Server::addLight(const std::string& /*args*/) {
        return { "authored point lights are disabled; light the scene with "
                 "visible emissive geometry/materials or sun/moon", true };
    }



    ToolResult Server::removeLight(const std::string& args) {
        int idx = -1;
        ai::jsonGetInt(args, "index", idx);
        if (idx < 0)
            ai::jsonGetInt(args, "id", idx);
        std::vector<voxel::worldfile::LightSource> lights;
        if (!voxel::worldfile::loadLightManifest(manifestPath(), lights))
            return { "no lights / manifest unreadable", true };
        if (idx < 0 || idx >= int(lights.size()))
            return { "invalid light index", true };
        lights.erase(lights.begin() + idx);
        if (!voxel::worldfile::writeLightManifest(manifestPath(), lights))
            return { "failed to write lights", true };
        return { "removed light " + std::to_string(idx), false };
    }



    // ----- UI settings ("ui" manifest block: sidebar controls as data) ------
    // The running app hot-applies from the manifest (~1 s); patch only the
    // keys provided. See world/ui_settings.cpp in the app.
    ToolResult Server::getUi() {
        std::ostringstream o;
        float e = 0.f, a = 0.f;
        if (voxel::worldfile::loadSunManifest(manifestPath(), e, a))
            o << "sun: elev " << e << " azim " << a << "\\n";
        voxel::worldfile::UiSettings u;
        if (voxel::worldfile::loadUiManifest(manifestPath(), u)) {
            o << "ui: " << voxel::worldfile::uiSettingsToJson(u) << "\\n";
            const std::string cam = cameraPoseFromManifest(u);
            if (!cam.empty())
                o << cam << " (AUTHORED - call camera_pose for the live view)\\n";
        } else
            o << "ui: (none - controls are at startup/env defaults)\\n";
        o << "keys: renderFlags backend motionBlur dof linearFx "
            "autoExposure exposure tonemapLook skyHdrGain ssaoStrength ssaoRadius "
            "ssaoBlur ssaoDebug splatRadius edgeBlend edgeShrink edgeFill "
            "edgeBridgeSize cornerFill lightBudget lightK camSpeed camPos "
            "camYaw camPitch camTargetX/Y/Z furEnabled furPerCell furLength furWidth furCurl "
            "furCycles furTilt furSss brushMode brushWidth brushDepth "
            "brushMaterial smoothStrength falloffCurve smoothPreserveVolume "
            "uiFontScale scenery\\nrenderFlags bits: 0 AO 1 Shadows 2 Flora 3 Water "
            "5 SSR 6 SSAO 7 DetailNormals 8 Enclosure 9 TerrainInterp "
            "10 AutoExpose 11 Transmission 13 PhotoCards";
        return { o.str(), false };
    }



    // The live camera lives in the App (a different process). Post a read-only
    // intent through the same lane the view/edit tools use, so the answer is
    // the App's actual pose - not the persisted ui block the user may have
    // flown away from. No running app is a normal case: postIntent keeps the
    // id queued and says so instead of blocking the stdio server forever.
    ToolResult Server::cameraPoseTool(const std::string& args) {
        return postIntent("camera_pose", args.empty() ? std::string("{}") : args,
                          800);
    }



    ToolResult Server::setUi(const std::string& args) {
        voxel::worldfile::UiSettings p;
        std::ostringstream applied;
        auto num = [&](const char* key, float& dst) {
            float v;
            if (ai::jsonGetFloat(args, key, v)) {
                dst = v;
                applied << " " << key << "=" << v;
            }
        };
        auto str = [&](const char* key, std::string& dst) {
            std::string v = jsonGetString(args, key);
            if (!v.empty()) { dst = v; applied << " " << key << "=" << v; }
        };
        num("renderFlags", p.renderFlags); str("backend", p.backend);
        num("motionBlur", p.motionBlur); num("dof", p.dof);
        num("linearFx", p.linearFx); num("autoExposure", p.autoExposure);
        num("exposure", p.exposure); num("tonemapLook", p.tonemapLook);
        num("skyHdrGain", p.skyHdrGain);
        num("ssaoStrength", p.ssaoStrength); num("ssaoRadius", p.ssaoRadius);
        num("ssaoBlur", p.ssaoBlur); num("ssaoDebug", p.ssaoDebug);
        num("splatRadius", p.splatRadius); num("edgeBlend", p.edgeBlend);
        num("edgeShrink", p.edgeShrink); num("edgeFill", p.edgeFill);
        num("edgeBridgeSize", p.edgeBridgeSize); num("cornerFill", p.cornerFill);
        num("lightBudget", p.lightBudget); num("lightK", p.lightK);
        num("camSpeed", p.camSpeed);
        std::vector<float> cam;
        if (ai::jsonGetFloatArray(args, "camPos", cam, 3) && cam.size() == 3) {
            p.camX = cam[0]; p.camY = cam[1]; p.camZ = cam[2];
            applied << " camPos";
        }
        num("camX", p.camX); num("camY", p.camY); num("camZ", p.camZ);
        num("camYaw", p.camYaw); num("camPitch", p.camPitch);
        // Aim by a POINT, not by the app's yaw convention (yaw 0 = +X,
        // degrees). The app derives yaw/pitch from pos -> target on apply;
        // a complete target wins over any camYaw/camPitch in the same call.
        std::vector<float> tgt;
        if (ai::jsonGetFloatArray(args, "camTarget", tgt, 3) ||
            ai::jsonGetFloatArray(args, "target", tgt, 3) ||
            ai::jsonGetFloatArray(args, "lookAt", tgt, 3)) {
            if (tgt.size() != 3 || !std::isfinite(tgt[0]) ||
                !std::isfinite(tgt[1]) || !std::isfinite(tgt[2]))
                return { "set_ui: camTarget needs three finite [x,y,z] metres", true };
            p.camTargetX = tgt[0]; p.camTargetY = tgt[1]; p.camTargetZ = tgt[2];
            applied << " camTarget";
        }
        num("camTargetX", p.camTargetX); num("camTargetY", p.camTargetY);
        num("camTargetZ", p.camTargetZ);
        num("furEnabled", p.furEnabled); num("furPerCell", p.furPerCell);
        num("furLength", p.furLength); num("furWidth", p.furWidth);
        num("furCurl", p.furCurl); num("furCycles", p.furCycles);
        num("furTilt", p.furTilt); num("furSss", p.furSss);
        str("brushMode", p.brushMode); num("brushWidth", p.brushWidth);
        num("brushDepth", p.brushDepth); num("brushMaterial", p.brushMaterial);
        num("smoothStrength", p.smoothStrength);
        str("falloffCurve", p.falloffCurve);
        num("smoothPreserveVolume", p.smoothPreserveVolume);
        num("uiFontScale", p.uiFontScale);
        str("scenery", p.scenery);
        if (applied.str().empty())
            return { "set_ui: no known keys in arguments (see get_ui)", true };
        if (!voxel::worldfile::mergeUiManifest(manifestPath(), p))
            return { "failed to write the ui block", true };
        std::string msg = "ui" + applied.str() +
                          " written; the running app hot-applies within ~1 s";
        voxel::worldfile::UiSettings merged;
        if (voxel::worldfile::loadUiManifest(manifestPath(), merged)) {
            const std::string cam = cameraPoseFromManifest(merged);
            if (!cam.empty())
                msg += "\n" + cam +
                       " (AUTHORED; camera_pose reads the live view)";
        }
        return { msg, false };
    }



    ToolResult Server::setSun(const std::string& args) {
        float elev, azim;
        if (!ai::jsonGetFloat(args, "elev", elev) ||
            !ai::jsonGetFloat(args, "azim", azim))
            return { "set_sun needs elev and azim (degrees, toward the sun; "
                     "day 34/238, night -30/96)", true };
        if (!std::isfinite(elev) || !std::isfinite(azim))
            return { "set_sun: elev/azim must be finite degrees", true };
        if (!voxel::worldfile::writeSunManifest(manifestPath(), elev, azim))
            return { "failed to write the sun block", true };
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "sun authored: elev %.2f azim %.2f; the running app "
                      "hot-applies (and rebakes shadows) within ~1 s", elev, azim);
        return { buf, false };
    }



    ToolResult Server::listSceneries() {
        std::ostringstream o;
        const std::string cur = voxel::scenery::root();
        for (const auto& s : voxel::scenery::list())
            o << s << (cur.size() >= s.size() &&
                              cur.compare(cur.size() - s.size(), s.size(), s) == 0
                          ? "  (active)" : "") << "\\n";
        o << "active root: " << cur;
        return { o.str(), false };
    }



    ToolResult Server::setScenery(const std::string& args) {
        std::string name = jsonGetString(args, "scenery");
        if (name.empty()) name = jsonGetString(args, "name");
        if (name.empty())
            return { "set_scenery needs \"scenery\" (folder name)", true };
        bool known = false;
        for (const auto& s : voxel::scenery::list())
            if (s == name) known = true;
        if (!known)
            return { "no scenery folder '" + name + "' under scenery/", true };
        voxel::worldfile::UiSettings p;
        p.scenery = name;
        if (!voxel::worldfile::mergeUiManifest(manifestPath(), p))
            return { "failed to write the ui block", true };
        return { "scenery switch to '" + name +
                    "' authored; the app switches between frames at its ~1 s poll", false };
    }



    // Legacy authored lights are accepted for cleanup only; the renderer
    // ignores them because every light must have visible emissive geometry.
    ToolResult Server::updateLight(const std::string& /*args*/) {
        return { "authored point lights are disabled and cannot be updated; "
                 "use visible emissive geometry/materials or sun/moon", true };
    }



    // ----- reload cached world ----------------------------------------------
    void Server::reloadWorld() { world().load(manifestPath()); }



    ToolResult Server::reloadWorldTool(const std::string& /*args*/) {
        reloadWorld();
        return { "world reloaded from " + manifestPath(), false };
    }



    // ----- LIVE screen capture ----------------------------------------------
    // Grab the running app's actual X window (HUD, sidebar and all) via
    // ImageMagick `import`. Unlike render_shot (a fresh headless process that
    // reads the baked files), this shows what the USER currently sees - the
    // only way to verify a hot-reload actually landed in the live view.
    ToolResult Server::captureScreen(const std::string& args) {
        std::string out = jsonGetString(args, "out");
        if (out.empty()) out = jsonGetString(args, "path");
        if (out.empty()) {
            const auto now = std::chrono::system_clock::now().time_since_epoch().count();
            out = "workspace/screenshots/live_" + std::to_string(now) + ".png";
            std::error_code dirEc;
            std::filesystem::create_directories("workspace/screenshots", dirEc);
        }
        // Find the main Voxelforge window. wmctrl prints "0xID  desktop  host  TITLE";
        // match a title that ends in "Voxelforge" but exclude the "AI panel" window,
        // terminals whose cwd/path merely contains the word, and browsers.
        std::string winId;
        {
            FILE* p = popen("wmctrl -l 2>/dev/null", "r");
            if (p) {
                char line[512];
                while (fgets(line, sizeof(line), p)) {
                    std::string s(line);
                    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
                    if (s.find("Voxelforge") == std::string::npos) continue;
                    if (s.find("AI panel") != std::string::npos ||
                        s.find("christoph") != std::string::npos ||
                        s.find("Firefox") != std::string::npos ||
                        s.find("Code") != std::string::npos) continue;
                    // title is the last whitespace-separated token run; require
                    // the line to end with "Voxelforge" so the terminal (ends in
                    // "voxelforge" path) and other titled windows are excluded.
                    if (s.size() < 10 || s.compare(s.size() - 10, 10, "Voxelforge") != 0)
                        continue;
                    size_t sp = s.find(' ');
                    if (sp == std::string::npos) continue;
                    winId = s.substr(0, sp);
                    break;
                }
                pclose(p);
            }
        }
        if (winId.empty())
            return { "capture_screen: no live Voxelforge window found (is the app "
                     "running on DISPLAY? wmctrl -l saw none titled 'Voxelforge')", true };

        std::ostringstream cmd;
        cmd << "import -window " << winId << " \"" << out << "\" 2>/tmp/opencode/mcp_capture.err";
        int rc = std::system(cmd.str().c_str());
        std::error_code ec;
        auto sz = std::filesystem::file_size(out, ec);
        if (rc != 0 || ec || sz == 0) {
            std::ifstream ef("/tmp/opencode/mcp_capture.err");
            std::string err((std::istreambuf_iterator<char>(ef)),
                            std::istreambuf_iterator<char>());
            return { "capture_screen failed for window " + winId + ": " +
                     err.substr(0, 300), true };
        }
        return { "captured LIVE app window " + winId + " -> " + out + " (" +
                 std::to_string(sz) + " bytes) - this is the user's actual view "
                 "(HUD + sidebar included)", false };
    }



    // Phase 4: contract-as-query. will_persist answers "will a Delete-brush
    // cave at this cell survive a world reload?" without waiting for a failure.
    // Rule: explicit air below the heightfield column top is re-solidified by
    // terrain promotion on reload -> NOT persistent. Above the top -> persistent.
    ToolResult Server::willPersist(const std::string& args) {
        int cell[3] = {};
        std::string err;
        if (!parseCellArg(args, cell, err)) return { err, true };
        const auto wp = voxel::selector::cellCentreWorld(cell);
        const float H = world().field().terrainHeightAtWorld(wp[0], wp[2]);
        const bool above = wp[1] > H + 0.05f;
        std::ostringstream o;
        o << "cell [" << cell[0] << "," << cell[1] << "," << cell[2] << "] world y="
          << wp[1] << " terrain=" << H << " -> ";
        if (above)
            o << "PERSISTENT (above column top: use baked rock-shell or store carve)";
        else
            o << "NOT persistent (below column top: store-lane air will be "
              << "re-solidified on reload; bake into heightmap or object layer)";
        return { o.str(), false };
    }



    // Phase 4: is_connected_to_air - a bounded BFS over the merged field from
    // a cell, checking whether the air component reaches outside the box (the
    // cave contract: a sealed air pocket is flood-filled solid by VoxelField).
    ToolResult Server::isConnectedToAir(const std::string& args) {
        int cell[3] = {};
        std::string err;
        if (!parseCellArg(args, cell, err)) return { err, true };
        std::vector<int> box;
        if (!ai::jsonGetIntArray(args, "box", box, 6))
            return { "is_connected_to_air needs box:[x0,y0,z0,x1,y1,z1]", true };
        const int bx0 = box[0], by0 = box[1], bz0 = box[2];
        const int bx1 = box[3], by1 = box[4], bz1 = box[5];
        const auto sample = [this](int x, int y, int z) {
            const int c[3] = { x, y, z };
            const auto wp = voxel::selector::cellCentreWorld(c);
            const glm::vec3 p(wp[0], wp[1], wp[2]);
            return world().field().sampleWorld(p).d > 0.f; // air
        };
        std::unordered_set<uint32_t> seen;
        std::deque<std::array<int,3>> q;
        q.push_back({ cell[0], cell[1], cell[2] });
        seen.insert(voxel::selector::keyOf(cell[0], cell[1], cell[2]));
        bool escaped = false;
        static const int dir[6][3] = { {1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1} };
        size_t visited = 0;
        while (!q.empty() && visited < 200000) {
            auto c = q.front(); q.pop_front(); ++visited;
            if (c[0] < bx0 || c[0] > bx1 || c[1] < by0 || c[1] > by1 ||
                c[2] < bz0 || c[2] > bz1) { escaped = true; break; }
            for (int d = 0; d < 6; ++d) {
                const int n[3] = { c[0]+dir[d][0], c[1]+dir[d][1], c[2]+dir[d][2] };
                const uint32_t k = voxel::selector::keyOf(n[0], n[1], n[2]);
                if (seen.count(k)) continue;
                seen.insert(k);
                if (sample(n[0], n[1], n[2])) q.push_back({ n[0], n[1], n[2] });
            }
        }
        std::ostringstream o;
        o << "is_connected_to_air visited=" << visited << " -> "
          << (escaped ? "CONNECTED to outside air (cave stays open)"
                      : "SEALED (VoxelField will flood-fill this air component solid)");
        return { o.str(), false };
    }

