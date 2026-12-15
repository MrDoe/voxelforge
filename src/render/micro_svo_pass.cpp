// micro_svo_pass.cpp - upload and draw the SEPARATE micro-voxel SVO worlds.
#include "render/micro_svo_pass.hpp"
#include <bit>
#include <core/paths.hpp>
#include "voxel/micro_rig.hpp"
#include "render/svo_pass.hpp"
#include "voxel/parallel_for.hpp"
#include "voxel/world.hpp"

#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <spdlog/spdlog.h>

namespace vf {

namespace {

// The mesh pass's own depth attachment. D32 is a mandatory depth-attachment
// format, and 24 bits of a D24_S8 would clamp a 200 m linear range to 1 cm
// steps - enough to z-fight a 5 mm lattice against itself.
constexpr VkFormat kMicroMeshDepthFormat = VK_FORMAT_D32_SFLOAT;

// Same per-file helper the other passes carry (each render translation unit has
// its own; it is four lines and not worth a header).
std::vector<uint8_t> loadSpirv(const std::string& path)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        spdlog::critical("Cannot open shader '{}'", path);
        return {};
    }
    const size_t n = static_cast<size_t>(f.tellg());
    f.seekg(0);
    std::vector<uint8_t> d(n);
    f.read(reinterpret_cast<char*>(d.data()), std::streamsize(n));
    return d;
}

// Mirrors the std140 MicroWorld struct in micro_overlay.comp: geo, base, lo, hi
// - four 16-byte slots per world. kMicroMaxWorlds is the shader's table size.
// 256 rows are ~360 KB, past the 64 KB a uniform buffer may be limited to, so
// the table is a storage buffer; init() checks the device limit.
constexpr int kMicroMaxWorlds = 256;
// One bone: the segment it occupies, and its CHAINED transform - a rigid
// one (R*p + t), because the composition of two pivot-rotations is not a
// pivot-rotation, and a child that turns about a rest joint while the parent
// moves tears at the seam.
struct alignas(16) MicroBoneRow {
    float a[4];       // the segment's start
    float b[4];       // the segment's end
    float xform[4];   // the chained transform's translation (xyz)
    float r0[4];      // the chained transform's rotation (row-major)
    float r1[4];
    float r2[4];
};

struct alignas(16) MicroWorldRow {
    // geo  = voxel, gridN, chunkM, dimY
    // base = gridBase, chunkInfoBase, dimX, dimZ   <- authored cell dims
    // lo/hi = world AABB min/max. lo.w carries the world's OFFSET into the
    // dense field buffer (in cells); hi.w is unused.
    // The cell dims matter: a chunk spans 16 cells, so the outermost chunks of
    // a small object reach past the authored grid. Those cells exist in the
    // brick but have no record behind them, and the shader must clamp its cell
    // index to the grid or it samples a filler cell - which reads as grass
    // material and turns a pale ceramic vase green.
    // preview = the live preview offset (xyz) + an active flag (w): a staged
    // Move delta for the selected micro object. The field stays where it was
    // baked and the RENDERED position is offset, so a drag is instant and
    // costs no re-bake.
    // rot0/rot1/rot2 = the live ROTATION preview's matrix (row-major) and
    // pivot = the pivot (xyz, world m) + an active flag (w). Same idea: the
    // field, the material lookup and the octree stay in the BAKED frame and
    // the RENDERED position is rotated out of it. A micro object has no world
    // owner id, so the splat pass's rotate preview cannot show it - this is
    // its only live rotation.
    // anim = the AUTONOMOUS BEHAVIOUR's offset (xyz) + an active flag (w);
    // arot0..2 = its rotation matrix (row-major) and apivot = its pivot
    // (xyz, world m). Same contract as the rotation preview: the field stays
    // in the baked frame and the transform is applied when it is sampled, so
    // a walk costs no re-bake.
    float geo[4];
    uint32_t base[4];
    float lo[4];
    float hi[4];
    float preview[4];
    float rot0[4];
    float rot1[4];
    float rot2[4];
    float pivot[4];
    float anim[4];
    float arot0[4];
    float arot1[4];
    float arot2[4];
    float apivot[4];
    // bones = the SKELETON: x = the bone count. The bones follow: their
    // SEGMENT and JOINT never change, and the gait rewrites only their
    // rotations.
    float bones[4];
    // 32 slots (kMicroMaxInfluences): a quadruped rig is spine, 4 legs, a
    // neck CHAIN of three links, the tail and a lower leg (knee or hock)
    // per leg = 13 bones; a biped GLB adds arms, feet and knee helpers on
    // top. A short table silently drops the bones above the cut - and every
    // bone index above it, including the parents the shader composes, would
    // name the wrong bone.
    MicroBoneRow bone[vf::voxel::kMicroMaxInfluences];
    // Studio reference projection (studio_reference.cpp): the rest position
    // (aPos) -> homogeneous picture pixel rows and info = (mix, camera xyz).
    // Mirrors the tail of MicroWorld in shaders/micro_rig.glsl.
    float refRow0[4];
    float refRow1[4];
    float refRow2[4];
    float refInfo[4];
};
static_assert(sizeof(MicroWorldRow) == 3312 + 64, "std140 slot size");

} // namespace

bool MicroSvoPass::uploadSsbo(Ssbo& s, const void* data, size_t bytes,
                              VkBufferUsageFlags usage)
{
    destroySsbo(s);
    if (!data || bytes == 0)
        return true;
    VkBufferCreateInfo bi { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = bytes;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | usage;
    VmaAllocationCreateInfo ai {};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateBuffer(m_ctx->allocator(), &bi, &ai, &s.buf, &s.alloc, nullptr) !=
        VK_SUCCESS)
        return false;
    s.bytes = bytes;
    Buffer staging = makeBuffer(*m_ctx, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    if (!staging.buf || !staging.mapped) {
        destroyBuffer(*m_ctx, staging); // was leaked on this early return
        return false;
    }
    memcpy(staging.mapped, data, bytes);
    const bool ok = m_ctx->immediateSubmit([&](VkCommandBuffer cmd) {
        VkBufferCopy c { 0, 0, bytes };
        vkCmdCopyBuffer(cmd, staging.buf, s.buf, 1, &c);
    });
    destroyBuffer(*m_ctx, staging);
    return ok;
}

void MicroSvoPass::destroySsbo(Ssbo& s)
{
    if (s.buf)
        vmaDestroyBuffer(m_ctx->allocator(), s.buf, s.alloc);
    s.buf = VK_NULL_HANDLE;
    s.alloc = VK_NULL_HANDLE;
    s.bytes = 0;
}

// One decoded GLB texture to a sampled image with a full mip chain (built by
// blits when the format allows linear filtering, one level otherwise).
bool MicroSvoPass::uploadGlbTexture(const voxel::GlbTexture& tex, bool srgb, Image3D& out)
{
    if (!m_ctx)
        return false;
    destroyImage3D(*m_ctx, out);
    out = {};
    if (tex.width <= 0 || tex.height <= 0 ||
        tex.rgba.size() < size_t(tex.width) * size_t(tex.height) * 4)
        return false;
    const VkFormat fmt = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    VkFormatProperties fp {};
    vkGetPhysicalDeviceFormatProperties(m_ctx->physicalDevice(), fmt, &fp);
    const VkFormatFeatureFlags blitFeatures =
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT |
        VK_FORMAT_FEATURE_BLIT_DST_BIT;
    const bool blit = (fp.optimalTilingFeatures & blitFeatures) == blitFeatures;
    uint32_t levels = 1;
    if (blit)
        for (uint32_t v = uint32_t(std::max(tex.width, tex.height)); v > 1; v >>= 1)
            ++levels;
    out = makeTexture2DArray(*m_ctx, uint32_t(tex.width), uint32_t(tex.height), 1, levels, fmt,
                             VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    if (!out.img)
        return false;
    // sampler2D wants a plain 2D view over the whole chain, not the array view.
    vkDestroyImageView(m_ctx->device(), out.view, nullptr);
    VkImageViewCreateInfo vi { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = out.img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1 };
    if (vkCreateImageView(m_ctx->device(), &vi, nullptr, &out.view) != VK_SUCCESS) {
        destroyImage3D(*m_ctx, out);
        return false;
    }
    if (!uploadToImage3D(*m_ctx, out, tex.rgba.data(),
                         size_t(tex.width) * size_t(tex.height) * 4))
        return false;
    if (levels <= 1)
        return true;
    const uint32_t w = uint32_t(tex.width), h = uint32_t(tex.height);
    const bool ok = m_ctx->immediateSubmit([&](VkCommandBuffer cmd) {
        auto trans = [&](uint32_t level, VkImageLayout from, VkImageLayout to,
                         VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds,
                         VkAccessFlags2 da) {
            transitionImage(cmd, out.img, VK_IMAGE_ASPECT_COLOR_BIT, from, to, ss, sa, ds, da,
                            1, 1, level);
        };
        const VkPipelineStageFlags2 readStage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        trans(0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              readStage, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
              VK_ACCESS_2_TRANSFER_READ_BIT);
        for (uint32_t level = 1; level < levels; ++level) {
            trans(level, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                  VK_ACCESS_2_TRANSFER_WRITE_BIT);
            const uint32_t sw = std::max(1u, w >> (level - 1));
            const uint32_t sh = std::max(1u, h >> (level - 1));
            VkImageBlit blitInfo {};
            blitInfo.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1 };
            blitInfo.srcOffsets[1] = { int32_t(sw), int32_t(sh), 1 };
            blitInfo.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 };
            blitInfo.dstOffsets[1] = { int32_t(std::max(1u, sw / 2)), int32_t(std::max(1u, sh / 2)),
                                       1 };
            vkCmdBlitImage(cmd, out.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out.img,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blitInfo, VK_FILTER_LINEAR);
            trans(level - 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                  VK_ACCESS_2_TRANSFER_READ_BIT, readStage, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            trans(level, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        }
        trans(levels - 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
              VK_ACCESS_2_TRANSFER_READ_BIT, readStage, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    });
    if (!ok)
        spdlog::warn("micro: glTF texture mip chain {}x{} failed", w, h);
    return ok;
}

VkDescriptorSet MicroSvoPass::makeGlbTexSet(VkImageView albedo, VkImageView normal)
{
    if (!m_ctx || !m_glbTexPool || albedo == VK_NULL_HANDLE || normal == VK_NULL_HANDLE)
        return VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    ai.descriptorPool = m_glbTexPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &m_glbTexLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(m_ctx->device(), &ai, &set) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    const VkDescriptorImageInfo infos[2] = {
        { m_glbSampler, albedo, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { m_glbSampler, normal, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };
    VkWriteDescriptorSet writes[2] = {};
    for (uint32_t i = 0; i < 2; ++i)
        writes[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, i, 0, 1,
                      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &infos[i], nullptr, nullptr };
    vkUpdateDescriptorSets(m_ctx->device(), 2, writes, 0, nullptr);
    return set;
}

VkDescriptorSet MicroSvoPass::glbDummyTexSet()
{
    m_glbDummySet = makeGlbTexSet(m_glbDummyAlbedo.view, m_glbDummyNormal.view);
    return m_glbDummySet;
}

void MicroSvoPass::clearGlbTextures()
{
    for (GlbTexRes& r : m_glbTexRes) {
        if (m_ctx) {
            destroyImage3D(*m_ctx, r.albedo);
            destroyImage3D(*m_ctx, r.normal);
        }
    }
    m_glbTexRes.clear();
    m_glbDummySet = VK_NULL_HANDLE;
    if (m_ctx && m_glbTexPool) {
        vkResetDescriptorPool(m_ctx->device(), m_glbTexPool, 0);
        glbDummyTexSet();
    }
}

void MicroSvoPass::bindMicroBuffers()
{
    VkDescriptorBufferInfo infos[7] = {
        { m_grid.buf, 0, VK_WHOLE_SIZE },    { m_childBase.buf, 0, VK_WHOLE_SIZE },
        { m_payload.buf, 0, VK_WHOLE_SIZE }, { m_handles.buf, 0, VK_WHOLE_SIZE },
        { m_bricks.buf, 0, VK_WHOLE_SIZE },  { m_chunkInfo.buf, 0, VK_WHOLE_SIZE },
        { m_field.buf, 0, VK_WHOLE_SIZE },
    };
    const uint32_t bindings[7] = { 1, 2, 3, 4, 5, 6, 10 };
    VkWriteDescriptorSet w[7] = {};
    for (int i = 0; i < 7; ++i)
        w[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, bindings[i], 0, 1,
                 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &infos[i], nullptr };
    vkUpdateDescriptorSets(m_ctx->device(), 7, w, 0, nullptr);
}

bool MicroSvoPass::setMicroWorlds(const std::vector<voxel::MicroWorld>& worlds)
{
    m_glbWorlds.clear(); // world indices are about to change
    m_worldCount = 0;
    // The world list is being rebuilt, so every mesh flag dies with it: the
    // app uploads the meshes again after this call, and a world that no longer
    // has one must go back to the tracer rather than draw a stale buffer.
    m_meshWorldCount = 0;
    m_meshWorlds.clear();
    if (worlds.empty()) {
        destroySsbo(m_grid);
        destroySsbo(m_childBase);
        destroySsbo(m_payload);
        destroySsbo(m_handles);
        destroySsbo(m_bricks);
        destroySsbo(m_chunkInfo);
        destroySsbo(m_field);
        if (m_worldTable.mapped)
            memset(m_worldTable.mapped, 0, sizeof(int32_t) * 4);
        return true;
    }
    if (int(worlds.size()) > kMicroMaxWorlds) {
        spdlog::error("micro: {} worlds exceeds the {}-world limit; the extra are "
                      "dropped",
                      worlds.size(), kMicroMaxWorlds);
    }
    const size_t n = std::min(worlds.size(), size_t(kMicroMaxWorlds));

    // Concatenate. Each world's chunk bases are REBASED onto the accumulated
    // arrays here, so the shader reaches every world's nodes/bricks with one
    // flat index and only needs the grid + chunkInfo bases from the table.
    std::vector<int32_t> grid;
    std::vector<voxel::GpuChunkInfo> info;
    std::vector<uint32_t> childBase, payload, handles, bricks;
    std::vector<uint8_t> field;
    std::vector<MicroWorldRow> rows;
    rows.reserve(n);
    for (size_t w = 0; w < n; ++w) {
        const voxel::MicroWorld& s = worlds[w];
        if (s.chunkGrid.empty() && !s.meshOnly)
            continue;
        MicroWorldRow row {};
        row.geo[0] = s.voxel;
        row.geo[1] = float(s.gridN);
        row.geo[2] = s.chunkM;
        row.geo[3] = float(s.fieldDim.y);
        row.base[2] = uint32_t(s.fieldDim.x);
        row.base[3] = uint32_t(s.fieldDim.z);
        row.base[0] = uint32_t(grid.size());
        row.base[1] = uint32_t(info.size());
        // The dense field is one contiguous array; each world's slice starts
        // where the previous one ended. The offset is padded to a multiple of
        // four because the shader reads the field as bytes out of a uint
        // array (std430 packs uints four to a block).
        while (field.size() % 4)
            field.push_back(0);
        // Passed as bits, not as a number: a float counts in steps of 8 past 64
        // million cells, and every object back there read its field up to 7 cells
        // off, which drew square holes in it. The bias keeps the bits a normal float.
        row.lo[3] = std::bit_cast<float>(uint32_t(field.size()) + 0x40000000u);
        field.insert(field.end(), s.field.begin(), s.field.end());
        for (int i = 0; i < 3; ++i) {
            row.lo[i] = s.worldMin[i];
            row.hi[i] = s.worldMax[i];
        }
        // Every world starts TRACED. setMesh() flips this to 1 for the ones
        // whose geometry is a posed mesh; a reload re-runs this loop, so a
        // layer that lost its mesh goes back to the tracer.
        // A mesh-only world is raster-owned from the start, and gridN 0 tells
        // every field lookup that there is nothing to read.
        row.hi[3] = s.meshOnly ? 1.0f : 0.0f;
        if (s.meshOnly)
            row.geo[1] = 0.0f;
        row.preview[3] = 0.0f; // no live preview until one is set
        // The bones: their segments and joints (static) and the identity
        // rotation, which the gait then drives.
        const size_t kMaxBones = sizeof(row.bone) / sizeof(row.bone[0]);
        // [1] = bones the rig has, [0] = bones the shader evaluates: none until
        // a pose moves one, so a lantern or a railing costs no skeleton maths.
        row.bones[0] = 0.0f;
        row.bones[1] = float(std::min(s.rig.bones.size(), kMaxBones));
        for (size_t bi = 0; bi < s.rig.bones.size() && bi < kMaxBones; ++bi) {
            const auto& b = s.rig.bones[bi];
            MicroBoneRow& br = row.bone[bi];
            br.a[0] = b.a.x; br.a[1] = b.a.y; br.a[2] = b.a.z;
            br.a[3] = b.radius; // per-bone capsule radius (for microBoneAt)
            br.b[0] = b.b.x; br.b[1] = b.b.y; br.b[2] = b.b.z;
            br.b[3] = 0.f;
            // The transform starts as the IDENTITY (no rotation, no
            // translation). It must NOT start as "the joint": the slot is
            // the transform's TRANSLATION, and a joint is a world position -
            // putting one there translated every object by metres (the vase
            // and the urn vanished from the scene). The behaviour pushes the
            // real transform every frame, and an object with no behaviour
            // keeps the identity.
            br.xform[0] = 0.f; br.xform[1] = 0.f; br.xform[2] = 0.f;
            br.r0[0] = 1.f;
            br.r1[1] = 1.f;
            br.r2[2] = 1.f;
        }
        // The rotation preview starts as the identity, inactive: pivot.w = 0
        // is what tells the shader there is nothing to rotate.
        row.rot0[0] = row.rot1[1] = row.rot2[2] = 1.0f;
        row.pivot[3] = 0.0f;
        // The behaviour's transform starts as the identity, inactive.
        row.arot0[0] = row.arot1[1] = row.arot2[2] = 1.0f;
        row.anim[3] = 0.0f;
        // The reference projection starts off (mix 0) with an identity map.
        row.refRow0[0] = 1.f; row.refRow0[1] = row.refRow0[2] = row.refRow0[3] = 0.f;
        row.refRow1[1] = 1.f; row.refRow1[0] = row.refRow1[2] = row.refRow1[3] = 0.f;
        row.refRow2[2] = 1.f; row.refRow2[0] = row.refRow2[1] = row.refRow2[3] = 0.f;
        row.refInfo[0] = row.refInfo[1] = row.refInfo[2] = row.refInfo[3] = 0.f;

        const uint32_t nodeOff = uint32_t(payload.size());
        const uint32_t handleOff = uint32_t(handles.size());
        const uint32_t brickOff = uint32_t(bricks.size() / voxel::BRICK_WORDS);
        for (voxel::GpuChunkInfo g : s.chunkInfo) {
            g.nodeBase += nodeOff;
            g.childBase += handleOff;
            g.brickBase += brickOff;
            info.push_back(g);
        }
        grid.insert(grid.end(), s.chunkGrid.begin(), s.chunkGrid.end());
        childBase.insert(childBase.end(), s.childBase.begin(), s.childBase.end());
        payload.insert(payload.end(), s.payload.begin(), s.payload.end());
        handles.insert(handles.end(), s.handles.begin(), s.handles.end());
        bricks.insert(bricks.end(), s.bricks.begin(), s.bricks.end());
        rows.push_back(row);
    }
    m_worldCount = rows.size();

    if (!uploadSsbo(m_grid, grid.data(), grid.size() * 4) ||
        !uploadSsbo(m_childBase, childBase.data(), childBase.size() * 4) ||
        !uploadSsbo(m_payload, payload.data(), payload.size() * 4) ||
        !uploadSsbo(m_handles, handles.data(), handles.size() * 4) ||
        !uploadSsbo(m_bricks, bricks.data(), bricks.size() * 4) ||
        !uploadSsbo(m_chunkInfo, info.data(), info.size() * 16) ||
        !uploadSsbo(m_field, field.data(), field.size())) {
        spdlog::error("micro: failed to upload one of the world buffers");
        m_worldCount = 0;
        return false;
    }
    bindMicroBuffers();

    // world table: rows then the count word
    if (m_worldTable.mapped) {
        std::memset(m_worldTable.mapped, 0, sizeof(MicroWorldRow) * kMicroMaxWorlds);
        memcpy(m_worldTable.mapped, rows.data(), sizeof(MicroWorldRow) * rows.size());
        int32_t* count = reinterpret_cast<int32_t*>(
            static_cast<uint8_t*>(m_worldTable.mapped) +
            sizeof(MicroWorldRow) * kMicroMaxWorlds);
        *count = int32_t(rows.size());
        // the finest voxel size, which the shader needs at every pixel
        float finest = 1e30f;
        for (const MicroWorldRow& r : rows)
            if (r.geo[1] > 0.0f) // a glTF mesh has no voxels
                finest = std::min(finest, r.geo[0]);
        std::memcpy(count + 1, &finest, sizeof(finest));
    }

    size_t totalBricks = 0;
    for (const auto& s : worlds)
        totalBricks += s.brickCount();
    spdlog::info("micro: {} world(s), {} bricks, {} grid chunks, {:.1f} KB gpu",
                 rows.size(), totalBricks, grid.size(),
                 double(gpuBytes()) / 1024.0);
    return true;
}

void MicroSvoPass::setReferenceProjection(size_t worldIndex, const glm::vec4 rows[3],
                                          const glm::vec4& info)
{
    if (!m_worldTable.mapped || worldIndex >= size_t(m_worldCount))
        return;
    auto* rowsW = reinterpret_cast<MicroWorldRow*>(m_worldTable.mapped);
    MicroWorldRow& row = rowsW[worldIndex];
    for (int i = 0; i < 4; ++i) {
        row.refRow0[i] = rows[0][i];
        row.refRow1[i] = rows[1][i];
        row.refRow2[i] = rows[2][i];
        row.refInfo[i] = info[i];
    }
    vmaFlushAllocation(m_ctx->allocator(), m_worldTable.alloc, 0, VK_WHOLE_SIZE);
}

void MicroSvoPass::writeGlbRefSet()
{
    if (!m_ctx || !m_glbRefSet || !m_glbSampler)
        return;
    const VkImageView view = m_glbRefView ? m_glbRefView : m_glbRefDummy.view;
    if (!view)
        return;
    VkDescriptorImageInfo ri { m_glbSampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_glbRefSet, 0,
                             0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ri, nullptr,
                             nullptr };
    vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);
}

void MicroSvoPass::setReferenceTexture(VkImageView view)
{
    if (!m_ctx)
        return;
    if (view == m_glbRefView)
        return;
    // The set may be read by an in-flight frame.
    vkDeviceWaitIdle(m_ctx->device());
    m_glbRefView = view;
    writeGlbRefSet();
}

void MicroSvoPass::setWorldPreview(size_t worldIndex, glm::vec3 offset, bool active)
{
    if (!m_worldTable.mapped || worldIndex >= size_t(m_worldCount))
        return;
    auto* rows = reinterpret_cast<MicroWorldRow*>(m_worldTable.mapped);
    MicroWorldRow& row = rows[worldIndex];
    row.preview[0] = offset.x;
    row.preview[1] = offset.y;
    row.preview[2] = offset.z;
    row.preview[3] = active ? 1.0f : 0.0f;
    vmaFlushAllocation(m_ctx->allocator(), m_worldTable.alloc, 0, VK_WHOLE_SIZE);
}

void MicroSvoPass::setWorldRotation(size_t worldIndex, glm::mat3 R, glm::vec3 pivot,
                                    bool active)
{
    if (!m_worldTable.mapped || worldIndex >= size_t(m_worldCount))
        return;
    auto* rows = reinterpret_cast<MicroWorldRow*>(m_worldTable.mapped);
    MicroWorldRow& row = rows[worldIndex];
    // Row-major, like the splat pass's rotate preview (uRotRow0..2).
    row.rot0[0] = R[0][0]; row.rot0[1] = R[0][1]; row.rot0[2] = R[0][2];
    row.rot1[0] = R[1][0]; row.rot1[1] = R[1][1]; row.rot1[2] = R[1][2];
    row.rot2[0] = R[2][0]; row.rot2[1] = R[2][1]; row.rot2[2] = R[2][2];
    row.pivot[0] = pivot.x;
    row.pivot[1] = pivot.y;
    row.pivot[2] = pivot.z;
    row.pivot[3] = active ? 1.0f : 0.0f;
    vmaFlushAllocation(m_ctx->allocator(), m_worldTable.alloc, 0, VK_WHOLE_SIZE);
}

void MicroSvoPass::setBoneRotations(size_t worldIndex,
                                    const std::vector<glm::mat3>& rot,
                                    const std::vector<glm::vec3>& xform){
    // The gait rewrites the bones' rotations every frame. Only the matrix
    // part of each bone changes, so the world table is edited in place (the
    // segments and the joints stay as they were uploaded).
    if (!m_worldTable.mapped || worldIndex >= size_t(m_worldCount))
        return;
    auto* rows = reinterpret_cast<MicroWorldRow*>(m_worldTable.mapped);
    MicroWorldRow& row = rows[worldIndex];
    const int count = int(row.bones[1]);
    if (count <= 0 || int(rot.size()) < count)
        return;
    bool posed = false;
    for (int i = 0; i < count; ++i)
        posed = posed || rot[size_t(i)] != glm::mat3(1.0f) ||
                (size_t(i) < xform.size() && xform[size_t(i)] != glm::vec3(0.0f));
    row.bones[0] = posed ? float(count) : 0.0f;
    for (int i = 0; i < count; ++i) {
        const glm::mat3& R = rot[size_t(i)];
        MicroBoneRow& br = row.bone[i];
        br.r0[0] = R[0][0]; br.r0[1] = R[0][1]; br.r0[2] = R[0][2];
        br.r1[0] = R[1][0]; br.r1[1] = R[1][1]; br.r1[2] = R[1][2];
        br.r2[0] = R[2][0]; br.r2[1] = R[2][1]; br.r2[2] = R[2][2];
        if (size_t(i) < xform.size()) {
            br.xform[0] = xform[size_t(i)].x;
            br.xform[1] = xform[size_t(i)].y;
            br.xform[2] = xform[size_t(i)].z;
        }
    }
    vmaFlushAllocation(m_ctx->allocator(), m_worldTable.alloc, 0, VK_WHOLE_SIZE);
}

void MicroSvoPass::setBoneSegments(size_t worldIndex,
                                   const std::vector<glm::vec3>& a,
                                   const std::vector<glm::vec3>& b,
                                   const std::vector<float>& radius)
{
    if (!m_worldTable.mapped || worldIndex >= size_t(m_worldCount))
        return;
    auto* rows = reinterpret_cast<MicroWorldRow*>(m_worldTable.mapped);
    MicroWorldRow& row = rows[worldIndex];
    const size_t count = std::min({ a.size(), b.size(), radius.size(),
                                    sizeof(row.bone) / sizeof(row.bone[0]) });
    for (size_t i = 0; i < count; ++i) {
        MicroBoneRow& br = row.bone[i];
        br.a[0] = a[i].x;
        br.a[1] = a[i].y;
        br.a[2] = a[i].z;
        br.a[3] = radius[i]; // per-bone capsule radius (for microBoneAt)
        br.b[0] = b[i].x;
        br.b[1] = b[i].y;
        br.b[2] = b[i].z;
    }
    vmaFlushAllocation(m_ctx->allocator(), m_worldTable.alloc, 0, VK_WHOLE_SIZE);
}

void MicroSvoPass::setWorldAnimation(size_t worldIndex, glm::vec3 offset, glm::mat3 R,
                                     glm::vec3 pivot, bool active,
                                     float light)
{
    if (!m_worldTable.mapped || worldIndex >= size_t(m_worldCount))
        return;
    auto* rows = reinterpret_cast<MicroWorldRow*>(m_worldTable.mapped);
    MicroWorldRow& row = rows[worldIndex];
    row.anim[0] = offset.x;
    row.anim[1] = offset.y;
    row.anim[2] = offset.z;
    row.anim[3] = active ? 1.0f : 0.0f;
    row.arot0[0] = R[0][0]; row.arot0[1] = R[0][1]; row.arot0[2] = R[0][2];
    row.arot1[0] = R[1][0]; row.arot1[1] = R[1][1]; row.arot1[2] = R[1][2];
    row.arot2[0] = R[2][0]; row.arot2[1] = R[2][1]; row.arot2[2] = R[2][2];
    row.arot0[3] = light;
    row.apivot[0] = pivot.x;
    row.apivot[1] = pivot.y;
    row.apivot[2] = pivot.z;
    vmaFlushAllocation(m_ctx->allocator(), m_worldTable.alloc, 0, VK_WHOLE_SIZE);
}

size_t MicroSvoPass::gpuBytes() const
{
    return m_grid.bytes + m_childBase.bytes + m_payload.bytes + m_handles.bytes +
           m_bricks.bytes + m_chunkInfo.bytes + m_field.bytes + m_meshVertsBuf.bytes +
           m_meshIndexBuf.bytes;
}

void MicroSvoPass::setGlbMeshes(const std::vector<GlbUpload>& meshes)
{
    m_glbWorlds.clear();
    if (!m_ctx)
        return;
    clearGlbTextures();
    std::vector<voxel::GlbGpuVertex> verts;
    std::vector<uint32_t> indices;
    for (const GlbUpload& g : meshes) {
        if (g.world >= size_t(m_worldCount) || g.verts.empty() || g.indices.empty())
            continue;
        // one model's textures and geometry, appended to the shared buffers
        auto add = [&](const std::vector<voxel::GlbGpuVertex>& v,
                       const std::vector<uint32_t>& ix, const voxel::GlbTexture* albedo,
                       const voxel::GlbTexture* normal, uint32_t& vertexBase,
                       uint32_t& indexBase, uint32_t& indexCount, VkDescriptorSet& set) {
            GlbTexRes res;
            VkImageView albView = m_glbDummyAlbedo.view, nrmView = m_glbDummyNormal.view;
            if (albedo) {
                if (uploadGlbTexture(*albedo, true, res.albedo))
                    albView = res.albedo.view;
                else
                    spdlog::warn("micro: glTF albedo texture of world {} failed to upload",
                                 g.world);
            }
            if (normal) {
                if (uploadGlbTexture(*normal, false, res.normal))
                    nrmView = res.normal.view;
                else
                    spdlog::warn("micro: glTF normal texture of world {} failed to upload",
                                 g.world);
            }
            res.set = makeGlbTexSet(albView, nrmView);
            if (res.set == VK_NULL_HANDLE)
                res.set = m_glbDummySet;
            set = res.set;
            m_glbTexRes.push_back(std::move(res));
            vertexBase = uint32_t(verts.size());
            indexBase = uint32_t(indices.size());
            indexCount = uint32_t(ix.size());
            verts.insert(verts.end(), v.begin(), v.end());
            indices.insert(indices.end(), ix.begin(), ix.end());
        };
        GlbWorld w {};
        w.world = uint32_t(g.world);
        add(g.verts, g.indices, g.albedo.get(), g.normal.get(), w.vertexBase, w.indexBase,
            w.indexCount, w.texSet);
        if (!g.altVerts.empty() && !g.altIndices.empty())
            add(g.altVerts, g.altIndices, g.altAlbedo.get(), g.altNormal.get(),
                w.altVertexBase, w.altIndexBase, w.altCount, w.altTexSet);
        m_glbWorlds.push_back(w);
    }
    if (m_glbWorlds.empty())
        return;
    if (!uploadSsbo(m_glbVertsBuf, verts.data(), verts.size() * sizeof(voxel::GlbGpuVertex),
                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) ||
        !uploadSsbo(m_glbIndexBuf, indices.data(), indices.size() * sizeof(uint32_t),
                    VK_BUFFER_USAGE_INDEX_BUFFER_BIT)) {
        spdlog::error("micro: failed to upload the glTF meshes");
        m_glbWorlds.clear();
        return;
    }
    spdlog::info("micro: {} glTF mesh(es), {} vertices, {} triangles", m_glbWorlds.size(),
                 verts.size(), indices.size() / 3);
    // Face anchors (rest centres + radii) for the worlds just uploaded;
    // the anim slot starts at rest and is driven per frame by setFaceAnim.
    if (m_faceTable.mapped) {
        auto* face = static_cast<glm::vec4*>(m_faceTable.mapped);
        for (const GlbUpload& g : meshes) {
            if (g.world >= size_t(kMicroMaxWorlds) || g.verts.empty() ||
                g.indices.empty())
                continue;
            face[g.world * kFaceRows + 0] = glm::vec4(0.f, 0.f, 0.f, 1.f);
            face[g.world * kFaceRows + 1] = g.faceJaw;
            face[g.world * kFaceRows + 2] = g.faceEyeL;
            face[g.world * kFaceRows + 3] = g.faceEyeR;
            face[g.world * kFaceRows + 4] = glm::vec4(0.f);
            face[g.world * kFaceRows + 5] = g.faceHead;
            face[g.world * kFaceRows + 6] = glm::vec4(0.f); // x = the smile
            face[g.world * kFaceRows + 7] = glm::vec4(0.f);
        }
        vmaFlushAllocation(m_ctx->allocator(), m_faceTable.alloc, 0, VK_WHOLE_SIZE);
    }
}

void MicroSvoPass::setGlbVariant(size_t world, bool alt)
{
    for (GlbWorld& g : m_glbWorlds)
        if (g.world == uint32_t(world))
            g.alt = alt && g.altCount > 0;
}

void MicroSvoPass::setFaceSmile(size_t world, float smile)
{
    if (!m_faceTable.mapped || world >= size_t(kMicroMaxWorlds))
        return;
    auto* face = static_cast<glm::vec4*>(m_faceTable.mapped);
    face[world * kFaceRows + 6].x = smile;
    vmaFlushAllocation(m_ctx->allocator(), m_faceTable.alloc, 0, VK_WHOLE_SIZE);
}

void MicroSvoPass::setFaceAnim(size_t world, glm::vec4 anim)
{
    if (!m_faceTable.mapped || world >= size_t(kMicroMaxWorlds))
        return;
    auto* face = static_cast<glm::vec4*>(m_faceTable.mapped);
    face[world * kFaceRows + 0] = anim;
    // Whole-table flush: partial ranges need nonCoherentAtomSize alignment
    // the caller's offset does not guarantee (the world table flushes whole
    // for the same reason; 24 KB is nothing per frame).
    vmaFlushAllocation(m_ctx->allocator(), m_faceTable.alloc, 0, VK_WHOLE_SIZE);
}

void MicroSvoPass::setFaceWind(size_t world, glm::vec4 wind)
{
    if (!m_faceTable.mapped || world >= size_t(kMicroMaxWorlds))
        return;
    auto* face = static_cast<glm::vec4*>(m_faceTable.mapped);
    face[world * kFaceRows + 4] = wind;
    vmaFlushAllocation(m_ctx->allocator(), m_faceTable.alloc, 0, VK_WHOLE_SIZE);
}

void MicroSvoPass::setMeshes(
    const std::vector<std::pair<size_t, std::vector<glm::vec4>>>& meshes)
{
    if (!m_ctx || !m_set)
        return;
    std::vector<std::pair<size_t, const std::vector<glm::vec4>*>> usable;
    for (const auto& [worldIndex, verts] : meshes) {
        if (worldIndex >= size_t(m_worldCount) || verts.empty())
            continue;
        if (m_meshWorlds.size() <= worldIndex)
            m_meshWorlds.resize(worldIndex + 1);
        usable.emplace_back(worldIndex, &verts);
    }
    if (usable.empty())
        return;
    voxel::parallelFor(usable.size(), [&](size_t i) {
        m_meshWorlds[usable[i].first].lods = voxel::buildMeshLods(*usable[i].second);
    });

    // Concatenate and upload once. This runs at LOAD time only (a reload re-runs
    // the whole thing).
    std::vector<glm::vec4> flat;
    std::vector<uint32_t> indices;
    for (MeshWorld& m : m_meshWorlds) {
        m.vertexBase = uint32_t(flat.size());
        m.indexBase = uint32_t(indices.size());
        flat.insert(flat.end(), m.lods.verts.begin(), m.lods.verts.end());
        indices.insert(indices.end(), m.lods.indices.begin(), m.lods.indices.end());
    }
    if (!uploadSsbo(m_meshVertsBuf, flat.data(), flat.size() * sizeof(glm::vec4)) ||
        !uploadSsbo(m_meshIndexBuf, indices.data(), indices.size() * sizeof(uint32_t),
                    VK_BUFFER_USAGE_INDEX_BUFFER_BIT)) {
        spdlog::error("micro: failed to upload the object meshes");
        return;
    }
    ++m_meshGeneration;
    VkDescriptorBufferInfo info { m_meshVertsBuf.buf, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 11, 0,
                             1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &info,
                             nullptr };
    vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);

    // Flip the worlds to RASTER-OWNED. The tracer skips them (so the rest pose is
    // no longer drawn on top of the posed mesh - the object would be its own
    // ghost) and the field sampler stops un-boning its points.
    m_meshWorldCount = 0;
    if (m_worldTable.mapped) {
        auto* rows = reinterpret_cast<MicroWorldRow*>(m_worldTable.mapped);
        for (const auto& mesh : usable)
            rows[mesh.first].hi[3] = 1.0f;
        for (size_t i = 0; i < m_worldCount; ++i)
            m_meshWorldCount += rows[i].hi[3] > 0.5f ? 1 : 0;
        vmaFlushAllocation(m_ctx->allocator(), m_worldTable.alloc, 0, VK_WHOLE_SIZE);
    }
    for (const auto& [worldIndex, verts] : usable) {
        std::string levels;
        for (const voxel::MeshLevel& l : m_meshWorlds[worldIndex].lods.levels)
            levels += fmt::format(" {}@{:.1f}mm", l.count / 3, l.error * 1000.0f);
        spdlog::info("micro: world {} raster-owned, {} corners -> {} vertices, triangles by "
                     "level:{}",
                     worldIndex, verts->size(), m_meshWorlds[worldIndex].lods.verts.size(),
                     levels);
    }
    spdlog::info("micro: {} mesh world(s)", m_meshWorldCount);
}

bool MicroSvoPass::init(const Context& ctx)
{
    m_ctx = &ctx;
#ifdef VF_MOBILE
    // half a pixel: at one, a close animal's coat visibly coarsens
    m_lodPixels = 0.5f;
#endif
    if (const char* px = std::getenv("VF_MESH_LOD_PX"))
        m_lodPixels = std::max(0.0f, float(std::atof(px)));
    VkDevice dev = ctx.device();

    // Binding 0 is intentionally absent (an unwritten binding invalidates the
    // whole set on this driver). b[] count is load-bearing: one more entry than
    // this overflows the array with no error anywhere.
    //
    // Every binding is declared for ALL THREE stages: the raster mesh pipeline
    // shares this set with the compute tracer (that is the point of one shared
    // layout), and a per-stage split would let the two paths drift apart.
    const VkShaderStageFlags gfx = VkShaderStageFlags(
        VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT |
        VK_SHADER_STAGE_FRAGMENT_BIT);
    VkDescriptorSetLayoutBinding b[24] = {};
    int n = 0;
    // 1-6: the micro worlds' own six pools (separate from the world's SVO set).
    for (uint32_t i = 1; i < 7; ++i)
        b[n++] = { i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, gfx, nullptr };
    // 7: per-world scale table.
    b[n++] = { 7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, gfx, nullptr };
    // 10: the dense signed-distance fields (one byte per cell, all worlds
    // concatenated). Separate from the bricks so the field is continuous
    // across brick boundaries - see MicroWorld::field.
    b[n++] = { 10, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, gfx, nullptr };
    // 11: the raster mesh worlds' vertices, vec4(rest.xyz, bone + 1), all
    // objects concatenated (the vertex shader indexes it with gl_VertexIndex,
    // so a world's slice is just the draw's firstVertex).
    b[n++] = { 11, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, gfx, nullptr };
    // 15: per-world face animation anchors + params (glb_mesh.vert).
    b[n++] = { 15, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, gfx, nullptr };
    // 8/9: terrain height texture + coarse object volume (declared by the
    // fragment/compute shaders themselves, NOT by the vertex stage - see
    // micro_rig.glsl; shared_model includes reference them by name).
    b[n++] = { 8, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, gfx, nullptr };
    b[n++] = { 9, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, gfx, nullptr };
    // 12/13/14: the main backend's hdr/gpos/gnorm, read-modify-write. gpos is
    // the depth reference; the others are the composited output.
    b[n++] = { 12, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, gfx, nullptr };
    b[n++] = { 13, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, gfx, nullptr };
    b[n++] = { 14, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, gfx, nullptr };
    // atlas sampler + table (shared detailAlbedo; same binding numbers as the
    // other backends so common_base.glsl's declaration is reused as-is).
    b[n++] = { 22, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, gfx, nullptr };
    b[n++] = { 23, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, gfx, nullptr };
    // explicit point lights (shared with the other backends)
    b[n++] = { 25, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, gfx, nullptr };
    // coarse irradiance volume (same binding as the other sets)
    b[n++] = { 26, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, gfx, nullptr };
    // 41: the PRE-MESH gpos snapshot, read-only. The raster mesh fragment uses
    // it as its world-depth reference; it must not read the live gpos, which
    // the same draw writes (a read/write hazard made the world/micro verdict
    // depend on fragment completion order).
    b[n++] = { 41, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, gfx, nullptr };

    VkDescriptorSetLayoutCreateInfo li { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    li.bindingCount = n;
    li.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev, &li, nullptr, &m_setLayout) != VK_SUCCESS)
        return false;

    VkPushConstantRange pc { gfx, 0, sizeof(RaymarchPush) };
    VkPipelineLayoutCreateInfo pli { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &m_setLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pc;
    if (vkCreatePipelineLayout(dev, &pli, nullptr, &m_layout) != VK_SUCCESS)
        return false;

    // Set 1 of the shaded GLB pipeline ONLY: the per-world material textures
    // (albedo + normal), bound at draw time. The depth prepass keeps the
    // plain set-0 layout - it has no fragment stage and reads no texture.
    {
        VkDescriptorSetLayoutBinding tb[2] = {
            { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
              nullptr },
            { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
              nullptr },
        };
        VkDescriptorSetLayoutCreateInfo tli { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        tli.bindingCount = 2;
        tli.pBindings = tb;
        if (vkCreateDescriptorSetLayout(dev, &tli, nullptr, &m_glbTexLayout) != VK_SUCCESS)
            return false;
        // set 2: the studio's reference picture (one combined image sampler)
        VkDescriptorSetLayoutBinding rb { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                          VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
        VkDescriptorSetLayoutCreateInfo rli { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        rli.bindingCount = 1;
        rli.pBindings = &rb;
        if (vkCreateDescriptorSetLayout(dev, &rli, nullptr, &m_glbRefLayout) != VK_SUCCESS)
            return false;
        VkDescriptorSetLayout layouts[3] = { m_setLayout, m_glbTexLayout, m_glbRefLayout };
        VkPipelineLayoutCreateInfo tpli { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        tpli.setLayoutCount = 3;
        tpli.pSetLayouts = layouts;
        tpli.pushConstantRangeCount = 1;
        tpli.pPushConstantRanges = &pc;
        if (vkCreatePipelineLayout(dev, &tpli, nullptr, &m_glbLayout) != VK_SUCCESS)
            return false;
    }

    auto spirv = loadSpirv(std::string(vf::shaderDir()) + "/micro_overlay.comp.spv");
    if (spirv.empty())
        return false;
    VkShaderModuleCreateInfo mci { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    mci.codeSize = spirv.size();
    mci.pCode = reinterpret_cast<const uint32_t*>(spirv.data());
    VkShaderModule mod;
    vkCreateShaderModule(dev, &mci, nullptr, &mod);
    VkComputePipelineCreateInfo cpi { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    cpi.layout = m_layout;
    cpi.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = mod;
    cpi.stage.pName = "main";
    const VkResult r =
        vkCreateComputePipelines(dev, m_ctx->pipelineCache(), 1, &cpi, nullptr, &m_pipeline);
    vkDestroyShaderModule(dev, mod, nullptr);
    if (r != VK_SUCCESS) {
        spdlog::critical("micro: pipeline failed ({})", int(r));
        return false;
    }

    // ---- the raster MESH pipeline ----------------------------------------
    // Same layout, same descriptor set and the same push block as the tracer -
    // that is the point of one shared set. It is DEPTH-ONLY: the fragment stage
    // writes hdr/gpos/gnorm with imageStore exactly like the compute path, so
    // the world/micro depth comparison and every downstream consumer (fur
    // cards, SSAO, SSR, post) cannot tell which path drew the object.
    //
    // The one attachment is this pass's own depth, which exists so a mesh
    // occludes ITSELF and the other mesh objects; the main backend's depth is
    // never touched. Linear depth (zc / 200 m) in the vertex shader keeps the
    // two trivially in step, and the depth test is what orders two overlapping
    // objects' gpos writes.
    // Runs on mobile too. It used to be compiled out because Adreno's compiler
    // (libllvm-qgl) segfaulted here; the cause was the vertex stage declaring
    // storage images the fragment stage uses (see micro_rig.glsl). VF_MESH=0
    // is the opt-out, and a pipeline the driver still refuses falls back to
    // the traced field (meshAvailable()).
    {
        auto makeModule = [&](const char* file, VkShaderModule* out) {
            auto spirv = loadSpirv(std::string(vf::shaderDir()) + "/" + file);
            if (spirv.empty())
                return false;
            VkShaderModuleCreateInfo smci { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
            smci.codeSize = spirv.size();
            smci.pCode = reinterpret_cast<const uint32_t*>(spirv.data());
            return vkCreateShaderModule(dev, &smci, nullptr, out) == VK_SUCCESS;
        };
        VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
        if (!makeModule("micro_mesh.vert.spv", &vs) ||
            !makeModule("micro_mesh.frag.spv", &fs)) {
            spdlog::critical("micro: mesh shader module load failed");
            return false;
        }
        VkPipelineShaderStageCreateInfo stages[2] = {};
        stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vs;
        stages[0].pName = "main";
        stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fs;
        stages[1].pName = "main";

        // No vertex input at all: the whole object is one storage buffer and
        // the vertex shader pulls its record with gl_VertexIndex.
        VkPipelineVertexInputStateCreateInfo vi {
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
        };
        VkPipelineInputAssemblyStateCreateInfo ia {
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO
        };
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp {
            VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO
        };
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs {
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO
        };
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        // CULLING IS ON, and it is the fix for the flicker this pass had.
        //
        // The mesh writes its G-buffer through `imageStore` from the FRAGMENT
        // stage. A closed shell drawn with culling OFF covers ~40 % of the
        // silhouette's pixels TWICE — the near wall and the far wall — and
        // where the depth test is a near-tie (interpolation noise, not
        // geometry) `LESS` does not settle which fragment survives. Both
        // execute, both store, and the last store wins, so the frame differs
        // run to run. Measured 2026-11-13: two renders of ONE binary with a
        // frozen pose differed on 4,536 px at the flicker camera, and
        // `layout(early_fragment_tests)` is inert on this driver so nothing
        // orders the stores. Culling removes the second writer, and the depth
        // test keeps early-Z: one fragment per pixel, nothing to race.
        //
        // It is only SAFE because `loadMicroMesh` now orients the winding:
        // the shipped alpaca arrived with 7,008 of its 26,897 shared edges
        // (26.1 %) traversed the same way by both neighbours, so a quarter of
        // the body faced inward and culling BACK deleted the outer wall
        // there. The falsifiable half, measured in one session on one binary:
        // the two cull conventions left near-DISJOINT residuals (4,536 px
        // unculled; 2,475 px with the shipping front face; 693 px with the
        // opposite one; Jaccard of the two residual masks 0.002, 5 px of
        // 3,163 overlapping). Every remaining ambiguous pixel was decided by
        // WHICH WALL SURVIVED the cull — the geometric definition of two
        // opposite walls contending, not of a barrier race.
        //
        // VF_MESH_CULL stays as a diagnostic: =0 disables culling (the
        // pre-fix A/B), =2 culls with the OPPOSITE front face (the
        // "orientation is inverted" arm). Neither is a configuration.
        const char* meshCull = std::getenv("VF_MESH_CULL");
        const bool cullOff = meshCull && meshCull[0] == '0';
        const bool flipFront = meshCull && meshCull[0] == '2';
        rs.cullMode = cullOff ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
        rs.frontFace = flipFront ? VK_FRONT_FACE_CLOCKWISE
                                 : VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms {
            VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO
        };
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds {
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO
        };
        // The mesh is a closed, consistently outward-wound surface (the loader
        // certifies both), so backface culling plus the depth test leave
        // exactly one fragment per pixel. Keep both enabled: without the depth
        // test the last-drawn triangle wins every pixel regardless of distance.
        ds.depthTestEnable = VK_TRUE;
        // NO depth write here. The depth buffer is owned by the PREPASS below:
        // this pass tests EQUAL against it, so a pixel can only be written by
        // the fragment that is exactly the nearest one. That is the difference
        // between "the nearest wins" and "the last store wins", and it matters
        // because `imageStore` is not suppressed by the depth test.
        ds.depthWriteEnable = VK_FALSE;
        ds.depthCompareOp = VK_COMPARE_OP_EQUAL;
        ds.depthBoundsTestEnable = VK_FALSE;
        ds.stencilTestEnable = VK_FALSE;
        // No colour attachments: the fragment stage's imageStore is the
        // output. Vulkan allows a depth-only dynamic-rendering pass.
        VkPipelineRenderingCreateInfo prc {
            VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO
        };
        prc.colorAttachmentCount = 0;
        prc.pColorAttachmentFormats = nullptr;
        prc.depthAttachmentFormat = kMicroMeshDepthFormat;

        VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dy {
            VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO
        };
        dy.dynamicStateCount = 2;
        dy.pDynamicStates = dyn;

        VkGraphicsPipelineCreateInfo gpi {
            VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO
        };
        gpi.pNext = &prc;
        gpi.stageCount = 2;
        gpi.pStages = stages;
        gpi.pVertexInputState = &vi;
        gpi.pInputAssemblyState = &ia;
        gpi.pViewportState = &vp;
        gpi.pRasterizationState = &rs;
        gpi.pMultisampleState = &ms;
        gpi.pDepthStencilState = &ds;
        gpi.pDynamicState = &dy;
        gpi.layout = m_layout;
        spdlog::info("micro: creating the mesh pipeline (shaded)");
        const VkResult mr =
            vkCreateGraphicsPipelines(dev, m_ctx->pipelineCache(), 1, &gpi, nullptr, &m_meshPipeline);

        // ---- the DEPTH PREPASS ------------------------------------------
        // The vertex stage ALONE. With no fragment shader there is no
        // `imageStore`, so this pass can only write depth — and two contending
        // fragments then resolve by the rasterizer's min-depth rule, which does
        // not depend on the order they arrive in. That is the one property the
        // shaded pass cannot offer, because a shader-side image write is not
        // suppressed by a late depth test (`layout(early_fragment_tests)` is
        // inert on this driver). The shaded pass then tests EQUAL against this
        // pass's depth, so exactly one fragment per pixel survives to write the
        // G-buffer.
        VkPipelineDepthStencilStateCreateInfo dsd = ds;
        dsd.depthWriteEnable = VK_TRUE;
        dsd.depthCompareOp = VK_COMPARE_OP_LESS;
        VkGraphicsPipelineCreateInfo gpd = gpi;
        gpd.stageCount = 1; // vertex only - no fragment stage at all
        gpd.pDepthStencilState = &dsd;
        spdlog::info("micro: creating the mesh pipeline (depth prepass)");
        const VkResult dr = vkCreateGraphicsPipelines(
            dev, m_ctx->pipelineCache(), 1, &gpd, nullptr, &m_meshDepthPipeline);
        vkDestroyShaderModule(dev, vs, nullptr);
        vkDestroyShaderModule(dev, fs, nullptr);

        // The glTF meshes: the same state, their own shaders and a real vertex
        // buffer (voxel::GlbGpuVertex).
        VkShaderModule gvs = VK_NULL_HANDLE, gfs = VK_NULL_HANDLE;
        if (makeModule("glb_mesh.vert.spv", &gvs) && makeModule("glb_mesh.frag.spv", &gfs)) {
            const VkVertexInputBindingDescription binding {
                0, sizeof(voxel::GlbGpuVertex), VK_VERTEX_INPUT_RATE_VERTEX
            };
            const VkVertexInputAttributeDescription attrs[9] = {
                { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(voxel::GlbGpuVertex, pos) },
                { 1, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(voxel::GlbGpuVertex, normal) },
                { 2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(voxel::GlbGpuVertex, color) },
                { 3, 0, VK_FORMAT_R8G8B8A8_UINT, offsetof(voxel::GlbGpuVertex, bone) },
                { 4, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(voxel::GlbGpuVertex, weight) },
                { 5, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(voxel::GlbGpuVertex, uv) },
                { 6, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(voxel::GlbGpuVertex, tangent) },
                { 7, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(voxel::GlbGpuVertex, face) },
                { 8, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(voxel::GlbGpuVertex, smile) },
            };
            VkPipelineVertexInputStateCreateInfo gvi = vi;
            gvi.vertexBindingDescriptionCount = 1;
            gvi.pVertexBindingDescriptions = &binding;
            gvi.vertexAttributeDescriptionCount = 9;
            gvi.pVertexAttributeDescriptions = attrs;
            VkPipelineShaderStageCreateInfo gstages[2] = { stages[0], stages[1] };
            gstages[0].module = gvs;
            gstages[1].module = gfs;
            VkGraphicsPipelineCreateInfo shaded = gpi;
            shaded.pStages = gstages;
            shaded.pVertexInputState = &gvi;
            shaded.layout = m_glbLayout; // set 0 + the per-world texture set 1
            VkGraphicsPipelineCreateInfo prepass = gpd;
            prepass.pStages = gstages;
            prepass.pVertexInputState = &gvi;
            if (vkCreateGraphicsPipelines(dev, m_ctx->pipelineCache(), 1, &shaded, nullptr,
                                          &m_glbPipeline) != VK_SUCCESS ||
                vkCreateGraphicsPipelines(dev, m_ctx->pipelineCache(), 1, &prepass, nullptr,
                                          &m_glbDepthPipeline) != VK_SUCCESS)
                spdlog::error("micro: glTF mesh pipeline failed - glTF models are not drawn");
        } else {
            spdlog::error("micro: glTF mesh shader load failed - glTF models are not drawn");
        }
        if (gvs)
            vkDestroyShaderModule(dev, gvs, nullptr);
        if (gfs)
            vkDestroyShaderModule(dev, gfs, nullptr);
        if (mr != VK_SUCCESS || dr != VK_SUCCESS) {
            // Not fatal: without the raster path every micro world is drawn
            // from its traced field (meshAvailable() reports it).
            spdlog::error("micro: mesh pipeline failed (shaded {}, prepass {}) - "
                          "mesh layers fall back to the traced field",
                          int(mr), int(dr));
            if (m_meshPipeline)
                vkDestroyPipeline(dev, m_meshPipeline, nullptr);
            if (m_meshDepthPipeline)
                vkDestroyPipeline(dev, m_meshDepthPipeline, nullptr);
            m_meshPipeline = VK_NULL_HANDLE;
            m_meshDepthPipeline = VK_NULL_HANDLE;
        }
    }

    // Pool sizes cover every binding above: STORAGE_IMAGE 8/9/12/13/14/41 (6),
    // STORAGE_BUFFER 1-7 + 10 + 11 + 25 (10), UNIFORM_BUFFER 23 (2 sized),
    // COMBINED_IMAGE_SAMPLER 22/26 (2).
    VkDescriptorPoolSize sizes[4] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 6 },
                                       { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 11 },
                                       { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 },
                                       { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 } };
    VkDescriptorPoolCreateInfo pi { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    pi.maxSets = 1;
    pi.poolSizeCount = 4;
    pi.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev, &pi, nullptr, &m_pool) != VK_SUCCESS)
        return false;

    VkDescriptorSetAllocateInfo ai { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    ai.descriptorPool = m_pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &m_setLayout;
    if (vkAllocateDescriptorSets(dev, &ai, &m_set) != VK_SUCCESS)
        return false;

    // world table: kMicroMaxWorlds rows + the 16 B count word
    {
        VkPhysicalDeviceProperties props {};
        vkGetPhysicalDeviceProperties(ctx.physicalDevice(), &props);
        const size_t need = sizeof(MicroWorldRow) * kMicroMaxWorlds + 16;
        if (props.limits.maxStorageBufferRange < need) {
            spdlog::error("micro: world table needs {} B of storage range, the device "
                          "offers {}",
                          need, props.limits.maxStorageBufferRange);
            return false;
        }
    }
    m_worldTable = makeBuffer(ctx, sizeof(MicroWorldRow) * kMicroMaxWorlds + 16,
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                              VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    if (!m_worldTable.buf || !m_worldTable.mapped)
        return false;
    memset(m_worldTable.mapped, 0, sizeof(MicroWorldRow) * kMicroMaxWorlds + 16);
    VkDescriptorBufferInfo wtInfo { m_worldTable.buf, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet wwt { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 7, 0,
                               1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &wtInfo,
                               nullptr };
    vkUpdateDescriptorSets(dev, 1, &wwt, 0, nullptr);
    // face table: 4 vec4 per world (anim, jaw anchor, eye anchors)
    m_faceTable = makeBuffer(ctx, sizeof(glm::vec4) * kFaceRows * kMicroMaxWorlds,
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                             VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    if (!m_faceTable.buf || !m_faceTable.mapped)
        return false;
    memset(m_faceTable.mapped, 0, sizeof(glm::vec4) * kFaceRows * kMicroMaxWorlds);
    VkDescriptorBufferInfo ftInfo { m_faceTable.buf, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet wft { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 15, 0,
                               1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &ftInfo,
                               nullptr };
    vkUpdateDescriptorSets(dev, 1, &wft, 0, nullptr);

    // Binding 11 must be WRITTEN even when no layer uses a mesh: an unwritten
    // binding in a declared layout is what silently invalidates the whole set
    // on this driver, and that failure looks like "the pass draws nothing".
    // Sixteen zero bytes is a legal empty buffer; no mesh world is drawn, so no
    // shader invocation ever reads it.
    {
        const float zero[4] = { 0.f, 0.f, 0.f, 0.f };
        if (!uploadSsbo(m_meshVertsBuf, zero, sizeof(zero)))
            return false;
    }
    VkDescriptorBufferInfo meshInfo { m_meshVertsBuf.buf, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet wmesh { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 11,
                                 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr,
                                 &meshInfo, nullptr };
    vkUpdateDescriptorSets(dev, 1, &wmesh, 0, nullptr);

    // The per-world GLB texture sets (set 1): sampler, pool, and the dummy
    // pair (white / flat normal) untextured models bind so their texture
    // multiplies stay identity. The sets themselves are allocated per upload
    // in setGlbMeshes.
    {
        VkPhysicalDeviceProperties props {};
        vkGetPhysicalDeviceProperties(ctx.physicalDevice(), &props);
        VkSamplerCreateInfo si { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        si.magFilter = VK_FILTER_LINEAR;
        si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        si.anisotropyEnable = props.limits.maxSamplerAnisotropy > 1.f ? VK_TRUE : VK_FALSE;
        si.maxAnisotropy = std::min(8.f, props.limits.maxSamplerAnisotropy);
        si.maxLod = 16.f;
        if (vkCreateSampler(dev, &si, nullptr, &m_glbSampler) != VK_SUCCESS)
            return false;
        VkDescriptorPoolSize ps { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 128 };
        VkDescriptorPoolCreateInfo pi2 { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        pi2.maxSets = 64;
        pi2.poolSizeCount = 1;
        pi2.pPoolSizes = &ps;
        if (vkCreateDescriptorPool(dev, &pi2, nullptr, &m_glbTexPool) != VK_SUCCESS)
            return false;
        voxel::GlbTexture white, flat;
        white.width = white.height = 1;
        white.rgba = { 255, 255, 255, 255 };
        flat.width = flat.height = 1;
        flat.rgba = { 128, 128, 255, 255 };
        if (!uploadGlbTexture(white, true, m_glbDummyAlbedo) ||
            !uploadGlbTexture(flat, false, m_glbDummyNormal))
            return false;
        glbDummyTexSet();
        // set 2: the studio reference picture's set + its 1x1 black dummy
        voxel::GlbTexture black;
        black.width = black.height = 1;
        black.rgba = { 0, 0, 0, 255 };
        if (!uploadGlbTexture(black, false, m_glbRefDummy))
            return false;
        VkDescriptorPoolSize rps { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 };
        VkDescriptorPoolCreateInfo rpi { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        rpi.maxSets = 1;
        rpi.poolSizeCount = 1;
        rpi.pPoolSizes = &rps;
        if (vkCreateDescriptorPool(dev, &rpi, nullptr, &m_glbRefPool) != VK_SUCCESS)
            return false;
        VkDescriptorSetAllocateInfo rai { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        rai.descriptorPool = m_glbRefPool;
        rai.descriptorSetCount = 1;
        rai.pSetLayouts = &m_glbRefLayout;
        if (vkAllocateDescriptorSets(dev, &rai, &m_glbRefSet) != VK_SUCCESS)
            return false;
        writeGlbRefSet();
    }
    return true;
}

void MicroSvoPass::updateDescriptors(const Image3D& hdrImage, const Image3D& gposImage,
                                     const Image3D& gnormImage)
{
    if (!m_set || !m_ctx)
        return;
    // The mesh depth attachment is created lazily in record() from the render
    // extent (m_hdr is not sized yet during init). The SNAPSHOT of the G-buffer
    // is made here instead, while the device is idle: it needs a descriptor, and
    // record() must not rewrite one of a set that frames are using.
    m_gposImage = gposImage.img;
    const uint32_t sw = hdrImage.extent.width, sh = hdrImage.extent.height;
    const bool haveScene = m_meshPipeline != VK_NULL_HANDLE && sw > 0 && sh > 0 &&
                           ensureMeshScene(sw, sh);
    VkDescriptorImageInfo ii { VK_NULL_HANDLE, hdrImage.view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo gi { VK_NULL_HANDLE, gposImage.view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo ni { VK_NULL_HANDLE, gnormImage.view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo hi { VK_NULL_HANDLE, m_heightView, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo oi { VK_NULL_HANDLE, m_objVolView, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w[6] = {};
    w[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 8, 0, 1,
             VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &hi, nullptr, nullptr };
    w[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 9, 0, 1,
             VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &oi, nullptr, nullptr };
    w[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 12, 0, 1,
             VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii, nullptr, nullptr };
    w[3] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 13, 0, 1,
             VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &gi, nullptr, nullptr };
    w[4] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 14, 0, 1,
             VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ni, nullptr, nullptr };
    // 41 names the snapshot; without one (no mesh pipeline, or no size yet) the
    // live gpos, since an unwritten binding in a declared layout invalidates
    // the whole set on this driver.
    VkDescriptorImageInfo si { VK_NULL_HANDLE, haveScene ? m_meshScene.view : gposImage.view,
                               VK_IMAGE_LAYOUT_GENERAL };
    w[5] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 41, 0, 1,
             VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &si, nullptr, nullptr };
    // early in the start-up some of these images do not exist yet; a null view
    // may not be written
    uint32_t have = 0;
    for (const VkWriteDescriptorSet& one : w)
        if (one.pImageInfo->imageView != VK_NULL_HANDLE)
            w[have++] = one;
    if (have)
        vkUpdateDescriptorSets(m_ctx->device(), have, w, 0, nullptr);
}

bool MicroSvoPass::ensureMeshDepth(uint32_t slot, uint32_t w, uint32_t h)
{
    slot %= kMeshSlots;
    Image3D& depth = m_meshDepth[slot];
    VkExtent2D& extent = m_meshDepthExtent[slot];
    if (!m_ctx) { spdlog::error("ensureMeshDepth: no ctx"); return false; }
    if (w == 0 || h == 0) { spdlog::error("ensureMeshDepth: zero extent {}x{}", w, h); return false; }
    if (depth.img && extent.width == w && extent.height == h)
        return true;
    destroyImage3D(*m_ctx, depth);
    depth = makeImage2D(*m_ctx, w, h, kMicroMeshDepthFormat,
                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                        VK_IMAGE_ASPECT_DEPTH_BIT);
    if (!depth.img) {
        spdlog::critical("micro: mesh depth image {}x{} failed", w, h);
        extent = { 0, 0 };
        return false;
    }
    extent = { w, h };
    // Leave it in DEPTH_ATTACHMENT_OPTIMAL once, here (the same shape the fur
    // accumulators use): the frame path then only needs the write-after-write
    // dependency between frames, never a layout transition.
    const bool ok = m_ctx->immediateSubmit([&](VkCommandBuffer cmd) {
        vf::transitionImage(cmd, depth.img, VK_IMAGE_ASPECT_DEPTH_BIT,
                            VK_IMAGE_LAYOUT_UNDEFINED,
                            VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                            VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                            VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    });
    if (!ok)
        spdlog::critical("micro: mesh depth transition failed");
    else
        spdlog::info("micro: mesh depth slot {} created {}x{}", slot, w, h);
    return ok;
}

bool MicroSvoPass::ensureMeshScene(uint32_t w, uint32_t h)
{
    if (!m_ctx) { spdlog::error("ensureMeshScene: no ctx"); return false; }
    if (w == 0 || h == 0) { spdlog::error("ensureMeshScene: zero extent {}x{}", w, h); return false; }
    if (m_meshScene.img && m_meshSceneExtent.width == w &&
        m_meshSceneExtent.height == h)
        return true;
    destroyImage3D(*m_ctx, m_meshScene);
    m_meshScene = makeImage2D(*m_ctx, w, h, VK_FORMAT_R16G16B16A16_SFLOAT,
                              VK_IMAGE_USAGE_STORAGE_BIT |
                                  VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    if (!m_meshScene.img) {
        spdlog::critical("micro: mesh scene snapshot {}x{} failed", w, h);
        m_meshSceneExtent = { 0, 0 };
        return false;
    }
    m_meshSceneExtent = { w, h };
    // Leave it in GENERAL once: a storage-image read AND a transfer
    // destination both accept GENERAL, so the frame only needs access
    // dependencies around the copy, never a layout transition.
    const bool ok = m_ctx->immediateSubmit([&](VkCommandBuffer cmd) {
        vf::transitionImage(cmd, m_meshScene.img, VK_IMAGE_ASPECT_COLOR_BIT,
                            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                            VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                            VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                            VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                                VK_ACCESS_2_TRANSFER_WRITE_BIT);
    });
    if (!ok) {
        spdlog::critical("micro: mesh scene snapshot transition failed");
        return false;
    }
    spdlog::info("micro: mesh scene snapshot {}x{} created", w, h);
    return true;
}

void MicroSvoPass::setTexAtlas(VkImageView view, VkSampler sampler, VkBuffer tableUbo)
{
    if (!m_ctx || view == VK_NULL_HANDLE || sampler == VK_NULL_HANDLE ||
        tableUbo == VK_NULL_HANDLE)
        return;
    const VkDescriptorImageInfo img { sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    const VkDescriptorBufferInfo buf { tableUbo, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet w[2] = {};
    w[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 22, 0, 1,
             VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &img, nullptr, nullptr };
    w[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 23, 0, 1,
             VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &buf, nullptr };
    vkUpdateDescriptorSets(m_ctx->device(), 2, w, 0, nullptr);
}

void MicroSvoPass::setIrrVolView(VkImageView view)
{
    if (!m_ctx || view == VK_NULL_HANDLE)
        return;
    m_irrView = view;
    if (!m_irrSampler) {
        VkSamplerCreateInfo sci { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        sci.magFilter = VK_FILTER_LINEAR;
        sci.minFilter = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.maxLod = 0.0f;
        if (vkCreateSampler(m_ctx->device(), &sci, nullptr, &m_irrSampler) != VK_SUCCESS) {
            spdlog::error("micro: irradiance sampler creation failed (binding 26 unbound)");
            m_irrSampler = VK_NULL_HANDLE;
            return;
        }
    }
    const VkDescriptorImageInfo img { m_irrSampler, view,
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 26, 0, 1,
                             VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &img, nullptr,
                             nullptr };
    vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);
}

void MicroSvoPass::setLights(const vf::voxel::LightUBO& lights)
{
    if (!m_ctx)
        return;
    if (!m_lightsBuf.buf)
        m_lightsBuf = makeBuffer(*m_ctx,
                                 sizeof(vf::voxel::LightUBO) + vf::voxel::LampShadowAtlas::gpuBytes(),
                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                 VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    if (!m_lightsBuf.buf || !m_lightsBuf.mapped)
        return;
    // The mapped lights buffer is read by an in-flight frame; drain the queue
    // before rewriting it (lights change on reload/edit, never per frame).
    vkQueueWaitIdle(m_ctx->graphicsQueue());
    memcpy(m_lightsBuf.mapped, &lights, sizeof(lights));
    vf::voxel::lampShadows().upload(static_cast<uint8_t*>(m_lightsBuf.mapped) + sizeof(lights),
                                    lights.posRadius, lights.count, m_shadowSeen);
    // Bind binding 25 ONCE per set: the buffer never changes after creation,
    // and vkUpdateDescriptorSets on a set that in-flight frames still use is
    // undefined behaviour (no UPDATE_AFTER_BIND). Only the contents change.
    if (m_set && m_lightsBoundSet != m_set) {
        m_lightsBoundSet = m_set;
        VkDescriptorBufferInfo info { m_lightsBuf.buf, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet w { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_set, 25, 0,
                                 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &info,
                                 nullptr };
        vkUpdateDescriptorSets(m_ctx->device(), 1, &w, 0, nullptr);
    }
}

void MicroSvoPass::record(VkCommandBuffer cmd, const RaymarchPush& push,
                          uint32_t frameSlot)
{
    // No micro worlds loaded -> nothing to composite. This is the whole cost of
    // the feature when it is off, and it guarantees the main render path is
    // byte-identical to before.
    if (m_worldCount == 0 || !m_pipeline || !m_set)
        return;
    // Frustum cull: skip the pass if no micro world's AABB intersects the view.
    // Also compute a screen-space bounding rectangle so the dispatch only
    // covers the pixels that can possibly contain a micro object (a full-screen
    // dispatch wastes ~95% of its threads on empty sky for a small vase).
    int rectMinX = (int)push.a.z, rectMinY = (int)push.a.w;
    int rectMaxX = 0, rectMaxY = 0;
    bool anyVisible = false;
    // the mesh worlds in view, each with the level it is drawn at
    struct MeshDraw {
        uint32_t world;
        voxel::MeshLevel level;
    };
    std::vector<MeshDraw> meshDraws;
    std::vector<GlbWorld> glbDraws;
    {
        const float tanHalf = push.a.x;
        const float aspect = push.a.y;
        const uint32_t W = (uint32_t)push.a.z;
        const uint32_t H = (uint32_t)push.a.w;
        auto* rows = reinterpret_cast<MicroWorldRow*>(m_worldTable.mapped);
        // THE RENDERED OBJECT IS NOT AT ITS BAKED AABB. The behaviour (the
        // alpaca's walk) and the live Move/Rotate previews are applied when the
        // FIELD IS SAMPLED, so the object moves while its box stays put. This
        // rectangle CLIPS the dispatch and `anyVisible` can skip the pass
        // entirely, so both must follow the same forward chain the shader
        // applies in microShadeToBaked - rotation preview, then the behaviour
        // (pivot rotation, then offset), then the Move translation.
        //
        // Measured: the box alone put a walking alpaca outside the rectangle,
        // and those pixels were simply never dispatched - the animal went fully
        // or partly transparent while it walked, while the fur pass (which
        // already mirrored this chain) still drew its coat.
        auto rowMat = [](const float* a, const float* b2, const float* c2) {
            glm::mat3 M;
            M[0] = glm::vec3(a[0], a[1], a[2]);
            M[1] = glm::vec3(b2[0], b2[1], b2[2]);
            M[2] = glm::vec3(c2[0], c2[1], c2[2]);
            return M;
        };
        auto posedCentre = [&rowMat](const MicroWorldRow& r) {
            glm::vec3 c(0.5f * (r.lo[0] + r.hi[0]), 0.5f * (r.lo[1] + r.hi[1]),
                        0.5f * (r.lo[2] + r.hi[2]));
            if (r.pivot[3] > 0.5f) {
                const glm::vec3 pv(r.pivot[0], r.pivot[1], r.pivot[2]);
                c = pv + rowMat(r.rot0, r.rot1, r.rot2) * (c - pv);
            }
            if (r.anim[3] > 0.5f) {
                const glm::vec3 pv(r.apivot[0], r.apivot[1], r.apivot[2]);
                c = pv + rowMat(r.arot0, r.arot1, r.arot2) * (c - pv) +
                    glm::vec3(r.anim[0], r.anim[1], r.anim[2]);
            }
            if (r.preview[3] > 0.5f)
                c += glm::vec3(r.preview[0], r.preview[1], r.preview[2]);
            return c;
        };
        for (int i = 0; i < m_worldCount; ++i) {
            const MicroWorldRow& r = rows[i];
            glm::vec3 mn(r.lo[0], r.lo[1], r.lo[2]);
            glm::vec3 mx(r.hi[0], r.hi[1], r.hi[2]);
            const glm::vec3 c = posedCentre(r);
            const glm::vec3 d = c - glm::vec3(push.camPos);
            const float zc = glm::dot(d, glm::vec3(push.camFwd));
            // The rest AABB's half-diagonal, plus the reach of one BONE: a
            // swinging limb carries the surface outside the box it was baked
            // in, and the shader's field answers for it (the field is the rest
            // pose, sampled through the bone's inverse).
            const float radius = 0.5f * glm::length(mx - mn) + 0.30f;
            if (zc < -radius)
                continue; // fully behind the camera
            // A mesh world whose bounding sphere meets the view is submitted,
            // with the level its distance calls for. Whether it shows is still
            // decided below: the pass runs only if some micro world is within
            // the horizon below, and draws inside the rectangle of those worlds.
            for (const GlbWorld& g : m_glbWorlds)
                if (g.world == uint32_t(i)) {
                    const float sx = tanHalf * aspect, sy = tanHalf;
                    const float x = std::fabs(glm::dot(d, glm::vec3(push.camRight)));
                    const float y = std::fabs(glm::dot(d, glm::vec3(push.camUp)));
                    if (x - sx * zc <= radius * std::sqrt(1.0f + sx * sx) &&
                        y - sy * zc <= radius * std::sqrt(1.0f + sy * sy))
                        glbDraws.push_back(g);
                    if (g.alt && !glbDraws.empty() && glbDraws.back().world == g.world) {
                        GlbWorld& d2 = glbDraws.back();
                        d2.vertexBase = d2.altVertexBase;
                        d2.indexBase = d2.altIndexBase;
                        d2.indexCount = d2.altCount;
                        d2.texSet = d2.altTexSet;
                    }
                }
            if (size_t(i) < m_meshWorlds.size() &&
                !m_meshWorlds[size_t(i)].lods.levels.empty()) {
                const float sx = tanHalf * aspect, sy = tanHalf;
                const float x = std::fabs(glm::dot(d, glm::vec3(push.camRight)));
                const float y = std::fabs(glm::dot(d, glm::vec3(push.camUp)));
                if (x - sx * zc <= radius * std::sqrt(1.0f + sx * sx) &&
                    y - sy * zc <= radius * std::sqrt(1.0f + sy * sy)) {
                    const auto& levels = m_meshWorlds[size_t(i)].lods.levels;
                    const float nearest = glm::length(d) - 0.5f * glm::length(mx - mn);
                    const float pixelAngle = 2.0f * tanHalf / float(H);
                    meshDraws.push_back(
                        { uint32_t(i), levels[voxel::selectMeshLevel(
                                           levels, nearest, pixelAngle * m_lodPixels)] });
                }
            }
#ifdef VF_MOBILE
            if (zc > 15.0f + radius)
#else
            if (zc > 60.0f + radius)
#endif
                continue; // too far (sub-pixel)
            const float xc = glm::dot(d, glm::vec3(push.camRight));
            const float yc = glm::dot(d, glm::vec3(push.camUp));
            const float halfX = tanHalf * aspect * std::max(zc, 0.1f) + radius;
            const float halfY = tanHalf * std::max(zc, 0.1f) + radius;
            if (std::fabs(xc) > halfX || std::fabs(yc) > halfY)
                continue;
            anyVisible = true;
            // Project the bounding sphere's four screen extremes; the NEAREST
            // depth it can reach is used, so a sphere that straddles the camera
            // does not collapse the rectangle. This mirrors the fur pass, so
            // the coat and the body it covers always agree on the screen area.
            const float zn = std::max(zc - radius, 0.1f);
            for (int s = 0; s < 4; ++s) {
                const float px = xc + ((s & 1) ? radius : -radius);
                const float py = yc + ((s & 2) ? radius : -radius);
                const int sx =
                    (int)((px / (tanHalf * aspect * zn) * 0.5f + 0.5f) * float(W));
                const int sy =
                    (int)((-py / (tanHalf * zn) * 0.5f + 0.5f) * float(H));
                rectMinX = std::min(rectMinX, sx - 16);
                rectMinY = std::min(rectMinY, sy - 16);
                rectMaxX = std::max(rectMaxX, sx + 16);
                rectMaxY = std::max(rectMaxY, sy + 16);
            }
        }
        if (!anyVisible)
            return;
        // clamp
        rectMinX = std::max(0, std::min(rectMinX, (int)W - 1));
        rectMinY = std::max(0, std::min(rectMinY, (int)H - 1));
        rectMaxX = std::max(rectMinX + 1, std::min(rectMaxX, (int)W));
        rectMaxY = std::max(rectMinY + 1, std::min(rectMaxY, (int)H));
        if (const char* dbg = std::getenv("VF_TRACE_MICRO_RECT"); dbg && *dbg) {
            for (int i = 0; i < m_worldCount; ++i) {
                const MicroWorldRow& r = rows[i];
                const glm::vec3 c = posedCentre(r);
                const glm::vec3 d = c - glm::vec3(push.camPos);
                const float z = glm::dot(d, glm::vec3(push.camFwd));
                const float x = glm::dot(d, glm::vec3(push.camRight));
                const float y = glm::dot(d, glm::vec3(push.camUp));
                const float zn = std::max(z, 0.1f);
                const int sx = (int)((x / (tanHalf * aspect * zn) * 0.5f + 0.5f) * float(W));
                const int sy = (int)((-y / (tanHalf * zn) * 0.5f + 0.5f) * float(H));
                spdlog::info("microrect world {} baked ({:.2f},{:.2f},{:.2f}) "
                             "anim ({:.2f},{:.2f},{:.2f}) on {} posed ({:.2f},{:.2f},{:.2f}) "
                             "screen ({},{}) z {:.2f} rect [{},{}..{},{}]",
                             i, 0.5f * (r.lo[0] + r.hi[0]), 0.5f * (r.lo[1] + r.hi[1]),
                             0.5f * (r.lo[2] + r.hi[2]), r.anim[0], r.anim[1], r.anim[2],
                             r.anim[3] > 0.5f ? 1 : 0, c.x, c.y, c.z, sx, sy, z,
                             rectMinX, rectMinY, rectMaxX, rectMaxY);
            }
        }
    }
    // Flush the host-written world table before the GPU reads it. makeBuffer
    // allocates with VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
    // which on a discrete GPU is host-visible but NOT host-coherent, so a
    // plain memcpy into the mapped range does not reach the device. The
    // symptom is silent and confusing: the dispatch runs and every early-out
    // passes, but `uWorldInfo.x` still reads 0, so the shader returns before
    // tracing anything and the pass renders nothing at all.
    if (m_worldTable.mapped)
        vmaFlushAllocation(m_ctx->allocator(), m_worldTable.alloc, 0, VK_WHOLE_SIZE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 1, &m_set, 0,
                            nullptr);
    RaymarchPush pushData = push;
    pushData.b.z = (float)rectMinX;
    pushData.b.w = (float)rectMinY;
    vkCmdPushConstants(cmd, m_layout, kSharedPushStages, 0, sizeof(pushData), &pushData);
    vkCmdDispatch(cmd, uint32_t(rectMaxX - rectMinX + 7) / 8,
                  uint32_t(rectMaxY - rectMinY + 7) / 8, 1);

    // CPU-STATE SPLIT for the mesh worlds. A headless render of a MESH object
    // used to differ from run to run at a fixed pose, so the first question is
    // whether the POSE the CPU uploads is identical: hash the per-world bone
    // table here, once per frame. Same hash in two runs + different pixels
    // means the divergence is on the GPU side (pass ordering / the raster
    // path), not in the rig or the clip clock.
    if (const char* dbg = std::getenv("VF_TRACE_MESH_HASH"); dbg && *dbg) {
        static int traceFrame = 0;
        const uint8_t* tb = reinterpret_cast<const uint8_t*>(m_worldTable.mapped);
        const size_t tn = sizeof(MicroWorldRow) * m_worldCount;
        uint64_t h = 1469598103934665603ull;
        for (size_t k = 0; k < tn; ++k) { h ^= tb[k]; h *= 1099511628211ull; }
        spdlog::info("meshhash frame {} table {:016x} bytes {} worlds {} meshWorlds {}",
                     traceFrame++, h, tn, m_worldCount, m_meshWorldCount);
        const auto* rows = reinterpret_cast<const MicroWorldRow*>(m_worldTable.mapped);
        for (size_t i = 0; i < m_worldCount; ++i) {
            spdlog::info("meshhash   world {} anim {:.6f} {:.6f} {:.6f} {:.3f}",
                         i, rows[i].anim[0], rows[i].anim[1], rows[i].anim[2],
                         rows[i].anim[3]);
        }
    }

    // ---- the RASTER MESH worlds ------------------------------------------
    // Everything above traced a field. A world whose geometry is a MESH is
    // skipped by the tracer (microWorldIsMesh) and drawn here instead, into the
    // same G-buffer, so the object is its surface and never the field's
    // rest-pose invention: no hole, no cut, no ghost. The field still supplies
    // every shaded term (material, texture, normal, AO, self-shadow), read at
    // the REST point the vertex stage passes down.
    // The per-frame resources come from the frame loop's OWN in-flight slot:
    // see the kMeshSlots comment in the header for why an attachment that every
    // frame clears cannot be single-buffered while frames overlap.
    const uint32_t meshSlot = frameSlot % kMeshSlots;
    Image3D& meshDepth = m_meshDepth[meshSlot];
    static bool warnedSceneSize = false;
    if (!meshDraws.empty() && m_meshPipeline != VK_NULL_HANDLE && !warnedSceneSize &&
        (m_meshSceneExtent.width != uint32_t(push.a.z) ||
         m_meshSceneExtent.height != uint32_t(push.a.w))) {
        warnedSceneSize = true;
        spdlog::warn("micro: mesh snapshot is {}x{} but the view {}x{} - meshes not drawn",
                     m_meshSceneExtent.width, m_meshSceneExtent.height,
                     uint32_t(push.a.z), uint32_t(push.a.w));
    }
    if (m_glbPipeline == VK_NULL_HANDLE || m_glbDepthPipeline == VK_NULL_HANDLE)
        glbDraws.clear();
    if ((!meshDraws.empty() || !glbDraws.empty()) && m_meshPipeline != VK_NULL_HANDLE &&
        (meshDraws.empty() || m_meshIndexBuf.buf != VK_NULL_HANDLE) &&
        ensureMeshDepth(meshSlot, uint32_t(push.a.z), uint32_t(push.a.w)) &&
        meshDepth.img && m_meshScene.img &&
        m_meshDepthExtent[meshSlot].width == uint32_t(push.a.z) &&
        m_meshDepthExtent[meshSlot].height == uint32_t(push.a.w) &&
        m_meshSceneExtent.width == uint32_t(push.a.z) &&
        m_meshSceneExtent.height == uint32_t(push.a.w)) {
        // SNAPSHOT the world reference BEFORE any mesh fragment writes.
        // The fragment stage needs gpos (the world's distance along the view
        // ray) but also writes it; reading the image a raster pass writes is a
        // read/write hazard, and a fragment that saw a SIBLING's position got a
        // distance off by up to a pixel footprint - enough to flip the
        // half-voxel boundary test, so a pixel toggled between the world and
        // the coat depending on fragment completion order. A copy of the rect
        // makes the fragment's read a plain, ordered read.
        if (m_gposImage != VK_NULL_HANDLE) {
            {
                VkMemoryBarrier2 mb { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
                mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                                  VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
                // WRITE: the world's gpos - a COLOUR ATTACHMENT in splat mode
                // (oGPos, location 1) and a storage image in the SVO/tile path
                // - plus the tracer's storage stores. READ: a PREVIOUS frame's
                // mesh fragments reading the snapshot (single-buffered across
                // frames in flight, so overwriting it is a write-after-read).
                mb.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                   VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                                   VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT |
                                   VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
                mb.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
                mb.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT |
                                   VK_ACCESS_2_TRANSFER_WRITE_BIT;
                VkDependencyInfo di { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
                di.memoryBarrierCount = 1;
                di.pMemoryBarriers = &mb;
                vkCmdPipelineBarrier2(cmd, &di);
            }
            VkImageCopy crop {};
            crop.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            crop.srcOffset = { int32_t(rectMinX), int32_t(rectMinY), 0 };
            crop.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            crop.dstOffset = { int32_t(rectMinX), int32_t(rectMinY), 0 };
            crop.extent = { uint32_t(rectMaxX - rectMinX),
                            uint32_t(rectMaxY - rectMinY), 1 };
            vkCmdCopyImage(cmd, m_gposImage, VK_IMAGE_LAYOUT_GENERAL,
                           m_meshScene.img, VK_IMAGE_LAYOUT_GENERAL, 1, &crop);
            {
                VkMemoryBarrier2 mb { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
                mb.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
                mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
                mb.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                mb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
                VkDependencyInfo di { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
                di.memoryBarrierCount = 1;
                di.pMemoryBarriers = &mb;
                vkCmdPipelineBarrier2(cmd, &di);
            }
        }
        // The caller's barrier only makes the dispatch visible to COMPUTE, so
        // without this the mesh's other reads race the tracer.
        {
            VkMemoryBarrier2 mb { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
            mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            mb.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
            mb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                               VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            VkDependencyInfo di { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
            di.memoryBarrierCount = 1;
            di.pMemoryBarriers = &mb;
            vkCmdPipelineBarrier2(cmd, &di);
        }
        // No dependency on the previous frame's depth here, and none was ever
        // effective: the same-layout transition this replaced did nothing,
        // because a barrier inside a command buffer orders work inside ITS OWN
        // submission and cannot reach a previous submission at all. The ordering
        // is structural instead — this frame draws into the depth attachment of
        // its own in-flight slot, which the frame loop's fence already proves
        // idle. See kMeshSlots in the header.

        const VkRect2D rect { { rectMinX, rectMinY },
                              { uint32_t(rectMaxX - rectMinX),
                                uint32_t(rectMaxY - rectMinY) } };
        VkRenderingAttachmentInfo depth {};
        depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        depth.imageView = meshDepth.view;
        depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        depth.clearValue.depthStencil = { 1.0f, 0 };
        VkRenderingInfo ri { VK_STRUCTURE_TYPE_RENDERING_INFO };
        ri.renderArea = rect;
        ri.layerCount = 1;
        ri.colorAttachmentCount = 0;
        ri.pColorAttachments = nullptr;
        ri.pDepthAttachment = &depth;

        vkCmdBeginRendering(cmd, &ri);
        const VkViewport gvp { 0.0f, 0.0f, float(push.a.z), float(push.a.w), 0.0f, 1.0f };
        vkCmdSetViewport(cmd, 0, 1, &gvp);
        vkCmdSetScissor(cmd, 0, 1, &rect);
        // One draw per world in view: the indices pick the level of detail,
        // `vertexOffset` the world's slice of the shared vertex buffer, and b.z
        // names the world (the fragment stage needs it for the field lookups).
        // The depth attachment orders the objects, so the order they are drawn
        // in does not change the result.
        auto drawGlbWorlds = [&](VkPipeline pipe) {
            if (glbDraws.empty())
                return;
            const bool textured = pipe == m_glbPipeline;
            const VkPipelineLayout layout = textured ? m_glbLayout : m_layout;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                                    0, 1, &m_set, 0, nullptr);
            const VkDeviceSize zero = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &m_glbVertsBuf.buf, &zero);
            vkCmdBindIndexBuffer(cmd, m_glbIndexBuf.buf, 0, VK_INDEX_TYPE_UINT32);
            for (const GlbWorld& g : glbDraws) {
                if (textured) {
                    const VkDescriptorSet texSet =
                        g.texSet != VK_NULL_HANDLE ? g.texSet : m_glbDummySet;
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                                            1, 1, &texSet, 0, nullptr);
                    if (m_glbRefSet)
                        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                                                2, 1, &m_glbRefSet, 0, nullptr);
                }
                RaymarchPush mp = push;
                mp.b.z = float(g.world);
                vkCmdPushConstants(cmd, layout, kSharedPushStages, 0, sizeof(mp), &mp);
                vkCmdDrawIndexed(cmd, g.indexCount, 1, g.indexBase, int32_t(g.vertexBase), 0);
            }
        };
        auto drawMeshWorlds = [&](VkPipeline pipe) {
            if (meshDraws.empty())
                return;
            vkCmdBindIndexBuffer(cmd, m_meshIndexBuf.buf, 0, VK_INDEX_TYPE_UINT32);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout,
                                    0, 1, &m_set, 0, nullptr);
            for (const MeshDraw& md : meshDraws) {
                const MeshWorld& m = m_meshWorlds[md.world];
                RaymarchPush mp = push;
                mp.b.z = float(md.world);
                vkCmdPushConstants(cmd, m_layout, kSharedPushStages,
                                   0, sizeof(mp), &mp);
                vkCmdDrawIndexed(cmd, md.level.count, 1, m.indexBase + md.level.first,
                                 int32_t(m.vertexBase), 0);
            }
        };
        static uint32_t traceFrame = 0;
        if (std::getenv("VF_TRACE") && traceFrame++ % 120 == 0) {
            size_t tris = 0;
            for (const MeshDraw& md : meshDraws)
                tris += md.level.count / 3;
            spdlog::info("micro mesh: {} of {} in view, {} triangles", meshDraws.size(),
                         m_meshWorldCount, tris);
        }

        // PREPASS. Depth only - it has no fragment stage, so it cannot write a
        // G-buffer texel even if two fragments cover the same pixel. Its
        // outcome is the nearest depth per pixel, which the rasterizer
        // resolves by comparison, not by arrival order.
        drawMeshWorlds(m_meshDepthPipeline);
        drawGlbWorlds(m_glbDepthPipeline);
        // No barrier between the two draws: depth tests and writes of one
        // rendering happen in the order the draws were recorded.
        // SHADED pass, EQUAL against the prepass depth: only the fragment that
        // IS the nearest one survives, so a pixel has one writer and the
        // frame is deterministic even though `imageStore` is not gated by a
        // late depth test.
        drawMeshWorlds(m_meshPipeline);
        drawGlbWorlds(m_glbPipeline);
        vkCmdEndRendering(cmd);

        // The FRAGMENT stage wrote the G-buffer, and the caller's next barrier
        // only names COMPUTE as the source (it was written for the dispatch).
        // Make the fragment writes visible here so the pass is self-contained
        // and the frame files stay agnostic about which path drew a pixel.
        {
            VkMemoryBarrier2 mb { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
            mb.srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
            mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            mb.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            mb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
            VkDependencyInfo di { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
            di.memoryBarrierCount = 1;
            di.pMemoryBarriers = &mb;
            vkCmdPipelineBarrier2(cmd, &di);
        }
    }
}

void MicroSvoPass::destroy()
{
    if (!m_ctx)
        return;
    VkDevice dev = m_ctx->device();
    destroySsbo(m_grid);
    destroySsbo(m_childBase);
    destroySsbo(m_payload);
    destroySsbo(m_handles);
    destroySsbo(m_bricks);
    destroySsbo(m_chunkInfo);
    destroySsbo(m_field);
    destroySsbo(m_meshVertsBuf);
    destroySsbo(m_meshIndexBuf);
    destroySsbo(m_glbVertsBuf);
    destroySsbo(m_glbIndexBuf);
    m_glbWorlds.clear();
    clearGlbTextures();
    if (m_ctx) {
        destroyImage3D(*m_ctx, m_glbDummyAlbedo);
        destroyImage3D(*m_ctx, m_glbDummyNormal);
        destroyImage3D(*m_ctx, m_glbRefDummy);
    }
    if (m_glbSampler)
        vkDestroySampler(dev, m_glbSampler, nullptr);
    if (m_glbTexPool)
        vkDestroyDescriptorPool(dev, m_glbTexPool, nullptr);
    if (m_glbRefPool)
        vkDestroyDescriptorPool(dev, m_glbRefPool, nullptr);
    if (m_glbLayout)
        vkDestroyPipelineLayout(dev, m_glbLayout, nullptr);
    if (m_glbTexLayout)
        vkDestroyDescriptorSetLayout(dev, m_glbTexLayout, nullptr);
    if (m_glbRefLayout)
        vkDestroyDescriptorSetLayout(dev, m_glbRefLayout, nullptr);
    if (m_irrSampler)
        vkDestroySampler(dev, m_irrSampler, nullptr);
    if (m_pipeline)
        vkDestroyPipeline(dev, m_pipeline, nullptr);
    if (m_meshPipeline)
        vkDestroyPipeline(dev, m_meshPipeline, nullptr);
    if (m_meshDepthPipeline)
        vkDestroyPipeline(dev, m_meshDepthPipeline, nullptr);
    if (m_glbPipeline)
        vkDestroyPipeline(dev, m_glbPipeline, nullptr);
    if (m_glbDepthPipeline)
        vkDestroyPipeline(dev, m_glbDepthPipeline, nullptr);
    for (int s = 0; s < kMeshSlots; ++s) {
        destroyImage3D(*m_ctx, m_meshDepth[s]);
        m_meshDepthExtent[s] = { 0, 0 };
    }
    destroyImage3D(*m_ctx, m_meshScene);
    m_meshSceneExtent = { 0, 0 };
    m_gposImage = VK_NULL_HANDLE;
    m_meshWorlds.clear();
    m_meshWorldCount = 0;
    m_meshPipeline = VK_NULL_HANDLE;
    m_meshDepthPipeline = VK_NULL_HANDLE;
    m_glbPipeline = VK_NULL_HANDLE;
    m_glbDepthPipeline = VK_NULL_HANDLE;
    m_glbSampler = VK_NULL_HANDLE;
    m_glbTexPool = VK_NULL_HANDLE;
    m_glbLayout = VK_NULL_HANDLE;
    m_glbTexLayout = VK_NULL_HANDLE;
    m_glbDummySet = VK_NULL_HANDLE;
    m_glbRefLayout = VK_NULL_HANDLE;
    m_glbRefPool = VK_NULL_HANDLE;
    m_glbRefSet = VK_NULL_HANDLE;
    m_glbRefView = VK_NULL_HANDLE;
    if (m_layout)
        vkDestroyPipelineLayout(dev, m_layout, nullptr);
    if (m_setLayout)
        vkDestroyDescriptorSetLayout(dev, m_setLayout, nullptr);
    if (m_pool)
        vkDestroyDescriptorPool(dev, m_pool, nullptr);
    destroyBuffer(*m_ctx, m_worldTable);
    if (m_faceTable.buf)
        destroyBuffer(*m_ctx, m_faceTable);
    destroyBuffer(*m_ctx, m_lightsBuf);
    m_lightsBoundSet = VK_NULL_HANDLE;
    m_pipeline = VK_NULL_HANDLE;
    m_layout = VK_NULL_HANDLE;
    m_setLayout = VK_NULL_HANDLE;
    m_pool = VK_NULL_HANDLE;
    m_set = VK_NULL_HANDLE;
    m_irrSampler = VK_NULL_HANDLE;
    m_worldCount = 0;
}

} // namespace vf