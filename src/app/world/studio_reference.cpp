// The animation studio's REFERENCE PICTURE: a photograph to compare the
// target model against and to project onto its mesh.
//
//   * Cameras come from a fit JSON in the form tools/sophia_face/fit.py
//     writes: {"cameras": {"front": [az, el, roll, dist, tx, ty, tz, f]}}.
//     The camera is in the model's SOURCE frame (the file's authored Z-up
//     coordinates: x ahead, y left, z up, metres; the glTF stores (x, z, -y))
//     for an 864 x 1152 picture. The target's load transform is inverted
//     (m_microSourceFromRest) to place the camera and the projection on the
//     REST vertices: pose, freeze and world placement do not move the picture.
//   * The reference view sets the studio camera to the fitted camera with its
//     own lens (vertical tan half FOV = (1152/2)/f, with its roll), locked on
//     the target's current transform (the behaviour's rotation and offset).
//   * The compare pass (StudioRefPass, shaders/studio_ref.comp) composites
//     the picture over the finished studio frame: overlay, wipe, absolute
//     difference or exact subject match (photo over the G-buffer subject mask
//     after tonemap), mapped pixel-exactly (a 864 x 1152 render from the
//     fitted camera puts picture pixel i on render pixel i).
//   * The mesh projection: the picture is sampled on the rest surface from
//     the same fitted camera (glb_mesh.vert/.frag, refRow0..2 in MicroWorld).
//
// The files under tools/sophia_face/ are Claude's: this code only READS the
// fit JSON (the editor's "Save" button with the control points is separate).
#include "app/app.hpp"

#include "app/frame/png_io.hpp"
#include "voxel/heightmap.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include <imgui.h>
#include <unistd.h>

#include <glm/gtc/matrix_inverse.hpp>

namespace vf {
namespace app {

namespace {

// ---- a tiny JSON DOM for the fitting files (fit.json / views.json) --------
// Only the editor's control-point load/save needs it: parse the whole file so
// everything but the edited numbers is written back untouched.
struct JVal {
    enum class T { Null, Bool, Num, Str, Arr, Obj } t = T::Null;
    bool b = false;
    double n = 0.0;
    // the literal text of an untouched number (preserved byte-for-byte on
    // save); cleared when the editor changes the value
    std::string raw;
    std::string s;
    std::vector<JVal> arr;
    std::vector<std::pair<std::string, JVal>> obj;
    JVal* find(const std::string& key)
    {
        for (auto& kv : obj)
            if (kv.first == key)
                return &kv.second;
        return nullptr;
    }
    const JVal* find(const std::string& key) const
    {
        for (const auto& kv : obj)
            if (kv.first == key)
                return &kv.second;
        return nullptr;
    }
};

struct JsonParser {
    const std::string& text;
    size_t i = 0;
    void ws()
    {
        while (i < text.size() && std::isspace((unsigned char)text[i]))
            ++i;
    }
    bool parse(JVal& out)
    {
        ws();
        return value(out);
    }
    bool string(std::string& out)
    {
        ws();
        if (i >= text.size() || text[i] != '"')
            return false;
        ++i;
        out.clear();
        while (i < text.size()) {
            const char c = text[i++];
            if (c == '"')
                return true;
            if (c == '\\' && i < text.size()) {
                const char e = text[i++];
                switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                default: out += e; break;
                }
            } else {
                out += c;
            }
        }
        return false;
    }
    bool value(JVal& v)
    {
        ws();
        if (i >= text.size())
            return false;
        const char c = text[i];
        if (c == '{') {
            v.t = JVal::T::Obj;
            ++i;
            ws();
            if (i < text.size() && text[i] == '}') {
                ++i;
                return true;
            }
            while (true) {
                std::string key;
                if (!string(key))
                    return false;
                ws();
                if (i >= text.size() || text[i] != ':')
                    return false;
                ++i;
                JVal val;
                if (!value(val))
                    return false;
                v.obj.emplace_back(std::move(key), std::move(val));
                ws();
                if (i >= text.size())
                    return false;
                if (text[i] == ',') {
                    ++i;
                    continue;
                }
                if (text[i] == '}') {
                    ++i;
                    return true;
                }
                return false;
            }
        }
        if (c == '[') {
            v.t = JVal::T::Arr;
            ++i;
            ws();
            if (i < text.size() && text[i] == ']') {
                ++i;
                return true;
            }
            while (true) {
                JVal val;
                if (!value(val))
                    return false;
                v.arr.push_back(std::move(val));
                ws();
                if (i >= text.size())
                    return false;
                if (text[i] == ',') {
                    ++i;
                    continue;
                }
                if (text[i] == ']') {
                    ++i;
                    return true;
                }
                return false;
            }
        }
        if (c == '"') {
            v.t = JVal::T::Str;
            return string(v.s);
        }
        if (text.compare(i, 4, "true") == 0) {
            v.t = JVal::T::Bool;
            v.b = true;
            i += 4;
            return true;
        }
        if (text.compare(i, 5, "false") == 0) {
            v.t = JVal::T::Bool;
            v.b = false;
            i += 5;
            return true;
        }
        if (text.compare(i, 4, "null") == 0) {
            v.t = JVal::T::Null;
            i += 4;
            return true;
        }
        const size_t start = i;
        while (i < text.size() &&
               (std::isdigit((unsigned char)text[i]) || text[i] == '-' || text[i] == '+' ||
                text[i] == '.' || text[i] == 'e' || text[i] == 'E'))
            ++i;
        if (i == start)
            return false;
        v.t = JVal::T::Num;
        try {
            v.n = std::stod(text.substr(start, i - start));
        } catch (...) {
            return false;
        }
        v.raw = text.substr(start, i - start);
        return true;
    }
};

void jsonDump(const JVal& v, std::string& out, int indent)
{
    const auto pad = [&](int n) { out.append(size_t(n), ' '); };
    switch (v.t) {
    case JVal::T::Null: out += "null"; break;
    case JVal::T::Bool: out += v.b ? "true" : "false"; break;
    case JVal::T::Num: {
        if (!v.raw.empty()) {
            out += v.raw;
            break;
        }
        char buf[64];
        if (std::abs(v.n - std::round(v.n)) < 1e-9 && std::abs(v.n) < 1e15)
            std::snprintf(buf, sizeof(buf), "%.0f", v.n);
        else
            std::snprintf(buf, sizeof(buf), "%.7g", v.n);
        out += buf;
        break;
    }
    case JVal::T::Str: {
        out += '"';
        for (char ch : v.s) {
            if (ch == '"' || ch == '\\')
                out += '\\';
            out += ch;
        }
        out += '"';
        break;
    }
    case JVal::T::Arr: {
        if (v.arr.empty()) {
            out += "[]";
            break;
        }
        out += "[\n";
        for (size_t k = 0; k < v.arr.size(); ++k) {
            pad(indent + 2);
            jsonDump(v.arr[k], out, indent + 2);
            out += k + 1 < v.arr.size() ? ",\n" : "\n";
        }
        pad(indent);
        out += ']';
        break;
    }
    case JVal::T::Obj: {
        if (v.obj.empty()) {
            out += "{}";
            break;
        }
        out += "{\n";
        for (size_t k = 0; k < v.obj.size(); ++k) {
            pad(indent + 2);
            out += '"';
            out += v.obj[k].first;
            out += "\": ";
            jsonDump(v.obj[k].second, out, indent + 2);
            out += k + 1 < v.obj.size() ? ",\n" : "\n";
        }
        pad(indent);
        out += '}';
        break;
    }
    }
}

bool writeTextAtomic(const std::string& path, const std::string& text)
{
    const std::string tmp = path + "." + std::to_string((long long)::getpid()) + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary);
        if (!f)
            return false;
        f.write(text.data(), std::streamsize(text.size()));
        if (!f)
            return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::error_code rm;
        std::filesystem::remove(tmp, rm);
        return false;
    }
    return true;
}

double roundTo(double v, double step)
{
    return std::round(v / step) * step;
}

// The fit camera's basis in its SOURCE frame (no target transform).
struct FitBasis {
    glm::vec3 pos { 0.f }, right { 1.f, 0.f, 0.f }, up { 0.f, 1.f, 0.f },
        fwd { 0.f, 0.f, 1.f };
    float f = 0.f;
};

bool fitCameraBasis(const std::array<float, 8>& c, FitBasis& b)
{
    const float az = c[0], el = c[1], roll = c[2], dist = c[3], f = c[7];
    if (!(f > 1.f) || !(dist > 1e-4f))
        return false;
    const glm::vec3 tgt(c[4], c[5], c[6]);
    const glm::vec3 back(std::cos(el) * std::cos(az), std::cos(el) * std::sin(az),
                         std::sin(el));
    b.pos = tgt + dist * back;
    b.fwd = -back;
    glm::vec3 r = glm::cross(b.fwd, glm::vec3(0.f, 0.f, 1.f));
    const float rl = glm::length(r);
    if (rl < 1e-5f)
        return false;
    r /= rl;
    glm::vec3 u = glm::cross(r, b.fwd);
    if (roll != 0.f) {
        const glm::vec3 r2 = r * std::cos(roll) + u * std::sin(roll);
        const glm::vec3 u2 = u * std::cos(roll) - r * std::sin(roll);
        r = r2;
        u = u2;
    }
    b.right = r;
    b.up = u;
    b.f = f;
    return true;
}

// The frame the fitted cameras' focal length is expressed for (fit.py's W, H).
constexpr float kRefFrameW = 864.f;
constexpr float kRefFrameH = 1152.f;

struct RefBasis {
    bool ok = false;
    glm::vec3 posR { 0.f }, rightR { 1.f, 0.f, 0.f }, upR { 0.f, 1.f, 0.f },
        fwdR { 0.f, 0.f, 1.f };
    glm::vec4 rows[3] {};
    float tanHalf = 0.25f;
};

// A picture that is the WHOLE 864 x 1152 frame (no close-up crop) may still be
// a pixel narrower or wider than the frame (the dress photo is 863 px): treat
// it as the full frame, so its own pixel grid is stretched onto the frame
// instead of being cut off at the right edge by one column.
bool isFullFrame(const StudioRef& ref)
{
    return ref.cropScale == 1.f && ref.cropOffset.x == 0.f && ref.cropOffset.y == 0.f;
}

// A fit camera -> the REST-world camera and the rest-vertex -> homogeneous
// picture pixel map. `S` maps a REST world point to the model's source frame.
RefBasis computeRefBasis(const std::array<float, 8>& c, const glm::mat4& S,
                         float cropScale, glm::vec2 cropOffset, int picW, int picH,
                         bool fullFrame)
{
    RefBasis out;
    FitBasis fb;
    if (!fitCameraBasis(c, fb))
        return out;
    const float f = fb.f;
    const glm::vec3 posS = fb.pos, fwdS = fb.fwd, rS = fb.right, uS = fb.up;
    const glm::mat3 L { glm::vec3(S[0]), glm::vec3(S[1]), glm::vec3(S[2]) };
    const glm::vec3 tr(S[3]);
    if (std::abs(glm::determinant(L)) < 1e-12f)
        return out;
    const glm::mat3 Li = glm::inverse(L);
    out.posR = Li * (posS - tr);
    out.fwdR = glm::normalize(Li * fwdS);
    out.rightR = glm::normalize(Li * rS);
    out.upR = glm::normalize(Li * uS);
    out.tanHalf = 0.5f * kRefFrameH / f;
    // rest -> homogeneous picture pixels: (numU, numV, den), u = numU/den.
    // In source coordinates: den = (p - posS).fwdS,
    // numU = cu*den + f*(p - posS).rS. A full-frame picture is expressed in
    // its own normalized uv (cu = 0.5, ku = f/864) so a picture that is one
    // pixel off the frame still spans it exactly; a close-up maps its crop.
    const float wPic = float(picW > 0 ? picW : int(kRefFrameW));
    const float hPic = float(picH > 0 ? picH : int(kRefFrameH));
    const float s = std::max(cropScale, 1e-3f);
    const float ku = fullFrame ? f / kRefFrameW : f / (s * wPic);
    const float kv = fullFrame ? f / kRefFrameH : f / (s * hPic);
    const float cu = fullFrame ? 0.5f : (0.5f * kRefFrameW - cropOffset.x) / (s * wPic);
    const float cv = fullFrame ? 0.5f : (0.5f * kRefFrameH - cropOffset.y) / (s * hPic);
    const glm::vec3 uLin = cu * fwdS + ku * rS;
    const glm::vec3 vLin = cv * fwdS - kv * uS;
    const glm::vec3 dLin = fwdS;
    const float uConst = -glm::dot(uLin, posS);
    const float vConst = -glm::dot(vLin, posS);
    const float dConst = -glm::dot(dLin, posS);
    auto compose = [&](const glm::vec3& lin, float cst) {
        return glm::vec4(glm::dot(lin, glm::vec3(L[0])), glm::dot(lin, glm::vec3(L[1])),
                         glm::dot(lin, glm::vec3(L[2])), glm::dot(lin, tr) + cst);
    };
    out.rows[0] = compose(uLin, uConst);
    out.rows[1] = compose(vLin, vConst);
    out.rows[2] = compose(dLin, dConst);
    out.ok = true;
    return out;
}

struct FitCam {
    std::string name;
    std::array<float, 8> v {};
};

// {"cameras": {"front": [8 numbers], ...}} — enough JSON for the camera fit.
std::vector<FitCam> parseFitCameras(const std::string& text)
{
    std::vector<FitCam> out;
    size_t at = text.find("\"cameras\"");
    if (at == std::string::npos)
        return out;
    at = text.find('{', at);
    if (at == std::string::npos)
        return out;
    size_t i = at + 1;
    int depth = 1;
    while (i < text.size() && depth > 0) {
        const char ch = text[i];
        if (ch == '{') { ++depth; ++i; continue; }
        if (ch == '}') { --depth; ++i; continue; }
        if (ch != '"') { ++i; continue; }
        size_t e = i + 1;
        std::string name;
        while (e < text.size() && text[e] != '"') {
            if (text[e] == '\\' && e + 1 < text.size()) ++e;
            name += text[e++];
        }
        if (e >= text.size())
            break;
        ++e;
        size_t k = text.find_first_not_of(" \t\r\n", e);
        if (k == std::string::npos || text[k] != ':') { i = e; continue; }
        k = text.find_first_not_of(" \t\r\n", k + 1);
        if (k == std::string::npos || text[k] != '[') { i = e; continue; }
        const size_t close = text.find(']', k);
        if (close == std::string::npos)
            break;
        std::string body = text.substr(k + 1, close - k - 1);
        for (char& c : body)
            if (c == ',') c = ' ';
        std::istringstream is(body);
        FitCam fc;
        fc.name = name;
        int n = 0;
        float x = 0.f;
        while (n < 8 && (is >> x))
            fc.v[size_t(n++)] = x;
        if (n == 8)
            out.push_back(std::move(fc));
        i = close + 1;
    }
    return out;
}

} // namespace

float App::viewTanHalfFov() const
{
    if (m_studio.active && m_studio.ref.view && m_studioRefTanHalf > 0.f)
        return m_studioRefTanHalf;
    return tanHalfFov60();
}

void App::studioRefLoadCams(const std::string& path)
{
    StudioRef& ref = m_studio.ref;
    const std::string prevName =
        (ref.camIndex >= 0 && size_t(ref.camIndex) < ref.camNames.size())
            ? ref.camNames[size_t(ref.camIndex)]
            : std::string();
    ref.camNames.clear();
    ref.cams.clear();
    ref.camIndex = -1;
    ref.camsFile = path;
    ref.pointNames.clear();
    ref.points.clear();
    ref.outline.clear();
    ref.dragKind = 0;
    ref.dragIndex = -1;
    if (path.empty())
        return;
    std::ifstream f(path);
    if (!f) {
        spdlog::warn("studio ref: camera file '{}' not found", path);
        return;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string text = ss.str();
    const std::vector<FitCam> cams = parseFitCameras(text);
    for (const FitCam& c : cams) {
        ref.camNames.push_back(c.name);
        ref.cams.push_back(c.v);
    }
    // the same file also carries the control points ("points": the 3D targets
    // the fitting pipeline bends onto the pictures) when this is a fit JSON
    JVal root;
    JsonParser jp { text };
    if (jp.parse(root) && root.t == JVal::T::Obj) {
        if (const JVal* pts = root.find("points");
            pts && pts->t == JVal::T::Obj) {
            for (const auto& kv : pts->obj) {
                if (kv.second.t == JVal::T::Arr && kv.second.arr.size() >= 3 &&
                    kv.second.arr[0].t == JVal::T::Num &&
                    kv.second.arr[1].t == JVal::T::Num &&
                    kv.second.arr[2].t == JVal::T::Num) {
                    ref.pointNames.push_back(kv.first);
                    ref.points.emplace_back(float(kv.second.arr[0].n),
                                            float(kv.second.arr[1].n),
                                            float(kv.second.arr[2].n));
                }
            }
        }
    }
    for (size_t i = 0; i < ref.camNames.size(); ++i)
        if (!prevName.empty() && ref.camNames[i] == prevName)
            ref.camIndex = int(i);
    if (!cams.empty())
        spdlog::info("studio ref: {} camera(s), {} control point(s) from '{}'",
                     cams.size(), ref.points.size(), path);
    else
        spdlog::warn("studio ref: no cameras in '{}'", path);
}

void App::studioRefLoadOutline()
{
    StudioRef& ref = m_studio.ref;
    ref.outline.clear();
    if (ref.camsFile.empty() || ref.camIndex < 0 ||
        size_t(ref.camIndex) >= ref.camNames.size())
        return;
    const std::filesystem::path dir = std::filesystem::path(ref.camsFile).parent_path();
    const std::string viewsPath = (dir / "views.json").string();
    std::ifstream f(viewsPath);
    if (!f)
        return;
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string text = ss.str();
    JVal root;
    JsonParser jp { text };
    if (!jp.parse(root) || root.t != JVal::T::Obj)
        return;
    const JVal* view = root.find(ref.camNames[size_t(ref.camIndex)]);
    if (!view || view->t != JVal::T::Obj)
        return;
    const JVal* ol = view->find("outline");
    if (!ol || ol->t != JVal::T::Arr)
        return;
    for (const JVal& e : ol->arr) {
        if (e.t != JVal::T::Arr || e.arr.size() < 2 || e.arr[0].t != JVal::T::Num ||
            e.arr[1].t != JVal::T::Num)
            continue;
        float side = 0.f;
        if (e.arr.size() >= 3 && e.arr[2].t == JVal::T::Str && !e.arr[2].s.empty() &&
            e.arr[2].s[0] == 'R')
            side = 1.f;
        ref.outline.emplace_back(float(e.arr[0].n), float(e.arr[1].n), side);
    }
    spdlog::info("studio ref: {} outline point(s) for '{}'", ref.outline.size(),
                 ref.camNames[size_t(ref.camIndex)]);
}

void App::studioRefDestroy()
{
    if (m_ctx.device())
        vkDeviceWaitIdle(m_ctx.device());
    StudioRef& ref = m_studio.ref;
    if (m_studioRefImg.img) {
        if (m_ctx.device()) {
            m_microSvoPass.setReferenceTexture(VK_NULL_HANDLE);
            m_studioRefPass.setReferenceImage(VK_NULL_HANDLE);
            vf::destroyImage3D(m_ctx, m_studioRefImg);
        }
        m_studioRefImg = {};
    }
    ref.width = 0;
    ref.height = 0;
    ref.image.clear();
}

bool App::studioRefLoad(const std::string& path)
{
    StudioRef& ref = m_studio.ref;
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    if (!vf::voxel::loadPngRGBA8(path, px, w, h) || w <= 0 || h <= 0) {
        spdlog::warn("studio ref: cannot load picture '{}'", path);
        return false;
    }
    if (!m_ctx.device())
        return false;
    vkDeviceWaitIdle(m_ctx.device());
    if (m_studioRefImg.img) {
        m_microSvoPass.setReferenceTexture(VK_NULL_HANDLE);
        m_studioRefPass.setReferenceImage(VK_NULL_HANDLE);
        vf::destroyImage3D(m_ctx, m_studioRefImg);
        m_studioRefImg = {};
    }
    // UNORM, not SRGB: the compare pass works on display-referred bytes, and
    // the mesh projection decodes sRGB itself before lighting.
    m_studioRefImg = vf::makeImage2D(
        m_ctx, uint32_t(w), uint32_t(h), VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    if (!m_studioRefImg.img) {
        spdlog::warn("studio ref: picture image {}x{} failed", w, h);
        return false;
    }
    if (!vf::uploadToImage3D(m_ctx, m_studioRefImg, px.data(), px.size())) {
        spdlog::warn("studio ref: picture upload failed");
        vf::destroyImage3D(m_ctx, m_studioRefImg);
        m_studioRefImg = {};
        return false;
    }
    m_microSvoPass.setReferenceTexture(m_studioRefImg.view);
    m_studioRefPass.setReferenceImage(m_studioRefImg.view);
    ref.image = path;
    ref.width = w;
    ref.height = h;
    spdlog::info("studio ref: '{}' {}x{}", path, w, h);
    return true;
}

void App::studioRefApplyCamera(int index)
{
    StudioRef& ref = m_studio.ref;
    if (index < 0 || size_t(index) >= ref.cams.size()) {
        ref.camIndex = -1;
        m_studioRefHasCam = false;
        ref.view = false;
        return;
    }
    ref.camIndex = index;
    m_studioRefCam = ref.cams[size_t(index)];
    m_studioRefHasCam = true;
    m_studioRefTanHalf = 0.5f * kRefFrameH /
                         std::max(m_studioRefCam[7], 1.f);
    ref.view = true;
    ref.dragKind = 0;
    ref.dragIndex = -1;
    studioRefLoadOutline();
    spdlog::info("studio ref: camera '{}' (tan half fov {:.4f})", ref.camNames[size_t(index)],
                 m_studioRefTanHalf);
    studioRefPush();
}

void App::studioRefPush()
{
    if (!m_studio.active || !m_studioRefHasCam)
        return;
    const int t = studioTarget();
    if (t < 0)
        return;
    const glm::mat4 S = (size_t(t) < m_microSourceFromRest.size())
                            ? m_microSourceFromRest[size_t(t)]
                            : glm::mat4(1.f);
    const StudioRef& ref = m_studio.ref;
    const RefBasis rb = computeRefBasis(m_studioRefCam, S, ref.cropScale, ref.cropOffset,
                                        ref.width, ref.height, isFullFrame(ref));
    if (!rb.ok)
        return;
    const glm::vec4 info(glm::clamp(ref.mix, 0.f, 1.f), rb.posR);
    m_microSvoPass.setReferenceProjection(size_t(t), rb.rows, info);
}

void App::studioApplyRefCamera()
{
    if (!m_studioRefHasCam)
        return;
    const int t = studioTarget();
    if (t < 0)
        return;
    const glm::mat4 S = (size_t(t) < m_microSourceFromRest.size())
                            ? m_microSourceFromRest[size_t(t)]
                            : glm::mat4(1.f);
    const StudioRef& ref = m_studio.ref;
    const RefBasis rb = computeRefBasis(m_studioRefCam, S, ref.cropScale, ref.cropOffset,
                                        ref.width, ref.height, isFullFrame(ref));
    if (!rb.ok)
        return;
    m_studioRefTanHalf = rb.tanHalf;
    // the behaviour's rigid transform carries the camera with the model
    glm::mat3 R(1.f);
    glm::vec3 off(0.f), pivot(0.f);
    if (auto* b = studioBehaviour()) {
        R = b->renderRot();
        off = b->renderOffset();
        pivot = b->pivot;
    }
    const glm::vec3 pos = pivot + R * (rb.posR - pivot) + off;
    const glm::vec3 fwd = R * rb.fwdR;
    const glm::vec3 right = R * rb.rightR;
    m_camera.pos = pos;
    m_camera.yaw = std::atan2(fwd.z, fwd.x);
    m_camera.pitch = std::asin(glm::clamp(fwd.y, -1.f, 1.f));
    // roll: from the right vector against the unrolled basis
    const glm::vec3 f = m_camera.forward();
    glm::vec3 r0 = glm::cross(f, glm::vec3(0.f, 1.f, 0.f));
    const float rl = glm::length(r0);
    r0 = rl > 1e-5f ? r0 / rl : glm::vec3(1.f, 0.f, 0.f);
    const glm::vec3 u0 = glm::cross(r0, f);
    m_camera.roll = std::atan2(glm::dot(right, u0), glm::dot(right, r0));
}

void App::studioRefTick()
{
    if (!m_studio.active)
        return;
    StudioRef& ref = m_studio.ref;
    if (ref.loadRequested) {
        ref.loadRequested = false;
        if (ref.image.empty())
            studioRefDestroy();
        else
            studioRefLoad(ref.image);
        if (ref.camIndex >= 0 && size_t(ref.camIndex) < ref.cams.size())
            studioRefApplyCamera(ref.camIndex);
    }
    if (ref.mode != 0 && m_studioRefHasCam)
        ref.view = true;
    if (ref.saveRequested) {
        ref.saveRequested = false;
        studioRefSavePng();
    }
}

void App::studioRefStartup()
{
    if (!m_studio.active)
        return;
    const Args& a = m_args;
    StudioRef& ref = m_studio.ref;
    if (!a.animRef.empty()) {
        ref.image = a.animRef;
        ref.loadRequested = true;
    }
    if (!a.animRefCams.empty())
        ref.camsFile = a.animRefCams;
    if (ref.camsFile.empty()) {
        std::error_code ec;
        if (std::filesystem::exists("tools/sophia_face/fit.json", ec))
            ref.camsFile = "tools/sophia_face/fit.json";
    }
    if (!ref.camsFile.empty())
        studioRefLoadCams(ref.camsFile);
    if (a.animRefAlpha >= 0.f) ref.alpha = a.animRefAlpha;
    if (a.animRefWipe >= 0.f) ref.wipe = a.animRefWipe;
    if (a.animRefMix >= 0.f) ref.mix = a.animRefMix;
    if (a.animRefGain >= 0.f) ref.diffGain = a.animRefGain;
    if (a.animRefScale >= 0.f) ref.cropScale = a.animRefScale;
    if (a.animRefOffSet) ref.cropOffset = a.animRefOffset;
    if (a.animRefRegionSet) ref.region = a.animRefRegion;
    if (!a.animRefMode.empty()) {
        const std::string& m = a.animRefMode;
        if (m == "off") ref.mode = 0;
        else if (m == "overlay") ref.mode = 1;
        else if (m == "diff") ref.mode = 2;
        else if (m == "wipe") ref.mode = 3;
        else if (m == "match") ref.mode = 4;
        else spdlog::warn("studio ref: unknown mode '{}' (off/overlay/diff/wipe/match)", m);
    }
    if (!a.animRefOut.empty())
        ref.outPath = a.animRefOut;
    if (ref.loadRequested)
        studioRefTick();
    int idx = -1;
    if (!a.animRefCam.empty()) {
        for (size_t i = 0; i < ref.camNames.size(); ++i)
            if (ref.camNames[i] == a.animRefCam)
                idx = int(i);
        if (idx < 0)
            spdlog::warn("studio ref: no camera '{}' in '{}'", a.animRefCam, ref.camsFile);
    }
    if (idx < 0 && (!ref.camNames.empty()) &&
        (ref.mode != 0 || !a.animRefCam.empty() || ref.mix > 0.f))
        idx = 0; // the first preset is the front view in fit.json
    // "--anim-ref-cam none": keep the fitted projector (for the mesh photo
    // projection) but leave the view camera free (--cam or the mouse).
    const bool lockView = a.animRefCam != "none";
    if (idx >= 0 && (lockView || ref.mode == 0 || ref.mix > 0.f)) {
        studioRefApplyCamera(idx);
        if (!lockView)
            ref.view = false;
    }
    if (std::getenv("VF_TEST_REF_POINTS"))
        ref.showPoints = true; // headless/interactive capture hook
    // headless test hook: simulate a control-point drag in FRAME pixels and
    // optionally save. Only run it with --anim-ref-cams pointing at copies:
    // the Save writes the fitting files.
    if (const char* dr = std::getenv("VF_TEST_REF_DRAG")) {
        int kind = 0, idx2 = 0;
        float dx = 0.f, dy = 0.f;
        if (std::sscanf(dr, "%d:%d:%f:%f", &kind, &idx2, &dx, &dy) == 4) {
            FitBasis fb;
            if (fitCameraBasis(m_studioRefCam, fb)) {
                const float cs = std::max(ref.cropScale, 1e-3f);
                if (kind == 1 && idx2 >= 0 && size_t(idx2) < ref.points.size()) {
                    const glm::vec3 start = ref.points[size_t(idx2)];
                    const float den = glm::dot(start - fb.pos, fb.fwd);
                    const float k = std::max(den, 1e-3f) * cs / fb.f;
                    ref.points[size_t(idx2)] =
                        start + k * (dx * fb.right - dy * fb.up);
                    spdlog::info("studio ref: TEST dragged point {} by {:.2f},{:.2f} px",
                                 idx2, dx, dy);
                } else if (kind == 2 && idx2 >= 0 &&
                           size_t(idx2) < ref.outline.size()) {
                    ref.outline[size_t(idx2)].x += dx;
                    ref.outline[size_t(idx2)].y += dy;
                    spdlog::info("studio ref: TEST dragged outline {} by {:.2f},{:.2f} px",
                                 idx2, dx, dy);
                }
            }
        }
    }
    if (std::getenv("VF_TEST_REF_SAVE"))
        studioRefSavePoints();
}

bool App::studioRefSavePng()
{
    StudioRef& ref = m_studio.ref;
    if (ref.outPath.empty() || !m_offscreen.img || !m_ctx.device()) {
        if (ref.outPath.empty())
            spdlog::warn("studio ref: no output path set (--anim-ref-out / Save PNG)");
        return false;
    }
    const uint32_t w = m_offscreen.extent.width, h = m_offscreen.extent.height;
    vkDeviceWaitIdle(m_ctx.device());
    vf::Buffer dst = vf::makeBuffer(m_ctx, VkDeviceSize(w) * h * 4,
                                    VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                    VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    if (!dst.buf || !dst.mapped)
        return false;
    const VkImageLayout from = m_scenePreview ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                              : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const bool ok = m_ctx.immediateSubmit([&](VkCommandBuffer cmd) {
        VkBufferImageCopy region {};
        region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.imageExtent = { w, h, 1 };
        vkCmdCopyImageToBuffer(cmd, m_offscreen.img, from, dst.buf, 1, &region);
        vf::transitionImage(cmd, m_offscreen.img, VK_IMAGE_ASPECT_COLOR_BIT, from,
                            VK_IMAGE_LAYOUT_GENERAL,
                            VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                            VK_ACCESS_2_TRANSFER_READ_BIT,
                            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                            VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    });
    if (!ok) {
        vf::destroyBuffer(m_ctx, dst);
        return false;
    }
    vmaInvalidateAllocation(m_ctx.allocator(), dst.alloc, 0, VK_WHOLE_SIZE);
    const auto* px = static_cast<const uint8_t*>(dst.mapped);
    std::vector<uint8_t> rgb(size_t(w) * h * 3);
    for (size_t i = 0, n = size_t(w) * h; i < n; ++i) {
        rgb[i * 3 + 0] = px[i * 4 + 0];
        rgb[i * 3 + 1] = px[i * 4 + 1];
        rgb[i * 3 + 2] = px[i * 4 + 2];
    }
    vf::destroyBuffer(m_ctx, dst);
    const std::vector<uint8_t> png = png::encodeRgb(rgb.data(), w, h);
    std::ofstream f(ref.outPath, std::ios::binary);
    if (!f) {
        spdlog::warn("studio ref: cannot write '{}'", ref.outPath);
        return false;
    }
    f.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
    spdlog::info("studio ref: wrote {} ({}x{})", ref.outPath, w, h);
    return true;
}

void App::studioRefCompareDispatch(VkCommandBuffer cmd)
{
    const StudioRef& ref = m_studio.ref;
    if (!m_studio.active || ref.mode == 0 || !ref.view || ref.width <= 0 ||
        !m_studioRefHasCam || !m_studioRefPass.valid())
        return;
    const uint32_t W = m_offscreen.extent.width, H = m_offscreen.extent.height;
    if (W == 0 || H == 0)
        return;
    // post's storage writes must be visible to this dispatch
    VkMemoryBarrier2 mb { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    mb.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    VkDependencyInfo di { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd, &di);
    // picture pixel = screen pixel * sc + ofs: the engine lens is the fitted
    // camera's (tanHalfY), so one tangent unit is 2*f*tanHalfY/H picture
    // pixels, and the crop scale maps the frame onto the loaded picture.
    const float tanHalfY = viewTanHalfFov();
    const float fct = m_studioRefCam[7];
    glm::vec2 scale(1.f), offset(0.f);
    if (isFullFrame(ref) && ref.width > 0 && ref.height > 0) {
        // the whole frame, stretched onto the picture's own pixel grid
        const float scF = 2.f * fct * tanHalfY / float(H); // frame px per screen px
        const glm::vec2 stretch(float(ref.width) / kRefFrameW,
                                float(ref.height) / kRefFrameH);
        scale = glm::vec2(scF) * stretch;
        offset = glm::vec2(0.5f * kRefFrameW - scF * 0.5f * float(W),
                           0.5f * kRefFrameH - scF * 0.5f * float(H)) * stretch;
    } else {
        const float s = std::max(ref.cropScale, 1e-3f);
        const float sc = 2.f * fct * tanHalfY / (float(H) * s);
        scale = glm::vec2(sc, sc);
        offset = glm::vec2((0.5f * kRefFrameW - ref.cropOffset.x) / s - sc * 0.5f * float(W),
                           (0.5f * kRefFrameH - ref.cropOffset.y) / s - sc * 0.5f * float(H));
    }
    m_studioRefPass.record(cmd, W, H, ref.mode, ref.diffGain, scale, offset,
                           glm::vec2(float(ref.width), float(ref.height)), ref.wipe,
                           ref.alpha, ref.region);
}

bool App::studioRefSavePoints()
{
    StudioRef& ref = m_studio.ref;
    bool wroteAny = false;
    // fit.json "points": the 3D targets the fitting pipeline bends the model
    // onto (model stays untouched; project.Warp takes points - model).
    if (!ref.camsFile.empty() && !ref.pointNames.empty()) {
        std::ifstream f(ref.camsFile);
        if (f) {
            std::stringstream ss;
            ss << f.rdbuf();
            JVal root;
            JsonParser jp { ss.str() };
            if (jp.parse(root) && root.t == JVal::T::Obj) {
                if (JVal* pts = root.find("points"); pts && pts->t == JVal::T::Obj) {
                    for (size_t i = 0; i < ref.pointNames.size() && i < ref.points.size();
                         ++i) {
                        JVal* p = pts->find(ref.pointNames[i]);
                        if (!p || p->t != JVal::T::Arr || p->arr.size() < 3)
                            continue;
                        auto setNum = [](JVal& cell, double val) {
                            const double r = roundTo(val, 1e-5);
                            if (cell.t == JVal::T::Num && cell.n == r)
                                return; // untouched: keep its literal text
                            cell.t = JVal::T::Num;
                            cell.n = r;
                            cell.raw.clear();
                        };
                        setNum(p->arr[0], ref.points[i].x);
                        setNum(p->arr[1], ref.points[i].y);
                        setNum(p->arr[2], ref.points[i].z);
                    }
                    std::string out;
                    jsonDump(root, out, 0);
                    out += "\n";
                    if (writeTextAtomic(ref.camsFile, out)) {
                        wroteAny = true;
                        spdlog::info("studio ref: {} point(s) saved to {}",
                                     ref.points.size(), ref.camsFile);
                    }
                }
            }
        }
    }
    // views.json "<view>.outline": the 2D silhouette points (frame pixels)
    if (!ref.camsFile.empty() && ref.camIndex >= 0 &&
        size_t(ref.camIndex) < ref.camNames.size() && !ref.outline.empty()) {
        const std::filesystem::path dir =
            std::filesystem::path(ref.camsFile).parent_path();
        const std::string viewsPath = (dir / "views.json").string();
        std::ifstream f(viewsPath);
        if (f) {
            std::stringstream ss;
            ss << f.rdbuf();
            JVal root;
            JsonParser jp { ss.str() };
            if (jp.parse(root) && root.t == JVal::T::Obj) {
                const std::string& name = ref.camNames[size_t(ref.camIndex)];
                JVal* view = root.find(name);
                JVal* ol = (view && view->t == JVal::T::Obj) ? view->find("outline")
                                                             : nullptr;
                if (ol && ol->t == JVal::T::Arr) {
                    const size_t n = std::min(ol->arr.size(), ref.outline.size());
                    for (size_t i = 0; i < n; ++i) {
                        JVal& e = ol->arr[i];
                        if (e.t != JVal::T::Arr || e.arr.size() < 2)
                            continue;
                        auto setNum = [](JVal& cell, double val) {
                            const double r = roundTo(val, 0.01);
                            if (cell.t == JVal::T::Num && cell.n == r)
                                return; // untouched: keep its literal text
                            cell.t = JVal::T::Num;
                            cell.n = r;
                            cell.raw.clear();
                        };
                        setNum(e.arr[0], ref.outline[i].x);
                        setNum(e.arr[1], ref.outline[i].y);
                    }
                    std::string out;
                    jsonDump(root, out, 0);
                    out += "\n";
                    if (writeTextAtomic(viewsPath, out)) {
                        wroteAny = true;
                        spdlog::info("studio ref: {} outline point(s) saved to {}",
                                     ref.outline.size(), viewsPath);
                    }
                }
            }
        }
    }
    if (!wroteAny)
        spdlog::warn("studio ref: no control points to save");
    return wroteAny;
}

// Control points in the reference view: fit.json "points" (3D source-frame
// targets, projected through the fitted camera) and the selected view's
// views.json outline (2D frame pixels). Drag to move; the Save button in the
// panel writes the files (nothing is saved automatically).
void App::studioRefDrawPoints()
{
    StudioRef& ref = m_studio.ref;
    if (!m_studio.active || !ref.showPoints || !ref.view || !m_studioRefHasCam)
        return;
    if (ref.width <= 0 || !m_offscreen.img)
        return;
    ImGuiIO& io = ImGui::GetIO();
    if (io.DisplaySize.x <= 0.f || io.DisplaySize.y <= 0.f)
        return;
    const float Wo = float(m_offscreen.extent.width);
    const float Ho = float(m_offscreen.extent.height);
    if (Wo <= 0.f || Ho <= 0.f)
        return;
    const glm::vec2 dpi(io.DisplaySize.x / Wo, io.DisplaySize.y / Ho);
    // the same screen -> picture map the compare pass uses (offscreen pixels)
    const float tanHalfY = viewTanHalfFov();
    const float fct = m_studioRefCam[7];
    const float cs = std::max(ref.cropScale, 1e-3f);
    const bool fullFrame = isFullFrame(ref) && ref.width > 0 && ref.height > 0;
    const float scF = 2.f * fct * tanHalfY / Ho; // frame px per offscreen px
    glm::vec2 sc2(1.f), ofs(0.f), stretch(1.f);
    if (fullFrame) {
        stretch = glm::vec2(float(ref.width) / kRefFrameW,
                            float(ref.height) / kRefFrameH);
        sc2 = glm::vec2(scF) * stretch;
        ofs = glm::vec2(0.5f * kRefFrameW - scF * 0.5f * Wo,
                        0.5f * kRefFrameH - scF * 0.5f * Ho) * stretch;
    } else {
        sc2 = glm::vec2(scF / cs);
        ofs = glm::vec2((0.5f * kRefFrameW - ref.cropOffset.x) / cs - sc2.x * 0.5f * Wo,
                        (0.5f * kRefFrameH - ref.cropOffset.y) / cs - sc2.y * 0.5f * Ho);
    }
    const auto offFromPic = [&](const glm::vec2& pic) {
        return glm::vec2((pic.x - ofs.x) / sc2.x, (pic.y - ofs.y) / sc2.y);
    };
    const auto picFromFrame = [&](glm::vec2 fr) {
        return fullFrame ? fr * stretch : (fr - ref.cropOffset) / cs;
    };
    const float framePerScreen = fullFrame ? scF : scF / cs;
    // the region the compare covers (picture pixels; 0 = all): handles outside
    // it are invisible in the overlay, so they are neither shown nor dragged
    const auto inRegion = [&](const glm::vec2& pic) {
        return !(ref.region.z > 0.f && ref.region.w > 0.f) ||
               (pic.x >= ref.region.x && pic.y >= ref.region.y &&
                pic.x < ref.region.z && pic.y < ref.region.w);
    };
    FitBasis fb;
    if (!fitCameraBasis(m_studioRefCam, fb))
        return;
    const auto fitPointPic = [&](const glm::vec3& p, glm::vec2& pic) -> bool {
        const glm::vec3 d = p - fb.pos;
        const float den = glm::dot(d, fb.fwd);
        if (!(den > 1e-4f))
            return false;
        const float u = kRefFrameW * 0.5f + fb.f * glm::dot(d, fb.right) / den;
        const float v = kRefFrameH * 0.5f - fb.f * glm::dot(d, fb.up) / den;
        pic = picFromFrame({ u, v });
        return true;
    };
    const glm::vec2 mouseOff(io.MousePos.x / dpi.x, io.MousePos.y / dpi.y);
    const glm::vec2 mousePic(mouseOff.x * sc2.x + ofs.x, mouseOff.y * sc2.y + ofs.y);
    const float tolPic = 12.f * sc2.x / std::max(dpi.x, 1e-3f);
    int bestKind = 0, bestIdx = -1;
    float bestD = tolPic;
    const bool canInteract = !io.WantCaptureMouse && !io.WantTextInput && !m_editActive &&
                             m_studio.gizmoDragBone < 0 &&
                             (m_studio.ref.camIndex >= 0);
    if (canInteract) {
        for (size_t i = 0; i < ref.points.size(); ++i) {
            glm::vec2 pic;
            if (!fitPointPic(ref.points[i], pic) || !inRegion(pic))
                continue;
            const float d = glm::length(pic - mousePic);
            if (d < bestD) {
                bestD = d;
                bestKind = 1;
                bestIdx = int(i);
            }
        }
        for (size_t i = 0; i < ref.outline.size(); ++i) {
            const glm::vec2 pic = picFromFrame({ ref.outline[i].x, ref.outline[i].y });
            if (!inRegion(pic))
                continue;
            const float d = glm::length(pic - mousePic);
            if (d < bestD) {
                bestD = d;
                bestKind = 2;
                bestIdx = int(i);
            }
        }
    }
    if (bestKind && ImGui::IsMouseClicked(0) && canInteract) {
        ref.dragKind = bestKind;
        ref.dragIndex = bestIdx;
        ref.dragStartMouse = mouseOff;
        ref.dragStartValue = bestKind == 1 ? ref.points[size_t(bestIdx)]
                                           : ref.outline[size_t(bestIdx)];
    }
    if (ref.dragKind && ImGui::IsMouseDown(0)) {
        const glm::vec2 dm = mouseOff - ref.dragStartMouse; // offscreen px
        const glm::vec2 df = dm * framePerScreen;           // frame px
        if (ref.dragKind == 2 && ref.dragIndex >= 0 &&
            size_t(ref.dragIndex) < ref.outline.size()) {
            ref.outline[size_t(ref.dragIndex)].x = ref.dragStartValue.x + df.x;
            ref.outline[size_t(ref.dragIndex)].y = ref.dragStartValue.y + df.y;
        } else if (ref.dragKind == 1 && ref.dragIndex >= 0 &&
                   size_t(ref.dragIndex) < ref.points.size()) {
            // move the 3D target in the reference camera's image plane at its
            // depth (the camera-facing plane: no depth change)
            const glm::vec3 start = ref.dragStartValue;
            const float den = glm::dot(start - fb.pos, fb.fwd);
            const float k = std::max(den, 1e-3f) * cs / fb.f;
            ref.points[size_t(ref.dragIndex)] =
                start + k * (df.x * fb.right - df.y * fb.up);
        }
    }
    if (!ImGui::IsMouseDown(0) && ref.dragKind) {
        ref.dragKind = 0;
        ref.dragIndex = -1;
    }
    // ---- draw the handles (foreground, over the viewport) -----------------
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const auto toLogical = [&](const glm::vec2& off) {
        return glm::vec2(off.x * dpi.x, off.y * dpi.y);
    };
    for (size_t i = 0; i < ref.points.size(); ++i) {
        glm::vec2 pic;
        if (!fitPointPic(ref.points[i], pic) || !inRegion(pic))
            continue;
        const glm::vec2 l = toLogical(offFromPic(pic));
        if (l.x < -30.f || l.y < -30.f || l.x > io.DisplaySize.x + 30.f ||
            l.y > io.DisplaySize.y + 30.f)
            continue;
        const bool active = ref.dragKind == 1 && ref.dragIndex == int(i);
        const bool hot = bestKind == 1 && bestIdx == int(i);
        dl->AddCircle(ImVec2(l.x, l.y), 6.f, IM_COL32(0, 0, 0, 190), 14, 2.0f);
        dl->AddCircleFilled(ImVec2(l.x, l.y), active || hot ? 4.0f : 2.8f,
                            active ? IM_COL32(255, 225, 70, 255)
                                   : IM_COL32(255, 200, 60, 210), 10);
        if (active || hot)
            dl->AddText(ImVec2(l.x + 8.f, l.y - 8.f), IM_COL32(255, 235, 140, 255),
                        ref.pointNames[i].c_str());
    }
    for (size_t i = 0; i < ref.outline.size(); ++i) {
        const glm::vec2 pic = picFromFrame({ ref.outline[i].x, ref.outline[i].y });
        if (!inRegion(pic))
            continue;
        const glm::vec2 l = toLogical(offFromPic(pic));
        if (l.x < -30.f || l.y < -30.f || l.x > io.DisplaySize.x + 30.f ||
            l.y > io.DisplaySize.y + 30.f)
            continue;
        const bool active = ref.dragKind == 2 && ref.dragIndex == int(i);
        const bool hot = bestKind == 2 && bestIdx == int(i);
        const bool rightSide = ref.outline[i].z > 0.5f;
        dl->AddRect(ImVec2(l.x - 5.f, l.y - 5.f), ImVec2(l.x + 5.f, l.y + 5.f),
                    IM_COL32(0, 0, 0, 190), 0.f, 0, 2.0f);
        dl->AddRectFilled(ImVec2(l.x - (active || hot ? 4.f : 2.8f), l.y - (active || hot ? 4.f : 2.8f)),
                          ImVec2(l.x + (active || hot ? 4.f : 2.8f), l.y + (active || hot ? 4.f : 2.8f)),
                          active ? IM_COL32(120, 255, 220, 255)
                                 : rightSide ? IM_COL32(120, 220, 255, 210)
                                             : IM_COL32(120, 255, 180, 210));
    }
}

} // namespace app
} // namespace vf
