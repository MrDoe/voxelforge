// What game mode draws over the view: the quest tracker, compass, meters, tool bar,
// prompts and messages, and the menus (bag, mission book, pause, options ...), in the
// style of game_ui.hpp. It replaces the editor sidebar and its overlays.
#include "app/app.hpp"

#include "app/frame/frame.hpp"
#include "app/game/game_ui.hpp"
#include "app/ui/gizmo_math.hpp"
#include "app/ui/sun_time.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace vf {
namespace app {

namespace {

namespace ui = gameui;

// Signed angle difference in (-pi, pi].
float wrapAngle(float a)
{
    return std::remainder(a, 6.2831853f);
}

// The picture of an item: its own, else the one of its tool, else a gem.
ui::Icon iconOf(const vf::game::ItemDef& item)
{
    if (!item.icon.empty())
        return ui::iconNamed(item.icon);
    if (item.tool == "dig")
        return ui::Icon::Spade;
    if (item.tool == "pick")
        return ui::Icon::Pickaxe;
    if (item.tool == "chop")
        return ui::Icon::Axe;
    return ui::Icon::Gem;
}

} // namespace

void App::drawGameHud()
{
    GameRuntime& g = m_game;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float u = ui::unit(screen);
    const float fs = ui::textSize(u);
    const float margin = 24.f * u;
    const glm::ivec2 screenSize(int(screen.x), int(screen.y));
    ImFont* body = ui::body();
    ImFont* bold = ui::bold();

    if (!g.worldReady || g.reloadPending) {
        const ImVec2 mid(screen.x * 0.5f, screen.y * 0.5f);
        const std::string s = g.state.night ? "Night falls ..." : "Loading ...";
        const ImVec2 m = ui::measure(ui::title(), 44.f * u, s);
        ui::panel(dl, ImVec2(mid.x - m.x * 0.5f - 40 * u, mid.y - m.y * 0.5f - 24 * u),
                  ImVec2(mid.x + m.x * 0.5f + 40 * u, mid.y + m.y * 0.5f + 24 * u), u);
        ui::textCentred(dl, ui::title(), 44.f * u, mid, ui::kGold, s);
        return;
    }

    const bool playing = g.screen == GameScreen::Playing;
    const bool showClock = g.data.clock.enabled && (playing || g.screen == GameScreen::Win);

    // ---- top right: the hour and the two needs ------------------------------
    if (showClock || (playing && g.data.needs.enabled)) {
        if (playing && g.state.weak()) // the view dims
            dl->AddRectFilled(ImVec2(0.f, 0.f), screen, IM_COL32(0, 0, 0, 90));
        const float w = 300.f * u, row = 34.f * u, gap = 9.f * u, pad = 14.f * u;
        const bool needs = playing && g.data.needs.enabled;
        const float h = pad * 2.f + (showClock ? row + gap : 0.f) + (needs ? 2.f * row + gap : 0.f) - gap;
        const ImVec2 a(screen.x - margin - w, margin), b(screen.x - margin, margin + h);
        ui::panel(dl, a, b, u, ui::Surface::Plate);
        float y = a.y + pad;
        if (showClock) {
            char at[8] = "";
            const float hours = g.settings.shownTime(g.state.clock);
            formatSunTime(hours, at, sizeof(at));
            const ImVec2 c(a.x + pad + row * 0.5f, y + row * 0.5f);
            const bool day = hours >= 6.f && hours < 19.f; // the sun, or the moon
            if (day) {
                dl->AddCircleFilled(c, row * 0.26f, ImColor(250, 206, 96, 255));
                for (int i = 0; i < 8; ++i) {
                    const float an = float(i) * 0.7853982f;
                    dl->AddLine(ImVec2(c.x + std::cos(an) * row * 0.34f, c.y + std::sin(an) * row * 0.34f),
                                ImVec2(c.x + std::cos(an) * row * 0.46f, c.y + std::sin(an) * row * 0.46f),
                                ImColor(250, 206, 96, 255), 2.f * u);
                }
            } else {
                dl->AddCircleFilled(c, row * 0.3f, ImColor(226, 230, 244, 255));
                dl->AddCircleFilled(ImVec2(c.x + row * 0.14f, c.y - row * 0.08f), row * 0.26f, ImColor(24, 18, 14, 255));
            }
            ui::text(dl, bold, fs * 1.25f, ImVec2(a.x + pad + row * 0.9f, y + row * 0.5f - fs * 0.7f), ui::kInk, at);
            y += row + gap;
        }
        if (needs) {
            const auto bar = [&](float level, ImU32 fill, ui::Icon ic, const char* name) {
                ui::meter(dl, ImVec2(a.x + pad, y), ImVec2(b.x - pad, y + row), level, fill, ic, level < 0.25f,
                          g.time, u);
                const float h0 = row;
                ui::text(dl, body, fs * 0.8f, ImVec2(a.x + pad + h0 * 1.2f, y + row * 0.5f - fs * 0.52f),
                         ui::kInk, std::string(name) + "  " + std::to_string(int(std::lround(level * 100.f))) + "%");
                y += row + gap;
            };
            bar(g.state.thirst, ui::kWater, ui::Icon::Droplet, "Water");
            bar(g.state.hunger, ui::kFood, ui::Icon::Food, "Food");
        }
    }

    // ---- the breath, below the surface ---------------------------------------------
    // A meter with a picture and a number, not only a colour; it shows while the air is not full.
    if (playing && g.data.dive.enabled && g.air < 0.999f) {
        const float w = 300.f * u, row = 34.f * u, pad = 14.f * u;
        const float top = margin + (showClock || g.data.needs.enabled
                                        ? pad * 2.f + (showClock ? row + 9.f * u : 0.f) +
                                              (g.data.needs.enabled ? 2.f * row + 9.f * u : 0.f) - 9.f * u + 12.f * u
                                        : 0.f);
        const ImVec2 a(screen.x - margin - w, top), b(screen.x - margin, top + pad * 2.f + row);
        ui::panel(dl, a, b, u, ui::Surface::Plate);
        ui::meter(dl, ImVec2(a.x + pad, a.y + pad), ImVec2(b.x - pad, a.y + pad + row), g.air,
                  IM_COL32(120, 200, 238, 255), ui::Icon::Bubbles, g.air < 0.3f, g.time, u);
        ui::text(dl, body, fs * 0.8f, ImVec2(a.x + pad + row * 1.2f, a.y + pad + row * 0.5f - fs * 0.52f), ui::kInk,
                 "Air  " + std::to_string(int(std::lround(g.air * 100.f))) + "%");
    }

    if (playing) {
        // ---- the crosshair and what it points at ----------------------------
        const ImVec2 mid(screen.x * 0.5f, screen.y * 0.5f);
        const bool target = !g.prompt.empty();
        dl->AddCircleFilled(mid, (target ? 4.5f : 3.f) * u, IM_COL32(0, 0, 0, 170));
        dl->AddCircleFilled(mid, (target ? 3.2f : 1.8f) * u, target ? ui::kGold : ui::kInk);
        if (target)
            dl->AddCircle(mid, 10.f * u, ImColor(236, 190, 92, 150), 0, 1.8f * u);
        if (target || !g.hint.empty()) {
            const std::string s = target ? g.prompt : g.hint;
            const float size = fs * 1.05f;
            const ImVec2 m = ui::measure(body, size, s);
            const float keyW = target ? size * 1.9f : 0.f;
            const float w = m.x + keyW + 34.f * u, h = size * 2.0f;
            const ImVec2 a(mid.x - w * 0.5f, mid.y + 34.f * u);
            ui::panel(dl, a, ImVec2(a.x + w, a.y + h), u, ui::Surface::Plate);
            float x = a.x + 17.f * u;
            if (target) {
                ui::keycap(dl, ImVec2(x + size * 0.75f, a.y + h * 0.5f), "E", size * 0.82f);
                x += keyW;
            }
            ui::text(dl, body, size, ImVec2(x, a.y + h * 0.5f - m.y * 0.5f), target ? ui::kInk : ui::kDim, s);
        }

        for (const glm::vec3& at : gameVisibleItems()) {
            if (glm::dot(at - m_camera.pos, m_camera.forward()) < 0.2f)
                continue; // behind the view
            const glm::vec2 px = projectScreen(at + glm::vec3(0.f, 0.18f, 0.f), m_camera,
                                               viewTanHalfFov(), screenSize);
            if (px.x < 0.f || px.y < 0.f || px.x > screen.x || px.y > screen.y)
                continue;
            const float r = (7.f + 2.f * std::sin(g.time * 4.0f)) * u;
            dl->AddQuadFilled(ImVec2(px.x, px.y - r), ImVec2(px.x + r * 0.6f, px.y), ImVec2(px.x, px.y + r),
                              ImVec2(px.x - r * 0.6f, px.y), ui::kGold);
            dl->AddQuad(ImVec2(px.x, px.y - r), ImVec2(px.x + r * 0.6f, px.y), ImVec2(px.x, px.y + r),
                        ImVec2(px.x - r * 0.6f, px.y), IM_COL32(60, 40, 10, 200), u);
        }

        // ---- top left: the quest, on a scroll --------------------------------
        const int step = g.state.objectiveIndex(g.data);
        if (step < int(g.data.objectives.size())) {
            const vf::game::ObjectiveDef& ob = g.data.objectives[size_t(step)];
            const std::string followed = g.state.trackedMission(g.data);
            const vf::game::MissionDef* mission = g.data.mission(followed);
            const float w = std::min(screen.x * 0.30f, 420.f * u), pad = 18.f * u;
            const float wrap = w - 2.f * pad;
            const float titleSize = fs * 1.05f, textSize = fs * 0.95f;
            const int other = g.state.otherObjectiveIndex(g.data);
            const std::string head = mission ? mission->title : "Quest";
            const ImVec2 mHead = ui::measure(bold, titleSize, head, wrap);
            const ImVec2 mText = ui::measure(body, textSize, ob.text, wrap);
            ImVec2 mAlso(0.f, 0.f);
            const std::string also = other >= 0 ? g.data.objectives[size_t(other)].text : std::string();
            if (other >= 0)
                mAlso = ui::measure(body, textSize * 0.86f, "Also: " + also, wrap);
            const float h = pad * 2.f + mHead.y + 14.f * u + mText.y + (other >= 0 ? 12.f * u + mAlso.y : 0.f) +
                            textSize * 1.3f;
            const ImVec2 a(margin, margin), b(margin + w, margin + h);
            ui::panel(dl, a, b, u, ui::Surface::Parchment);
            float y = a.y + pad;
            ui::text(dl, bold, titleSize, ImVec2(a.x + pad, y), IM_COL32(110, 30, 26, 255), head, wrap, false);
            y += mHead.y + 7.f * u;
            ui::ornament(dl, ImVec2(a.x + w * 0.5f, y), wrap * 0.9f, u, true);
            y += 7.f * u;
            ui::text(dl, body, textSize, ImVec2(a.x + pad, y), ui::kPaperInk, ob.text, wrap, false);
            y += mText.y;
            if (other >= 0) {
                y += 12.f * u;
                ui::text(dl, body, textSize * 0.86f, ImVec2(a.x + pad, y), ui::kPaperDim, "Also: " + also, wrap,
                         false);
                y += mAlso.y;
            }
            ui::keycap(dl, ImVec2(b.x - pad - textSize * 0.8f, b.y - pad - textSize * 0.4f), "J", textSize * 0.7f);
            ui::text(dl, body, textSize * 0.7f, ImVec2(b.x - pad - textSize * 3.9f, b.y - pad - textSize * 0.75f),
                     ui::kPaperDim, "Missions", 0.f, false);

            // ---- top centre: the compass -------------------------------------
            if (g.state.can("compass") && ob.hasMarker) {
                // north is +Z, east +X (yaw 0 looks east)
                const float width = std::min(screen.x * 0.30f, 560.f * u), hh = 44.f * u;
                const float x0 = screen.x * 0.5f - width * 0.5f, y0 = margin;
                ui::panel(dl, ImVec2(x0, y0), ImVec2(x0 + width, y0 + hh), u, ui::Surface::Plate);
                const auto at = [&](float bearing) {
                    const float d = wrapAngle(bearing - m_camera.yaw);
                    return x0 + width * 0.5f + std::clamp(d / 1.5707963f, -1.f, 1.f) * (width * 0.5f - 22.f * u);
                };
                for (int i = 0; i < 24; ++i) { // a tick every 15 degrees
                    const float bearing = float(i) * 0.2617994f;
                    if (std::abs(wrapAngle(bearing - m_camera.yaw)) > 1.5f)
                        continue;
                    const bool major = i % 6 == 0;
                    const float x = at(bearing);
                    dl->AddLine(ImVec2(x, y0 + hh - 6.f * u), ImVec2(x, y0 + hh - (major ? 15.f : 10.f) * u),
                                ImColor(190, 176, 150, major ? 230 : 120), u);
                }
                const char* names[4] = { "E", "N", "W", "S" };
                for (int i = 0; i < 4; ++i) {
                    const float bearing = float(i) * 1.5707963f;
                    if (std::abs(wrapAngle(bearing - m_camera.yaw)) > 1.5f)
                        continue;
                    ui::textCentred(dl, bold, fs * 0.95f, ImVec2(at(bearing), y0 + hh * 0.38f), ui::kInk, names[i]);
                }
                const glm::vec3 to = ob.marker - g.player.pos;
                const float x = at(std::atan2(to.z, to.x));
                const float cy = y0 + hh * 0.5f;
                dl->AddQuadFilled(ImVec2(x, cy - 15.f * u), ImVec2(x + 8.f * u, cy), ImVec2(x, cy + 15.f * u),
                                  ImVec2(x - 8.f * u, cy), ui::kGold);
                dl->AddQuad(ImVec2(x, cy - 15.f * u), ImVec2(x + 8.f * u, cy), ImVec2(x, cy + 15.f * u),
                            ImVec2(x - 8.f * u, cy), IM_COL32(60, 40, 10, 220), 1.5f * u);
                const int metres = int(std::lround(glm::length(glm::vec2(to.x, to.z))));
                ui::textCentred(dl, bold, fs * 0.9f, ImVec2(screen.x * 0.5f, y0 + hh + 18.f * u), ui::kGold,
                                std::to_string(metres) + " m");
            }
        }

        // ---- bottom left: what is carried in numbers --------------------------
        {
            struct Chip {
                ui::Icon icon;
                std::string text;
            };
            std::vector<Chip> chips;
            if (g.state.can("pick") && !g.data.quarry.mats.empty())
                chips.push_back({ ui::Icon::Stone, std::to_string(g.state.stones) + " / " + std::to_string(g.data.quarry.need) });
            if (g.data.chop.enabled && g.state.can(g.data.chop.ability))
                chips.push_back({ ui::Icon::Log, std::to_string(g.state.wood) + " / " + std::to_string(g.data.chop.need) });
            if (g.state.fireBurns())
                chips.push_back({ ui::Icon::Fire, std::to_string(int(std::ceil(g.state.fireLeft / 60.f))) + " min" });
            float y = screen.y - margin;
            for (auto it = chips.rbegin(); it != chips.rend(); ++it) {
                const float h = 40.f * u, size = fs * 0.95f;
                const ImVec2 m = ui::measure(bold, size, it->text);
                const float w = h + m.x + 20.f * u;
                ui::panel(dl, ImVec2(margin, y - h), ImVec2(margin + w, y), u, ui::Surface::Plate);
                ui::icon(dl, it->icon, ImVec2(margin + h * 0.55f, y - h * 0.5f), h * 0.72f);
                ui::text(dl, bold, size, ImVec2(margin + h + 6.f * u, y - h * 0.5f - m.y * 0.5f), ui::kInk, it->text);
                y -= h + 8.f * u;
            }
        }

        // ---- bottom centre: the tool bar --------------------------------------
        {
            const std::vector<std::string> tools = g.state.tools(g.data);
            const bool torch = g.state.can("torch");
            const bool bottle = g.state.has("item:bottle");
            const float sz = 66.f * u, gap = 10.f * u;
            const size_t n = tools.size() + (torch ? 1 : 0) + (bottle ? 1 : 0);
            if (n > 0) {
#ifdef VF_MOBILE
                // the button row owns the bottom right: the bar sits over the stick
                float x = margin;
                const float y = screen.y - margin - sz - 56.f * u;
#else
                const float total = float(n) * sz + float(n - 1) * gap;
                float x = screen.x * 0.5f - total * 0.5f;
                const float y = screen.y - margin - sz;
#endif
                const auto cell = [&](ui::Icon ic, const std::string& key, bool selected, bool lit, const std::string& name) {
                    const ImVec2 a(x, y), b(x + sz, y + sz);
                    ui::panel(dl, ImVec2(a.x - 5 * u, a.y - 5 * u), ImVec2(b.x + 5 * u, b.y + 5 * u), u, ui::Surface::Plate);
                    ui::slot(dl, a, b, u, selected, false);
                    if (lit)
                        dl->AddCircleFilled(ImVec2(a.x + sz * 0.5f, a.y + sz * 0.5f), sz * 0.46f, IM_COL32(255, 170, 60, 38));
                    ui::icon(dl, ic, ImVec2(a.x + sz * 0.5f, a.y + sz * 0.5f), sz * 0.7f);
                    ui::text(dl, bold, fs * 0.8f, ImVec2(a.x + 6.f * u, a.y + 2.f * u), selected ? ui::kGold : ui::kDim, key);
                    if (selected) {
                        const ImVec2 m = ui::measure(bold, fs * 0.9f, name);
                        ui::text(dl, bold, fs * 0.9f, ImVec2(a.x + sz * 0.5f - m.x * 0.5f, a.y - m.y - 12.f * u), ui::kGold, name);
                    }
                    x += sz + gap;
                };
                for (size_t i = 0; i < tools.size(); ++i) {
                    const vf::game::ItemDef* item = g.data.item(tools[i]);
                    cell(item ? iconOf(*item) : ui::Icon::Gem, std::to_string(i + 1), tools[i] == g.state.equipped, false,
                         item ? item->toolName : tools[i]);
                }
                if (torch)
                    cell(ui::Icon::Torch, "L", g.state.torchOn, g.state.torchOn, g.state.torchOn ? "Torch lit" : "Torch");
                if (bottle)
                    cell(g.state.bottleFull ? ui::Icon::BottleFull : ui::Icon::Bottle, "Q", false, false, "Bottle");
            }
        }

        // ---- the keys, for those with a keyboard --------------------------------
#ifdef VF_MOBILE
        drawTouchControls();
#else
        {
            std::string keys = "WASD walk   Shift run   Space jump   E use   I bag   J missions";
            if (!g.state.heldTool(g.data).empty())
                keys += "   Left mouse use the tool   1-9 or wheel change tool";
            for (const std::string& id : g.state.inventory)
                if (const vf::game::ItemDef* item = g.data.item(id); item && item->meal) {
                    if (item->cook && g.state.fireBurns()) {
                        keys += "   F grill and eat (at the fire)";
                        break;
                    }
                    if (!item->cook && g.state.can("pick")) {
                        keys += "   F open coconut";
                        break;
                    }
                }
            if (g.player.onTrunk)
                keys = "W up   S down   Space let go   E pick";
            keys += "   Esc menu";
            const float size = fs * 0.72f;
            const ImVec2 m = ui::measure(body, size, keys, screen.x * 0.5f);
            const ImVec2 a(screen.x - margin - m.x - 20.f * u, screen.y - margin - m.y - 100.f * u - 10.f * u);
            ui::panel(dl, a, ImVec2(screen.x - margin + 0.f, a.y + m.y + 20.f * u), u, ui::Surface::Plate);
            ui::text(dl, body, size, ImVec2(a.x + 10.f * u, a.y + 10.f * u), ui::kDim, keys, screen.x * 0.5f);
        }
#endif

        // ---- messages, as banners ----------------------------------------------
        float y = screen.y * 0.66f;
        for (const GameMessage& m : g.messages) {
            const float size = fs * 1.02f, wrap = std::min(screen.x * 0.58f, 900.f * u);
            const ImVec2 t = ui::measure(body, size, m.text, wrap);
            const float w = t.x + 40.f * u, h = t.y + 20.f * u;
            const float fade = std::clamp(m.ttl / 0.7f, 0.f, 1.f);
            const ImVec2 a(screen.x * 0.5f - w * 0.5f, y);
            ui::panel(dl, a, ImVec2(a.x + w, a.y + h), u, ui::Surface::Plate);
            dl->AddRectFilled(a, ImVec2(a.x + 5.f * u, a.y + h), ui::kGold, 3.f * u);
            ui::text(dl, body, size, ImVec2(a.x + 22.f * u, a.y + 10.f * u),
                     IM_COL32(244, 236, 220, int(255 * fade)), m.text, wrap);
            y += h + 8.f * u;
        }

        // ---- live conversation with Sophia --------------------------------
        static bool chatWasOpen = false;
        if (g.chatting) {
            std::string replySnap, failSnap;
            int stateSnap = 0;
            {
                std::lock_guard<std::mutex> lk(g.chatMtx);
                replySnap = g.chatReply;
                failSnap = g.chatFail;
                stateSnap = g.chatState;
            }
            const float pw = std::min(screen.x * 0.62f, 680.f * u);
            const float fs2 = fs * 0.96f;
            struct ChatLine { std::string who, text; };
            std::vector<ChatLine> show;
            const size_t from = g.chatLog.size() > 5 ? g.chatLog.size() - 5 : 0;
            for (size_t i = from; i < g.chatLog.size(); ++i)
                show.push_back({ g.chatLog[i].first, g.chatLog[i].second });
            float contentH = 62.f * u;
            for (const auto& l : show) {
                const ImVec2 t =
                    ui::measure(body, fs2, l.who + ": " + l.text, pw - 28.f * u);
                contentH += t.y + 5.f * u;
            }
            if (stateSnap == 1 || stateSnap == 2 || !failSnap.empty())
                contentH += 20.f * u;
            const float ph = contentH + 46.f * u;
            const ImVec2 a(screen.x * 0.5f - pw * 0.5f, screen.y - ph - 14.f * u);
            // The input field needs a REAL window: this HUD otherwise draws
            // only to the foreground list, and a widget submitted with no
            // current window never receives keyboard focus (typing did
            // nothing). The plate goes on the window's draw list so it
            // stays under the field; the transcript texts keep the fg list.
            ImGui::SetNextWindowPos(a, ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(pw, ph), ImGuiCond_Always);
            const bool chatWin = ImGui::Begin(
                "##chatwin", nullptr,
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                    ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                    ImGuiWindowFlags_NoScrollWithMouse);
            if (chatWin) {
                ui::panel(ImGui::GetWindowDrawList(), a,
                          ImVec2(a.x + pw, a.y + ph), u, ui::Surface::Plate);
            }
            ui::text(dl, body, fs, ImVec2(a.x + 14.f * u, a.y + 8.f * u), ui::kGold,
                     "Talk with Sophia");
            float cy = a.y + 32.f * u;
            for (const auto& l : show) {
                const std::string line = l.who + ": " + l.text;
                const ImVec2 t = ui::measure(body, fs2, line, pw - 28.f * u);
                ui::text(dl, body, fs2, ImVec2(a.x + 14.f * u, cy),
                         l.who == "You" ? ui::kDim
                                        : IM_COL32(244, 236, 220, 255),
                         line, pw - 28.f * u);
                cy += t.y + 5.f * u;
            }
            if (stateSnap == 1)
                ui::text(dl, body, fs2, ImVec2(a.x + 14.f * u, cy), ui::kDim,
                         "Sophia is thinking...");
            else if (stateSnap == 2)
                ui::text(dl, body, fs2, ImVec2(a.x + 14.f * u, cy), ui::kDim,
                         "Sophia is about to speak...");
            if (!failSnap.empty())
                ui::text(dl, body, fs2, ImVec2(a.x + 14.f * u, cy),
                         IM_COL32(255, 150, 130, 255), failSnap);
            static char chatBuf[512] = "";
            const bool chatFresh = !chatWasOpen;
            chatWasOpen = true;
            if (chatWin) {
                ImGui::SetCursorScreenPos(ImVec2(a.x + 14.f * u, a.y + ph - 40.f * u));
                ImGui::SetNextItemWidth(pw - 28.f * u);
                if (chatFresh)
                    ImGui::SetKeyboardFocusHere(0);
                if (ImGui::InputText("##chatsay", chatBuf, sizeof(chatBuf),
                                     ImGuiInputTextFlags_EnterReturnsTrue)) {
                    gameChatSend(std::string(chatBuf));
                    chatBuf[0] = '\0';
                }
            }
            ImGui::End();
            ui::text(dl, body, fs * 0.8f,
                     ImVec2(a.x + 14.f * u, a.y + ph - 15.f * u), ui::kDim,
                     "Enter to send · Esc to stop");
        } else {
            chatWasOpen = false;
        }
        return;
    }

    // ---- menus ---------------------------------------------------------------
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), screen, IM_COL32(8, 5, 3, 150));
    const auto press = [&](const char* label, const char* action, ui::Icon ic = ui::Icon::None,
                           bool emphasised = false) {
        if (ui::button(label, u, ic, 0.f, true, emphasised)) {
            g.audio.play("click");
            gameMenu(action);
        }
    };
    const float narrow = std::min(560.f * u, screen.x * 0.92f);
    switch (g.screen) {
    case GameScreen::Title:
        ui::beginMenu("##game-title", screen, narrow, g.data.title, u, false, 1.7f);
        ui::focusOnOpen();
        press(g.started ? "Continue" : "Start", "continue", ui::Icon::Compass, true);
        if (g.started)
            press("New game", "newgame", ui::Icon::Book);
        press("Saved games", "slots", ui::Icon::Bag);
        press("Options", "options", ui::Icon::Cog);
        press("Quit", "quit");
        ui::endMenu(u);
        break;
    case GameScreen::Intro:
        ui::beginMenu("##game-intro", screen, std::min(720.f * u, screen.x * 0.92f), g.data.title, u);
        ImGui::TextWrapped("%s", g.data.intro.c_str());
        ImGui::Spacing();
        ui::focusOnOpen();
        press("Begin", "begin", ui::Icon::Compass, true);
        ui::endMenu(u);
        break;
    case GameScreen::Note:
        ui::beginMenu("##game-note", screen, std::min(700.f * u, screen.x * 0.92f), g.noteTitle, u, true);
        ImGui::TextWrapped("%s", g.noteText.c_str());
        ImGui::Spacing();
        ui::focusOnOpen();
        press("Put it down", "close", ui::Icon::Note, true);
        ui::endMenu(u);
        break;
    case GameScreen::Paused:
        ui::beginMenu("##game-pause", screen, narrow, "Paused", u);
        ui::focusOnOpen();
        press("Resume", "resume", ui::Icon::Compass, true);
        press("Options", "options", ui::Icon::Cog);
        if (ui::button("Back to where you washed up", u, ui::Icon::Bag)) {
            g.audio.play("click");
            gameReturnToStart();
        }
        press("New game", "newgame", ui::Icon::Book);
        press("Main menu", "title");
        press("Save and quit", "quit");
        ui::endMenu(u);
        break;
    case GameScreen::Slots:
        ui::beginMenu("##game-slots", screen, narrow, "Saved games", u);
        ui::focusOnOpen();
        for (size_t i = 0; i < g.slotText.size(); ++i) {
            const std::string action = "slot " + std::to_string(i + 1);
            press(g.slotText[i].c_str(), action.c_str(), ui::Icon::Book, int(i) + 1 == g.slot);
        }
        press("Back", "back");
        ui::endMenu(u);
        break;
    case GameScreen::ConfirmNew:
        ui::beginMenu("##game-confirm", screen, narrow, "Start over?", u);
        ImGui::TextWrapped("The current save is set aside in the save folder.");
        ImGui::Spacing();
        ui::focusOnOpen();
        press("Yes, start over", "yes", ui::Icon::None, true);
        press("No", "no");
        ui::endMenu(u);
        break;
    case GameScreen::Options:
        ui::beginMenu("##game-options", screen, std::min(900.f * u, screen.x * 0.94f), "Options", u);
        drawGameOptions();
        ImGui::Spacing();
        ui::focusOnOpen();
        press("Back", "back", ui::Icon::None, true);
        ui::endMenu(u);
        break;
    case GameScreen::Win:
        ui::beginMenu("##game-win", screen, std::min(720.f * u, screen.x * 0.92f), "The ship has seen you", u);
        ImGui::TextWrapped("%s", g.winText.c_str());
        ImGui::Spacing();
        ui::focusOnOpen();
        press("Keep exploring", "resume", ui::Icon::Compass, true);
        press("New game", "newgame", ui::Icon::Book);
        press("Main menu", "title");
        press("Save and quit", "quit");
        ui::endMenu(u);
        break;
    case GameScreen::GameOver:
        ui::beginMenu("##game-over", screen, narrow, g.state.thirst <= 0.f ? "You died of thirst" : "You died of hunger", u);
        ImGui::TextWrapped("The ship will pass, and nobody will light the lamp.");
        ImGui::Spacing();
        ui::focusOnOpen();
        press("Try again", "retry", ui::Icon::Compass, true);
        press("Save and quit", "quit");
        ui::endMenu(u);
        break;
    case GameScreen::Inventory:
        drawGameInventory();
        break;
    case GameScreen::Missions:
        drawGameMissions();
        break;
    case GameScreen::Rest:
        ui::beginMenu("##game-rest", screen, narrow, "Too early", u);
        ImGui::TextWrapped("A lamp is wasted in daylight: no ship would see it. Wait for dusk.");
        ImGui::Spacing();
        ui::focusOnOpen();
        press("Rest until dusk", "rest", ui::Icon::None, true);
        press("Not now", "close");
        ui::endMenu(u);
        break;
    case GameScreen::Playing: break;
    }
}

// The bag: what you hold, what you carry, and the actions that have no key on a phone.
void App::drawGameInventory()
{
    GameRuntime& g = m_game;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float u = ui::unit(screen);
    const float fs = ui::textSize(u);
    ui::beginMenu("##game-bag", screen, std::min(820.f * u, screen.x * 0.94f), "Backpack", u);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float inner = ImGui::GetContentRegionAvail().x;

    const auto section = [&](const char* name) {
        ImGui::Spacing();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ui::text(dl, ui::bold(), fs * 0.95f, p, ui::kGold, name);
        ImGui::Dummy(ImVec2(inner, fs * 1.25f));
    };

    // the needs
    if (g.data.needs.enabled) {
        const float row = 34.f * u;
        for (int i = 0; i < 2; ++i) {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float level = i == 0 ? g.state.thirst : g.state.hunger;
            ui::meter(dl, p, ImVec2(p.x + inner, p.y + row), level, i == 0 ? ui::kWater : ui::kFood,
                      i == 0 ? ui::Icon::Droplet : ui::Icon::Food, level < 0.25f, g.time, u);
            ui::text(dl, ui::body(), fs * 0.8f, ImVec2(p.x + row * 1.2f, p.y + row * 0.5f - fs * 0.52f), ui::kInk,
                     std::string(i == 0 ? "Water  " : "Food  ") + std::to_string(int(std::lround(level * 100.f))) + "%");
            ImGui::Dummy(ImVec2(inner, row));
        }
    }

    // a slot as a button: the picture, a count, a tip on hover
    const float sz = 76.f * u;
    const auto itemSlot = [&](const std::string& id, ui::Icon ic, const std::string& count, const std::string& tip,
                              bool selected, const std::string& badge) {
        const ImVec2 a = ImGui::GetCursorScreenPos();
        ImGui::PushID(id.c_str());
        const bool pressed = ImGui::InvisibleButton("##slot", ImVec2(sz, sz));
        ImGui::PopID();
        const bool hovered = ImGui::IsItemHovered() || ImGui::IsItemFocused();
        ui::slot(dl, a, ImVec2(a.x + sz, a.y + sz), u, selected, hovered);
        ui::icon(dl, ic, ImVec2(a.x + sz * 0.5f, a.y + sz * 0.5f), sz * 0.7f);
        if (!count.empty()) {
            const ImVec2 m = ui::measure(ui::bold(), fs * 0.82f, count);
            ui::text(dl, ui::bold(), fs * 0.82f, ImVec2(a.x + sz - m.x - 6.f * u, a.y + sz - m.y - 3.f * u), ui::kInk, count);
        }
        if (!badge.empty())
            ui::text(dl, ui::bold(), fs * 0.8f, ImVec2(a.x + 6.f * u, a.y + 2.f * u), selected ? ui::kGold : ui::kDim, badge);
        if (hovered && !tip.empty())
            ImGui::SetTooltip("%s", tip.c_str());
        return pressed;
    };

    section("In your hands");
    const std::vector<std::string> tools = g.state.tools(g.data);
    if (tools.empty())
        ImGui::TextDisabled("No tools yet.");
    for (size_t i = 0; i < tools.size(); ++i) {
        const vf::game::ItemDef* item = g.data.item(tools[i]);
        if (i > 0)
            ImGui::SameLine();
        ImGui::BeginGroup();
        if (itemSlot("tool" + tools[i], item ? iconOf(*item) : ui::Icon::Gem, "",
                     item ? item->toolName + (tools[i] == g.state.equipped ? " (in hand): click to put away" : ": click to take in hand") : "",
                     tools[i] == g.state.equipped, std::to_string(i + 1))) {
            g.audio.play("click");
            gameMenu("equip " + tools[i]);
        }
        const std::string name = item ? item->toolName : tools[i];
        const ImVec2 m = ui::measure(ui::body(), fs * 0.8f, name);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ui::text(dl, ui::body(), fs * 0.8f, ImVec2(p.x + sz * 0.5f - m.x * 0.5f, p.y), ui::kDim, name);
        ImGui::Dummy(ImVec2(sz, fs * 1.1f));
        ImGui::EndGroup();
    }

    section("In the satchel");
    int perRow = std::max(1, int((inner + 10.f * u) / (sz + 10.f * u)));
    int shown = 0;
    const auto next = [&]() {
        if (shown % perRow != 0)
            ImGui::SameLine();
        ++shown;
    };
    for (const std::string& id : g.state.inventory) {
        const vf::game::ItemDef* item = g.data.item(id);
        if (!item || !item->tool.empty())
            continue;
        next();
        const bool isBottle = id == "bottle";
        const bool isTorch = std::find(item->grants.begin(), item->grants.end(), "torch") != item->grants.end();
        ui::Icon ic = iconOf(*item);
        std::string tip = item->name;
        if (isBottle) {
            ic = g.state.bottleFull ? ui::Icon::BottleFull : ui::Icon::Bottle;
            tip += g.state.bottleFull ? " (full): click to drink" : " (empty): fill it at the well";
        } else if (item->meal) {
            tip += ": click to eat";
        } else if (isTorch) {
            tip += g.state.torchOn ? ": click to put out" : ": click to light";
        }
        if (itemSlot("item" + id, ic, "", tip, isTorch && g.state.torchOn, "")) {
            g.audio.play("click");
            if (isBottle)
                gameMenu("drink");
            else if (item->meal)
                gameMenu("eat");
            else if (isTorch)
                gameMenu("torch");
        }
    }
    if (g.state.can("pick") && !g.data.quarry.mats.empty()) {
        next();
        itemSlot("stones", ui::Icon::Stone, std::to_string(g.state.stones), "Stones, for the well's wall", false, "");
    }
    if (g.data.chop.enabled && g.state.can(g.data.chop.ability)) {
        next();
        itemSlot("logs", ui::Icon::Log, std::to_string(g.state.wood), "Logs, for the fire", false, "");
    }
    if (shown == 0)
        ImGui::TextDisabled("Nothing yet.");
    if (g.state.fireBurns())
        ImGui::TextDisabled("The fire burns for %d more minutes.", int(std::ceil(g.state.fireLeft / 60.f)));

    ImGui::Spacing();
    ImGui::Separator();
    bool meal = false;
    for (const std::string& id : g.state.inventory)
        if (const vf::game::ItemDef* item = g.data.item(id); item && item->meal)
            meal = true;
    const float third = (inner - 2.f * 10.f * u) / 3.f;
    ui::focusOnOpen();
    if (ui::button("Drink", u, ui::Icon::Droplet, third, g.state.bottleFull)) {
        g.audio.play("click");
        gameMenu("drink");
    }
    ImGui::SameLine();
    if (ui::button("Eat", u, ui::Icon::Food, third, meal)) {
        g.audio.play("click");
        gameMenu("eat");
    }
    if (g.state.can("torch")) {
        ImGui::SameLine();
        if (ui::button(g.state.torchOn ? "Put out" : "Light torch", u, ui::Icon::Torch, third)) {
            g.audio.play("click");
            gameMenu("torch");
        }
    }
    const float half = (inner - 10.f * u) * 0.5f;
    if (ui::button("Mission book  (J)", u, ui::Icon::Book, half)) {
        g.audio.play("click");
        gameMenu("missions");
    }
    ImGui::SameLine();
    if (ui::button("Close  (I)", u, ui::Icon::None, half, true, true)) {
        g.audio.play("click");
        gameMenu("close");
    }
    ui::endMenu(u);
}

// The mission book: a sheet of parchment, the missions on the left and the chosen one on the
// right with its steps ticked off. "Follow" puts its step first on the screen.
void App::drawGameMissions()
{
    GameRuntime& g = m_game;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float u = ui::unit(screen);
    const float fs = ui::textSize(u);
    const float width = std::min(1040.f * u, screen.x * 0.95f);
    ui::beginMenu("##game-book", screen, width, "Mission Book", u, true);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float inner = ImGui::GetContentRegionAvail().x;
    const float height = std::min(screen.y * 0.58f, 560.f * u);
    const float listW = std::min(inner * 0.34f, 320.f * u);
    const std::string followed = g.state.trackedMission(g.data);

    std::vector<const vf::game::MissionDef*> open;
    for (const vf::game::MissionDef& m : g.data.missions)
        if (g.state.missionOpen(g.data, m))
            open.push_back(&m);
    if (open.empty()) {
        ImGui::TextDisabled("No missions yet.");
    } else {
        // the one shown on the right: the choice, else the followed one, else the first
        const vf::game::MissionDef* chosen = g.data.mission(g.bookSel);
        if (!chosen || !g.state.missionOpen(g.data, *chosen))
            chosen = g.data.mission(followed) ? g.data.mission(followed) : open.front();

        ImGui::BeginChild("##missions", ImVec2(listW, height), false);
        ImDrawList* cl = ImGui::GetWindowDrawList();
        ui::focusOnOpen();
        for (const vf::game::MissionDef* m : open) {
            const bool done = g.state.missionDone(g.data, *m);
            const bool sel = m == chosen;
            const float h = 62.f * u;
            const ImVec2 a = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x;
            ImGui::PushID(m->id.c_str());
            const bool pressed = ImGui::InvisibleButton("##row", ImVec2(w, h));
            ImGui::PopID();
            const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
            if (sel || hot)
                cl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), sel ? IM_COL32(150, 100, 40, 70) : IM_COL32(150, 100, 40, 36), 6.f * u);
            if (sel)
                cl->AddRect(a, ImVec2(a.x + w, a.y + h), IM_COL32(140, 90, 36, 200), 6.f * u, 0, 2.f * u);
            // the marker: a ribbon for the followed mission, a tick when done
            const ImVec2 mc(a.x + 26.f * u, a.y + h * 0.5f);
            if (done) {
                cl->AddCircleFilled(mc, 13.f * u, IM_COL32(86, 130, 66, 255));
                cl->AddLine(ImVec2(mc.x - 6.f * u, mc.y), ImVec2(mc.x - 1.f * u, mc.y + 5.f * u), IM_COL32(250, 246, 230, 255), 3.f * u);
                cl->AddLine(ImVec2(mc.x - 1.f * u, mc.y + 5.f * u), ImVec2(mc.x + 7.f * u, mc.y - 5.f * u), IM_COL32(250, 246, 230, 255), 3.f * u);
            } else if (m->id == followed) {
                cl->AddQuadFilled(ImVec2(mc.x - 9.f * u, mc.y - 13.f * u), ImVec2(mc.x + 9.f * u, mc.y - 13.f * u),
                                  ImVec2(mc.x + 9.f * u, mc.y + 13.f * u), ImVec2(mc.x - 9.f * u, mc.y + 13.f * u),
                                  IM_COL32(160, 40, 36, 255));
                cl->AddTriangleFilled(ImVec2(mc.x - 9.f * u, mc.y + 13.f * u), ImVec2(mc.x + 9.f * u, mc.y + 13.f * u),
                                      ImVec2(mc.x, mc.y + 6.f * u), IM_COL32(236, 224, 192, 255));
            } else {
                cl->AddCircle(mc, 11.f * u, IM_COL32(120, 90, 54, 255), 0, 2.f * u);
            }
            ui::text(cl, ui::bold(), fs * 0.95f, ImVec2(a.x + 52.f * u, a.y + h * 0.5f - fs * 0.6f),
                     done ? ui::kPaperDim : ui::kPaperInk, m->title, w - 60.f * u, false);
            if (pressed) {
                g.audio.play("click");
                g.bookSel = m->id;
            }
        }
        ImGui::EndChild();
        ImGui::SameLine(0.f, 18.f * u);
        // the spine of the book
        const ImVec2 sp = ImGui::GetCursorScreenPos();
        dl->AddLine(ImVec2(sp.x - 9.f * u, sp.y), ImVec2(sp.x - 9.f * u, sp.y + height), IM_COL32(120, 84, 44, 150), 2.f * u);

        ImGui::BeginChild("##mission", ImVec2(inner - listW - 18.f * u, height), false);
        ImDrawList* pl = ImGui::GetWindowDrawList();
        const bool done = g.state.missionDone(g.data, *chosen);
        {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float wrap = ImGui::GetContentRegionAvail().x;
            const ImVec2 m = ui::text(pl, ui::bold(), fs * 1.25f, p, IM_COL32(110, 30, 26, 255), chosen->title, wrap, false);
            ImGui::Dummy(ImVec2(wrap, m.y + 6.f * u));
        }
        if (!chosen->text.empty()) {
            ImGui::TextWrapped("%s", chosen->text.c_str());
            ImGui::Spacing();
        }
        const int now = g.state.missionStep(g.data, chosen->id);
        for (size_t i = 0; i < g.data.objectives.size(); ++i) {
            const vf::game::ObjectiveDef& o = g.data.objectives[i];
            if (o.mission != chosen->id || int(i) > now)
                continue; // the steps still to come are not known yet
            const bool stepDone = g.state.has(o.until);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float box = 22.f * u;
            pl->AddRectFilled(ImVec2(p.x, p.y + 4.f * u), ImVec2(p.x + box, p.y + 4.f * u + box), IM_COL32(246, 236, 206, 255), 4.f * u);
            pl->AddRect(ImVec2(p.x, p.y + 4.f * u), ImVec2(p.x + box, p.y + 4.f * u + box),
                        stepDone ? IM_COL32(86, 130, 66, 255) : IM_COL32(120, 84, 44, 255), 4.f * u, 0, 2.f * u);
            if (stepDone) {
                pl->AddLine(ImVec2(p.x + 5.f * u, p.y + 4.f * u + box * 0.5f), ImVec2(p.x + box * 0.42f, p.y + 4.f * u + box * 0.78f), IM_COL32(60, 110, 44, 255), 3.f * u);
                pl->AddLine(ImVec2(p.x + box * 0.42f, p.y + 4.f * u + box * 0.78f), ImVec2(p.x + box - 4.f * u, p.y + 4.f * u + 4.f * u), IM_COL32(60, 110, 44, 255), 3.f * u);
            }
            ImGui::SetCursorScreenPos(ImVec2(p.x + box + 12.f * u, p.y));
            ImGui::PushStyleColor(ImGuiCol_Text, stepDone ? ui::kPaperDim : ui::kPaperInk);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - 4.f * u);
            ImGui::TextUnformatted(o.text.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
            ImGui::Spacing();
        }
        if (done) {
            ImGui::Spacing();
            ImGui::TextDisabled("Completed.");
        } else if (chosen->id != followed) {
            ImGui::Spacing();
            if (ui::button("Follow this mission", u, ui::Icon::Compass, 0.f, true, true)) {
                g.audio.play("click");
                gameMenu("track " + chosen->id);
            }
        } else {
            ImGui::Spacing();
            ImGui::TextDisabled("Shown on the screen.");
        }
        ImGui::EndChild();
    }
    ImGui::Spacing();
    if (ui::button("Close  (J)", u, ui::Icon::None, 0.f, true, true)) {
        g.audio.play("click");
        gameMenu("close");
    }
    ui::endMenu(u);
}

// The Options menu: fullscreen, quality presets, the individual rendering
// switches and brightness. Every change shows at once.
void App::drawGameOptions()
{
    GameRuntime& g = m_game;
    struct Row {
        const char* name;
        const char* label;
    };
    const auto check = [&](const Row& row) {
        const bool* flag = g.settings.option(row.name);
        bool value = *flag && !(flag == &g.settings.fullscreen && g.fullscreenRefused);
        if (ImGui::Checkbox(row.label, &value)) {
            g.audio.play("click");
            gameMenu(std::string("toggle ") + row.name);
        }
    };
    // compact rows: the whole menu must fit a 720p screen
    const ImGuiStyle& style = ImGui::GetStyle();
    // label and slider on one line; shown at once, saved when let go
    const auto slider = [&](const char* label, const char* id, float& value, float lo,
                            float hi) {
        const float column =
            ImGui::CalcTextSize("Brightness").x + 2.f * ImGui::GetStyle().ItemSpacing.x;
        const float left = ImGui::GetCursorPosX();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine(left + column);
        ImGui::SetNextItemWidth(-1.f);
        if (ImGui::SliderFloat(id, &value, lo, hi, "%.2f",
                               ImGuiSliderFlags_AlwaysClamp))
            gameApplySettings();
        if (ImGui::IsItemDeactivatedAfterEdit())
            vf::game::saveSettings(g.settingsFile, g.settings);
    };
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(style.FramePadding.x, style.FramePadding.y * 0.4f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(style.ItemSpacing.x, style.ItemSpacing.y * 0.6f));
    // pages: the menu must fit a 720p screen
    if (!ImGui::BeginTabBar("##options-pages")) {
        ImGui::PopStyleVar(2);
        return;
    }
    if (ImGui::BeginTabItem("Picture", nullptr,
                            g.showPage == "picture" ? ImGuiTabItemFlags_SetSelected
                                                    : 0)) {
        check({ "fullscreen", "Fullscreen  (F11)" });
        struct Choice {
            vf::game::Renderer renderer;
            const char* label;
        };
        for (const Choice& c : { Choice { vf::game::Renderer::Surfels, "Surfels" },
                                 Choice { vf::game::Renderer::Voxels, "Voxels" },
                                 Choice { vf::game::Renderer::Gaussians, "3DGS" },
                                 Choice { vf::game::Renderer::Hybrid, "Hybrid" } }) {
            if (c.renderer != vf::game::Renderer::Surfels)
                ImGui::SameLine();
            if (ImGui::RadioButton(c.label, g.settings.renderer == c.renderer)) {
                g.audio.play("click");
                gameMenu(std::string("renderer ") + vf::game::rendererName(c.renderer));
            }
        }
        // Resolution of the 3D view, in fixed steps. Applied on release: every
        // change rebuilds the view's images.
        {
            constexpr int kSteps = int(std::size(vf::game::kResolutionSteps));
            int step = 0;
            for (int i = 1; i < kSteps; ++i)
                if (std::abs(vf::game::kResolutionSteps[i] - g.settings.resolutionScale) <
                    std::abs(vf::game::kResolutionSteps[step] - g.settings.resolutionScale))
                    step = i;
            const vf::game::RenderSize size = vf::game::renderSize(
                m_swapchain.extent().width, m_swapchain.extent().height,
                g.settings.resolutionScale);
            char text[48];
            std::snprintf(text, sizeof(text), "%.2fx  %u x %u", g.settings.resolutionScale,
                          size.width, size.height);
            const float column =
                ImGui::CalcTextSize("Brightness").x + 2.f * ImGui::GetStyle().ItemSpacing.x;
            const float left = ImGui::GetCursorPosX();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Resolution");
            ImGui::SameLine(left + column);
            ImGui::SetNextItemWidth(-1.f);
            if (ImGui::SliderInt("##resolution", &step, 0, kSteps - 1, text,
                                 ImGuiSliderFlags_NoInput))
                g.settings.resolutionScale = vf::game::kResolutionSteps[step];
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                gameApplySettings();
                vf::game::saveSettings(g.settingsFile, g.settings);
            }
        }
        // the voxel raymarcher draws no splats
        ImGui::BeginDisabled(g.settings.renderer == vf::game::Renderer::Voxels);
        slider("Surfel size", "##splat-size", g.settings.splatSize,
               vf::game::Settings::kMinSplatSize, vf::game::Settings::kMaxSplatSize);
        ImGui::EndDisabled();
        // label and presets share a row: the page must fit a 720p screen
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Quality");
        ImGui::SameLine();
        const float third = (ImGui::GetContentRegionAvail().x -
                             2.f * ImGui::GetStyle().ItemSpacing.x) / 3.f;
        for (const Row& p : { Row { "preset low", "Low" }, Row { "preset medium", "Medium" },
                              Row { "preset high", "High" } }) {
            if (ImGui::Button(p.label, ImVec2(third, 0.f))) {
                g.audio.play("click");
                gameMenu(p.name);
            }
            ImGui::SameLine();
        }
        ImGui::NewLine();
        if (ImGui::BeginTable("##render-options", 2, ImGuiTableFlags_SizingStretchSame)) {
            for (const Row& row : {
                     Row { "shadows", "Shadows" }, Row { "ao", "Ambient occlusion" },
                     Row { "ssao", "Contact shading" }, Row { "reflections", "Reflections" },
                     Row { "detail", "Surface detail" }, Row { "grass", "Grass and leaves" },
                     Row { "grassShadows", "Grass shadows" },
                     Row { "motionBlur", "Motion blur" },
                     Row { "depthOfField", "Depth of field" },
                     Row { "animalFur", "Animal fur" } }) {
                ImGui::TableNextColumn();
                check(row);
            }
            ImGui::EndTable();
        }
        slider("Brightness", "##brightness", g.settings.exposure, 0.5f, 2.0f);

        if (ImGui::CollapsingHeader("Fur coat")) {
            int density = g.settings.furDensity;
            ImGui::TextUnformatted("Fur density");
            ImGui::SetNextItemWidth(-1.f);
            if (ImGui::SliderInt("##fur-density", &density, 1, 12, "%d / cell")) {
                g.settings.furDensity = density;
                gameApplySettings();
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                rebuildFurCards();
                vf::game::saveSettings(g.settingsFile, g.settings);
            }
            float lenMm = g.settings.furLength * 1000.0f;
            ImGui::TextUnformatted("Strand length");
            ImGui::SetNextItemWidth(-1.f);
            if (ImGui::SliderFloat("##fur-len", &lenMm, 8.0f, 60.0f, "%.0f mm",
                                   ImGuiSliderFlags_Logarithmic |
                                       ImGuiSliderFlags_AlwaysClamp)) {
                g.settings.furLength = lenMm * 0.001f;
                gameApplySettings();
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                rebuildFurCards();
                vf::game::saveSettings(g.settingsFile, g.settings);
            }
            float opacity = g.settings.furOpacity;
            slider("Fur opacity", "##fur-opacity", opacity, 0.0f, 1.0f);
            g.settings.furOpacity = opacity;
            if (ImGui::IsItemDeactivatedAfterEdit())
                rebuildFurCards(); // alpha is baked into each card record
        }
        ImGui::Spacing();
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Time", nullptr,
                            g.showPage == "time" ? ImGuiTabItemFlags_SetSelected : 0)) {
        ImGui::BeginDisabled(!g.data.clock.enabled);
        bool story = g.settings.timeOfDay < 0.f;
        if (ImGui::Checkbox("Follow the story", &story)) {
            g.audio.play("click");
            // switching it off starts from the time on screen
            g.settings.timeOfDay =
                story ? -1.f : std::min(g.state.clock, vf::game::Settings::kLastTimeOfDay);
            gameApplySettings();
            vf::game::saveSettings(g.settingsFile, g.settings);
        }
        // moving the slider picks a time, also while the box is ticked
        float hours = g.settings.shownTime(g.state.clock);
        char at[8] = "";
        formatSunTime(hours, at, sizeof(at));
        ImGui::TextUnformatted("Time of day");
        ImGui::SetNextItemWidth(-1.f);
        if (ImGui::SliderFloat("##time-of-day", &hours, 0.f,
                               vf::game::Settings::kLastTimeOfDay, at,
                               ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) {
            g.settings.timeOfDay = hours;
            gameApplySettings();
        }
        if (ImGui::IsItemDeactivatedAfterEdit())
            vf::game::saveSettings(g.settingsFile, g.settings);
        ImGui::TextWrapped("Changes how the island looks. The story's own evening "
                           "goes on as before.");
        ImGui::EndDisabled();
        ImGui::Spacing();
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Sound", nullptr, 
                            g.showPage == "sound" ? ImGuiTabItemFlags_SetSelected
                                                  : 0)) {
        for (const Row& row : { Row { "music", "Music" }, Row { "effects", "Effects" },
                                Row { "voice", "Voices" } }) {
            float* value = g.settings.volume(row.name);
            ImGui::TextUnformatted(row.label);
            ImGui::SetNextItemWidth(-1.f);
            if (ImGui::SliderFloat((std::string("##") + row.name).c_str(), value, 0.f,
                                   1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
                gameApplySettings();
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                vf::game::saveSettings(g.settingsFile, g.settings);
                g.audio.play("click");
            }
        }
        ImGui::TextUnformatted("Music track");
        const Row tracks[] = { { "auto", "Automatic (follows the game)" },
                               { "title", "Title theme" },
                               { "explore", "Exploring" },
                               { "win", "Ending" } };
        const char* chosen = tracks[0].label;
        for (const Row& t : tracks)
            if (g.settings.musicTrack == t.name)
                chosen = t.label;
        ImGui::SetNextItemWidth(-1.f);
        if (ImGui::BeginCombo("##music-track", chosen)) {
            for (const Row& t : tracks)
                if (ImGui::Selectable(t.label, g.settings.musicTrack == t.name)) {
                    g.audio.play("click");
                    gameMenu(std::string("track ") + t.name);
                }
            ImGui::EndCombo();
        }
        ImGui::Spacing();
        check({ "spatialAudio", "3D audio (headphones)" });
        ImGui::TextWrapped("Places sounds all around you. Switch it off for "
                           "loudspeakers.");
        ImGui::Spacing();
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Chat", nullptr,
                            g.showPage == "chat" ? ImGuiTabItemFlags_SetSelected : 0)) {
        // Sophia's live-chat LLM: llama.cpp (OpenAI-compatible endpoint) or
        // the local OpenCode service, with the model list fetched from the
        // chosen provider (synchronous localhost HTTP, cached per key).
        static std::vector<std::string> llmModels;
        static std::string llmModelsKey, llmModelsErr;
        const bool useOpencode = g.settings.llmProvider == "opencode";
        ImGui::TextUnformatted("Provider");
        ImGui::SetNextItemWidth(-1.f);
        if (ImGui::BeginCombo("##llm-provider",
                              useOpencode ? "OpenCode"
                                          : "llama.cpp (OpenAI-compatible)")) {
            if (ImGui::Selectable("llama.cpp (OpenAI-compatible)", !useOpencode)) {
                g.settings.llmProvider = "openai";
                vf::game::saveSettings(g.settingsFile, g.settings);
                g.audio.play("click");
            }
            if (ImGui::Selectable("OpenCode", useOpencode)) {
                g.settings.llmProvider = "opencode";
                vf::game::saveSettings(g.settingsFile, g.settings);
                g.audio.play("click");
            }
            ImGui::EndCombo();
        }
        ImGui::BeginDisabled(useOpencode);
        ImGui::TextUnformatted("Endpoint");
        ImGui::SetNextItemWidth(-1.f);
        char urlbuf[256];
        std::snprintf(urlbuf, sizeof(urlbuf), "%s", g.settings.llmUrl.c_str());
        if (ImGui::InputText("##llm-url", urlbuf, sizeof(urlbuf),
                             ImGuiInputTextFlags_EnterReturnsTrue) ||
            ImGui::IsItemDeactivatedAfterEdit()) {
            if (g.settings.llmUrl != urlbuf) {
                g.settings.llmUrl = urlbuf;
                vf::game::saveSettings(g.settingsFile, g.settings);
            }
        }
        ImGui::EndDisabled();
        const std::string listKey = g.settings.llmProvider + "|" + g.settings.llmUrl;
        auto fetchModels = [&]() {
            llmModels.clear();
            llmModelsErr.clear();
            std::string err;
            if (g.settings.llmProvider == "opencode") {
                vf::ai::OpenCodeClient oc([](const vf::ai::OpenCodeEvent&) {});
                if (oc.connect(&err)) {
                    for (const auto& m : oc.listModels(
                             std::filesystem::current_path().string(), &err))
                        llmModels.push_back(m.providerID + "/" + m.id);
                }
                oc.stop();
            } else {
                vf::ai::OllamaClient client(g.settings.llmUrl, g.settings.llmModel, 5000);
                llmModels = client.listModels(&err);
            }
            if (llmModels.empty())
                llmModelsErr = err;
            llmModelsKey = listKey;
        };
        if (llmModelsKey != listKey)
            fetchModels();
        ImGui::TextUnformatted("Model");
        ImGui::SameLine();
        if (ImGui::SmallButton("Refresh"))
            fetchModels();
        ImGui::SetNextItemWidth(-1.f);
        if (ImGui::BeginCombo("##llm-model",
                              g.settings.llmModel.empty() ? "(none)"
                                                          : g.settings.llmModel.c_str())) {
            if (llmModels.empty())
                ImGui::TextDisabled("%s",
                                    llmModelsErr.empty()
                                        ? "(no models — is the server running?)"
                                        : ("unavailable: " + llmModelsErr).c_str());
            for (const std::string& m : llmModels) {
                if (ImGui::Selectable(m.c_str(), m == g.settings.llmModel)) {
                    g.settings.llmModel = m;
                    vf::game::saveSettings(g.settingsFile, g.settings);
                    g.audio.play("click");
                }
                if (m == g.settings.llmModel)
                    ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::TextWrapped("Applies to Sophia's live chat. For llama.cpp the "
                           "VF_LLM_URL / VF_LLM_MODEL environment variables "
                           "override these values when set.");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextUnformatted("Sophia's voice (TTS)");
        struct TtsProv {
            const char* id;
            const char* label;
            const char* voice;
        };
        static const TtsProv kTtsProvs[] = {
            { "chatterbox", "Chatterbox (clone)", "clio" },
            { "turbo", "Chatterbox Turbo (clone, fast)", "clio" },
            { "phonon", "Phonon 31M (preset)", "Zoey" },
            { "kokoro", "Kokoro 82M (preset)", "af_heart" },
        };
        static const std::vector<std::string> kPhononVoices = {
            "Zoey", "Juniper", "Everly", "Harper", "Hadley", "Delia",
            "Easton", "Micah", "Trevor", "Russell", "Preston", "Miles",
            "Maeve", "Freya", "Pippa", "Elodie-Rose", "Imogen", "Lottie",
            "Bryony", "Alfie", "Hugh", "Edwin", "Spencer", "Toby", "Teddy" };
        static const std::vector<std::string> kKokoroVoices = {
            "af_heart", "af_bella", "af_nicole", "af_sarah", "af_sky",
            "af_nova", "af_river", "af_jessica", "af_kore", "af_alloy",
            "af_aoede", "am_adam", "am_michael", "am_puck", "bf_emma",
            "bf_isabella", "bf_lily", "bm_george", "bm_lewis" };
        static const std::vector<std::string> kRefVoices = [] {
            std::vector<std::string> out;
            const char* home = std::getenv("HOME");
            if (home) {
                std::error_code ec;
                const std::filesystem::path dir = std::filesystem::path(home) /
                    "tts_test/output/breeze_voices";
                for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
                    const std::string name = e.path().filename().string();
                    if (e.is_directory(ec) &&
                        std::filesystem::exists(e.path() / "ref.wav", ec) &&
                        name != "clio")
                        out.push_back(name);
                }
            }
            out.insert(out.begin(), "clio");
            std::sort(out.begin(), out.end());
            return out;
        }();
        auto voicesFor = [&](const std::string& prov) -> const std::vector<std::string>& {
            if (prov == "phonon")
                return kPhononVoices;
            if (prov == "kokoro")
                return kKokoroVoices;
            return kRefVoices;
        };
        const char* ttsLabel = kTtsProvs[0].label;
        for (const TtsProv& p : kTtsProvs)
            if (g.settings.ttsProvider == p.id)
                ttsLabel = p.label;
        ImGui::TextUnformatted("Voice provider");
        ImGui::SetNextItemWidth(-1.f);
        if (ImGui::BeginCombo("##tts-provider", ttsLabel)) {
            for (const TtsProv& p : kTtsProvs) {
                if (ImGui::Selectable(p.label, g.settings.ttsProvider == p.id)) {
                    g.settings.ttsProvider = p.id;
                    const auto& vs = voicesFor(p.id);
                    if (std::find(vs.begin(), vs.end(), g.settings.ttsVoice) == vs.end())
                        g.settings.ttsVoice = p.voice;
                    vf::game::saveSettings(g.settingsFile, g.settings);
                    gameChatPreloadTts(); // load the new provider right away
                    g.audio.play("click");
                }
            }
            ImGui::EndCombo();
        }
        ImGui::TextUnformatted("Voice");
        ImGui::SetNextItemWidth(-1.f);
        if (ImGui::BeginCombo("##tts-voice", g.settings.ttsVoice.c_str())) {
            for (const std::string& v : voicesFor(g.settings.ttsProvider)) {
                if (ImGui::Selectable(v.c_str(), v == g.settings.ttsVoice)) {
                    g.settings.ttsVoice = v;
                    vf::game::saveSettings(g.settingsFile, g.settings);
                    g.audio.play("click");
                }
                if (v == g.settings.ttsVoice)
                    ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::TextWrapped("Chatterbox voices are reference clips in "
                           "~/tts_test/output/breeze_voices (clio is Sophia's). "
                           "Phonon/Kokoro use preset voices; if a voice server "
                           "cannot start, her reply still appears as text.");
        ImGui::Spacing();
        ImGui::EndTabItem();
    }
    g.showPage.clear(); // asked for once
    ImGui::EndTabBar();
    ImGui::PopStyleVar(2);
}

} // namespace app
} // namespace vf
