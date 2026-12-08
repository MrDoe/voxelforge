#version 460
#extension GL_GOOGLE_include_directive : require
// A binary glTF model drawn as its mesh (src/voxel/glb_mesh.hpp). No voxels:
// the surface, its normals and its colours are the file's. The object uses a
// row of the micro world table only for where it stands and how its bones are
// posed, so the gait drives it like any other animal.

#define VF_MICRO_VERTEX 1
#include "micro_rig.glsl"

// GlbGpuVertex
layout(location = 0) in vec3 aPos;    // rest, in the rig's frame (m)
layout(location = 1) in vec4 aNormal; // snorm; w = ambient occlusion
layout(location = 2) in vec4 aColor;  // sqrt(linear albedo), roughness
layout(location = 3) in uvec4 aBone;
layout(location = 4) in vec4 aWeight; // the file's own skinning weights

layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec4 vColor;
layout(location = 3) out float vAo;

// micro_mesh.vert's near clip distance: both write one depth attachment
const float kMeshNear = 0.02;

void main()
{
    const int w = int(pc.b.z + 0.5);
    vec3 p = aPos;
    vec3 n = aNormal.xyz;
    const float sum = dot(aWeight, vec4(1.0));
    // bones.x is 0 until a pose moves one
    if (sum > 0.0 && int(wt.uWorlds[w].bones.x) > 0) {
        p = vec3(0.0);
        n = vec3(0.0);
        for (int i = 0; i < 4; ++i) {
            if (aWeight[i] <= 0.0)
                continue;
            const float k = aWeight[i] / sum;
            p += microRebone(w, aPos, int(aBone[i])) * k;
            n += microDirRebone(w, aNormal.xyz, int(aBone[i])) * k;
        }
    }
    const vec3 world = microShadeFromBaked(w, p);
    vWorld = world;
    vNormal = microDirFromBaked(w, n);
    vColor = aColor;
    vAo = aNormal.w;

    // the tracer's own projection (micro_mesh.vert)
    const vec3 d = world - pc.camPos.xyz;
    const float zc = dot(d, pc.camFwd.xyz);
    const float xc = dot(d, pc.camRight.xyz);
    const float yc = dot(d, pc.camUp.xyz);
    gl_Position = vec4(xc / (pc.a.x * pc.a.y), -yc / pc.a.x, zc - kMeshNear, zc);
}
