// The animation studio's LAMPS: up to three directional lights and an even light
// from everywhere, so a figure on the stage can be lit as a reference picture
// is. While any of them is on they take the place of the scene's lamps in the
// lamp buffer (binding 25); a radius below zero marks them there, and
// studioLamps() in shaders/common_base.glsl shines them on the object, its fur
// and its hair. The sun stays the Render panel's.
#include "app/app.hpp"
#include "voxel/worldfile.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

#include <spdlog/spdlog.h>

namespace vf {
namespace app {

bool App::studioLampsOn() const
{
    if (!m_studio.active)
        return false;
    if (m_studio.ambient > 0.f)
        return true;
    return std::any_of(m_studio.lamps.begin(), m_studio.lamps.end(),
                       [](const StudioLamp& l) { return l.on && l.strength > 0.f; });
}

void App::uploadStudioLamps()
{
    vf::voxel::worldfile::LightUBO ubo {};
    int n = 0;
    for (const StudioLamp& l : m_studio.lamps) {
        if (!l.on || l.strength <= 0.f)
            continue;
        const float a = glm::radians(l.azim), e = glm::radians(l.elev);
        ubo.posRadius[n] = { std::cos(e) * std::sin(a), std::sin(e), std::cos(e) * std::cos(a), -1.f };
        ubo.colorIntensity[n] = glm::vec4(l.color, l.strength);
        ++n;
    }
    if (m_studio.ambient > 0.f) {
        ubo.posRadius[n] = { 0.f, 0.f, 0.f, -2.f };
        ubo.colorIntensity[n] = glm::vec4(m_studio.ambientColor, m_studio.ambient);
        ++n;
    }
    ubo.count = n;
    m_microSvoPass.setLights(ubo);
    m_furPass.setLights(ubo);
}

// One light a line:  lamp AZIMUTH ELEVATION STRENGTH R G B
//                    ambient STRENGTH R G B
//                    sun ELEVATION AZIMUTH   (as --sun; below 0 leaves the lamps alone)
// '#' starts a comment.
void App::loadStudioLamps(const std::string& path)
{
    std::ifstream f(path);
    if (!f)
        return;
    for (StudioLamp& l : m_studio.lamps)
        l.on = false;
    m_studio.ambient = 0.f;
    m_studio.lampsSun = false;
    size_t n = 0;
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream ls(line.substr(0, line.find('#')));
        std::string kind;
        if (!(ls >> kind))
            continue;
        if (kind == "lamp" && n < m_studio.lamps.size()) {
            StudioLamp l;
            l.on = true;
            if (ls >> l.azim >> l.elev >> l.strength >> l.color.r >> l.color.g >> l.color.b)
                m_studio.lamps[n++] = l;
        } else if (kind == "sun") {
            m_studio.lampsSun = bool(ls >> m_studio.sunElev >> m_studio.sunAzim);
        } else if (kind == "ambient") {
            float s = 0.f;
            glm::vec3 c { 1.f };
            if (ls >> s >> c.r >> c.g >> c.b) {
                m_studio.ambient = s;
                m_studio.ambientColor = c;
            }
        }
    }
    m_studio.lampsChanged = true;
    spdlog::info("studio: {} lamps, ambient {:.2f} from {}", n, m_studio.ambient, path);
}

bool App::saveStudioLamps(const std::string& path) const
{
    const std::string tmp = vf::voxel::worldfile::tempPathFor(path);
    {
        std::ofstream f(tmp);
        if (!f)
            return false;
        f << "# the animation studio's lamps: lamp AZIMUTH ELEVATION STRENGTH R G B\n";
        const glm::vec3 s = glm::normalize(glm::vec3(m_sunDir));
        f << "sun " << glm::degrees(std::asin(std::clamp(s.y, -1.f, 1.f))) << ' '
          << glm::degrees(std::atan2(s.x, s.z)) << '\n';
        for (const StudioLamp& l : m_studio.lamps)
            if (l.on)
                f << "lamp " << l.azim << ' ' << l.elev << ' ' << l.strength << ' ' << l.color.r << ' '
                  << l.color.g << ' ' << l.color.b << '\n';
        if (m_studio.ambient > 0.f)
            f << "ambient " << m_studio.ambient << ' ' << m_studio.ambientColor.r << ' '
              << m_studio.ambientColor.g << ' ' << m_studio.ambientColor.b << '\n';
        if (!f.flush())
            return false;
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    spdlog::info("studio: lamps saved to {}", path);
    return true;
}

} // namespace app
} // namespace vf
