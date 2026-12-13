#include "ai/mcp_server.hpp"
#include "ai/mcp_internal.hpp"

using namespace mcp_detail;


    ToolResult Server::addShape(const std::string& tool, const std::string& args) {
        glm::ivec3 anchor;
        std::string err;
        if (!resolveAnchor(args, anchor, err))
            return { err, true };

        int mat = 6;
        ai::jsonGetInt(args, "material", mat) || ai::jsonGetInt(args, "mat", mat);
        mat = std::clamp(mat, 0, 15);

        std::vector<voxel::VoxelRecord> recs;
        // optional explicit colour/response (overrides the palette)
        std::vector<int> rgb;
        int refl = -1, rough = -1;
        if (ai::jsonGetIntArray(args, "rgb", rgb, 3))
            ; // collected below
        ai::jsonGetInt(args, "refl", refl);
        ai::jsonGetInt(args, "rough", rough);
        auto finishAppearance = [&]() {
            if (!rgb.empty() || refl >= 0 || rough >= 0) {
                int r = rgb.size() > 0 ? rgb[0] : -1;
                int g = rgb.size() > 1 ? rgb[1] : -1;
                int b = rgb.size() > 2 ? rgb[2] : -1;
                applyAppearance(recs, r, g, b, refl, rough);
            }
        };

        if (tool == "add_box") {
            std::vector<int> sz;
            if (!ai::jsonGetIntArray(args, "size", sz, 3)) {
                // accept meters ("size_m") as a courtesy
                std::vector<float> sm;
                if (ai::jsonGetFloatArray(args, "size_m", sm, 3)) {
                    sz = { int(std::lround(sm[0] / voxel::VOXEL)),
                            int(std::lround(sm[1] / voxel::VOXEL)),
                            int(std::lround(sm[2] / voxel::VOXEL)) };
                } else {
                    sz = { 4, 4, 4 }; // conservative default prop
                }
            }
            glm::ivec3 s = glm::clamp(glm::ivec3(sz[0], sz[1], sz[2]),
                                       glm::ivec3(1), glm::ivec3(32));
            recs = editable.makeBox(anchor, s, uint8_t(mat));
        } else if (tool == "add_cylinder") {
            float r = 0.35f, h = 0.9f;
            ai::jsonGetFloat(args, "radius", r);
            ai::jsonGetFloat(args, "height", h);
            recs = editable.makeCylinderY(anchor, r, h, uint8_t(mat));
        } else if (tool == "add_ellipsoid") {
            std::vector<float> rad{ 0.5f, 0.5f, 0.5f };
            ai::jsonGetFloatArray(args, "radius", rad, 3);
            if (rad.size() != 3)
                rad = { 0.5f, 0.5f, 0.5f };
            recs = editable.makeEllipsoid(
                anchor, { rad[0], rad[1], rad[2] }, uint8_t(mat));
        } else if (tool == "add_stamp") {
            std::vector<ai::StampCellLite> cells;
            if (!ai::parseStampCells(args, cells))
                return { "add_stamp needs cells:[{dx,dy,dz,mat},...]", true };
            if (cells.size() > 1000)
                cells.resize(1000);
            std::vector<voxel::StampCell> scs;
            for (auto& c : cells)
                scs.push_back({ int8_t(c.dx), int8_t(c.dy), int8_t(c.dz),
                                uint8_t(std::clamp(c.mat, 0, 15)) });
            recs = editable.makeStamp(anchor, scs);
        } else {
            return { "unknown add-tool", true };
        }

        finishAppearance();
        size_t added = editable.append(recs);
        if (added == 0)
            return { "nothing added (all cells overlap existing edits)", true };
        char buf[224];
        snprintf(buf, sizeof(buf), "%zu voxels added at anchor [%d %d %d]; "
                                    "the running app hot-reloads within ~1 s "
                                    "(visible in every render mode)",
                 added, anchor.x, anchor.y, anchor.z);
        return { buf, false };
    }



    // Arbitrary shape from explicit voxel cells (relative to anchor). Each cell
    // may override colour/response; otherwise the material palette is used.
    ToolResult Server::addVoxels(const std::string& args) {
        glm::ivec3 anchor;
        std::string err;
        if (!resolveAnchor(args, anchor, err))
            return { err, true };
        std::vector<RawVox> cells;
        if (!parseRawVoxels(args, "cells", cells, 20000))
            return { "add_voxels needs cells:[{dx,dy,dz,mat?,r?,g?,b?,refl?,"
                     "rough?,tex?},...]",
                     true };
        std::vector<voxel::VoxelRecord> recs;
        recs.reserve(cells.size());
        for (auto& c : cells) {
            int ax = anchor.x + c.x, ay = anchor.y + c.y, az = anchor.z + c.z;
            if (ax < 0 || ay < 0 || az < 0 || ax >= 1024 || ay >= 1024 || az >= 1024)
                continue;
            recs.push_back(voxel::makeVoxelRecord(ax, ay, az, uint8_t(c.mat), c.r,
                                                  c.g, c.b, c.refl, c.rough,
                                                  c.tex));
        }
        // Optional \"name\"/\"layer\": write to a standalone named object layer
        // instead of ai_edits. This makes every add addressable and removable
        // (delete_voxels/undo_call work on named layers) - the old behaviour
        // of dumping everything into ai_edits left no surgical way back.
        std::string layerName = jsonGetString(args, "name");
        if (layerName.empty()) layerName = jsonGetString(args, "layer");
        if (!layerName.empty()) {
            if (!editable.writeObjectLayer(layerName, recs))
                return { "add_voxels: failed to write object layer \"" + layerName +
                         "\" (illegal name or manifest error)", true };
            char buf2[256];
            snprintf(buf2, sizeof(buf2),
                     "%zu voxels added to named object layer \"%s\" (.vxw "
                     "registered + enabled); the running app hot-reloads "
                     "within ~1 s",
                     recs.size(), layerName.c_str());
            return { buf2, false };
        }

        size_t added = editable.append(recs);
        if (added == 0)
            return { "nothing added (cells empty or all out of bounds)", true };
        char buf[224];
        snprintf(buf, sizeof(buf), "%zu voxels added to ai_edits at anchor "
                                    "[%d %d %d]; the running app hot-reloads "
                                    "within ~1 s",
                 added, anchor.x, anchor.y, anchor.z);
        return { buf, false };
    }



    // Create or overwrite a standalone named object layer from absolute voxels.
    ToolResult Server::writeObject(const std::string& args) {
        std::string name = jsonGetString(args, "name");
        if (name.empty())
            name = jsonGetString(args, "layer");
        if (name.empty())
            return { "write_object needs a \"name\"", true };
        std::vector<voxel::VoxelRecord> recs;

        // Composed-object path: a list of primitives relative to one base
        // anchor (the same anchor/ground convention as the add_* tools). This
        // is the easy way to build a creature: one call, many primitives.
        std::vector<ShapeSpec> shapes;
        if (parseShapes(args, shapes, 512)) {
            glm::ivec3 base;
            std::string err;
            if (!resolveAnchor(args, base, err))
                return { err, true };
            for (auto& sh : shapes) {
                glm::ivec3 sa = glm::clamp(
                    glm::ivec3(base.x + sh.at[0], base.y + sh.at[1],
                                base.z + sh.at[2]),
                    glm::ivec3(0), glm::ivec3(1023));
                int m = std::clamp(sh.mat, 0, 15);
                std::vector<voxel::VoxelRecord> part;
                if (sh.type == "box") {
                    glm::ivec3 s = glm::clamp(
                        glm::ivec3(sh.size[0], sh.size[1], sh.size[2]),
                        glm::ivec3(1), glm::ivec3(64));
                    part = editable.makeBox(sa, s, uint8_t(m));
                } else if (sh.type == "ellipsoid") {
                    part = editable.makeEllipsoid(
                        sa, glm::vec3(sh.radii[0], sh.radii[1], sh.radii[2]),
                        uint8_t(m));
                } else if (sh.type == "cylinder") {
                    part = editable.makeCylinderY(sa, sh.radius, sh.height,
                                                  uint8_t(m));
                }
                // unknown type -> skipped
                if (sh.rgb[0] >= 0 || sh.refl >= 0 || sh.rough >= 0)
                    applyAppearance(part, sh.rgb[0], sh.rgb[1], sh.rgb[2],
                                    sh.refl, sh.rough);
                recs.insert(recs.end(), part.begin(), part.end());
            }
            if (recs.empty())
                return { "shapes produced no voxels (check types/sizes)", true };
        } else {
            // Raw-voxel path: explicit absolute cells.
            std::vector<RawVox> cells;
            if (!parseRawVoxels(args, "voxels", cells, 200000))
                return { "write_object needs shapes:[...] or "
                         "voxels:[{x,y,z,mat?,r?,g?,b?,refl?,rough?,tex?},...]",
                         true };
            recs.reserve(cells.size());
            for (auto& c : cells) {
                if (c.rel)
                    return { "write_object voxels must use absolute x,y,z (not "
                             "dx,dy,dz)",
                             true };
                if (c.x < 0 || c.y < 0 || c.z < 0 || c.x >= 1024 || c.y >= 1024 ||
                    c.z >= 1024)
                    continue;
                recs.push_back(voxel::makeVoxelRecord(c.x, c.y, c.z,
                                                    uint8_t(c.mat), c.r, c.g,
                                                    c.b, c.refl, c.rough,
                                                    c.tex));
            }
            if (recs.empty())
                return { "write_object: no valid voxels", true };
        }

        if (!editable.writeObjectLayer(name, recs))
            return { "write_object failed (illegal name or manifest error)",
                     true };
        char buf[256];
        snprintf(buf, sizeof(buf),
                 "wrote %zu voxels to object layer \"%s\" (.vxw registered + "
                 "enabled); the running app hot-reloads within ~1 s",
                 recs.size(), name.c_str());
        return { buf, false };
    }



    // Dump an existing object layer's voxels so an AI can read-modify-write it.
    ToolResult Server::readObject(const std::string& args) {
        std::string name = jsonGetString(args, "name");
        if (name.empty())
            name = jsonGetString(args, "layer");
        if (name.empty())
            return { "read_object needs a \"name\"", true };
        std::string safe = voxel::EditableWorld::sanitizeLayerName(name);
        if (safe.empty())
            return { "illegal layer name", true };
        voxel::WorldFileData d;
        if (!voxel::worldfile::read(
                voxel::scenery::root() + "/" + safe + ".vxw", d))
            return { "cannot read layer (missing or corrupt .vxw)", true };
        std::ostringstream o;
        // AABB + physical size: a CPU-side sanity check (no GPU needed) so an
        // agent can confirm an object's proportions before rendering.
        if (!d.voxels.empty()) {
            int mn[3] = { 1 << 30, 1 << 30, 1 << 30 };
            int mx[3] = { -(1 << 30), -(1 << 30), -(1 << 30) };
            for (const auto& v : d.voxels) {
                int c[3] = { v.x, v.y, v.z };
                for (int a = 0; a < 3; ++a) {
                    mn[a] = std::min(mn[a], c[a]);
                    mx[a] = std::max(mx[a], c[a]);
                }
            }
            int dim[3] = { mx[0] - mn[0] + 1, mx[1] - mn[1] + 1, mx[2] - mn[2] + 1 };
            o << "object \"" << safe << "\": " << d.voxels.size() << " voxels, "
              << "bounds x[" << mn[0] << ".." << mx[0] << "] y[" << mn[1] << ".."
              << mx[1] << "] z[" << mn[2] << ".." << mx[2] << "], size "
              << dim[0] << "x" << dim[1] << "x" << dim[2] << " voxels (~"
              << (dim[0] * 0.1f) << "m x " << (dim[1] * 0.1f) << "m x "
              << (dim[2] * 0.1f) << "m)\n";
        } else {
            o << "object \"" << safe << "\": 0 voxels\n";
        }
        // Cap the listing so the transport stays small; the AI can re-query a
        // sub-region by asking for specific cells if it needs them all.
        size_t shown = std::min<size_t>(d.voxels.size(), 2000);
        for (size_t i = 0; i < shown; ++i) {
            const auto& v = d.voxels[i];
            o << "{\"x\":" << v.x << ",\"y\":" << v.y << ",\"z\":" << v.z
              << ",\"mat\":" << int(v.materialId) << ",\"r\":" << int(v.r)
              << ",\"g\":" << int(v.g) << ",\"b\":" << int(v.b)
              << ",\"refl\":" << int(v.reflectivity)
              << ",\"rough\":" << int(v.roughness)
              << ",\"tex\":" << int(v.reserved) << "}\n"; // per-cell atlas slot
        }
        if (d.voxels.size() > shown)
            o << "... (" << (d.voxels.size() - shown) << " more)\n";
        return { o.str(), false };
    }



    ToolResult Server::deleteObject(const std::string& args) {
        std::string name = jsonGetString(args, "name");
        if (name.empty())
            name = jsonGetString(args, "layer");
        if (name.empty())
            return { "delete_object needs a \"name\"", true };
        if (!editable.deleteObjectLayer(name))
            return { "cannot delete layer (absent, protected, or illegal name)",
                     true };
        return { "deleted object layer \"" + name +
                     "\"; the running app hot-reloads within ~1 s",
                 false };
    }



    // Studio parity for micro animations: author a bone key in a .anim clip
    // using the SAME quantisation/seeding rule as studioKeyAt and sampleTrackEuler.
    ToolResult Server::clipKey(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty()) name = jsonGetString(args, "name");
        if (name.empty()) return { "clip_key needs a \"layer\"", true };
        int boneId = -1;
        ai::jsonGetInt(args, "bone", boneId);
        if (boneId < 0) return { "clip_key needs \"bone\" (id >= 0)", true };
        float t = 0.f;
        if (!ai::jsonGetFloat(args, "time", t) || t < 0.f)
            return { "clip_key needs \"time\" >= 0", true };
        std::vector<float> rot;
        if (!ai::jsonGetFloatArray(args, "rot", rot, 3))
            return { "clip_key needs \"rot\":[rx,ry,rz] in degrees", true };
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (!voxel::worldfile::loadManifest(manifestPath(), layers))
            return { "manifest unreadable", true };
        voxel::worldfile::WorldLayer* layer = nullptr;
        for (auto& l : layers)
            if (l.name == name || l.file == name) { layer = &l; break; }
        if (!layer || layer->role != "micro")
            return { "clip_key needs a role:\"micro\" layer", true };
        std::string rel = jsonGetString(args, "clip");
        if (rel.empty()) {
            const size_t slash = layer->file.find_last_of('/');
            const std::string base = slash == std::string::npos
                ? layer->file.substr(0, layer->file.find_last_of('.'))
                : layer->file.substr(slash + 1, layer->file.find_last_of('.') - slash - 1);
            rel = (slash == std::string::npos ? std::string("micro/")
                                              : layer->file.substr(0, slash + 1)) +
                  base + ".anim";
        }
        const std::string path = voxel::scenery::root() + "/" + rel;
        voxel::MicroClip clip;
        if (!voxel::readMicroClip(path, clip)) {
            clip = voxel::MicroClip();
            clip.name = "studio";
            clip.description = "authored through vf_mcp clip_key";
            clip.layer = layer->file;
            clip.length = std::max(2.f, t + 0.5f);
            clip.fps = 30.f;
            clip.loop = true;
            clip.clock = voxel::ClipClock::Time;
            clip.speed = 0.20f;
            clip.stride = 0.90f;
            clip.blendIn = 0.20f;
        }
        clip.length = std::max(clip.length, t + 0.5f);
        voxel::BoneTrack* track = nullptr;
        for (auto& tr : clip.tracks)
            if (tr.boneId == uint32_t(boneId)) { track = &tr; break; }
        if (!track) {
            clip.tracks.push_back({});
            track = &clip.tracks.back();
            track->boneId = uint32_t(boneId);
        }
        const float step = clip.fps > 1e-3f ? 1.f / clip.fps : 1.f / 30.f;
        t = std::round(t / step) * step;
        voxel::BoneKey* key = nullptr;
        for (auto& k : track->keys)
            if (std::abs(k.t - t) < 0.5f * step) { key = &k; break; }
        if (!key) {
            voxel::BoneKey k;
            k.t = t;
            k.rotDeg = voxel::sampleTrackEuler(track->keys, t); // seed from the blend
            k.ease = voxel::ClipEase::Smooth;
            track->keys.push_back(k);
            std::sort(track->keys.begin(), track->keys.end(),
                      [](const voxel::BoneKey& a, const voxel::BoneKey& b) { return a.t < b.t; });
            for (auto& kk : track->keys)
                if (std::abs(kk.t - t) < 0.5f * step) { key = &kk; break; }
        }
        key->rotDeg = glm::vec3(rot[0], rot[1], rot[2]);
        std::string ease = jsonGetString(args, "ease");
        if (ease == "step") key->ease = voxel::ClipEase::Step;
        else if (ease == "linear") key->ease = voxel::ClipEase::Linear;
        else key->ease = voxel::ClipEase::Smooth;
        if (!voxel::writeMicroClip(path, clip))
            return { "cannot write clip: " + path, true };
        bool listed = false;
        for (const auto& c : layer->clips) if (c == rel) listed = true;
        if (!listed) {
            layer->clips.push_back(rel);
            if (!voxel::worldfile::writeManifest(manifestPath(), layers))
                return { "clip written but manifest update failed", true };
        }
        reloadWorld();
        return { "clip_key " + rel + ": bone " + std::to_string(boneId) +
                 " t=" + std::to_string(t) + " rot=(" + std::to_string(rot[0]) + "," +
                 std::to_string(rot[1]) + "," + std::to_string(rot[2]) + "), " +
                 std::to_string(track->keys.size()) + " key(s); the app hot-reloads",
                 false };
    }



    // Region-scoped recolor using the shared selector. Keeps recolor_layer as
    // the whole-layer sugar; this is the surgical, dry-run-able version.
    ToolResult Server::paintCells(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty()) name = jsonGetString(args, "name");
        if (name.empty()) return { "paint needs a \"layer\"", true };
        int toMat = -1, filter = materialFilter(args);
        ai::jsonGetInt(args, "mat", toMat) || ai::jsonGetInt(args, "material", toMat);
        std::vector<voxel::selector::Spec> specs;
        std::string err;
        if (!parseSelector(args, filter, specs, err))
            return { err, true };
        int r = -1, g = -1, b = -1, refl = -1, rough = -1, tex = -1;
        ai::jsonGetInt(args, "r", r); ai::jsonGetInt(args, "g", g);
        ai::jsonGetInt(args, "b", b);
        ai::jsonGetInt(args, "refl", refl); ai::jsonGetInt(args, "rough", rough);
        ai::jsonGetInt(args, "tex", tex);
        if (toMat < 0 && r < 0 && g < 0 && b < 0 && refl < 0 && rough < 0 && tex < 0)
            return { "paint needs at least one of mat/r/g/b/refl/rough/tex", true };
        if (toMat >= int(voxel::kPaletteN))
            return { "mat must be 0.." + std::to_string(voxel::kPaletteN - 1), true };

        std::string file = name;
        bool protectedLayer = false;
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (voxel::worldfile::loadManifest(manifestPath(), layers))
            for (auto& l : layers)
                if (l.name == name || l.file == name) {
                    file = l.file;
                    if (l.role == "landscape" || l.role == "packed") protectedLayer = true;
                    break;
                }
        if (file.find(".vxw") == std::string::npos) file += ".vxw";
        if (!safeLayerRel(file)) return { "layer path must stay inside the scenery: " + file, true };
        if (protectedLayer) return { "refusing to paint protected layer " + file, true };
        if (file == "ai_edits.vxw")
            return { "paint ai_edits via stamp(mat/...) in the store lane", true };
        const std::string path = voxel::scenery::root() + "/" + file;
        voxel::WorldFileData d;
        if (!voxel::worldfile::read(path, d))
            return { "cannot read layer file: " + file, true };
        voxel::selector::Selection sel;
        if (!voxel::selector::selectCells(d.voxels, specs, sel, err))
            return { err, true };
        std::array<int, int(voxel::kPaletteN)> before{}, after{};
        for (const auto& v : d.voxels)
            before[std::min(int(v.materialId), int(voxel::kPaletteN) - 1)]++;
        int touched = 0;
        for (auto& v : d.voxels) {
            if (!sel.contains(v.x, v.y, v.z)) continue;
            ++touched;
            if (toMat >= 0) v.materialId = uint8_t(toMat);
            if (r >= 0) v.r = uint8_t(std::clamp(r, 0, 255));
            if (g >= 0) v.g = uint8_t(std::clamp(g, 0, 255));
            if (b >= 0) v.b = uint8_t(std::clamp(b, 0, 255));
            if (refl >= 0) v.reflectivity = uint8_t(std::clamp(refl, 0, 255));
            if (rough >= 0) v.roughness = uint8_t(std::clamp(rough, 0, 255));
            if (tex >= 0) v.reserved = uint8_t(std::clamp(tex, 0, 255));
        }
        after.fill(0);
        for (const auto& v : d.voxels)
            after[std::min(int(v.materialId), int(voxel::kPaletteN) - 1)]++;
        std::ostringstream o;
        for (size_t i = 0; i < specs.size(); ++i)
            o << (i ? " + " : "") << specs[i].describe();
        o << "\n  " << sel.summary() << " -> recoloured " << touched << " cells\n";
        for (int m = 0; m < int(voxel::kPaletteN); ++m)
            if (before[m] || after[m])
                o << "  mat " << m << ": " << before[m] << " -> " << after[m] << "\n";
        int dry = 0; ai::jsonGetInt(args, "dry_run", dry);
        if (dry) return { o.str() + "dry run, nothing written", false };
        const std::string tmp = voxel::worldfile::tempPathFor(path);
        std::error_code ec;
        if (!voxel::worldfile::write(tmp, d)) {
            std::remove(tmp.c_str());
            return { "failed to write " + tmp, true };
        }
        std::filesystem::rename(tmp, path, ec);
        if (ec) { std::remove(tmp.c_str()); return { "failed to replace " + file, true }; }
        reloadWorld();
        return { o.str() + "the running app hot-reloads within ~1 s", false };
    }



    // ----- intent builders: intent -> cells, generated on the server ---------
    ToolResult Server::buildPath(const std::string& args) {
        std::vector<float> a, b;
        if (!ai::jsonGetFloatArray(args, "from", a, 2) ||
            !ai::jsonGetFloatArray(args, "to", b, 2))
            return { "add_path needs from:[x,z] and to:[x,z] in metres", true };
        float width = 0.4f, step = 0.2f;
        ai::jsonGetFloat(args, "width", width);
        ai::jsonGetFloat(args, "step", step);
        int mat = 3;
        ai::jsonGetInt(args, "mat", mat) || ai::jsonGetInt(args, "material", mat);
        if (width <= 0.f || width > 12.f || step <= 0.f || step > 5.f ||
            mat < 0 || mat >= int(voxel::kPaletteN))
            return { "add_path: width 0..12, step 0..5, mat valid", true };
        int allow = 0;
        ai::jsonGetInt(args, "allow_keepout", allow);
        const float mx = 0.5f * (a[0] + b[0]), mz = 0.5f * (a[1] + b[1]);
        if (!allow && (ai::builders::inKeepOut(a[0], a[1]) ||
                       ai::builders::inKeepOut(b[0], b[1]) ||
                       ai::builders::inKeepOut(mx, mz)))
            return { "add_path crosses the live_edit keep-out (world x -3..3, "
                     "z -1..6); pass allow_keepout:true only if you know the "
                     "carve-water test depends on that region", true };
        const float dx = b[0] - a[0], dz = b[1] - a[1];
        const float len = std::sqrt(dx * dx + dz * dz);
        const float inv = len > 1e-5f ? 1.f / len : 0.f;
        const float px = -dz * inv, pz = dx * inv; // lateral unit vector
        const int lanes = std::max(1, int(std::ceil(width / voxel::VOXEL)));
        const auto height = [this](float x, float z) {
            return world().field().terrainHeightAtWorld(x, z);
        };
        std::vector<voxel::VoxelRecord> recs;
        for (int lane = 0; lane < lanes; ++lane) {
            const float off = (float(lane) - 0.5f * float(lanes - 1)) * voxel::VOXEL;
            auto recsLane = ai::builders::path(
                { a[0] + px * off, a[1] + pz * off },
                { b[0] + px * off, b[1] + pz * off }, step, mat, height);
            recs.insert(recs.end(), recsLane.begin(), recsLane.end());
        }
        if (recs.empty())
            return { "add_path produced no cells", true };
        std::string name = jsonGetString(args, "name");
        if (name.empty()) name = "mcp_path_" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        if (!editable.writeObjectLayer(name, recs))
            return { "add_path: failed to write layer (illegal name?)", true };
        return { "add_path '" + name + "': " + std::to_string(recs.size()) +
                 " cells over " + std::to_string(int(std::ceil(len / step)) + 1) +
                 " samples, ground sampled per cell; the app hot-reloads", false };
    }



    ToolResult Server::buildTree(const std::string& args) {
        glm::ivec3 anchor;
        std::string err;
        if (!resolveAnchor(args, anchor, err))
            return { err, true };
        float height = 2.5f, canopy = 1.1f;
        ai::jsonGetFloat(args, "height", height);
        ai::jsonGetFloat(args, "canopy_r", canopy);
        unsigned int seed = 1;
        { int s = 1; ai::jsonGetInt(args, "seed", s); seed = unsigned(s); }
        if (height < 0.3f || height > 12.f || canopy < 0.2f || canopy > 6.f)
            return { "add_tree: height 0.3..12, canopy_r 0.2..6", true };
        auto recs = ai::builders::tree(anchor, height, canopy, seed);
        std::string name = jsonGetString(args, "name");
        if (name.empty()) name = "mcp_tree_" + std::to_string(seed);
        if (!editable.writeObjectLayer(name, recs))
            return { "add_tree: failed to write layer", true };
        return { "add_tree '" + name + "': " + std::to_string(recs.size()) +
                 " cells (seed " + std::to_string(seed) + "); deterministic; "
                 "the app hot-reloads", false };
    }



    ToolResult Server::stampTool(const std::string& args) {
        int cell[3] = {};
        std::string err;
        // A screen click is resolved by the App through pickAtWindowPos; no
        // cell is needed on this side, but one is still accepted (and remains
        // the deterministic form used by the gate).
        std::vector<float> scr;
        if (!ai::jsonGetFloatArray(args, "screen", scr, 2) &&
            !ai::jsonGetFloatArray(args, "pixel", scr, 2) &&
            !parseCellArg(args, cell, err))
            return { err, true };
        std::string mode = jsonGetString(args, "mode");
        if (mode.empty()) mode = jsonGetString(args, "brush");
        static const char* kModes[] = { "carve", "add", "delete", "paint", "smooth" };
        bool ok = false;
        for (const char* m : kModes) if (mode == m) ok = true;
        if (!ok)
            return { "stamp needs mode: carve|add|delete|paint|smooth", true };
        float diameter = 2.f, depth = 1.5f, strength = 0.65f;
        ai::jsonGetFloat(args, "diameter", diameter);
        ai::jsonGetFloat(args, "depth", depth);
        ai::jsonGetFloat(args, "strength", strength);
        int mat = -1; ai::jsonGetInt(args, "mat", mat);
        if (diameter < 0.1f || diameter > 32.f || depth < 0.1f || depth > 12.f ||
            strength < 0.f || strength > 1.f || mat >= int(voxel::kPaletteN))
            return { "stamp: diameter 0.1..32, depth 0.1..12, strength 0..1, mat 0.."
                     + std::to_string(voxel::kPaletteN - 1), true };
        // Phase 2: optional inline report. Default (wait_ms absent/0) keeps
        // the queued behavior that the gate and callers rely on.
        int waitMs = 0;
        ai::jsonGetInt(args, "wait_ms", waitMs);
        return postIntent("stamp", args, std::clamp(waitMs, 0, 3000));
    }



    // Surgically remove CELLS from an existing layer, leaving the rest of the
    // layer (and its manifest entry/placement) intact. This is the missing
    // counterpart to delete_object (whole layer) and clear_edits (ai_edits
    // only); it is how you take ONE tree out of a 150k-cell forest layer.
    //
    // Selectors (unioned if several are given):
    //   box:[x0,y0,z0,x1,y1,z1]   inclusive lattice cells
    //   min:[x,y,z], max:[x,y,z]  same, spelled as two corners
    //   anchor:[x,y,z] + radius:<metres>       sphere around the cell centre
    //   anchor:[x,y,z] + component:true        the whole connected component
    //   connectivity:26            optional (default 6) for component mode
    //   mat / from / material:<id> optional material filter
    //   dry_run:true               report the selection without writing
    ToolResult Server::deleteVoxels(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty()) name = jsonGetString(args, "name");
        if (name.empty()) return { "delete_voxels needs a \"layer\"", true };

        std::string file = name;
        bool protectedLayer = false;
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (voxel::worldfile::loadManifest(manifestPath(), layers))
            for (auto& l : layers)
                if (l.name == name || l.file == name) {
                    file = l.file;
                    if (l.role == "landscape" || l.role == "packed")
                        protectedLayer = true;
                    break;
                }
        if (file.find(".vxw") == std::string::npos) file += ".vxw";
        if (!safeLayerRel(file)) return { "layer path must stay inside the scenery: " + file, true };
        if (protectedLayer)
            return { "refusing to carve protected layer " + file +
                     " (landscape/packed)", true };
        if (file == "ai_edits.vxw")
            return { "carve ai_edits with the in-app brush/Undo instead "
                     "(the app owns that layer's live state)", true };

        const std::string path = voxel::scenery::root() + "/" + file;
        voxel::WorldFileData d;
        if (!voxel::worldfile::read(path, d))
            return { "cannot read layer file: " + file, true };
        const size_t total = d.voxels.size();
        if (total == 0)
            return { file + ": layer is empty", true };

        // The shared selector grammar is the single implementation of box /
        // sphere / material-masked component used by EVERY cell verb.
        int matFilter = materialFilter(args);
        ai::jsonGetInt(args, "mat", matFilter) ||
            ai::jsonGetInt(args, "material", matFilter);
        int dryFlag = 0;
        ai::jsonGetInt(args, "dry_run", dryFlag);
        std::vector<int> box, anc;
        const bool hasBox = ai::jsonGetIntArray(args, "box", box, 6);
        const bool hasMinMax = ai::jsonGetIntArray(args, "min", box, 3) &&
                               ai::jsonGetIntArray(args, "max", anc, 3);
        const bool hasAnchor = ai::jsonGetIntArray(args, "anchor", anc, 3);
        if (!hasBox && !hasMinMax && !hasAnchor)
            return { "delete_voxels needs box:[x0,y0,z0,x1,y1,z1] (or min/max), "
                     "or anchor + radius (metres) / component:true", true };
        std::vector<voxel::selector::Spec> specs;
        std::string selErr;
        if (!parseSelector(args, matFilter, specs, selErr))
            return { selErr, true };
        voxel::selector::Selection sel;
        if (!voxel::selector::selectCells(d.voxels, specs, sel, selErr))
            return { selErr.empty() ? file + ": no cells matched the selection" : selErr, true };
        const size_t removeCount = sel.size();
        if (removeCount >= total)
            return { "selection covers every cell of " + file +
                     "; use delete_object to remove the whole layer", true };

        std::vector<voxel::VoxelRecord> keep;
        keep.reserve(total - removeCount);
        for (const auto& v : d.voxels)
            if (!sel.contains(v.x, v.y, v.z))
                keep.push_back(v);
        const int* mn = sel.lo;
        const int* mx = sel.hi;
        std::ostringstream o;
        o << (dryFlag ? "would carve " : "carved ") << removeCount << " of "
          << total << " cells from " << file << " (bounds ["
          << mn[0] << ".." << mx[0] << "] [" << mn[1] << ".." << mx[1]
          << "] [" << mn[2] << ".." << mx[2] << "]), " << keep.size()
          << " remain";
        if (dryFlag)
            return { o.str() + "; dry run, nothing written", false };
        d.voxels = std::move(keep);

        // Same atomic temp+rename contract as writeManifest / OverlayWriter:
        // never truncate a tracked .vxw in place (a crash would leave a
        // corrupt layer and no way back).
        const std::string tmp = voxel::worldfile::tempPathFor(path);
        std::error_code ec;
        if (!voxel::worldfile::write(tmp, d)) {
            std::remove(tmp.c_str());
            return { "failed to write " + tmp + "; original layer untouched", true };
        }
        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            std::remove(tmp.c_str());
            return { "failed to replace " + file + "; original layer untouched", true };
        }
        // This server caches a LayeredWorld; worldSignature() watches only
        // world.json / ai_edits.vxw, so an object-layer carve needs an
        // explicit reload before probe/ground answer from the new content.
        reloadWorld();
        o << "; the running app hot-reloads within ~1 s. Not undoable - "
             "keep a backup of the .vxw before carving.";
        return { o.str(), false };
    }



    // Cell-level carve of the ai_edits live layer. delete_voxels refuses
    // ai_edits because the running app owns that file's live state; this tool
    // is the explicit, snapshot-backed escape hatch for removing a bad add
    // (e.g. a flat lava disk) surgically instead of clear_edits (nuke all).
    // Requires confirm:true. Writes atomically via temp+rename and leaves a
    // labelled .bak beside the file so undo_call/restore_snapshot can revert.
    ToolResult Server::deleteEdits(const std::string& args) {
        int confirmed = 0;
        ai::jsonGetInt(args, "confirm", confirmed);
        if (!confirmed)
            return { "delete_edits requires confirm:true (it carves the live "
                     "ai_edits layer); use dry_run:true first to see the "
                     "selection", true };

        const std::string path = voxel::scenery::root() + "/" +
                                 voxel::EditableWorld::kFileName;
        voxel::WorldFileData d;
        if (!voxel::worldfile::read(path, d))
            return { "cannot read ai_edits.vxw", true };
        const size_t total = d.voxels.size();
        if (total == 0)
            return { "ai_edits.vxw is empty", true };

        int matFilter = materialFilter(args);
        ai::jsonGetInt(args, "mat", matFilter) ||
            ai::jsonGetInt(args, "material", matFilter);
        int dryFlag = 0;
        ai::jsonGetInt(args, "dry_run", dryFlag);
        std::vector<int> box, anc;
        const bool hasBox = ai::jsonGetIntArray(args, "box", box, 6);
        const bool hasMinMax = ai::jsonGetIntArray(args, "min", box, 3) &&
                               ai::jsonGetIntArray(args, "max", anc, 3);
        const bool hasAnchor = ai::jsonGetIntArray(args, "anchor", anc, 3);
        if (!hasBox && !hasMinMax && !hasAnchor)
            return { "delete_edits needs box:[x0,y0,z0,x1,y1,z1] (or min/max) "
                     "or anchor + radius/component", true };
        std::vector<voxel::selector::Spec> specs;
        std::string selErr;
        if (!parseSelector(args, matFilter, specs, selErr))
            return { selErr, true };
        voxel::selector::Selection sel;
        if (!voxel::selector::selectCells(d.voxels, specs, sel, selErr))
            return { selErr.empty() ? "ai_edits: no cells matched" : selErr, true };
        const size_t removeCount = sel.size();
        if (removeCount >= total)
            return { "selection covers every cell of ai_edits; use "
                     "clear_edits to drop the whole layer", true };

        std::vector<voxel::VoxelRecord> keep;
        keep.reserve(total - removeCount);
        for (const auto& v : d.voxels)
            if (!sel.contains(v.x, v.y, v.z)) keep.push_back(v);
        const int* mn = sel.lo;
        const int* mx = sel.hi;
        std::ostringstream o;
        o << (dryFlag ? "would carve " : "carved ") << removeCount << " of "
          << total << " ai_edits cells (bounds [" << mn[0] << ".." << mx[0]
          << "] [" << mn[1] << ".." << mx[1] << "] [" << mn[2] << ".." << mx[2]
          << "]), " << keep.size() << " remain";
        if (dryFlag)
            return { o.str() + "; dry run, nothing written", false };

        std::error_code ec;
        const auto now = std::chrono::system_clock::now().time_since_epoch().count();
        const std::string bak = path + ".snap-" + std::to_string(now) + ".bak";
        std::filesystem::copy_file(path, bak,
            std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) return { "snapshot copy failed: " + ec.message(), true };

        d.voxels = std::move(keep);
        const std::string tmp = voxel::worldfile::tempPathFor(path);
        if (!voxel::worldfile::write(tmp, d)) {
            std::remove(tmp.c_str());
            return { "failed to write ai_edits tmp; original untouched", true };
        }
        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            std::remove(tmp.c_str());
            return { "failed to replace ai_edits; original untouched", true };
        }
        // The in-memory EditableWorld cache must be reloaded too, otherwise a
        // later add_* would save the old records back and resurrect the cells.
        editable.load();
        reloadWorld();
        o << "; backup " << bak << "; the app hot-reloads within ~1 s. "
             "Revert with restore_snapshot(file:\"" << bak << "\").";
        return { o.str(), false };
    }



    // Convert an STL/OBJ mesh file into a voxel object layer. Same pipeline as
    // the offline mesh_to_voxel tool: solid voxelization on the 0.1 m lattice,
    // written as a named layer the app hot-reloads.
    ToolResult Server::importMesh(const std::string& args) {
        std::string file = jsonGetString(args, "file");
        if (file.empty())
            file = jsonGetString(args, "path");
        if (file.empty())
            return { "import_mesh needs a \"file\" (.stl or .obj)", true };
        std::string name = jsonGetString(args, "name");
        if (name.empty())
            name = jsonGetString(args, "layer");
        if (name.empty())
            return { "import_mesh needs a \"name\" for the object layer", true };
        glm::ivec3 anchor;
        std::string err;
        if (!resolveAnchor(args, anchor, err))
            return { err, true };

        voxel::MeshImportOptions imp;
        float scale = 0.f, fit = 0.f, rotY = 0.f;
        if (ai::jsonGetFloat(args, "scale", scale) && scale > 0.f) {
            imp.scale = scale;
        } else if (ai::jsonGetFloat(args, "fit", fit) && fit > 0.f) {
            imp.fitMeters = glm::clamp(fit, 0.1f, 90.f);
            imp.hasFit = true;
        }
        if (ai::jsonGetFloat(args, "rotY", rotY))
            imp.rotY = rotY;
        if (ai::jsonGetFloat(args, "rot_y", rotY))
            imp.rotY = rotY;
        int sw = 0, fl = 0, sh = 0;
        ai::jsonGetInt(args, "swapYz", sw) || ai::jsonGetInt(args, "swap_yz", sw);
        ai::jsonGetInt(args, "flip", fl);
        ai::jsonGetInt(args, "shell", sh);
        imp.swapYz = sw != 0;
        imp.flip = fl != 0;
        ai::jsonGetInt(args, "material", imp.mat) ||
            ai::jsonGetInt(args, "mat", imp.mat);
        imp.mat = std::clamp(imp.mat, 0, int(vf::voxel::kPaletteN) - 1);

        std::vector<voxel::VoxelRecord> recs;
        voxel::MeshImportStats stats;
        if (!voxel::convertMeshToRecords(file, imp, sh == 0, anchor,
                                         recs, stats, err))
            return { "mesh conversion failed: " + err, true };

        if (!editable.writeObjectLayer(name, recs))
            return { "import_mesh failed (illegal name or manifest error)",
                     true };
        std::ostringstream o;
        o << "imported " << file << " -> layer \"" << name << "\": " << recs.size()
          << " voxels, size " << stats.nx << "x" << stats.ny << "x" << stats.nz
          << " cells (~" << stats.extent.x << "m x " << stats.extent.y << "m x "
          << stats.extent.z << "m) at anchor [" << anchor.x << " " << anchor.y
          << " " << anchor.z << "]";
        if (stats.clamped > 0)
            o << "; " << stats.clamped << " cells were out of bounds and dropped";
        if (sh == 0 && stats.leak)
            o << "\nWARNING: no interior volume (the mesh is not watertight at "
                 "this scale) - only the shell was written, so it may render "
                 "hollow. Repair the mesh or increase --fit.";
        o << "; the running app hot-reloads within ~1 s";
        return { o.str(), false };
    }

