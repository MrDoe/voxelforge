#pragma once
// Notices a window that is being drawn to but never shows a frame. Seen on a
// hybrid-graphics laptop under X11: in fullscreen every swapchain image
// acquire reports "out of date", so the game runs with a black screen. The
// game then leaves fullscreen.
#include <cstdint>

namespace vf::game {

class PresentWatch {
public:
    // How long, and over how many tries, no frame may appear. The tries keep
    // one long stall (loading a world) from counting.
    static constexpr double kSeconds = 2.0;
    static constexpr int kTries = 30;

    // Call once per frame-loop turn: `presented` is the number of frames shown
    // so far, `now` is in seconds, `watching` is false while no picture is
    // expected (windowed, minimised). True once when the window is stuck.
    bool stuck(uint64_t presented, double now, bool watching)
    {
        if (!watching || presented != m_presented || m_tries == 0) {
            m_presented = presented;
            m_since = now;
            m_tries = watching ? 1 : 0;
            return false;
        }
        if (++m_tries < kTries || now - m_since < kSeconds)
            return false;
        m_tries = 0;
        return true;
    }

private:
    uint64_t m_presented = 0;
    double m_since = 0.0;
    int m_tries = 0;
};

} // namespace vf::game
