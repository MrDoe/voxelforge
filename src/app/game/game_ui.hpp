#pragma once
// The look of the game's own interface: a dark-wood and parchment fantasy style with
// gold trim, serif type, drawn icons and slot grids. Everything is sized from one unit
// (the screen height over 1080), so the HUD and the menus scale together on a phone,
// a laptop and a television. The editor keeps its own dense theme; this is for game mode.
#include <imgui.h>

#include <string>

namespace vf::app::gameui {

struct Fonts {
    ImFont* body = nullptr;  // Noto Serif, baked at kBodyPx
    ImFont* bold = nullptr;  // Noto Serif Bold, baked at kBodyPx
    ImFont* title = nullptr; // Noto Serif Display Bold, baked at kTitlePx
};
inline constexpr float kBodyPx = 28.f;
inline constexpr float kTitlePx = 48.f;
Fonts& fonts();
ImFont* body();
ImFont* bold();
ImFont* title();

// The palette.
inline constexpr ImU32 kInk = IM_COL32(244, 236, 220, 255);      // cream text on wood
inline constexpr ImU32 kDim = IM_COL32(190, 176, 150, 255);
inline constexpr ImU32 kGold = IM_COL32(236, 190, 92, 255);
inline constexpr ImU32 kGoldDeep = IM_COL32(150, 108, 44, 255);
inline constexpr ImU32 kWood = IM_COL32(34, 24, 17, 238);
inline constexpr ImU32 kWoodLight = IM_COL32(58, 41, 28, 240);
inline constexpr ImU32 kParchment = IM_COL32(226, 210, 172, 252);
inline constexpr ImU32 kParchmentDark = IM_COL32(190, 166, 120, 255);
inline constexpr ImU32 kPaperInk = IM_COL32(58, 38, 22, 255);    // brown ink on parchment
inline constexpr ImU32 kPaperDim = IM_COL32(122, 98, 66, 255);
inline constexpr ImU32 kDanger = IM_COL32(214, 70, 58, 255);
inline constexpr ImU32 kWater = IM_COL32(88, 168, 226, 255);
inline constexpr ImU32 kFood = IM_COL32(226, 150, 62, 255);
inline constexpr ImU32 kGreen = IM_COL32(112, 168, 84, 255);

// One unit scales everything: 1 at 1080 px of screen height.
float unit(ImVec2 screen);
// The body text size in pixels at that unit (18 px at 1080 is the PC minimum).
inline float textSize(float u) { return 22.f * u; }

// ---- icons -----------------------------------------------------------------
enum class Icon {
    None, Spade, Pickaxe, Axe, Torch, Bottle, BottleFull, Droplet, Food, Stone, Log, Rope,
    Coconut, Corn, Carrot, Cabbage, Herb, Book, Key, Compass, Bag, Fire, Note, Cassette,
    Can, Cog, Gem, Bubbles
};
Icon iconNamed(const std::string& name);
// An icon in the square of `size` about `centre`.
void icon(ImDrawList* dl, Icon ic, ImVec2 centre, float size);

// ---- text ------------------------------------------------------------------
ImVec2 measure(ImFont* font, float size, const std::string& s, float wrap = 0.f);
// With a soft shadow so it reads over the world. Returns the size.
ImVec2 text(ImDrawList* dl, ImFont* font, float size, ImVec2 at, ImU32 col, const std::string& s,
            float wrap = 0.f, bool shadow = true);
ImVec2 textCentred(ImDrawList* dl, ImFont* font, float size, ImVec2 centre, ImU32 col,
                   const std::string& s, bool shadow = true);

// ---- frames ----------------------------------------------------------------
enum class Surface { Wood, Parchment, Plate };
void panel(ImDrawList* dl, ImVec2 a, ImVec2 b, float u, Surface surface = Surface::Wood);
// A line with a diamond in the middle.
void ornament(ImDrawList* dl, ImVec2 centre, float width, float u, bool onPaper = false);
void keycap(ImDrawList* dl, ImVec2 centre, const std::string& key, float size);
// A slot: the inset square tools and things sit in.
void slot(ImDrawList* dl, ImVec2 a, ImVec2 b, float u, bool selected, bool hovered);
// A meter with an icon in a round frame at its left. `danger` pulses and shows a mark.
void meter(ImDrawList* dl, ImVec2 a, ImVec2 b, float level, ImU32 fill, Icon ic, bool danger,
           float time, float u);

// ---- menu windows ----------------------------------------------------------
// Begins a centred window with a wood panel, a title and the themed widgets. Draw the
// content, then call endMenu().
// `paper` makes it a sheet of parchment with dark ink (the note, the mission book).
bool beginMenu(const char* id, ImVec2 screen, float width, const std::string& title, float u,
               bool paper = false, float titleScale = 1.f);
void endMenu(float u);
// A plaque button as wide as the window (or `width`); focus ring for keyboard and pad.
bool button(const char* label, float u, Icon ic = Icon::None, float width = 0.f,
            bool enabled = true, bool emphasised = false);
// Gives keyboard/pad focus to the next widget when its window has just opened.
void focusOnOpen();

} // namespace vf::app::gameui
