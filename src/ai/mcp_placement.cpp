#include "ai/mcp_server.hpp"
#include "ai/mcp_internal.hpp"

using namespace mcp_detail;


    ToolResult Server::listLayers() {
        std::vector<voxel::worldfile::WorldLayer> layers;
        std::ostringstream o;
        if (!voxel::worldfile::loadManifest(voxel::scenery::root() + "/world.json",
                                     layers)) {
            return { "no world.json manifest found", true };
        }
        for (auto& l : layers) {
            if (l.role == "packed")
                continue;
            o << l.name << " (" << l.file << ", " << l.role << ", "
              << (l.enabled ? "enabled" : "disabled") << ")\n";
        }
        o << "ai_edits voxels this session: " << editable.size();
        return { o.str(), false };
    }



    ToolResult Server::enableLayer(const std::string& args) {
        std::string layerName = jsonGetString(args, "layer");
        if (layerName.empty())
            layerName = jsonGetString(args, "name");
        int enabledInt = 1;
        ai::jsonGetInt(args, "enabled", enabledInt);
        std::vector<voxel::worldfile::WorldLayer> layers;
        const std::string manifestPath =
            voxel::scenery::root() + "/world.json";
        if (!voxel::worldfile::loadManifest(manifestPath, layers))
            return { "manifest unreadable", true };
        bool found = false;
        for (auto& l : layers) {
            if (l.name == layerName || l.file == layerName) {
                if (l.role == "landscape")
                    return { "landscape is always enabled", true };
                if (l.role == "packed")
                    return { "cannot toggle merged cache", true };
                l.enabled = enabledInt != 0;
                found = true;
                break;
            }
        }
        if (!found)
            return { "no such layer: " + layerName, true };
        if (!voxel::worldfile::writeManifest(manifestPath, layers))
            return { "failed to write manifest", true };
        return { "layer " + layerName + (enabledInt ? " enabled" : " disabled") +
                     "; the running app hot-reloads within ~1 s",
                 false };
    }



    // Two-call transform flow. commit:false answers "where would it land?" by
    // running the SAME worldfile::transformRecords the app uses at load, and
    // reports the resulting AABB without writing anything. commit:true writes
    // the manifest (the panel's Apply equivalent) and the app hot-reloads.
    ToolResult Server::transformLayer(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty()) name = jsonGetString(args, "name");
        if (name.empty()) return { "transform needs a \"layer\"", true };
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (!voxel::worldfile::loadManifest(manifestPath(), layers))
            return { "manifest unreadable", true };
        voxel::worldfile::WorldLayer* target = nullptr;
        for (auto& l : layers)
            if (l.name == name || l.file == name) { target = &l; break; }
        if (!target) return { "no such layer: " + name, true };
        // Collect the requested delta. Both commits use the same convention as
        // set_layer_transform: pos is a metres offset, angles are degrees.
        std::vector<float> pos;
        float yaw = target->rotDeg, pitch = target->rotX, roll = target->rotZ;
        bool havePos = ai::jsonGetFloatArray(args, "pos", pos, 3);
        ai::jsonGetFloat(args, "yaw", yaw) || ai::jsonGetFloat(args, "rot", yaw);
        ai::jsonGetFloat(args, "pitch", pitch) || ai::jsonGetFloat(args, "rotX", pitch);
        ai::jsonGetFloat(args, "roll", roll) || ai::jsonGetFloat(args, "rotZ", roll);
        if (havePos && pos.size() != 3)
            return { "pos must be [x,y,z] metres", true };
        const glm::vec3 off = havePos ? glm::vec3(pos[0], pos[1], pos[2])
                                      : glm::vec3(target->pos[0], target->pos[1], target->pos[2]);
        int commit = 0;
        ai::jsonGetInt(args, "commit", commit);
        std::ostringstream o;
        o << "layer " << name << " pos=[" << off.x << "," << off.y << "," << off.z
          << "] yaw/pitch/roll=" << yaw << "/" << pitch << "/" << roll << "\n";
        if (commit) {
            const std::string resultMsg = setLayerTransform(args).text;
            return { o.str() + "committed: " + resultMsg, false };
        }
        // Preview: apply the exact load-time placement to the layer's records.
        const std::string file = target->file.find(".vxw") == std::string::npos
            ? target->file + ".vxw" : target->file;
        voxel::WorldFileData d;
        if (!voxel::worldfile::read(voxel::scenery::root() + "/" + file, d))
            return { "cannot read layer file for preview: " + file, true };
        std::vector<voxel::VoxelRecord> out;
        voxel::worldfile::transformRecords(d.voxels, d.meta, off, yaw, pitch, roll, out);
        if (out.empty())
            return { "transform preview produced no cells", true };
        int lo[3] = { 1 << 30, 1 << 30, 1 << 30 };
        int hi[3] = { -(1 << 30), -(1 << 30), -(1 << 30) };
        for (const auto& v : out) {
            lo[0] = std::min(lo[0], int(v.x)); lo[1] = std::min(lo[1], int(v.y));
            lo[2] = std::min(lo[2], int(v.z));
            hi[0] = std::max(hi[0], int(v.x)); hi[1] = std::max(hi[1], int(v.y));
            hi[2] = std::max(hi[2], int(v.z));
        }
        const auto wp0 = voxel::selector::cellCentreWorld(lo);
        const auto wp1 = voxel::selector::cellCentreWorld(hi);
        o << "PREVIEW only (no manifest write): " << out.size() << " cells, "
          << "bounds [" << lo[0] << ".." << hi[0] << "][" << lo[1] << ".." << hi[1]
          << "][" << lo[2] << ".." << hi[2] << "] world ["
          << wp0[0] << "," << wp0[1] << "," << wp0[2] << "] .. ["
          << wp1[0] << "," << wp1[1] << "," << wp1[2] << "]\n"
          << "call again with commit:true to write world.json";
        return { o.str(), false };
    }



    // The per-layer Import button, exposed: translate a layer's records so its
    // bottom-centre lands on the anchor and append only that copy to ai_edits.
    // Layer files hold absolute lattice coords, so enabling a layer shows it
    // where it was baked — import is the ONLY runtime placement path.
    ToolResult Server::placeCopy(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty()) name = jsonGetString(args, "name");
        if (name.empty()) return { "place_copy needs a \"layer\"", true };
        std::string file = name;
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (voxel::worldfile::loadManifest(manifestPath(), layers))
            for (auto& l : layers)
                if (l.name == name || l.file == name) { file = l.file; break; }
        if (file.find(".vxw") == std::string::npos) file += ".vxw";
        if (!safeLayerRel(file)) return { "layer path must stay inside the scenery: " + file, true };
        if (file == "ai_edits.vxw" || file == "landscape.vxw")
            return { "place_copy refuses " + file + " (live/derived layer)", true };
        glm::ivec3 anchor;
        std::string err;
        if (!resolveAnchor(args, anchor, err))
            return { err, true };
        const size_t added = editable.importLayer(
            voxel::scenery::root() + "/" + file, anchor);
        if (added == 0)
            return { "place_copy: nothing added (missing layer, bad meta, or "
                     "all cells out of bounds)", true };
        reloadWorld();
        return { "place_copy '" + file + "': " + std::to_string(added) +
                 " cells appended to ai_edits at anchor [" + std::to_string(anchor.x) +
                 "," + std::to_string(anchor.y) + "," + std::to_string(anchor.z) +
                 "]; the app hot-reloads within ~1 s", false };
    }



    ToolResult Server::snapshotLayer(const std::string& args, bool restore) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty()) name = jsonGetString(args, "name");
        if (name.empty()) return { "needs a \"layer\"", true };
        std::vector<voxel::worldfile::WorldLayer> layers;
        std::string file = name;
        if (voxel::worldfile::loadManifest(manifestPath(), layers))
            for (auto& l : layers)
                if (l.name == name || l.file == name) { file = l.file; break; }
        if (file.find(".vxw") == std::string::npos) file += ".vxw";
        if (!safeLayerRel(file)) return { "layer path must stay inside the scenery: " + file, true };
        if (file == "ai_edits.vxw" || file == "landscape.vxw")
            return { "snapshot/restore of " + file + " is refused (live/derived layer)", true };
        const std::string path = voxel::scenery::root() + "/" + file;
        std::error_code ec;
        if (!restore) {
            if (!std::filesystem::exists(path, ec)) return { "no such layer file: " + file, true };
            const auto now = std::chrono::system_clock::now().time_since_epoch().count();
            const std::string bak = path + ".snap-" + std::to_string(now) + ".bak";
            std::filesystem::copy_file(path, bak,
                std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) return { "snapshot copy failed: " + ec.message(), true };
            return { "snapshot " + bak + " (" + std::to_string(std::filesystem::file_size(bak, ec)) +
                     " B). Preserved outside /tmp.", false };
        }
        std::string src = jsonGetString(args, "file");
        if (src.empty()) src = jsonGetString(args, "snapshot");
        if (src.empty()) return { "restore_snapshot needs \"file\" (the .bak path)", true };
        // Only a snapshot OF THIS LAYER may be restored: a sibling named
        // `<layer>.vxw.snap-<n>.bak`, exactly what snapshot_layer writes.
        // Copying an arbitrary path over a layer let a caller pull any file
        // on the machine into the scenery.
        {
            namespace fs = std::filesystem;
            const fs::path sp = fs::path(src).is_absolute()
                                    ? fs::path(src)
                                    : fs::path(voxel::scenery::root()) / src;
            const std::string want = fs::path(path).filename().string() + ".snap-";
            const std::string base = sp.filename().string();
            const bool named = base.rfind(want, 0) == 0 && base.size() > want.size() + 4 &&
                               base.compare(base.size() - 4, 4, ".bak") == 0;
            const bool sibling = fs::weakly_canonical(sp.parent_path(), ec) ==
                                 fs::weakly_canonical(fs::path(path).parent_path(), ec);
            if (!named || !sibling)
                return { "restore_snapshot only accepts a snapshot of " + file +
                         " written by snapshot_layer (" + want + "<n>.bak next to it)", true };
            src = sp.string();
        }
        if (!std::filesystem::exists(src, ec)) return { "no such snapshot: " + src, true };
        const std::string tmp = voxel::worldfile::tempPathFor(path);
        std::filesystem::copy_file(src, tmp,
            std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) return { "restore copy failed: " + ec.message(), true };
        std::filesystem::rename(tmp, path, ec);
        if (ec) { std::remove(tmp.c_str()); return { "restore rename failed: " + ec.message(), true }; }
        reloadWorld();
        return { "restored " + file + " from " + src + "; the app hot-reloads within ~1 s", false };
    }



    ToolResult Server::setLayerTransform(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty())
            name = jsonGetString(args, "name");
        if (name.empty())
            name = jsonGetString(args, "file");
        if (name.empty())
            return { "set_layer_transform needs a \"layer\"", true };
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (!voxel::worldfile::loadManifest(manifestPath(), layers))
            return { "manifest unreadable", true };
        bool found = false;
        for (auto& l : layers) {
            if (l.name != name && l.file != name)
                continue;
            std::vector<float> pos;
            if (ai::jsonGetFloatArray(args, "pos", pos, 3))
                if (pos.size() == 3) {
                    l.pos[0] = pos[0];
                    l.pos[1] = pos[1];
                    l.pos[2] = pos[2];
                }
            float v = 0.f;
            if (ai::jsonGetFloat(args, "rot", v))
                l.rotDeg = v;
            if (ai::jsonGetFloat(args, "rotX", v))
                l.rotX = v;
            if (ai::jsonGetFloat(args, "rotZ", v))
                l.rotZ = v;
            if (ai::jsonGetFloat(args, "scale", v) && v > 0.f)
                l.scale = v;
            // also accept yaw/pitch/roll aliases
            if (ai::jsonGetFloat(args, "yaw", v))
                l.rotDeg = v;
            if (ai::jsonGetFloat(args, "pitch", v))
                l.rotX = v;
            if (ai::jsonGetFloat(args, "roll", v))
                l.rotZ = v;
            found = true;
            break;
        }
        if (!found)
            return { "no such layer: " + name, true };
        if (!voxel::worldfile::writeManifest(manifestPath(), layers))
            return { "failed to write manifest", true };
        return { "transform updated for " + name + "; the running app hot-reloads within ~1 s",
                 false };
    }



    ToolResult Server::setLayerBehaviour(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty())
            name = jsonGetString(args, "name");
        if (name.empty())
            name = jsonGetString(args, "file");
        if (name.empty())
            return { "set_layer_behaviour needs a \"layer\"", true };
        std::string behaviour = jsonGetString(args, "behaviour");
        if (behaviour.empty())
            behaviour = jsonGetString(args, "behavior");
        std::string command = jsonGetString(args, "command");
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (!voxel::worldfile::loadManifest(manifestPath(), layers))
            return { "manifest unreadable", true };
        const bool hasBehaviour = args.find("\"behaviour\"") != std::string::npos ||
                                 args.find("\"behavior\"") != std::string::npos;
        const bool hasCommand = args.find("\"command\"") != std::string::npos;
        bool found = false;
        for (auto& l : layers) {
            if (l.name != name && l.file != name)
                continue;
            if (hasBehaviour)
                l.behaviour = behaviour;
            if (hasCommand)
                l.command = command;
            found = true;
            break;
        }
        if (!found)
            return { "no such layer: " + name, true };
        if (!voxel::worldfile::writeManifest(manifestPath(), layers))
            return { "failed to write manifest", true };
        std::string msg = "updated " + name;
        if (hasBehaviour)
            msg += " behaviour='" + behaviour + "'";
        if (hasCommand)
            msg += " command='" + command + "'";
        msg += "; the running app hot-reloads within ~1 s";
        return { msg, false };
    }



    ToolResult Server::duplicateLayer(const std::string& args) {
        std::string src = jsonGetString(args, "source");
        if (src.empty())
            src = jsonGetString(args, "from");
        if (src.empty())
            src = jsonGetString(args, "layer");
        std::string newName = jsonGetString(args, "name");
        if (newName.empty())
            newName = jsonGetString(args, "to");
        if (src.empty() || newName.empty())
            return { "duplicate_layer needs \"source\" and \"name\"", true };
        std::string safe = voxel::EditableWorld::sanitizeLayerName(newName);
        if (safe.empty())
            return { "illegal target name", true };
        // Resolve the source file, carrying its role and directory across. A
        // micro layer has its OWN fine lattice; duplicating it as a world-lattice
        // "object" makes layered_world silently resample it on load, so the copy
        // loses its detail. Keep role="micro" and write beside the source
        // (micro/), matching world.json's convention.
        std::string srcFile = src;
        std::string srcRole = "object";
        std::string srcDir;
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (voxel::worldfile::loadManifest(manifestPath(), layers))
            for (auto& l : layers)
                if (l.name == src || l.file == src) {
                    srcFile = l.file;
                    srcRole = l.role.empty() ? "object" : l.role;
                    const size_t slash = srcFile.find_last_of('/');
                    srcDir = slash == std::string::npos ? std::string() : srcFile.substr(0, slash + 1);
                    break;
                }
        if (srcFile.find(".vxw") == std::string::npos)
            srcFile += ".vxw";
        if (!safeLayerRel(srcFile)) return { "layer path must stay inside the scenery: " + srcFile, true };
        std::string dstFile = srcDir + safe + ".vxw";
        std::ifstream in(voxel::scenery::root() + "/" + srcFile, std::ios::binary);
        if (!in)
            return { "cannot read source layer: " + srcFile, true };
        std::ofstream out(voxel::scenery::root() + "/" + dstFile, std::ios::binary);
        if (!out)
            return { "cannot write target layer", true };
        out << in.rdbuf();
        in.close();
        out.close();
        // register in manifest
        voxel::worldfile::WorldLayer nl;
        nl.file = dstFile;
        nl.name = safe;
        nl.role = srcRole;
        nl.enabled = false;
        nl.listed = true;
        nl.pos[0] = nl.pos[1] = nl.pos[2] = 0.f;
        nl.rotDeg = 0.f;
        layers.clear();
        voxel::worldfile::loadManifest(manifestPath(), layers);
        // avoid duplicate file entries
        bool exists = false;
        for (auto& l : layers)
            if (l.file == dstFile) {
                exists = true;
                break;
            }
        if (!exists) {
            size_t insertAt = 0;
            for (size_t i = 0; i < layers.size(); ++i)
                if (layers[i].role == "landscape") {
                    insertAt = i;
                    break;
                }
            layers.insert(layers.begin() + insertAt, nl);
            if (!voxel::worldfile::writeManifest(manifestPath(), layers))
                return { "copied file but manifest update failed", true };
        }
        return { "duplicated " + srcFile + " -> " + dstFile + "; (disabled by default)",
                 false };
    }



    ToolResult Server::renameLayer(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty())
            name = jsonGetString(args, "name");
        if (name.empty())
            name = jsonGetString(args, "from");
        std::string newName = jsonGetString(args, "new_name");
        if (newName.empty())
            newName = jsonGetString(args, "to");
        if (name.empty() || newName.empty())
            return { "rename_layer needs \"layer\" and \"new_name\"", true };
        std::string safe = voxel::EditableWorld::sanitizeLayerName(newName);
        if (safe.empty())
            return { "illegal new name", true };
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (!voxel::worldfile::loadManifest(manifestPath(), layers))
            return { "manifest unreadable", true };
        int idx = -1;
        for (size_t i = 0; i < layers.size(); ++i)
            if (layers[i].name == name || layers[i].file == name) {
                idx = int(i);
                break;
            }
        if (idx < 0)
            return { "no such layer: " + name, true };
        std::string oldFile = layers[idx].file;
        std::string newFile = safe + ".vxw";
        // rename file on disk if present
        std::string oldPath = voxel::scenery::root() + "/" + oldFile;
        std::string newPath = voxel::scenery::root() + "/" + newFile;
        std::error_code ec;
        if (std::filesystem::exists(oldPath, ec))
            std::filesystem::rename(oldPath, newPath, ec);
        layers[idx].file = newFile;
        layers[idx].name = safe;
        if (!voxel::worldfile::writeManifest(manifestPath(), layers))
            return { "renamed file but manifest update failed", true };
        return { "renamed " + oldFile + " -> " + newFile, false };
    }



    ToolResult Server::deleteLayer(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty())
            name = jsonGetString(args, "name");
        if (name.empty())
            return { "delete_layer needs a \"layer\"", true };
        return editable.deleteObjectLayer(name) ? ToolResult{ "deleted layer " + name, false }
                                                : ToolResult{ "cannot delete (absent/protected/illegal)", true };
    }



    ToolResult Server::setTextureBindingTool(const std::string& args) {
        int mat = -1;
        ai::jsonGetInt(args, "mat", mat) || ai::jsonGetInt(args, "material", mat);
        if (mat < 0 || mat >= voxel::kPaletteN)
            return { "set_texture needs a valid \"mat\" (0.." + std::to_string(voxel::kPaletteN - 1) + ")",
                     true };
        std::string file = jsonGetString(args, "file");
        float scale = 0.f;
        ai::jsonGetFloat(args, "scale", scale);
        int em = -1;
        ai::jsonGetInt(args, "emissive", em);
        float es = 0.f;
        ai::jsonGetFloat(args, "emissiveScale", es);
        std::string card = jsonGetString(args, "card");
        std::vector<voxel::worldfile::TextureBinding> bindings;
        voxel::worldfile::loadTextureManifest(manifestPath(), bindings);
        // Carry the replaced binding's card over: editing one field (e.g.
        // scale) must never silently drop its foliage card. Explicit
        // "card": "" clears it.
        std::string oldCard;
        for (const auto& b : bindings)
            if (b.mat == mat) oldCard = b.card;
        bindings.erase(std::remove_if(bindings.begin(), bindings.end(),
                                     [&](const voxel::worldfile::TextureBinding& b) {
                                         return b.mat == mat;
                                     }),
                       bindings.end());
        if (!file.empty()) {
            voxel::worldfile::TextureBinding b;
            b.file = file;
            b.mat = mat;
            b.scale = scale > 0.02f ? scale : 0.5f;
            b.emissive = em > 0;
            b.emissiveScale = es > 0.f ? es : 1.f;
            b.card = args.find("\"card\"") != std::string::npos ? card : oldCard;
            bindings.push_back(b);
        }
        if (!voxel::worldfile::writeTextureManifest(manifestPath(), bindings))
            return { "failed to write textures", true };
        return { "texture binding updated for material " + std::to_string(mat) +
                     (file.empty() ? " (palette fallback)" : " <- " + file) +
                     "; the running app hot-reloads within ~1 s",
                 false };
    }



    // Alter an existing layer's voxels in place: mat swap (whole layer or
    // only cells matching `from`), colour/response, AND the per-cell atlas
    // override `tex` (0 clears it, 1..255 selects a bound atlas slot).
    ToolResult Server::recolorLayer(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty()) name = jsonGetString(args, "name");
        if (name.empty()) name = jsonGetString(args, "file");
        if (name.empty()) return { "recolor_layer needs a \"layer\"", true };
        std::string file = name;
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (voxel::worldfile::loadManifest(manifestPath(), layers))
            for (auto& l : layers)
                if (l.name == name || l.file == name) { file = l.file; break; }
        if (file.find(".vxw") == std::string::npos) file += ".vxw";
        if (!safeLayerRel(file)) return { "layer path must stay inside the scenery: " + file, true };
        if (file == "ai_edits.vxw")
            return { "recolor ai_edits via the chat/brush tools instead "
                     "(the app owns that layer's live state)", true };
        int toMat = -1, fromMat = -1, r = -1, g = -1, b = -1;
        int refl = -1, rough = -1, tex = -1;
        ai::jsonGetInt(args, "mat", toMat) || ai::jsonGetInt(args, "material", toMat);
        ai::jsonGetInt(args, "from", fromMat);
        ai::jsonGetInt(args, "r", r);
        ai::jsonGetInt(args, "g", g);
        ai::jsonGetInt(args, "b", b);
        ai::jsonGetInt(args, "refl", refl);
        ai::jsonGetInt(args, "rough", rough);
        ai::jsonGetInt(args, "tex", tex);
        if (toMat < 0 && fromMat < 0 && r < 0 && g < 0 && b < 0 && refl < 0 &&
            rough < 0 && tex < 0)
            return { "recolor_layer needs at least one of mat/from/r/g/b/"
                     "refl/rough/tex", true };
        if (toMat >= int(voxel::kPaletteN))
            return { "mat must be 0.." + std::to_string(voxel::kPaletteN - 1), true };
        const std::string path = voxel::scenery::root() + "/" + file;
        voxel::WorldFileData d;
        if (!voxel::worldfile::read(path, d))
            return { "cannot read layer file: " + file, true };
        int touched = 0;
        for (auto& v : d.voxels) {
            if (fromMat >= 0 && int(v.materialId) != fromMat) continue;
            if (toMat >= 0) v.materialId = uint8_t(toMat);
            if (r >= 0) v.r = uint8_t(std::clamp(r, 0, 255));
            if (g >= 0) v.g = uint8_t(std::clamp(g, 0, 255));
            if (b >= 0) v.b = uint8_t(std::clamp(b, 0, 255));
            if (refl >= 0) v.reflectivity = uint8_t(std::clamp(refl, 0, 255));
            if (rough >= 0) v.roughness = uint8_t(std::clamp(rough, 0, 255));
            // reserved byte is the per-cell atlas-slot override (Sample::tex
            // -> surfel tan_aspect.w); 0 = material's own slot
            if (tex >= 0) v.reserved = uint8_t(std::clamp(tex, 0, 255));
            ++touched;
        }
        if (touched == 0)
            return { file + ": no cells matched (from=" +
                         std::to_string(fromMat) + ")", true };
        if (!voxel::worldfile::write(path, d))
            return { "failed to rewrite " + file, true };
        std::ostringstream o;
        o << "recoloured " << touched << " cells in " << file;
        if (toMat >= 0) o << " -> material " << toMat;
        if (r >= 0 || g >= 0 || b >= 0)
            o << " rgb(" << r << "," << g << "," << b << ")";
        if (tex >= 0) o << " tex=" << std::clamp(tex, 0, 255)
                        << (tex == 0 ? " (cleared; material's own slot)" : "");
        o << "; the running app hot-reloads within ~1 s";
        return { o.str(), false };
    }



    ToolResult Server::setPose(const std::string& args) {
        std::string name = jsonGetString(args, "layer");
        if (name.empty())
            name = jsonGetString(args, "name");
        if (name.empty())
            return { "set_pose needs a \"layer\"", true };
        std::vector<float> pose;
        // jsonGetFloatArray demands an exact count, so parse the array manually
        // for the variable-length pose.
        {
            std::string pat = "\"pose\"";
            size_t p = args.find(pat);
            if (p != std::string::npos) {
                size_t a = args.find('[', p);
                size_t b = args.find(']', a);
                if (a != std::string::npos && b != std::string::npos) {
                    std::string inside = args.substr(a + 1, b - a - 1);
                    std::string tok;
                    for (size_t i = 0; i <= inside.size(); ++i) {
                        if (i == inside.size() || inside[i] == ',') {
                            if (!tok.empty()) {
                                try {
                                    pose.push_back(std::stof(tok));
                                } catch (...) {
                                }
                            }
                            tok.clear();
                        } else if (!std::isspace((unsigned char)inside[i])) {
                            tok += inside[i];
                        }
                    }
                }
            }
        }
        if (pose.empty() || pose.size() % 4 != 0)
            return { "set_pose needs \"pose\":[bone,rx,ry,rz, ...] (degrees, flat)", true };
        // resolve file
        std::string file = name;
        std::vector<voxel::worldfile::WorldLayer> layers;
        if (!voxel::worldfile::loadManifest(manifestPath(), layers))
            return { "manifest unreadable", true };
        bool found = false;
        for (auto& l : layers) {
            if (l.name != name && l.file != name)
                continue;
            l.pose = pose;
            found = true;
            break;
        }
        if (!found)
            return { "no such layer: " + name, true };
        if (!voxel::worldfile::writeManifest(manifestPath(), layers))
            return { "failed to write manifest", true };
        return { "pose set on " + name + " (" + std::to_string(pose.size() / 4) +
                     " bones); the running app hot-reloads within ~1 s",
                 false };
    }

