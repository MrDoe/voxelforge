#pragma once
// Placing sounds around the listener. A spatialiser takes one mono block per
// slot, each with a direction, and adds them into a stereo pair.
#include <glm/glm.hpp>

#include <memory>

namespace vf::audio {

inline constexpr int kBlock = 128;       // frames per processing block
inline constexpr int kSpatialSlots = 16; // placed sounds heard at once

// Where the ears are. yaw and pitch in radians, as the game's camera: yaw 0
// looks east (+x), a quarter turn looks north (+z).
struct Listener {
    glm::vec3 pos { 0.f };
    float yaw = 0.f, pitch = 0.f;
};

// The direction of `pos` seen by the listener, in degrees: x = azimuth,
// positive to the LEFT (-180..180), y = elevation, positive up.
glm::vec2 directionOf(const Listener& l, glm::vec3 pos);

class Spatializer {
public:
    virtual ~Spatializer() = default;
    virtual const char* name() const = 0;
    virtual void setDirection(int slot, float azimuthDeg, float elevationDeg) = 0;
    // `in` holds kSpatialSlots blocks of kBlock frames (silent slots are
    // zeros). The result is ADDED to left and right.
    virtual void process(const float* const* in, float* left, float* right) = 0;
};

// Constant-power stereo panning; a source behind is a little quieter.
std::unique_ptr<Spatializer> makePanSpatializer();

// Binaural rendering for headphones with measured head responses: the
// binauraliser of the Spatial Audio Framework (the engine of the SPARTA
// plug-in of that name). Null when the build has no SAF or it cannot start.
std::unique_ptr<Spatializer> makeBinauralSpatializer(int sampleRate);

} // namespace vf::audio
