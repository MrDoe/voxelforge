#include "app/game/game_ui.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace vf::app::gameui {

namespace {

ImU32 alpha(ImU32 c, float a)
{
    const ImU32 av = ImU32(std::clamp(a, 0.f, 1.f) * float((c >> 24) & 255));
    return (c & 0x00FFFFFFu) | (av << 24);
}

ImU32 mix(ImU32 a, ImU32 b, float t)
{
    const auto ch = [&](int shift) {
        const float x = float((a >> shift) & 255), y = float((b >> shift) & 255);
        return ImU32(x + (y - x) * std::clamp(t, 0.f, 1.f));
    };
    return ch(0) | (ch(8) << 8) | (ch(16) << 16) | (ch(24) << 24);
}

// The menu being drawn (one at a time).
struct MenuState {
    float width = 0.f, pad = 0.f;
    int colours = 0, vars = 0;
    bool paper = false;
};
MenuState g_menu;

} // namespace

Fonts& fonts()
{
    static Fonts f;
    return f;
}
ImFont* body() { return fonts().body ? fonts().body : ImGui::GetFont(); }
ImFont* bold() { return fonts().bold ? fonts().bold : body(); }
ImFont* title() { return fonts().title ? fonts().title : bold(); }

float unit(ImVec2 screen) { return std::clamp(screen.y / 1080.f, 0.55f, 2.6f); }

// ---------------------------------------------------------------- text ------

ImVec2 measure(ImFont* font, float size, const std::string& s, float wrap)
{
    return font->CalcTextSizeA(size, 1e9f, wrap, s.c_str());
}

ImVec2 text(ImDrawList* dl, ImFont* font, float size, ImVec2 at, ImU32 col, const std::string& s,
            float wrap, bool shadow)
{
    if (shadow)
        dl->AddText(font, size, ImVec2(at.x + size * 0.06f, at.y + size * 0.06f),
                    IM_COL32(0, 0, 0, std::min<int>(200, int((col >> 24) & 255))), s.c_str(),
                    nullptr, wrap);
    dl->AddText(font, size, at, col, s.c_str(), nullptr, wrap);
    return measure(font, size, s, wrap);
}

ImVec2 textCentred(ImDrawList* dl, ImFont* font, float size, ImVec2 centre, ImU32 col,
                   const std::string& s, bool shadow)
{
    const ImVec2 m = measure(font, size, s);
    text(dl, font, size, ImVec2(centre.x - m.x * 0.5f, centre.y - m.y * 0.5f), col, s, 0.f, shadow);
    return m;
}

// --------------------------------------------------------------- frames -----

void panel(ImDrawList* dl, ImVec2 a, ImVec2 b, float u, Surface surface)
{
    const float r = 12.f * u;
    if (surface == Surface::Plate) {
        dl->AddRectFilled(a, b, IM_COL32(18, 12, 9, 176), r * 0.7f);
        dl->AddRect(a, b, alpha(kGold, 0.35f), r * 0.7f, 0, std::max(1.f, u));
        return;
    }
    dl->AddRectFilled(ImVec2(a.x - 2 * u, a.y + 4 * u), ImVec2(b.x + 2 * u, b.y + 9 * u),
                      IM_COL32(0, 0, 0, 90), r + 3 * u); // the shadow it casts
    if (surface == Surface::Wood) {
        dl->AddRectFilled(a, b, kWood, r);
        // planks: faint horizontal grain
        for (float y = a.y + 22 * u; y < b.y - 10 * u; y += 22 * u)
            dl->AddLine(ImVec2(a.x + 8 * u, y), ImVec2(b.x - 8 * u, y), IM_COL32(0, 0, 0, 44), u);
        dl->AddRectFilledMultiColor(ImVec2(a.x + 4 * u, a.y + 4 * u),
                                    ImVec2(b.x - 4 * u, a.y + (b.y - a.y) * 0.4f),
                                    IM_COL32(255, 226, 180, 34), IM_COL32(255, 226, 180, 34),
                                    IM_COL32(255, 226, 180, 0), IM_COL32(255, 226, 180, 0));
        dl->AddRect(a, b, kGoldDeep, r, 0, 3.f * u);
        dl->AddRect(ImVec2(a.x + 5 * u, a.y + 5 * u), ImVec2(b.x - 5 * u, b.y - 5 * u),
                    alpha(kGold, 0.55f), r - 3 * u, 0, std::max(1.f, u));
        for (const ImVec2 c : { ImVec2(a.x + 12 * u, a.y + 12 * u), ImVec2(b.x - 12 * u, a.y + 12 * u),
                                ImVec2(a.x + 12 * u, b.y - 12 * u), ImVec2(b.x - 12 * u, b.y - 12 * u) }) {
            dl->AddCircleFilled(c, 3.6f * u, kGoldDeep);
            dl->AddCircleFilled(ImVec2(c.x - u, c.y - u), 1.6f * u, kGold);
        }
    } else { // parchment
        const float rr = r * 0.45f;
        dl->AddRectFilled(a, b, kParchmentDark, rr);
        dl->AddRectFilledMultiColor(ImVec2(a.x + 3 * u, a.y + 3 * u), ImVec2(b.x - 3 * u, b.y - 3 * u),
                                    IM_COL32(240, 226, 190, 255), IM_COL32(236, 220, 182, 255),
                                    IM_COL32(210, 188, 144, 255), IM_COL32(214, 192, 148, 255));
        dl->AddRect(a, b, IM_COL32(96, 66, 36, 255), rr, 0, 3.f * u);
        dl->AddRect(ImVec2(a.x + 8 * u, a.y + 8 * u), ImVec2(b.x - 8 * u, b.y - 8 * u),
                    IM_COL32(150, 112, 66, 150), rr, 0, std::max(1.f, u));
    }
}

void ornament(ImDrawList* dl, ImVec2 c, float width, float u, bool onPaper)
{
    const ImU32 line = onPaper ? IM_COL32(120, 84, 44, 200) : alpha(kGold, 0.8f);
    const ImU32 gem = onPaper ? IM_COL32(150, 40, 36, 255) : kGold;
    const float gap = 10.f * u;
    dl->AddLine(ImVec2(c.x - width * 0.5f, c.y), ImVec2(c.x - gap, c.y), line, 1.6f * u);
    dl->AddLine(ImVec2(c.x + gap, c.y), ImVec2(c.x + width * 0.5f, c.y), line, 1.6f * u);
    dl->AddQuadFilled(ImVec2(c.x, c.y - 6 * u), ImVec2(c.x + 6 * u, c.y), ImVec2(c.x, c.y + 6 * u),
                      ImVec2(c.x - 6 * u, c.y), gem);
    dl->AddCircleFilled(ImVec2(c.x - width * 0.5f, c.y), 2.2f * u, line);
    dl->AddCircleFilled(ImVec2(c.x + width * 0.5f, c.y), 2.2f * u, line);
}

void keycap(ImDrawList* dl, ImVec2 c, const std::string& key, float size)
{
    const ImVec2 m = measure(bold(), size, key);
    const float w = std::max(size * 1.45f, m.x + size * 0.7f), h = size * 1.45f;
    const ImVec2 a(c.x - w * 0.5f, c.y - h * 0.5f), b(c.x + w * 0.5f, c.y + h * 0.5f);
    dl->AddRectFilled(ImVec2(a.x, a.y + size * 0.12f), ImVec2(b.x, b.y + size * 0.12f),
                      IM_COL32(60, 44, 30, 255), size * 0.28f); // the key's side
    dl->AddRectFilled(a, b, IM_COL32(238, 228, 204, 255), size * 0.28f);
    dl->AddRect(a, b, IM_COL32(120, 90, 54, 255), size * 0.28f, 0, std::max(1.f, size * 0.06f));
    dl->AddText(bold(), size, ImVec2(c.x - m.x * 0.5f, c.y - m.y * 0.5f), kPaperInk, key.c_str());
}

void slot(ImDrawList* dl, ImVec2 a, ImVec2 b, float u, bool selected, bool hovered)
{
    const float r = 7.f * u;
    dl->AddRectFilled(a, b, IM_COL32(20, 14, 10, 232), r);
    dl->AddRectFilledMultiColor(ImVec2(a.x + 2 * u, a.y + 2 * u), ImVec2(b.x - 2 * u, a.y + (b.y - a.y) * 0.3f),
                                IM_COL32(0, 0, 0, 110), IM_COL32(0, 0, 0, 110), IM_COL32(0, 0, 0, 0),
                                IM_COL32(0, 0, 0, 0)); // the inset's shadow
    dl->AddRect(a, b, hovered ? kGold : IM_COL32(104, 78, 42, 255), r, 0, 2.f * u);
    if (selected) {
        dl->AddRect(ImVec2(a.x - 3 * u, a.y - 3 * u), ImVec2(b.x + 3 * u, b.y + 3 * u), alpha(kGold, 0.28f),
                    r + 3 * u, 0, 7.f * u);
        dl->AddRect(ImVec2(a.x - 1 * u, a.y - 1 * u), ImVec2(b.x + 1 * u, b.y + 1 * u), kGold, r + u, 0,
                    3.f * u);
    }
}

void meter(ImDrawList* dl, ImVec2 a, ImVec2 b, float level, ImU32 fill, Icon ic, bool danger,
           float time, float u)
{
    const float h = b.y - a.y, mid = 0.5f * (a.y + b.y);
    const float x0 = a.x + h * 0.75f, ty0 = mid - h * 0.26f, ty1 = mid + h * 0.26f;
    const float r = (ty1 - ty0) * 0.5f;
    dl->AddRectFilled(ImVec2(x0, ty0), ImVec2(b.x, ty1), IM_COL32(16, 11, 8, 220), r);
    const float w = std::max(0.f, (b.x - x0 - 2 * u) * std::clamp(level, 0.f, 1.f));
    if (w > r) {
        dl->AddRectFilled(ImVec2(x0 + u, ty0 + u), ImVec2(x0 + u + w, ty1 - u),
                          danger ? kDanger : fill, r);
        dl->AddRectFilled(ImVec2(x0 + u + r * 0.4f, ty0 + 2 * u), ImVec2(x0 + u + w - r * 0.4f, mid),
                          IM_COL32(255, 255, 255, 50), r * 0.6f); // a glint along the top
    }
    for (int i = 1; i < 4; ++i) { // quarter marks
        const float x = x0 + (b.x - x0) * float(i) * 0.25f;
        dl->AddLine(ImVec2(x, ty0 + 2 * u), ImVec2(x, ty1 - 2 * u), IM_COL32(0, 0, 0, 120), u);
    }
    dl->AddRect(ImVec2(x0, ty0), ImVec2(b.x, ty1), kGoldDeep, r, 0, 2.f * u);
    const ImVec2 c(a.x + h * 0.5f, mid);
    const float pulse = danger ? 0.5f + 0.5f * std::sin(time * 7.f) : 0.f;
    dl->AddCircleFilled(c, h * 0.52f, IM_COL32(24, 17, 12, 245));
    dl->AddCircle(c, h * 0.52f, danger ? mix(kGold, kDanger, pulse) : kGold, 0, 2.6f * u);
    icon(dl, ic, c, h * 0.74f);
    if (danger) // not by colour alone: a mark as well
        textCentred(dl, bold(), h * 0.8f, ImVec2(b.x - h * 0.55f, mid), IM_COL32(255, 235, 220, 255), "!");
}

// --------------------------------------------------------------- icons ------

Icon iconNamed(const std::string& n)
{
    static const struct { const char* name; Icon icon; } kNames[] = {
        { "spade", Icon::Spade }, { "pickaxe", Icon::Pickaxe }, { "axe", Icon::Axe },
        { "torch", Icon::Torch }, { "bottle", Icon::Bottle }, { "droplet", Icon::Droplet }, { "bubbles", Icon::Bubbles },
        { "food", Icon::Food }, { "stone", Icon::Stone }, { "log", Icon::Log }, { "rope", Icon::Rope },
        { "coconut", Icon::Coconut }, { "corn", Icon::Corn }, { "carrot", Icon::Carrot },
        { "cabbage", Icon::Cabbage }, { "herb", Icon::Herb }, { "book", Icon::Book },
        { "key", Icon::Key }, { "compass", Icon::Compass }, { "bag", Icon::Bag },
        { "fire", Icon::Fire }, { "note", Icon::Note }, { "cassette", Icon::Cassette },
        { "can", Icon::Can }, { "cog", Icon::Cog }, { "gem", Icon::Gem } };
    for (const auto& e : kNames)
        if (n == e.name)
            return e.icon;
    return Icon::Gem;
}

void icon(ImDrawList* dl, Icon ic, ImVec2 c, float size)
{
    const float s = size * 0.5f;
    const auto P = [&](float x, float y) { return ImVec2(c.x + x * s, c.y + y * s); };
    const float t = std::max(1.5f, size * 0.09f);
    const ImU32 wood = IM_COL32(158, 108, 62, 255), woodDark = IM_COL32(96, 64, 36, 255);
    const ImU32 steel = IM_COL32(176, 182, 194, 255), steelDark = IM_COL32(84, 90, 104, 255);
    const ImU32 outline = IM_COL32(24, 16, 10, 230);
    const auto poly = [&](std::initializer_list<ImVec2> pts, ImU32 fill, ImU32 edge) {
        ImVec2 v[16];
        int n = 0;
        for (const ImVec2& p : pts)
            if (n < 16)
                v[n++] = p;
        dl->AddConvexPolyFilled(v, n, fill);
        dl->AddPolyline(v, n, edge, ImDrawFlags_Closed, std::max(1.f, size * 0.04f));
    };
    switch (ic) {
    case Icon::None: break;
    case Icon::Spade:
        dl->AddLine(P(0.62f, -0.88f), P(-0.15f, 0.2f), woodDark, t * 1.6f);
        dl->AddLine(P(0.62f, -0.88f), P(-0.15f, 0.2f), wood, t);
        dl->AddLine(P(0.38f, -0.98f), P(0.92f, -0.6f), woodDark, t * 1.5f);
        poly({ P(-0.3f, 0.02f), P(0.1f, 0.3f), P(-0.55f, 0.98f), P(-0.95f, 0.62f) }, steel, steelDark);
        break;
    case Icon::Pickaxe:
        dl->AddLine(P(-0.7f, 0.9f), P(0.32f, -0.5f), woodDark, t * 1.6f);
        dl->AddLine(P(-0.7f, 0.9f), P(0.32f, -0.5f), wood, t);
        dl->AddBezierQuadratic(P(-0.6f, -0.55f), P(0.1f, -1.1f), P(0.92f, -0.15f), steelDark, t * 2.3f);
        dl->AddBezierQuadratic(P(-0.6f, -0.55f), P(0.1f, -1.1f), P(0.92f, -0.15f), steel, t * 1.4f);
        break;
    case Icon::Axe:
        dl->AddLine(P(-0.72f, 0.9f), P(0.28f, -0.62f), woodDark, t * 1.6f);
        dl->AddLine(P(-0.72f, 0.9f), P(0.28f, -0.62f), wood, t);
        poly({ P(-0.05f, -0.9f), P(0.6f, -1.0f), P(0.92f, -0.28f), P(0.34f, -0.2f), P(0.18f, -0.55f) }, steel,
             steelDark);
        break;
    case Icon::Torch:
        dl->AddLine(P(-0.45f, 0.95f), P(0.05f, -0.2f), woodDark, t * 1.7f);
        dl->AddLine(P(-0.45f, 0.95f), P(0.05f, -0.2f), wood, t * 1.1f);
        dl->AddCircleFilled(P(0.08f, -0.3f), s * 0.24f, IM_COL32(58, 42, 34, 255));
        poly({ P(0.12f, -1.0f), P(-0.16f, -0.48f), P(0.34f, -0.48f) }, IM_COL32(255, 150, 40, 255),
             IM_COL32(200, 80, 20, 255));
        poly({ P(0.12f, -0.78f), P(-0.02f, -0.5f), P(0.24f, -0.5f) }, IM_COL32(255, 232, 160, 255),
             IM_COL32(255, 232, 160, 255));
        break;
    case Icon::Bottle:
    case Icon::BottleFull:
        dl->AddRectFilled(P(-0.14f, -0.95f), P(0.14f, -0.78f), IM_COL32(150, 112, 70, 255), 2.f);
        dl->AddRectFilled(P(-0.17f, -0.8f), P(0.17f, -0.35f), IM_COL32(84, 150, 112, 255), 3.f);
        dl->AddRectFilled(P(-0.46f, -0.4f), P(0.46f, 0.95f), IM_COL32(70, 132, 98, 255), s * 0.28f);
        if (ic == Icon::BottleFull)
            dl->AddRectFilled(P(-0.38f, 0.1f), P(0.38f, 0.88f), IM_COL32(120, 196, 238, 255), s * 0.2f);
        dl->AddRect(P(-0.46f, -0.4f), P(0.46f, 0.95f), outline, s * 0.28f, 0, std::max(1.f, size * 0.04f));
        dl->AddLine(P(-0.3f, -0.2f), P(-0.3f, 0.5f), IM_COL32(255, 255, 255, 110), t * 0.7f);
        break;
    case Icon::Droplet:
        dl->AddCircleFilled(P(0.f, 0.3f), s * 0.58f, kWater);
        poly({ P(0.f, -0.98f), P(-0.54f, 0.15f), P(0.54f, 0.15f) }, kWater, kWater);
        dl->AddCircleFilled(P(-0.2f, 0.3f), s * 0.14f, IM_COL32(255, 255, 255, 120));
        break;
    case Icon::Bubbles:
        for (const auto& b : { std::array<float, 3> { -0.28f, 0.34f, 0.46f }, std::array<float, 3> { 0.34f, -0.08f, 0.32f },
                               std::array<float, 3> { -0.12f, -0.52f, 0.22f } }) {
            dl->AddCircleFilled(P(b[0], b[1]), s * b[2], IM_COL32(150, 214, 240, 70));
            dl->AddCircle(P(b[0], b[1]), s * b[2], IM_COL32(196, 238, 252, 255), 0, t);
            dl->AddCircleFilled(P(b[0] - b[2] * 0.35f, b[1] - b[2] * 0.35f), s * b[2] * 0.22f, IM_COL32(255, 255, 255, 190));
        }
        break;
    case Icon::Food:
        dl->AddCircleFilled(P(0.f, 0.22f), s * 0.64f, IM_COL32(206, 82, 52, 255));
        dl->AddCircleFilled(P(-0.22f, 0.02f), s * 0.18f, IM_COL32(255, 160, 120, 140));
        dl->AddLine(P(0.f, -0.35f), P(0.08f, -0.8f), woodDark, t);
        poly({ P(0.1f, -0.62f), P(0.5f, -0.9f), P(0.46f, -0.5f) }, kGreen, IM_COL32(60, 100, 40, 255));
        break;
    case Icon::Stone:
        poly({ P(-0.86f, 0.5f), P(-0.55f, -0.4f), P(0.2f, -0.72f), P(0.86f, -0.1f), P(0.74f, 0.62f), P(-0.2f, 0.82f) },
             IM_COL32(150, 148, 142, 255), IM_COL32(70, 68, 66, 255));
        poly({ P(-0.55f, -0.4f), P(0.2f, -0.72f), P(0.1f, -0.1f), P(-0.4f, 0.05f) }, IM_COL32(190, 188, 182, 255),
             IM_COL32(190, 188, 182, 255));
        break;
    case Icon::Log:
        dl->AddRectFilled(P(-0.9f, -0.4f), P(0.62f, 0.62f), IM_COL32(120, 80, 46, 255), s * 0.2f);
        dl->AddLine(P(-0.7f, -0.1f), P(0.4f, -0.1f), IM_COL32(80, 52, 30, 255), t * 0.7f);
        dl->AddLine(P(-0.7f, 0.3f), P(0.4f, 0.3f), IM_COL32(80, 52, 30, 255), t * 0.7f);
        dl->AddEllipseFilled(P(0.62f, 0.11f), ImVec2(s * 0.3f, s * 0.52f), IM_COL32(214, 172, 112, 255));
        dl->AddEllipse(P(0.62f, 0.11f), ImVec2(s * 0.3f, s * 0.52f), IM_COL32(110, 74, 40, 255), 0.f, 0, t * 0.6f);
        dl->AddEllipse(P(0.62f, 0.11f), ImVec2(s * 0.14f, s * 0.26f), IM_COL32(150, 108, 64, 255), 0.f, 0, t * 0.5f);
        break;
    case Icon::Rope:
        for (const float r : { 0.78f, 0.52f, 0.26f })
            dl->AddCircle(P(0.f, 0.05f), s * r, IM_COL32(200, 168, 104, 255), 0, t * 1.1f);
        dl->AddBezierQuadratic(P(0.6f, 0.4f), P(0.9f, 0.9f), P(0.2f, 0.95f), IM_COL32(200, 168, 104, 255), t * 1.1f);
        break;
    case Icon::Coconut:
        dl->AddCircleFilled(P(0.f, 0.05f), s * 0.74f, IM_COL32(112, 76, 44, 255));
        dl->AddCircleFilled(P(-0.22f, -0.18f), s * 0.16f, IM_COL32(70, 46, 26, 255));
        dl->AddCircleFilled(P(0.18f, -0.22f), s * 0.16f, IM_COL32(70, 46, 26, 255));
        dl->AddCircleFilled(P(0.f, 0.02f), s * 0.16f, IM_COL32(70, 46, 26, 255));
        dl->AddCircleFilled(P(-0.3f, 0.35f), s * 0.12f, IM_COL32(186, 150, 104, 150));
        break;
    case Icon::Corn:
        poly({ P(0.f, -0.95f), P(0.34f, -0.4f), P(0.3f, 0.45f), P(0.f, 0.78f), P(-0.3f, 0.45f), P(-0.34f, -0.4f) },
             IM_COL32(240, 200, 64, 255), IM_COL32(150, 110, 24, 255));
        for (const float x : { -0.12f, 0.12f })
            dl->AddLine(P(x, -0.6f), P(x, 0.5f), IM_COL32(190, 140, 30, 200), t * 0.5f);
        poly({ P(-0.05f, 0.1f), P(-0.62f, 0.95f), P(0.1f, 0.7f) }, kGreen, IM_COL32(50, 90, 36, 255));
        poly({ P(0.05f, 0.1f), P(0.62f, 0.95f), P(-0.1f, 0.7f) }, IM_COL32(132, 184, 96, 255),
             IM_COL32(50, 90, 36, 255));
        break;
    case Icon::Carrot:
        poly({ P(-0.36f, -0.36f), P(0.36f, -0.36f), P(0.f, 0.98f) }, IM_COL32(238, 124, 30, 255),
             IM_COL32(150, 70, 14, 255));
        for (const float x : { -0.3f, 0.f, 0.3f })
            dl->AddLine(P(x * 0.4f, -0.34f), P(x * 1.2f, -0.98f), kGreen, t * 1.2f);
        break;
    case Icon::Cabbage:
        dl->AddCircleFilled(P(0.f, 0.08f), s * 0.8f, IM_COL32(118, 170, 90, 255));
        dl->AddCircle(P(0.f, 0.08f), s * 0.8f, IM_COL32(50, 96, 40, 255), 0, t * 0.8f);
        dl->AddBezierQuadratic(P(-0.5f, -0.5f), P(0.1f, -0.1f), P(-0.3f, 0.7f), IM_COL32(190, 226, 150, 255), t * 0.8f);
        dl->AddBezierQuadratic(P(0.5f, -0.5f), P(-0.1f, 0.0f), P(0.3f, 0.7f), IM_COL32(190, 226, 150, 255), t * 0.8f);
        break;
    case Icon::Herb:
        for (const float x : { -0.5f, 0.f, 0.5f }) {
            dl->AddLine(P(x * 0.3f, 0.95f), P(x, -0.4f), IM_COL32(70, 120, 52, 255), t * 0.8f);
            dl->AddCircleFilled(P(x, -0.45f), s * 0.28f, kGreen);
            dl->AddCircleFilled(P(x * 0.8f, -0.1f), s * 0.2f, IM_COL32(94, 150, 68, 255));
        }
        break;
    case Icon::Book:
        dl->AddRectFilled(P(-0.72f, -0.88f), P(0.72f, 0.88f), IM_COL32(150, 40, 40, 255), s * 0.12f);
        dl->AddRectFilled(P(-0.6f, -0.78f), P(0.68f, 0.8f), IM_COL32(236, 224, 192, 255), s * 0.06f);
        dl->AddRectFilled(P(-0.72f, -0.88f), P(-0.5f, 0.88f), IM_COL32(110, 28, 28, 255), s * 0.1f);
        for (float y = -0.4f; y < 0.5f; y += 0.3f)
            dl->AddLine(P(-0.3f, y), P(0.5f, y), IM_COL32(110, 80, 50, 200), t * 0.6f);
        break;
    case Icon::Key:
        dl->AddCircle(P(-0.45f, -0.45f), s * 0.38f, kGold, 0, t * 1.6f);
        dl->AddLine(P(-0.2f, -0.2f), P(0.8f, 0.8f), kGold, t * 1.5f);
        dl->AddLine(P(0.45f, 0.45f), P(0.75f, 0.15f), kGold, t * 1.4f);
        dl->AddLine(P(0.65f, 0.65f), P(0.92f, 0.38f), kGold, t * 1.4f);
        break;
    case Icon::Compass:
        dl->AddCircleFilled(P(0.f, 0.f), s * 0.86f, IM_COL32(46, 34, 24, 255));
        dl->AddCircle(P(0.f, 0.f), s * 0.86f, kGold, 0, t * 1.5f);
        poly({ P(0.f, -0.7f), P(0.2f, 0.f), P(-0.2f, 0.f) }, IM_COL32(210, 56, 48, 255), IM_COL32(210, 56, 48, 255));
        poly({ P(0.f, 0.7f), P(0.2f, 0.f), P(-0.2f, 0.f) }, IM_COL32(230, 226, 214, 255),
             IM_COL32(230, 226, 214, 255));
        break;
    case Icon::Bag:
        dl->AddRectFilled(P(-0.62f, -0.3f), P(0.62f, 0.92f), IM_COL32(134, 88, 48, 255), s * 0.28f);
        dl->AddRectFilled(P(-0.52f, -0.78f), P(0.52f, -0.08f), IM_COL32(104, 68, 36, 255), s * 0.26f);
        dl->AddRectFilled(P(-0.22f, 0.2f), P(0.22f, 0.7f), IM_COL32(88, 56, 30, 255), s * 0.1f);
        dl->AddRect(P(-0.62f, -0.3f), P(0.62f, 0.92f), outline, s * 0.28f, 0, std::max(1.f, size * 0.04f));
        dl->AddLine(P(-0.32f, -0.08f), P(0.32f, -0.08f), kGold, t * 0.7f);
        break;
    case Icon::Fire:
        dl->AddLine(P(-0.8f, 0.85f), P(0.8f, 0.55f), woodDark, t * 1.6f);
        dl->AddLine(P(-0.8f, 0.55f), P(0.8f, 0.85f), wood, t * 1.6f);
        poly({ P(0.f, -0.95f), P(-0.5f, 0.1f), P(-0.26f, 0.5f), P(0.26f, 0.5f), P(0.5f, 0.1f) },
             IM_COL32(244, 120, 34, 255), IM_COL32(190, 70, 20, 255));
        poly({ P(0.f, -0.4f), P(-0.24f, 0.2f), P(0.24f, 0.2f) }, IM_COL32(255, 226, 150, 255),
             IM_COL32(255, 226, 150, 255));
        break;
    case Icon::Note:
        dl->AddRectFilled(P(-0.62f, -0.88f), P(0.62f, 0.88f), IM_COL32(232, 218, 182, 255), s * 0.06f);
        dl->AddRect(P(-0.62f, -0.88f), P(0.62f, 0.88f), IM_COL32(120, 90, 54, 255), s * 0.06f, 0, t * 0.8f);
        for (float y = -0.6f; y < 0.7f; y += 0.28f)
            dl->AddLine(P(-0.4f, y), P(0.4f, y), IM_COL32(90, 64, 40, 200), t * 0.6f);
        break;
    case Icon::Cassette:
        dl->AddRectFilled(P(-0.9f, -0.58f), P(0.9f, 0.58f), IM_COL32(58, 54, 52, 255), s * 0.1f);
        dl->AddRectFilled(P(-0.62f, -0.4f), P(0.62f, 0.04f), IM_COL32(210, 196, 160, 255), s * 0.06f);
        dl->AddCircle(P(-0.3f, -0.18f), s * 0.14f, steelDark, 0, t * 0.8f);
        dl->AddCircle(P(0.3f, -0.18f), s * 0.14f, steelDark, 0, t * 0.8f);
        break;
    case Icon::Can:
        dl->AddRectFilled(P(-0.55f, -0.5f), P(0.6f, 0.9f), IM_COL32(190, 52, 40, 255), s * 0.14f);
        dl->AddRectFilled(P(-0.3f, -0.82f), P(0.1f, -0.5f), IM_COL32(190, 52, 40, 255), s * 0.06f);
        dl->AddLine(P(0.1f, -0.7f), P(0.78f, -0.95f), IM_COL32(190, 52, 40, 255), t * 1.4f);
        dl->AddRectFilled(P(-0.36f, -0.2f), P(0.4f, 0.4f), IM_COL32(236, 226, 200, 255), s * 0.06f);
        break;
    case Icon::Cog: {
        dl->AddCircleFilled(P(0.f, 0.f), s * 0.62f, IM_COL32(150, 154, 164, 255));
        for (int i = 0; i < 8; ++i) {
            const float a = float(i) * 0.7853982f;
            dl->AddLine(P(std::cos(a) * 0.6f, std::sin(a) * 0.6f), P(std::cos(a) * 0.92f, std::sin(a) * 0.92f),
                        IM_COL32(150, 154, 164, 255), t * 1.7f);
        }
        dl->AddCircleFilled(P(0.f, 0.f), s * 0.24f, IM_COL32(40, 36, 34, 255));
        break;
    }
    case Icon::Gem:
        poly({ P(0.f, -0.9f), P(0.8f, -0.1f), P(0.f, 0.9f), P(-0.8f, -0.1f) }, IM_COL32(96, 196, 226, 255),
             IM_COL32(30, 90, 120, 255));
        dl->AddLine(P(-0.8f, -0.1f), P(0.8f, -0.1f), IM_COL32(255, 255, 255, 140), t * 0.6f);
        break;
    }
}

// ----------------------------------------------------------- menu windows ---

bool beginMenu(const char* id, ImVec2 screen, float width, const std::string& title, float u,
               bool paper, float titleScale)
{
    g_menu = {};
    g_menu.paper = paper;
    g_menu.width = width;
    g_menu.pad = 28.f * u;
    const auto col = [&](ImGuiCol c, ImU32 v) {
        ImGui::PushStyleColor(c, v);
        ++g_menu.colours;
    };
    const auto var = [&](ImGuiStyleVar v, float x) {
        ImGui::PushStyleVar(v, x);
        ++g_menu.vars;
    };
    const auto var2 = [&](ImGuiStyleVar v, ImVec2 x) {
        ImGui::PushStyleVar(v, x);
        ++g_menu.vars;
    };
    // the widgets that are not drawn by hand: checkboxes, sliders, tabs, bars
    col(ImGuiCol_Text, kInk);
    col(ImGuiCol_TextDisabled, kDim);
    col(ImGuiCol_FrameBg, IM_COL32(24, 17, 12, 240));
    col(ImGuiCol_FrameBgHovered, IM_COL32(52, 38, 26, 250));
    col(ImGuiCol_FrameBgActive, IM_COL32(66, 48, 32, 255));
    col(ImGuiCol_CheckMark, kGold);
    col(ImGuiCol_SliderGrab, kGoldDeep);
    col(ImGuiCol_SliderGrabActive, kGold);
    col(ImGuiCol_Button, IM_COL32(74, 52, 34, 255));
    col(ImGuiCol_ButtonHovered, IM_COL32(110, 78, 44, 255));
    col(ImGuiCol_ButtonActive, IM_COL32(140, 100, 52, 255));
    col(ImGuiCol_Header, IM_COL32(74, 52, 34, 255));
    col(ImGuiCol_HeaderHovered, IM_COL32(110, 78, 44, 255));
    col(ImGuiCol_HeaderActive, IM_COL32(140, 100, 52, 255));
    col(ImGuiCol_Tab, IM_COL32(44, 31, 21, 255));
    col(ImGuiCol_TabHovered, IM_COL32(120, 86, 46, 255));
    col(ImGuiCol_TabActive, IM_COL32(104, 74, 40, 255));
    col(ImGuiCol_Separator, alpha(kGoldDeep, 0.8f));
    col(ImGuiCol_Border, alpha(kGoldDeep, 0.8f));
    col(ImGuiCol_ScrollbarBg, IM_COL32(16, 11, 8, 180));
    col(ImGuiCol_ScrollbarGrab, kGoldDeep);
    col(ImGuiCol_NavHighlight, kGold);
    col(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
    col(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
    if (paper) { // dark ink on the sheet
        col(ImGuiCol_Text, kPaperInk);
        col(ImGuiCol_TextDisabled, kPaperDim);
        col(ImGuiCol_Separator, IM_COL32(120, 84, 44, 200));
        col(ImGuiCol_ScrollbarGrab, IM_COL32(130, 96, 54, 220));
        col(ImGuiCol_ScrollbarBg, IM_COL32(120, 90, 54, 60));
    }
    col(ImGuiCol_PopupBg, IM_COL32(30, 22, 16, 250));
    var2(ImGuiStyleVar_WindowPadding, ImVec2(g_menu.pad, g_menu.pad * 0.8f));
    var2(ImGuiStyleVar_ItemSpacing, ImVec2(10.f * u, 10.f * u));
    var2(ImGuiStyleVar_FramePadding, ImVec2(12.f * u, 7.f * u));
    var(ImGuiStyleVar_FrameRounding, 7.f * u);
    var(ImGuiStyleVar_GrabRounding, 7.f * u);
    var(ImGuiStyleVar_TabRounding, 7.f * u);
    var(ImGuiStyleVar_WindowBorderSize, 0.f);
    var(ImGuiStyleVar_FrameBorderSize, 1.f);
    var(ImGuiStyleVar_ScrollbarSize, 12.f * u);

    ImGui::SetNextWindowPos(ImVec2(screen.x * 0.5f, screen.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.f), ImVec2(width, screen.y * 0.94f));
    const bool open = ImGui::Begin(id, nullptr,
                                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PushFont(body());
    ImGui::SetWindowFontScale(textSize(u) / kBodyPx);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->ChannelsSplit(2);
    dl->ChannelsSetCurrent(1);
    if (!title.empty()) {
        const float size = 36.f * u * titleScale;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float inner = width - 2.f * g_menu.pad;
        textCentred(dl, gameui::title(), size, ImVec2(p.x + inner * 0.5f, p.y + size * 0.55f),
                    paper ? IM_COL32(110, 30, 26, 255) : kGold, title, !paper);
        ImGui::Dummy(ImVec2(inner, size * 1.1f));
        ornament(dl, ImVec2(p.x + inner * 0.5f, ImGui::GetCursorScreenPos().y), inner * 0.8f, u, paper);
        ImGui::Dummy(ImVec2(inner, 14.f * u));
    }
    return open;
}

void endMenu(float u)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetWindowPos();
    const ImVec2 end = ImGui::GetCursorScreenPos();
    const ImVec2 b(a.x + g_menu.width, end.y + g_menu.pad * 1.0f);
    dl->ChannelsSetCurrent(0);
    panel(dl, a, b, u, g_menu.paper ? Surface::Parchment : Surface::Wood);
    dl->ChannelsMerge();
    ImGui::PopFont();
    ImGui::End();
    ImGui::PopStyleVar(g_menu.vars);
    ImGui::PopStyleColor(g_menu.colours);
}

void focusOnOpen()
{
    if (ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
}

bool button(const char* label, float u, Icon ic, float width, bool enabled, bool emphasised)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = width > 0.f ? width : ImGui::GetContentRegionAvail().x;
    const float size = textSize(u);
    const float h = size * 2.15f;
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const ImVec2 b(a.x + w, a.y + h);
    ImGui::PushID(label);
    if (!enabled)
        ImGui::BeginDisabled();
    const bool pressed = ImGui::InvisibleButton("##plaque", ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool focused = ImGui::IsItemFocused();
    if (!enabled)
        ImGui::EndDisabled();
    ImGui::PopID();

    const float r = 9.f * u;
    const float press = held ? 2.f * u : 0.f;
    const ImVec2 pa(a.x, a.y + press), pb(b.x, b.y + press);
    ImU32 top = IM_COL32(104, 74, 46, 255), bottom = IM_COL32(64, 44, 28, 255);
    if (emphasised) {
        top = IM_COL32(140, 100, 46, 255);
        bottom = IM_COL32(88, 60, 28, 255);
    }
    if (hovered || focused) {
        top = mix(top, IM_COL32(255, 220, 150, 255), 0.22f);
        bottom = mix(bottom, IM_COL32(255, 220, 150, 255), 0.14f);
    }
    if (!enabled) {
        top = IM_COL32(52, 42, 34, 255);
        bottom = IM_COL32(40, 32, 26, 255);
    }
    dl->AddRectFilled(ImVec2(pa.x, pa.y + 3 * u), ImVec2(pb.x, pb.y + 3 * u), IM_COL32(0, 0, 0, 120), r);
    dl->AddRectFilled(pa, pb, mix(top, bottom, 0.5f), r);
    dl->AddRectFilledMultiColor(ImVec2(pa.x + 3 * u, pa.y + 3 * u), ImVec2(pb.x - 3 * u, pb.y - 3 * u), top, top,
                                bottom, bottom);
    dl->AddRect(pa, pb, enabled ? (emphasised || hovered || focused ? kGold : kGoldDeep) : IM_COL32(80, 66, 52, 255), r,
                0, 2.f * u);
    if (focused)
        dl->AddRect(ImVec2(pa.x - 3 * u, pa.y - 3 * u), ImVec2(pb.x + 3 * u, pb.y + 3 * u), alpha(kGold, 0.55f),
                    r + 3 * u, 0, 2.5f * u);
    const ImU32 ink = enabled ? kInk : IM_COL32(130, 118, 100, 255);
    const char* hash = std::strstr(label, "##");
    const std::string shown = hash ? std::string(label, size_t(hash - label)) : std::string(label);
    float x = 0.5f * (pa.x + pb.x);
    if (ic != Icon::None) {
        const ImVec2 m = measure(bold(), size, shown);
        const float iconSize = h * 0.62f, gap = 10.f * u;
        const float total = iconSize + gap + m.x;
        icon(dl, ic, ImVec2(x - total * 0.5f + iconSize * 0.5f, 0.5f * (pa.y + pb.y)), iconSize);
        x += (iconSize + gap) * 0.5f;
    }
    textCentred(dl, bold(), size, ImVec2(x, 0.5f * (pa.y + pb.y)), ink, shown);
    return pressed && enabled;
}

} // namespace vf::app::gameui
