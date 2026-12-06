// What game mode draws over the view: crosshair and prompt, objective,
// compass, inventory, messages, and the intro / pause / win panels. It replaces
// the editor sidebar and its overlays.
#include "app/app.hpp"

#include "app/frame/frame.hpp"
#include "app/ui/gizmo_math.hpp"
#include "app/ui/sun_time.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <string>

namespace vf {
namespace app {

namespace {

const ImU32 kInk = IM_COL32(244, 238, 224, 255);
const ImU32 kDim = IM_COL32(196, 188, 170, 255);
const ImU32 kGold = IM_COL32(255, 199, 92, 255);
const ImU32 kPlate = IM_COL32(12, 14, 18, 175);

ImVec2 measure(const std::string& s, float size, float wrap)
{
    return ImGui::GetFont()->CalcTextSizeA(size, 1e9f, wrap, s.c_str());
}

// Text on a dark plate. `align` places `at` relative to the block: 0 = left /
// top, 0.5 = centre, 1 = right / bottom.
ImVec2 plate(ImDrawList* dl, ImVec2 at, ImVec2 align, const std::string& s, float size,
             ImU32 colour, float wrap = 0.f)
{
    const ImVec2 t = measure(s, size, wrap);
    const float pad = size * 0.35f;
    const ImVec2 min(at.x - align.x * (t.x + 2 * pad), at.y - align.y * (t.y + 2 * pad));
    const ImVec2 max(min.x + t.x + 2 * pad, min.y + t.y + 2 * pad);
    dl->AddRectFilled(min, max, kPlate, size * 0.25f);
    dl->AddText(ImGui::GetFont(), size, ImVec2(min.x + pad, min.y + pad), colour,
                s.c_str(), nullptr, wrap);
    return max;
}

// Signed angle difference in (-pi, pi].
float wrapAngle(float a)
{
    return std::remainder(a, 6.2831853f);
}

} // namespace

void App::drawGameHud()
{
    GameRuntime& g = m_game;
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float fs = std::min(ImGui::GetFontSize(), screen.y / 28.f);
    const float margin = fs;
    const glm::ivec2 screenSize(int(screen.x), int(screen.y));

    if (!g.worldReady || g.reloadPending) {
        plate(dl, ImVec2(screen.x * 0.5f, screen.y * 0.5f), ImVec2(0.5f, 0.5f),
              g.state.night ? "Night falls ..." : "Loading ...", fs * 1.4f, kInk);
        return;
    }

    if (g.data.clock.enabled &&
        (g.screen == GameScreen::Playing || g.screen == GameScreen::Win)) {
        char at[8] = "";
        formatSunTime(g.settings.shownTime(g.state.clock), at, sizeof(at));
        plate(dl, ImVec2(screen.x - margin, margin), ImVec2(1.f, 0.f), at, fs * 1.2f, kInk);
    }

    if (g.screen == GameScreen::Playing && g.data.needs.enabled) {
        if (g.state.weak()) // the view dims
            dl->AddRectFilled(ImVec2(0.f, 0.f), screen, IM_COL32(0, 0, 0, 90));
        const auto bar = [&](float y, const char* name, float level, ImU32 colour) {
            const float w = fs * 7.f, x = screen.x - margin - w;
            dl->AddRectFilled(ImVec2(x - fs * 4.2f, y), ImVec2(x + w + fs * 0.3f, y + fs * 1.2f),
                              kPlate, fs * 0.25f);
            dl->AddText(ImGui::GetFont(), fs, ImVec2(x - fs * 3.9f, y + fs * 0.1f), kInk, name);
            dl->AddRectFilled(ImVec2(x, y + fs * 0.35f),
                              ImVec2(x + w * level, y + fs * 0.85f),
                              level < 0.1f ? IM_COL32(220, 60, 50, 255) : colour);
        };
        const float top = margin + fs * (g.data.clock.enabled ? 2.4f : 0.f);
        bar(top, "Water", g.state.thirst, IM_COL32(90, 170, 230, 255));
        bar(top + fs * 1.5f, "Food", g.state.hunger, IM_COL32(222, 160, 70, 255));
    }

    if (g.screen == GameScreen::Playing) {
        const ImVec2 mid(screen.x * 0.5f, screen.y * 0.5f);
        const bool target = !g.prompt.empty();
        dl->AddCircleFilled(mid, target ? fs * 0.18f : fs * 0.11f, IM_COL32(0, 0, 0, 160));
        dl->AddCircleFilled(mid, target ? fs * 0.13f : fs * 0.07f, target ? kGold : kInk);
        if (target)
            plate(dl, ImVec2(mid.x, mid.y + fs * 1.5f), ImVec2(0.5f, 0.f),
                  "[E]  " + g.prompt, fs, kInk);
        else if (!g.hint.empty())
            plate(dl, ImVec2(mid.x, mid.y + fs * 1.5f), ImVec2(0.5f, 0.f), g.hint, fs, kDim);

        for (const glm::vec3& at : gameVisibleItems()) {
            if (glm::dot(at - m_camera.pos, m_camera.forward()) < 0.2f)
                continue; // behind the view
            const glm::vec2 px = projectScreen(at + glm::vec3(0.f, 0.18f, 0.f), m_camera,
                                               tanHalfFov60(), screenSize);
            if (px.x < 0.f || px.y < 0.f || px.x > screen.x || px.y > screen.y)
                continue;
            const float r = fs * (0.22f + 0.07f * std::sin(g.time * 4.0f));
            dl->AddQuadFilled(ImVec2(px.x, px.y - r), ImVec2(px.x + r * 0.6f, px.y),
                              ImVec2(px.x, px.y + r), ImVec2(px.x - r * 0.6f, px.y),
                              kGold);
        }

        const int step = g.state.objectiveIndex(g.data);
        if (step < int(g.data.objectives.size())) {
            const vf::game::ObjectiveDef& ob = g.data.objectives[size_t(step)];
            const ImVec2 end = plate(dl, ImVec2(margin, margin), ImVec2(0.f, 0.f), ob.text, fs,
                                     kInk, screen.x * 0.30f);
            const int other = g.state.otherObjectiveIndex(g.data);
            if (other >= 0)
                plate(dl, ImVec2(margin, end.y + fs * 0.3f), ImVec2(0.f, 0.f),
                      "Also: " + g.data.objectives[size_t(other)].text, fs * 0.8f, kDim,
                      screen.x * 0.30f);
            if (g.state.can("compass") && ob.hasMarker) {
                // north is +Z, east +X (yaw 0 looks east)
                const float width = screen.x * 0.34f;
                const float x0 = screen.x * 0.5f - width * 0.5f, y0 = margin;
                dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + width, y0 + fs * 1.5f),
                                  kPlate, fs * 0.25f);
                const auto at = [&](float bearing) {
                    const float d = wrapAngle(bearing - m_camera.yaw);
                    return x0 + width * 0.5f +
                           std::clamp(d / 1.5707963f, -1.f, 1.f) * (width * 0.5f - fs);
                };
                const char* names[4] = { "E", "N", "W", "S" };
                for (int i = 0; i < 4; ++i) {
                    const float bearing = float(i) * 1.5707963f;
                    if (std::abs(wrapAngle(bearing - m_camera.yaw)) > 1.5f)
                        continue;
                    dl->AddText(ImGui::GetFont(), fs,
                                ImVec2(at(bearing) - fs * 0.3f, y0 + fs * 0.25f), kDim,
                                names[i]);
                }
                const glm::vec3 to = ob.marker - g.player.pos;
                const float x = at(std::atan2(to.z, to.x));
                const float cy = y0 + fs * 0.75f;
                dl->AddQuadFilled(ImVec2(x, cy - fs * 0.5f), ImVec2(x + fs * 0.35f, cy),
                                  ImVec2(x, cy + fs * 0.5f), ImVec2(x - fs * 0.35f, cy),
                                  kGold);
                const int metres = int(std::lround(glm::length(glm::vec2(to.x, to.z))));
                plate(dl, ImVec2(screen.x * 0.5f, y0 + fs * 1.8f), ImVec2(0.5f, 0.f),
                      std::to_string(metres) + " m", fs * 0.85f, kGold);
            }
        }

        std::string bag;
        if (g.state.bottleFull)
            bag += "Bottle (full)";
        if (g.state.can("pick") && !g.data.quarry.mats.empty())
            bag += (bag.empty() ? "" : "\n") + std::string("Stones  ") +
                   std::to_string(g.state.stones) + " / " + std::to_string(g.data.quarry.need);
        if (g.data.chop.enabled && g.state.can(g.data.chop.ability))
            bag += (bag.empty() ? "" : "\n") + std::string("Logs  ") +
                   std::to_string(g.state.wood) + " / " + std::to_string(g.data.chop.need);
        if (g.state.fireBurns())
            bag += (bag.empty() ? "" : "\n") + std::string("Fire  ") +
                   std::to_string(int(std::ceil(g.state.fireLeft / 60.f))) + " min";
        for (const auto& [name, n] : g.state.resources)
            bag += (bag.empty() ? "" : "\n") + name + "  " + std::to_string(n);
        if (!bag.empty())
            plate(dl, ImVec2(margin, screen.y - margin), ImVec2(0.f, 1.f), bag, fs * 0.9f,
                  kDim);

        {   // the tools carried, the one in the hand lit
            const std::vector<std::string> tools = g.state.tools(g.data);
            const float w = fs * 5.6f, h = fs * 2.0f, gap = fs * 0.35f;
            const float total = float(tools.size()) * (w + gap) - gap;
            float x = screen.x * 0.5f - total * 0.5f;
            const float y = screen.y - margin - h - fs * 0.2f;
            for (size_t i = 0; i < tools.size(); ++i, x += w + gap) {
                const bool held = tools[i] == g.state.equipped;
                dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h),
                                  held ? IM_COL32(86, 66, 20, 215) : kPlate, fs * 0.3f);
                dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), held ? kGold : kDim, fs * 0.3f,
                            0, held ? 2.5f : 1.f);
                const vf::game::ItemDef* item = g.data.item(tools[i]);
                dl->AddText(ImGui::GetFont(), fs * 0.8f, ImVec2(x + fs * 0.4f, y + fs * 0.25f),
                            held ? kGold : kDim, std::to_string(i + 1).c_str());
                dl->AddText(ImGui::GetFont(), fs * 0.95f, ImVec2(x + fs * 1.2f, y + fs * 0.5f),
                            held ? kInk : kDim, item ? item->toolName.c_str() : "?");
            }
        }
        std::string keys = "WASD walk   Shift run   Space jump   E use   I bag   J missions";
        if (!g.state.heldTool(g.data).empty())
            keys += "   Left mouse use the tool   1-9 or wheel change tool";
        if (g.state.can("torch"))
            keys += "   L torch";
        if (g.state.bottleFull)
            keys += "   Q drink";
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
        plate(dl, ImVec2(screen.x - margin, screen.y - margin - fs * 2.9f), ImVec2(1.f, 1.f), keys,
              fs * 0.75f, kDim, screen.x * 0.45f);

        float y = screen.y * 0.70f;
        for (const GameMessage& m : g.messages) {
            y = plate(dl, ImVec2(screen.x * 0.5f, y), ImVec2(0.5f, 0.f), m.text, fs, kInk,
                      screen.x * 0.55f).y + fs * 0.4f;
        }
        return;
    }

    // ---- menus ---------------------------------------------------------------
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), screen,
                                                  IM_COL32(0, 0, 0, 110));
    ImGui::SetNextWindowPos(ImVec2(screen.x * 0.5f, screen.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(screen.x * 0.7f, ImGui::GetFontSize() * 28.f),
                                    0.f));
    ImGui::Begin("##game-menu", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
    const ImVec2 button(-1.f, ImGui::GetFontSize() * 1.8f);
    const auto press = [&](const char* label, const char* action) {
        if (ImGui::Button(label, button)) {
            g.audio.play("click");
            gameMenu(action);
        }
    };
    const auto title = [&](const std::string& s) {
        ImGui::PushStyleColor(ImGuiCol_Text, kGold);
        ImGui::TextWrapped("%s", s.c_str());
        ImGui::PopStyleColor();
        ImGui::Separator();
        ImGui::Spacing();
    };
    switch (g.screen) {
    case GameScreen::Title:
        ImGui::SetWindowFontScale(1.8f);
        title(g.data.title);
        ImGui::SetWindowFontScale(1.0f);
        press(g.started ? "Continue  (E)" : "Start  (E)", "continue");
        if (g.started)
            press("New game", "newgame");
        press("Options", "options");
        press("Quit", "quit");
        break;
    case GameScreen::Intro:
        title(g.data.title);
        ImGui::TextWrapped("%s", g.data.intro.c_str());
        ImGui::Spacing();
        press("Begin  (E)", "begin");
        break;
    case GameScreen::Note:
        title(g.noteTitle);
        ImGui::TextWrapped("%s", g.noteText.c_str());
        ImGui::Spacing();
        press("Put it down  (E)", "close");
        break;
    case GameScreen::Paused:
        title("Paused");
        press("Resume  (Esc)", "resume");
        press("Options", "options");
        if (ImGui::Button("Back to where you washed up", button)) {
            g.audio.play("click");
            gameReturnToStart();
        }
        press("New game", "newgame");
        press("Main menu", "title");
        press("Save and quit", "quit");
        break;
    case GameScreen::ConfirmNew:
        title("Start over?");
        ImGui::TextWrapped("The current save is set aside in the save folder.");
        ImGui::Spacing();
        press("Yes, start over", "yes");
        press("No", "no");
        break;
    case GameScreen::Options:
        title("Options");
        drawGameOptions();
        press("Back  (Esc)", "back");
        break;
    case GameScreen::Win:
        title("The ship has seen you");
        ImGui::TextWrapped("%s", g.winText.c_str());
        ImGui::Spacing();
        press("Keep exploring", "resume");
        press("New game", "newgame");
        press("Main menu", "title");
        press("Save and quit", "quit");
        break;
    case GameScreen::GameOver:
        title(g.state.thirst <= 0.f ? "You died of thirst" : "You died of hunger");
        ImGui::TextWrapped("The ship will pass, and nobody will light the lamp.");
        ImGui::Spacing();
        press("Try again", "retry");
        press("Save and quit", "quit");
        break;
    case GameScreen::Inventory:
        drawGameInventory();
        break;
    case GameScreen::Missions:
        drawGameMissions();
        break;
    case GameScreen::Rest:
        title("Too early");
        ImGui::TextWrapped("A lamp is wasted in daylight: no ship would see it. Wait for "
                           "dusk.");
        ImGui::Spacing();
        press("Rest until dusk", "rest");
        press("Not now", "close");
        break;
    case GameScreen::Playing: break;
    }
    ImGui::End();
}

// The bag: what you carry, the tools (tap one to take it in hand), and the
// actions that have no key on a phone (drink, eat, the torch). Mouse or touch.
void App::drawGameInventory()
{
    GameRuntime& g = m_game;
    const float fs = ImGui::GetFontSize();
    const auto act = [&](const char* label, const std::string& action, bool on = true,
                         ImVec2 size = ImVec2(0.f, 0.f)) {
        if (!on)
            ImGui::BeginDisabled();
        const bool hit = ImGui::Button(label, size);
        if (!on)
            ImGui::EndDisabled();
        if (hit) {
            g.audio.play("click");
            gameMenu(action);
        }
    };
    ImGui::PushStyleColor(ImGuiCol_Text, kGold);
    ImGui::TextUnformatted("Bag");
    ImGui::PopStyleColor();
    ImGui::Separator();

    ImGui::TextUnformatted("In your hands");
    const std::vector<std::string> tools = g.state.tools(g.data);
    if (tools.empty())
        ImGui::TextDisabled("No tools yet.");
    for (size_t i = 0; i < tools.size(); ++i) {
        const vf::game::ItemDef* item = g.data.item(tools[i]);
        const bool held = tools[i] == g.state.equipped;
        if (held) {
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(120, 90, 24, 255));
            ImGui::PushStyleColor(ImGuiCol_Text, kGold);
        }
        const std::string label = std::to_string(i + 1) + "  " +
                                  (item ? item->toolName : tools[i]) +
                                  (held ? "   (in hand)" : "");
        if (ImGui::Button(label.c_str(), ImVec2(-1.f, fs * 2.0f))) {
            g.audio.play("click");
            gameMenu("equip " + tools[i]);
        }
        if (held)
            ImGui::PopStyleColor(2);
    }
    ImGui::Spacing();
    ImGui::TextUnformatted("You carry");
    bool any = false;
    for (const std::string& id : g.state.inventory) {
        const vf::game::ItemDef* item = g.data.item(id);
        if (!item || !item->tool.empty())
            continue;
        any = true;
        ImGui::BulletText("%s%s", item->name.c_str(),
                          id == "bottle" && g.state.bottleFull ? " (full)" : "");
    }
    if (g.state.can("pick") && !g.data.quarry.mats.empty()) {
        any = true;
        ImGui::BulletText("Stones  %d / %d", g.state.stones, g.data.quarry.need);
    }
    if (g.data.chop.enabled && g.state.can(g.data.chop.ability)) {
        any = true;
        ImGui::BulletText("Logs  %d / %d", g.state.wood, g.data.chop.need);
    }
    if (g.state.fireBurns())
        ImGui::BulletText("The fire burns for %d more minutes",
                          int(std::ceil(g.state.fireLeft / 60.f)));
    if (!any)
        ImGui::TextDisabled("Nothing yet.");

    ImGui::Spacing();
    bool meal = false;
    for (const std::string& id : g.state.inventory)
        if (const vf::game::ItemDef* item = g.data.item(id); item && item->meal)
            meal = true;
    act("Drink", "drink", g.state.bottleFull);
    ImGui::SameLine();
    act("Eat", "eat", meal);
    if (g.state.can("torch")) {
        ImGui::SameLine();
        act(g.state.torchOn ? "Put out the torch" : "Light the torch", "torch");
    }
    ImGui::Spacing();
    ImGui::Separator();
    act("Mission book  (J)", "missions", true, ImVec2(-1.f, fs * 1.8f));
    act("Close  (I)", "close", true, ImVec2(-1.f, fs * 1.8f));
}

// The mission book: the missions that have been opened, the steps done and the
// one to do now. A tap on "Follow" puts a mission's step first on the screen.
void App::drawGameMissions()
{
    GameRuntime& g = m_game;
    const float fs = ImGui::GetFontSize();
    ImGui::PushStyleColor(ImGuiCol_Text, kGold);
    ImGui::TextUnformatted("Mission book");
    ImGui::PopStyleColor();
    ImGui::Separator();
    const std::string followed = g.state.trackedMission(g.data);
    bool any = false;
    for (const vf::game::MissionDef& m : g.data.missions) {
        if (!g.state.missionOpen(g.data, m))
            continue;
        any = true;
        const bool done = g.state.missionDone(g.data, m);
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, done ? kDim : kGold);
        ImGui::TextWrapped("%s%s", m.title.c_str(), done ? "   (done)" : "");
        ImGui::PopStyleColor();
        if (!m.text.empty())
            ImGui::TextWrapped("%s", m.text.c_str());
        const int now = g.state.missionStep(g.data, m.id);
        for (size_t i = 0; i < g.data.objectives.size(); ++i) {
            const vf::game::ObjectiveDef& o = g.data.objectives[i];
            if (o.mission != m.id || int(i) > now)
                continue; // the steps still to come are not known yet
            const bool stepDone = g.state.has(o.until);
            ImGui::PushStyleColor(ImGuiCol_Text, stepDone ? kDim : kInk);
            ImGui::TextWrapped("%s %s", stepDone ? "[x]" : "[ ]", o.text.c_str());
            ImGui::PopStyleColor();
        }
        if (!done && m.id != followed) {
            const std::string label = "Follow this mission##" + m.id;
            if (ImGui::Button(label.c_str(), ImVec2(-1.f, fs * 1.8f))) {
                g.audio.play("click");
                gameMenu("track " + m.id);
            }
        } else if (!done) {
            ImGui::TextDisabled("Shown on the screen");
        }
        ImGui::Separator();
    }
    if (!any)
        ImGui::TextDisabled("No missions yet.");
    ImGui::Spacing();
    if (ImGui::Button("Close  (J)", ImVec2(-1.f, fs * 1.8f))) {
        g.audio.play("click");
        gameMenu("close");
    }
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
                     Row { "grassShadows", "Grass shadows" }, Row { "taa", "Smooth edges (TAA)" },
                     Row { "fog", "Mist" }, Row { "motionBlur", "Motion blur" },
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
    g.showPage.clear(); // asked for once
    ImGui::EndTabBar();
    ImGui::PopStyleVar(2);
}

} // namespace app
} // namespace vf
