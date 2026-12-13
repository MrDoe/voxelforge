#include "ai/mcp_server.hpp"
#include "ai/mcp_internal.hpp"

using namespace mcp_detail;


    ToolResult Server::probe(const std::string& args) {
        float x = 0, y = 0, z = 0;
        ai::jsonGetFloat(args, "x", x);
        ai::jsonGetFloat(args, "y", y);
        ai::jsonGetFloat(args, "z", z);
        auto s = world().field().sampleWorld({ x, y, z });
        char buf[128];
        snprintf(buf, sizeof(buf), "d=%+.3f material=%d (%s)", s.d, int(s.mat),
                 s.d < 0 ? "solid" : "empty");
        return { buf, false };
    }



    ToolResult Server::ground(const std::string& args) {
        float x = 0, z = 0;
        ai::jsonGetFloat(args, "x", x);
        ai::jsonGetFloat(args, "z", z);
        const voxel::VoxelField& f = world().field();
        float H = f.terrainHeightAtWorld(x, z);
        int cy = int((H + 0.5f * voxel::WORLD) / voxel::VOXEL);
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "terrain %.2f m at (%.1f, %.1f); anchor cell [%d %d %d]",
                 H, x, z, int((x + 0.5f * voxel::WORLD) / voxel::VOXEL), cy,
                 int((z + 0.5f * voxel::WORLD) / voxel::VOXEL));
        return { buf, false };
    }



    // One-call surface map over an x/z rectangle. Each column reports the top
    // solid world Y and material, sampled through the SAME field probe uses,
    // so live store edits / the overlay are reflected. This replaces dozens
    // of probe() round-trips when mapping terrain (a cone, a crater, a shore).
    ToolResult Server::surfaceScan(const std::string& args) {
        float x0 = -5.f, z0 = -5.f, x1 = 5.f, z1 = 5.f;
        std::vector<float> box;
        if (ai::jsonGetFloatArray(args, "box", box, 4) && box.size() == 4) {
            x0 = box[0]; z0 = box[1]; x1 = box[2]; z1 = box[3];
        } else {
            std::vector<float> mn, mx;
            if (ai::jsonGetFloatArray(args, "min", mn, 2) && mn.size() == 2 &&
                ai::jsonGetFloatArray(args, "max", mx, 2) && mx.size() == 2) {
                x0 = mn[0]; z0 = mn[1]; x1 = mx[0]; z1 = mx[1];
            } else {
                ai::jsonGetFloat(args, "x0", x0);
                ai::jsonGetFloat(args, "z0", z0);
                ai::jsonGetFloat(args, "x1", x1);
                ai::jsonGetFloat(args, "z1", z1);
            }
        }
        if (x0 > x1) std::swap(x0, x1);
        if (z0 > z1) std::swap(z0, z1);
        float step = 0.5f;
        ai::jsonGetFloat(args, "step", step);
        step = std::clamp(step, 0.1f, 5.f);
        const int nx = int(std::floor((x1 - x0) / step)) + 1;
        const int nz = int(std::floor((z1 - z0) / step)) + 1;
        if (nx < 1 || nz < 1 || size_t(nx) * size_t(nz) > 2500)
            return { "surface_scan grid too large (max 2500 columns); raise "
                     "\"step\" or shrink the box", true };

        char b[64];
        std::ostringstream o;
        o << "surface_scan x[" << x0 << ".." << x1 << "] z[" << z0 << ".." << z1
          << "] step=" << step << "m grid=" << nx << "x" << nz << "\nx:";
        for (int ix = 0; ix < nx; ++ix) {
            snprintf(b, sizeof(b), "%7.1f", x0 + ix * step);
            o << b;
        }
        o << "\n";
        std::vector<int> hist(voxel::kPaletteN, 0);
        float lo = 1e9f, hi = -1e9f;
        for (int iz = 0; iz < nz; ++iz) {
            snprintf(b, sizeof(b), "z=%5.1f:", z0 + iz * step);
            o << b;
            for (int ix = 0; ix < nx; ++ix) {
                const float x = x0 + ix * step;
                const float z = z0 + iz * step;
                float top = -1e9f;
                int mat = -1;
                for (float y = 30.f; y >= -5.f; y -= 0.1f) {
                    auto s = world().field().sampleWorld({ x, y, z });
                    if (s.d < 0) { top = y; mat = int(s.mat); break; }
                }
                if (mat >= 0 && mat < voxel::kPaletteN) {
                    hist[mat]++;
                    lo = std::min(lo, top);
                    hi = std::max(hi, top);
                }
                if (top < -1e8f) snprintf(b, sizeof(b), "      --");
                else snprintf(b, sizeof(b), "%5.1f/%-2d", top, mat);
                o << b;
            }
            o << "\n";
        }
        o << "surface height " << lo << ".." << hi << " m; materials:";
        for (size_t i = 0; i < hist.size(); ++i)
            if (hist[i]) o << " " << i << ":" << hist[i];
        return { o.str(), false };
    }



    // Verification primitive: compare two headless --shot PPMs. The engine's
    // own 1.25 % TAA noise floor is the interpretation threshold; callers pair
    // this with render_shot before/after a write (and pin micro poses first).
    ToolResult Server::diffShots(const std::string& args) {
        const std::string a = jsonGetString(args, "a");
        const std::string b = jsonGetString(args, "b");
        if (a.empty() || b.empty())
            return { "diff_shots needs \"a\" and \"b\" (.ppm paths)", true };
        int threshold = 12;
        ai::jsonGetInt(args, "threshold", threshold);
        auto readPpm = [](const std::string& p, int& w, int& h,
                          std::vector<uint8_t>& rgb) -> bool {
            std::ifstream f(p, std::ios::binary);
            if (!f) return false;
            std::string magic;
            f >> magic >> w >> h;
            int maxv = 0;
            f >> maxv;
            if (magic != "P6" || maxv != 255 || w <= 0 || h <= 0) return false;
            f.get(); // one whitespace after maxval
            rgb.resize(size_t(w) * size_t(h) * 3);
            return bool(f.read(reinterpret_cast<char*>(rgb.data()), rgb.size()));
        };
        int wa = 0, ha = 0, wb = 0, hb = 0;
        std::vector<uint8_t> ca, cb;
        if (!readPpm(a, wa, ha, ca)) return { "cannot read PPM: " + a, true };
        if (!readPpm(b, wb, hb, cb)) return { "cannot read PPM: " + b, true };
        if (wa != wb || ha != hb)
            return { "shot dimensions differ", true };
        size_t changed = 0;
        double sum = 0.0;
        for (size_t i = 0; i < ca.size(); i += 3) {
            int d = std::max({ std::abs(int(ca[i]) - int(cb[i])),
                               std::abs(int(ca[i + 1]) - int(cb[i + 1])),
                               std::abs(int(ca[i + 2]) - int(cb[i + 2])) });
            if (d > threshold) ++changed;
            sum += std::abs((int(ca[i]) + int(ca[i + 1]) + int(ca[i + 2])) / 3.0 -
                            (int(cb[i]) + int(cb[i + 1]) + int(cb[i + 2])) / 3.0);
        }
        const size_t px = size_t(wa) * size_t(ha);
        std::ostringstream o;
        o << "diff " << a << " vs " << b << ": " << wa << "x" << ha
          << " px=" << px << " changed=" << changed
          << " (" << (100.0 * double(changed) / double(px)) << " %)"
          << " meanAbsLuma=" << (sum / double(px))
          << " threshold=" << threshold
          << " (engine TAA noise floor ~1.25 %)";
        return { o.str(), false };
    }



    // Read the persisted store overlay WITHOUT applying it. Only the chunk
    // list and edit AABBs are needed to answer "is this cell store-edited?".
    Server::OverlayInfo Server::readOverlayInfo() const {
        OverlayInfo info;
        std::string path = voxel::scenery::root() + "/runtime_edits.vxw";
        if (const char* p = getenv("VF_OVERLAY_PATH"); p && *p) path = p;
        std::error_code ec;
        if (!std::filesystem::exists(path, ec))
            return info;
        info.present = true;
        info.bytes = std::filesystem::file_size(path, ec);
        voxel::WorldFileData d;
        if (!voxel::worldfile::read(path, d))
            return info;
        for (const auto& s : d.sections) {
            if (s.type != voxel::worldfile::kSectionStoreChunks)
                continue;
            const std::vector<uint8_t>& b = s.data;
            size_t off = 0;
            auto rd32 = [&](uint32_t& v) -> bool {
                if (off + 4 > b.size()) return false;
                std::memcpy(&v, b.data() + off, 4); off += 4; return true;
            };
            uint32_t schema = 0, count = 0;
            if (!rd32(schema) || schema != 3 || !rd32(count))
                break;
            for (uint32_t k = 0; k < count; ++k) {
                uint32_t ci = 0, nbox = 0, nbrick = 0;
                if (!rd32(ci)) break;
                off += 4;                       // state byte + 3 pad
                std::array<int, 6> bounds{};
                if (off + 24 > b.size()) break;
                std::memcpy(bounds.data(), b.data() + off, 24); off += 24;
                if (!rd32(nbox) || !rd32(nbrick)) break;
                off += size_t(nbox) * 10;
                off += size_t(nbrick) * (4 + 1024 * 4);
                if (off > b.size()) break;
                info.chunks.push_back({ int(ci), bounds });
            }
            break;
        }
        return info;
    }



    bool Server::cellStoreEdited(const OverlayInfo& info, const int cell[3]) const {
        const int ci = voxel::chunkIndexOfCell(cell[0], cell[1], cell[2]);
        for (const auto& kv : info.chunks) {
            if (kv.first != ci)
                continue;
            const auto& b = kv.second;
            return cell[0] >= b[0] && cell[0] <= b[3] && cell[1] >= b[1] &&
                   cell[1] <= b[4] && cell[2] >= b[2] && cell[2] <= b[5];
        }
        return false;
    }



    // One call answering "what IS here, and which lane should edit it?".
    ToolResult Server::describeCell(const std::string& args) {
        int cell[3] = {};
        std::string err;
        if (!parseCellArg(args, cell, err))
            return { err, true };
        const auto wp = voxel::selector::cellCentreWorld(cell);
        const auto smp = world().field().sampleWorld({ wp[0], wp[1], wp[2] });
        const std::string owner =
            smp.layer ? world().layerFile(smp.layer) : std::string();

        std::ostringstream o;
        o << "cell=[" << cell[0] << "," << cell[1] << "," << cell[2] << "] world=["
          << wp[0] << "," << wp[1] << "," << wp[2] << "]m\n"
          << "  material=" << int(smp.mat) << " ("
          << (smp.mat < int(voxel::kPaletteN) ? kMatNames[smp.mat] : "?") << ")\n"
          << "  object=" << (smp.obj ? "true" : "false")
          << " layerId=" << int(smp.layer)
          << " owner=" << (owner.empty() ? "(terrain / unowned)" : owner) << "\n"
          << "  terrainHeight=" << world().field().terrainHeightAtWorld(wp[0], wp[2])
          << "\n";

        const OverlayInfo ov = readOverlayInfo();
        const bool edited = cellStoreEdited(ov, cell);
        o << "  overlay=" << (ov.present ? ("present (" + std::to_string(ov.chunks.size()) +
                                             " edit chunks, " + std::to_string(ov.bytes) + " B)") : "none")
          << " storeEdited=" << (edited ? "true" : "false") << "\n";

        // Bounded material-masked flood over the merged field: component
        // bounds + histogram, the census a selector edit would operate on.
        std::unordered_set<uint32_t> seen;
        std::deque<std::array<int, 3>> q;
        q.push_back({ cell[0], cell[1], cell[2] });
        seen.insert(voxel::selector::keyOf(cell[0], cell[1], cell[2]));
        int lo[3] = { cell[0], cell[1], cell[2] };
        int hi[3] = { cell[0], cell[1], cell[2] };
        std::array<int, int(voxel::kPaletteN)> hist{};
        static const int dir[6][3] = { {1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1} };
        ++hist[std::min(int(smp.mat), int(voxel::kPaletteN) - 1)];
        while (!q.empty() && seen.size() < 20000) {
            const auto c = q.front(); q.pop_front();
            for (int d = 0; d < 6; ++d) {
                const int n[3] = { c[0] + dir[d][0], c[1] + dir[d][1], c[2] + dir[d][2] };
                if (n[0] < 0 || n[1] < 0 || n[2] < 0 || n[0] > 1023 || n[1] > 1023 || n[2] > 1023)
                    continue;
                const uint32_t k = voxel::selector::keyOf(n[0], n[1], n[2]);
                if (seen.count(k)) continue;
                const auto pp = voxel::selector::cellCentreWorld(n);
                const auto s2 = world().field().sampleWorld({ pp[0], pp[1], pp[2] });
                if (s2.d > 0.f) continue;
                seen.insert(k);
                ++hist[std::min(int(s2.mat), int(voxel::kPaletteN) - 1)];
                q.push_back({ n[0], n[1], n[2] });
                for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], n[a]); hi[a] = std::max(hi[a], n[a]); }
            }
        }
        o << "  component=" << seen.size() << " cells bounds[" << lo[0] << ".." << hi[0]
          << "][" << lo[1] << ".." << hi[1] << "][" << lo[2] << ".." << hi[2] << "]\n"
          << "  histogram:";
        for (int m = 0; m < int(voxel::kPaletteN); ++m)
            if (hist[m]) o << " " << m << "=" << hist[m];
        o << "\n  lane=" << (edited ? "store (already edited live)" :
                              (owner.empty() ? "store (terrain: stamp)" :
                               "either: stamp=reversible, selector=baked/permanent")) << "\n";
        return { o.str(), false };
    }



    ToolResult Server::getLayer(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty())
            name = jsonGetString(args, "name");
        if (name.empty())
            name = jsonGetString(args, "file");
        if (name.empty())
            return { "get_layer needs a \"layer\" (name or file)", true };
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (!voxel::worldfile::loadManifest(manifestPath(), layers))
            return { "manifest unreadable", true };
        for (auto& l : layers) {
            if (l.name != name && l.file != name)
                continue;
            std::ostringstream o;
            o << "file=" << l.file << " role=" << l.role << " name=" << l.name
              << " enabled=" << (l.enabled ? "true" : "false")
              << " listed=" << (l.listed ? "true" : "false")
              << " pos=[" << l.pos[0] << "," << l.pos[1] << "," << l.pos[2] << "]"
              << " rot=" << l.rotDeg << " rotX=" << l.rotX << " rotZ=" << l.rotZ
              << " scale=" << l.scale;
            if (!l.behaviour.empty())
                o << " behaviour=" << l.behaviour;
            // voxel count if readable
            voxel::WorldFileData d;
            if (voxel::worldfile::read(voxel::scenery::root() + "/" + l.file, d))
                o << " voxels=" << d.voxels.size();
            return { o.str(), false };
        }
        return { "no such layer: " + name, true };
    }



    ToolResult Server::listMaterials() {
        std::ostringstream o;
        for (int i = 0; i < voxel::kPaletteN; ++i) {
            const glm::vec3& c = voxel::kPalette[i];
            const glm::vec2& rr = voxel::kMaterialReflection[i];
            const glm::vec3& em = voxel::kEmissive[i];
            o << i << " " << kMatNames[i]
              << " rgb(" << int(c.r * 255) << "," << int(c.g * 255) << ","
              << int(c.b * 255) << ") refl=" << int(rr.x) << " rough=" << int(rr.y);
            if (em.x > 0 || em.y > 0 || em.z > 0)
                o << " emissive=" << em.x << "," << em.y << "," << em.z;
            o << "\\n";
        }
        return { o.str(), false };
    }



    ToolResult Server::listTextures() {
        std::ostringstream o;
        std::string dir = std::string(VOXELFORGE_ASSET_DIR) + "/textures";
        std::error_code ec;
        std::vector<std::string> files;
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            if (!e.is_regular_file())
                continue;
            std::string ext = e.path().extension().string();
            for (char& c : ext)
                c = char(std::tolower(static_cast<unsigned char>(c)));
            if (ext != ".png" && ext != ".jpg" && ext != ".jpeg")
                continue;
            files.push_back(e.path().filename().string());
        }
        std::sort(files.begin(), files.end());
        for (auto& f : files)
            o << f << "\\n";
        o << files.size() << " texture files";
        // also list current bindings
        std::vector<voxel::worldfile::TextureBinding> bindings;
        if (voxel::worldfile::loadTextureManifest(manifestPath(), bindings)) {
            o << "\\n--- bindings ---\\n";
            for (auto& b : bindings)
                o << "mat " << b.mat << " <- " << b.file << " scale=" << b.scale
                  << (b.emissive ? " emissive" : "") << "\\n";
        }
        return { o.str(), false };
    }



    ToolResult Server::listModels() {
        std::ostringstream o;
        std::string dir = std::string(VOXELFORGE_ASSET_DIR) + "/models";
        std::error_code ec;
        std::vector<std::string> files;
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            if (!e.is_regular_file())
                continue;
            std::string ext = e.path().extension().string();
            for (char& c : ext)
                c = char(std::tolower(static_cast<unsigned char>(c)));
            if (ext != ".stl" && ext != ".obj")
                continue;
            files.push_back(e.path().filename().string());
        }
        std::sort(files.begin(), files.end());
        for (auto& f : files)
            o << f << "\\n";
        o << files.size() << " model files";
        return { o.str(), false };
    }



    ToolResult Server::listMicro() {
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (!voxel::worldfile::loadManifest(manifestPath(), layers))
            return { "manifest unreadable", true };
        std::ostringstream o;
        for (auto& l : layers) {
            if (l.role != "micro")
                continue;
            o << l.name << " (" << l.file << ", " << (l.enabled ? "enabled" : "disabled")
              << ") pos=[" << l.pos[0] << "," << l.pos[1] << "," << l.pos[2] << "]"
              << " rot=" << l.rotDeg << " rotX=" << l.rotX << " rotZ=" << l.rotZ;
            if (!l.behaviour.empty())
                o << " behaviour=" << l.behaviour;
            o << "\\n";
        }
        return { o.str(), false };
    }



    ToolResult Server::worldInfo() {
        std::ostringstream o;
        o << "worldSize=" << voxel::WORLD << " voxelSize=" << voxel::VOXEL
          << " waterLevel=" << voxel::WATER_LEVEL
          << " gridSize=" << voxel::GRID_N << " brickSize=" << voxel::BRICK_N
          << " latticeN=1024 materials=" << voxel::kPaletteN
          << " maxLights=" << voxel::kMaxLights;
        return { o.str(), false };
    }



    ToolResult Server::layerStats(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty())
            name = jsonGetString(args, "name");
        if (name.empty())
            name = jsonGetString(args, "file");
        if (name.empty())
            return { "layer_stats needs a \"layer\" (name or file)", true };
        // resolve file
        std::string file = name;
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (voxel::worldfile::loadManifest(manifestPath(), layers)) {
            for (auto& l : layers)
                if (l.name == name || l.file == name) {
                    file = l.file;
                    break;
                }
        }
        if (file.find(".vxw") == std::string::npos)
            file += ".vxw";
        if (!safeLayerRel(file)) return { "layer path must stay inside the scenery: " + file, true };
        voxel::WorldFileData d;
        if (!voxel::worldfile::read(voxel::scenery::root() + "/" + file, d))
            return { "cannot read layer file: " + file, true };
        if (d.voxels.empty())
            return { file + ": 0 voxels", false };
        int mn[3] = { 1 << 30, 1 << 30, 1 << 30 };
        int mx[3] = { -(1 << 30), -(1 << 30), -(1 << 30) };
        for (const auto& v : d.voxels)
            for (int a = 0; a < 3; ++a) {
                int c = a == 0 ? v.x : (a == 1 ? v.y : v.z);
                mn[a] = std::min(mn[a], c);
                mx[a] = std::max(mx[a], c);
            }
        std::ostringstream o;
        o << file << ": " << d.voxels.size() << " voxels, bounds x[" << mn[0]
          << ".." << mx[0] << "] y[" << mn[1] << ".." << mx[1] << "] z["
          << mn[2] << ".." << mx[2] << "], size " << (mx[0] - mn[0] + 1) << "x"
          << (mx[1] - mn[1] + 1) << "x" << (mx[2] - mn[2] + 1) << " voxels (~"
          << ((mx[0] - mn[0] + 1) * 0.1f) << "m x "
          << ((mx[1] - mn[1] + 1) * 0.1f) << "m x "
          << ((mx[2] - mn[2] + 1) * 0.1f) << "m)";
        return { o.str(), false };
    }



    // Phase 4: numeric pixel verification - no vision captions, no shell
    // round-trip. Decodes a PNG and counts pixels matching a predicate:
    //   mode "lava" (default): r>170 && r>b+50 && g<170 && r>g+25
    //   mode "bright": r,g,b all > 180        mode "dark": all < 80
    // Returns count + bounding box of the matches. The agent uses this to
    // prove a live-view change (e.g. lava visible) with numbers.
    ToolResult Server::regionStats(const std::string& args) {
        std::string path = jsonGetString(args, "path");
        if (path.empty()) path = jsonGetString(args, "out");
        if (path.empty())
            return { "region_stats needs path:<png>", true };
        std::string mode = jsonGetString(args, "mode");
        if (mode.empty()) mode = "lava";
        std::vector<int> box;
        bool haveBox = ai::jsonGetIntArray(args, "box", box, 4);
        std::vector<uint8_t> px;
        int w = 0, h = 0;
        if (!voxel::loadPngRGBA8(path, px, w, h) || w <= 0 || h <= 0)
            return { "region_stats: cannot decode " + path, true };
        int bx0 = 0, by0 = 0, bx1 = w - 1, by1 = h - 1;
        if (haveBox && box.size() == 4) {
            bx0 = std::clamp(box[0], 0, w - 1); by0 = std::clamp(box[1], 0, h - 1);
            bx1 = std::clamp(box[2], 0, w - 1); by1 = std::clamp(box[3], 0, h - 1);
        }
        long count = 0, loX = w, loY = h, hiX = -1, hiY = -1;
        for (int y = by0; y <= by1; ++y)
            for (int x = bx0; x <= bx1; ++x) {
                const size_t i = (size_t(y) * size_t(w) + size_t(x)) * 4;
                if (i + 2 >= px.size()) continue;
                const int r = px[i], g = px[i + 1], b = px[i + 2];
                bool match = false;
                if (mode == "lava")   match = r > 170 && r > b + 50 && g < 170 && r > g + 25;
                else if (mode == "bright") match = r > 180 && g > 180 && b > 180;
                else if (mode == "dark")   match = r < 80 && g < 80 && b < 80;
                else return { "region_stats: mode must be lava|bright|dark", true };
                if (match) {
                    ++count;
                    loX = std::min<long>(loX, x); loY = std::min<long>(loY, y);
                    hiX = std::max<long>(hiX, x); hiY = std::max<long>(hiY, y);
                }
            }
        std::ostringstream o;
        o << "region_stats mode=" << mode << " count=" << count;
        if (count > 0)
            o << " bounds=[" << loX << ".." << hiX << "]x[" << loY << ".." << hiY << "]";
        return { o.str(), false };
    }



    // ----- headless render shot ---------------------------------------------
    ToolResult Server::renderShot(const std::string& args) {
        // locate the voxelforge binary next to this executable
        char self[PATH_MAX];
        ssize_t len = readlink("/proc/self/exe", self, sizeof(self) - 1);
        if (len == -1)
            return { "cannot resolve own executable path", true };
        self[len] = '\0';
        std::filesystem::path bin = std::filesystem::path(self).parent_path() / "voxelforge";
        if (!std::filesystem::exists(bin))
            return { "voxelforge binary not found next to vf_mcp (" + bin.string() + ")", true };

        std::string out = jsonGetString(args, "out");
        if (out.empty())
            out = jsonGetString(args, "path");
        if (out.empty()) {
            // Agent screenshots live in the local (gitignored) gallery so
            // the in-app AI panel can show them; unique per call to avoid
            // clobbering a previous turn's evidence.
            const auto now = std::chrono::system_clock::now().time_since_epoch().count();
            out = "workspace/screenshots/shot_" + std::to_string(now) + ".ppm";
            std::error_code dirEc;
            std::filesystem::create_directories("workspace/screenshots", dirEc);
        }

        std::ostringstream cmd;
        cmd << bin.string() << " --shot " << out;
        int w = 0, h = 0;
        ai::jsonGetInt(args, "width", w);
        ai::jsonGetInt(args, "height", h);
        if (w > 0) cmd << " --width " << w;
        if (h > 0) cmd << " --height " << h;
        std::string mode = jsonGetString(args, "mode");
        if (!mode.empty()) cmd << " --mode " << mode;
        std::vector<float> cam;
        if (ai::jsonGetFloatArray(args, "cam", cam, 6) && cam.size() == 6) {
            std::ostringstream c;
            c << cam[0] << "," << cam[1] << "," << cam[2] << "," << cam[3] << ","
              << cam[4] << "," << cam[5];
            cmd << " --cam " << c.str();
        }
        float at = 0.f;
        if (ai::jsonGetFloat(args, "animtime", at))
            cmd << " --animtime " << at;
        std::vector<float> sun;
        if (ai::jsonGetFloatArray(args, "sun", sun, 2) && sun.size() == 2)
            cmd << " --sun " << sun[0] << " " << sun[1];
        // isolate overlay so a session's paints don't pollute the shot
        std::string full = "VF_NO_OVERLAY=1 VF_OVERLAY_PATH=/tmp/opencode/mcp_overlay.vxw " +
                           cmd.str() + " 2>/tmp/opencode/mcp_shot.err";
        int rc = std::system(full.c_str());
        std::ifstream ef("/tmp/opencode/mcp_shot.err");
        std::string err((std::istreambuf_iterator<char>(ef)),
                        std::istreambuf_iterator<char>());
        if (rc != 0)
            return { "render failed (rc=" + std::to_string(rc) + "): " + err.substr(0, 500),
                     true };
        // report output size
        std::error_code ec;
        auto sz = std::filesystem::file_size(out, ec);
        std::ostringstream o;
        o << "rendered " << out << " (" << (ec ? 0 : sz) << " bytes)";
        if (!err.empty())
            o << "\\nstderr: " << err.substr(0, 300);
        return { o.str(), false };
    }



    // ----- inspect layer (bbox + count + material histogram) -----------------
    ToolResult Server::inspectLayer(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty())
            name = jsonGetString(args, "name");
        if (name.empty())
            name = jsonGetString(args, "file");
        if (name.empty())
            name = jsonGetString(args, "path");
        if (name.empty())
            return { "inspect_layer needs a \"layer\"/\"path\"", true };
        std::string file = name;
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (voxel::worldfile::loadManifest(manifestPath(), layers))
            for (auto& l : layers)
                if (l.name == name || l.file == name) {
                    file = l.file;
                    break;
                }
        if (file.find(".vxw") == std::string::npos)
            file += ".vxw";
        if (!safeLayerRel(file)) return { "layer path must stay inside the scenery: " + file, true };
        voxel::WorldFileData d;
        if (!voxel::worldfile::read(voxel::scenery::root() + "/" + file, d))
            return { "cannot read layer file: " + file, true };
        if (d.voxels.empty())
            return { file + ": 0 voxels", false };
        int mn[3] = { 1 << 30, 1 << 30, 1 << 30 };
        int mx[3] = { -(1 << 30), -(1 << 30), -(1 << 30) };
        std::vector<int> hist(voxel::kPaletteN, 0);
        for (const auto& v : d.voxels) {
            int c[3] = { v.x, v.y, v.z };
            for (int a = 0; a < 3; ++a) {
                mn[a] = std::min(mn[a], c[a]);
                mx[a] = std::max(mx[a], c[a]);
            }
            if (v.materialId < voxel::kPaletteN)
                hist[v.materialId]++;
        }
        std::ostringstream o;
        o << file << ": " << d.voxels.size() << " voxels, bounds x[" << mn[0]
          << ".." << mx[0] << "] y[" << mn[1] << ".." << mx[1] << "] z["
          << mn[2] << ".." << mx[2] << "], size " << (mx[0] - mn[0] + 1) << "x"
          << (mx[1] - mn[1] + 1) << "x" << (mx[2] - mn[2] + 1) << " voxels (~"
          << ((mx[0] - mn[0] + 1) * 0.1f) << "m x "
          << ((mx[1] - mn[1] + 1) * 0.1f) << "m x "
          << ((mx[2] - mn[2] + 1) * 0.1f) << "m)\\nmaterial histogram:";
        for (int i = 0; i < voxel::kPaletteN; ++i)
            if (hist[i] > 0)
                o << " " << i << ":" << hist[i];
        return { o.str(), false };
    }



    // ----- probe region: solid/air counts + material histogram ---------------
    ToolResult Server::probeRegion(const std::string& args) {
        // accept lattice cell bounds [x0,y0,z0,x1,y1,z1] or world meters via
        // x0/y0/z0/x1/y1/z1 numbers (metres). Detect: if any value > 1024 treat
        // as... no, just accept cell coords when all ints. Simpler: accept
        // "min":[x,y,z], "max":[x,y,z] in lattice cells, defaulting to a
        // 10-cell cube around origin if absent.
        std::vector<int> mn, mx;
        ai::jsonGetIntArray(args, "min", mn, 3);
        ai::jsonGetIntArray(args, "max", mx, 3);
        // also accept x0..z1
        int x0 = 0, y0 = 0, z0 = 0, x1 = 9, y1 = 9, z1 = 9;
        if (mn.size() == 3 && mx.size() == 3) {
            x0 = mn[0]; y0 = mn[1]; z0 = mn[2];
            x1 = mx[0]; y1 = mx[1]; z1 = mx[2];
        } else {
            ai::jsonGetInt(args, "x0", x0);
            ai::jsonGetInt(args, "y0", y0);
            ai::jsonGetInt(args, "z0", z0);
            ai::jsonGetInt(args, "x1", x1);
            ai::jsonGetInt(args, "y1", y1);
            ai::jsonGetInt(args, "z1", z1);
        }
        if (x0 > x1) std::swap(x0, x1);
        if (y0 > y1) std::swap(y0, y1);
        if (z0 > z1) std::swap(z0, z1);
        x0 = std::clamp(x0, 0, 1023);
        y0 = std::clamp(y0, 0, 1023);
        z0 = std::clamp(z0, 0, 1023);
        x1 = std::clamp(x1, 0, 1023);
        y1 = std::clamp(y1, 0, 1023);
        z1 = std::clamp(z1, 0, 1023);
        long solid = 0, air = 0;
        std::vector<int> hist(voxel::kPaletteN, 0);
        for (int z = z0; z <= z1; ++z)
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    float wx = -0.5f * voxel::WORLD + (x + 0.5f) * voxel::VOXEL;
                    float wy = -0.5f * voxel::WORLD + (y + 0.5f) * voxel::VOXEL;
                    float wz = -0.5f * voxel::WORLD + (z + 0.5f) * voxel::VOXEL;
                    auto s = world().field().sampleWorld({ wx, wy, wz });
                    if (s.d < 0) {
                        ++solid;
                        if (s.mat < voxel::kPaletteN)
                            hist[s.mat]++;
                    } else {
                        ++air;
                    }
                }
        std::ostringstream o;
        o << "region [" << x0 << "," << y0 << "," << z0 << "]-[" << x1 << "," << y1
          << "," << z1 << "]: solid=" << solid << " air=" << air
          << " total=" << (solid + air) << "\\nmaterial histogram:";
        for (int i = 0; i < voxel::kPaletteN; ++i)
            if (hist[i] > 0)
                o << " " << i << ":" << hist[i];
        return { o.str(), false };
    }


    // ----- inspect rig (derive skeleton from a micro layer) -----------------
    ToolResult Server::inspectRig(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty())
            name = jsonGetString(args, "name");
        if (name.empty())
            name = jsonGetString(args, "file");
        if (name.empty())
            return { "inspect_rig needs a \"layer\" (name or file)", true };
        // resolve file
        std::string file = name;
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (voxel::worldfile::loadManifest(manifestPath(), layers))
            for (auto& l : layers)
                if (l.name == name || l.file == name) {
                    file = l.file;
                    break;
                }
        if (file.find(".vxw") == std::string::npos)
            file += ".vxw";
        if (!safeLayerRel(file)) return { "layer path must stay inside the scenery: " + file, true };
        // micro layers live under micro/ possibly; if not found try as-is
        std::string fullPath = voxel::scenery::root() + "/" + file;
        voxel::WorldFileData d;
        if (!voxel::worldfile::read(fullPath, d))
            return { "cannot read layer file: " + file, true };
        if (d.voxels.empty())
            return { file + ": empty", true };
        // build field + derive rig
        voxel::MicroField field;
        std::string err;
        if (!voxel::buildMicroField(d.voxels, d.meta, field, &err))
            return { "buildMicroField failed: " + err, true };
        voxel::MicroRig rig;
        if (!voxel::deriveMicroRig(field, rig))
            return { "deriveMicroRig failed", true };
        const char* roleNames[] = { "spine", "leg", "head", "tail", "neck" };
        std::ostringstream o;
        o << file << ": " << rig.bones.size() << " bones, " << rig.legCount
          << " legs, spine axis " << (rig.forward.x != 0 ? "X" : "Z")
          << ", length " << rig.length << " m\\n";
        for (size_t i = 0; i < rig.bones.size(); ++i) {
            const auto& b = rig.bones[i];
            const char* rn = (int(b.role) >= 0 && int(b.role) < 5)
                                 ? roleNames[int(b.role)]
                                 : "?";
            o << i << ": " << rn << " parent=" << b.parent
              << " a=(" << b.a.x << "," << b.a.y << "," << b.a.z << ")"
              << " b=(" << b.b.x << "," << b.b.y << "," << b.b.z << ")"
              << " len=" << glm::length(b.b - b.a) << "\\n";
        }
        return { o.str(), false };
    }



    ToolResult Server::furStats(const std::string& /*args*/) {
        // Read .opencode/fur_stats.json (written by loadMicroObjects).
        std::string path = ".opencode/fur_stats.json";
        std::ifstream f(path);
        if (!f) {
            // try relative to asset dir parent
            path = std::string(VOXELFORGE_ASSET_DIR) + "/../.opencode/fur_stats.json";
            f.open(path);
        }
        if (!f)
            return { "fur_stats.json not found (run the app first)", true };
        std::ostringstream buf;
        buf << f.rdbuf();
        return { buf.str(), false };
    }

