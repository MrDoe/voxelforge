#pragma once
// glb_mesh.hpp - a binary glTF model drawn AS ITS MESH: no voxels.
//
// A micro layer whose `file` ends in ".glb" is such an object. The file brings
// its own surface (positions, normals, material colours), its own skinning
// weights and its own joints; the game's gait poses those joints.
//
// Read: triangles, NORMAL, COLOR_0, the material's base colour and roughness
// factors, the skin. NOT read: textures, morph targets, and the file's
// animations (the gait walks the skeleton instead).
#ifndef VOXELFORGE_GLB_MESH_HPP
#define VOXELFORGE_GLB_MESH_HPP

#include "voxel/micro_rig.hpp"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace vf::voxel {

struct GlbJoint {
    std::string name;
    int parent = -1;     // index into GlbModel::joints
    glm::vec3 pos { 0.f }; // where it sits in the rest pose
};

struct GlbModel {
    struct Vertex {
        glm::vec3 pos { 0.f };
        glm::vec3 nrm { 0.f, 1.f, 0.f };
        glm::vec3 color { 1.f }; // LINEAR albedo
        float rough = 1.f;
        uint16_t material = 0;   // into `materials`
        std::array<uint16_t, 4> joint {};
        std::array<float, 4> weight {}; // all zero = not skinned
        float ao = 1.f; // how open the surface is here (makeGlbActor)
    };
    std::vector<Vertex> verts;
    std::vector<uint32_t> indices; // triangles, counter-clockwise from outside
    std::vector<GlbJoint> joints;
    std::vector<std::string> materials;
    std::vector<std::string> warnings;
    glm::vec3 lo { 0.f }, hi { 0.f };
};

bool loadGlb(const std::string& path, GlbModel& out, std::string& err);

// A vertex this closed in is inside another part of the model.
constexpr float kGlbBuriedAo = 0.12f;

// The vertex as the mesh pass reads it (28 B).
struct GlbGpuVertex {
    glm::vec3 pos;                 // rest, world placement (the rig's frame)
    std::array<int8_t, 4> normal {};  // snorm; w = ambient occlusion
    uint32_t color = 0;            // rgb = sqrt(linear albedo), a = roughness
    std::array<uint8_t, 4> bone {};   // rig bones
    std::array<uint8_t, 4> weight {}; // unorm; all zero = rigid
};
static_assert(sizeof(GlbGpuVertex) == 28);

// A model ready to stand in the world.
struct GlbActor {
    // Turned to face +Z, scaled, its min corner at the origin.
    GlbModel model;
    MicroRig rig;                 // empty for a model without joints
    std::vector<int> boneOfJoint; // per model joint, the rig bone it moves with
};

// Read the joints as an animal's skeleton BY WHERE THEY ARE, not by what they
// are called: chains that reach the ground are legs, the longest other chain
// off the root is neck and head (and says which way is forward), the one
// behind is the tail. Joints beyond that move with the bone they hang off.
bool makeGlbActor(GlbModel model, float scale, GlbActor& out, std::string& err);

// The actor's vertices at `offset` (the layer's min corner in the world).
std::vector<GlbGpuVertex> glbGpuVertices(const GlbActor& actor, glm::vec3 offset);

} // namespace vf::voxel

#endif
