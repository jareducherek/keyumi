// One scale for everything drawn over the arena: the HUD, menus, panels, and
// lobbies are laid out for a 1280 by 720 window and drawn larger on a larger
// one, so they read the same from a laptop to a 4K screen. The arena is not
// scaled this way; it fits the window itself.
//
// Code drawing UI asks ui_width() and ui_height() for the space it has, and
// ui_mouse() for the pointer, between begin_ui() and end_ui().

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "controls.hpp"
#include "list_view.hpp"
#include "raylib.h"

namespace keyumi::client {

// The player's multiplier on top of the window's own scale, 0.5 to 2.
void set_ui_preference(float scale);
float ui_preference();
// The scale this frame: the window over 1280 by 720, never below 1, times
// the preference, in quarter steps so the pixel font stays crisp.
float ui_scale();
int ui_width();
int ui_height();
Vector2 ui_mouse();

void begin_ui();
void end_ui();

// The game's pixel font, from assets/sprites/font.png, drawn at whole
// multiples of its size; nullptr without one, when text is raylib's own.
void set_pixel_font(const Font* font);
const Font* pixel_font();

// A list's input this frame: the menu keys up and down (or left and right,
// for a row of choices side by side), the wheel, and the row under the
// pointer, found from `box`, the box of each place on screen.
ListInput list_input(const MenuInput& nav, const ListView& list, const std::function<Rectangle(int)>& box,
                     bool across = false);

// ---- The interface's type --------------------------------------------------
//
// Every line of interface text is drawn in one of a few sizes, each a whole
// number of display pixels to a pixel of the pixel font, so it stays crisp
// at any interface size on any screen. Each size aims at a height in the
// interface's units and takes the nearest whole step to it that does not run
// much over: on a Retina screen at 1280 by 720 the steps are 4.5 units
// apart, at 1920 by 1080 on an ordinary one 6. Without the font, text is
// raylib's own at sizes near the same heights.
enum class Type : std::uint8_t {
    Caption,  // a row's detail, a column's heading, small print: about 13
    Body,     // key hints, the status line, a table's text: about 18
    Label,    // a row to choose, a button: about 22
    Heading,  // a panel's title, a clock, a mission's name: about 31
    Title,    // a screen's title, a banner over the arena: about 54
};

void draw_text(const std::string& text, int x, int y, Type type, Color color);
// `grow` scales the size for text that pops in, by whole pixels of the font
// still, so it stays crisp as it grows and settles.
void draw_text(const std::string& text, Vector2 at, Type type, Color color, float grow = 1.0f);
int text_width(const std::string& text, Type type, float grow = 1.0f);
// The height a line takes, in the units it is drawn in.
int text_height(Type type);
// `text` cut short with "..." to fit `width`.
std::string fit_text(const std::string& text, Type type, int width);
// The boxes of the "<" and ">" around `text` drawn at x in `type`, within
// the row at (box_y, box_height): what a click on an arrow hits, and what
// hovering one lights. Left is first.
std::array<Rectangle, 2> arrow_boxes(float x, float box_y, float box_height, const std::string& text, Type type);
// -1 for the left arrow under the pointer, 1 for the right, 0 for neither.
int arrow_pointed(float x, float box_y, float box_height, const std::string& text, Type type);
// Draws "<  text  >" with its text at (x, text_y), an arrow lit in the
// accent while pointed at.
void draw_arrow_text(float x, int text_y, float box_y, float box_height, const std::string& text, Type type, Color ink);
// Lines of `text` wrapped to `width`.
std::vector<std::string> wrap_text(const std::string& text, Type type, int width);

// ---- One look for every screen ----------------------------------------------
//
// Menus, panels, lobbies, browsers, and results draw their frames, rows,
// and lines of text through these, so a choice looks and is highlighted the
// same way everywhere.

namespace style {

// Text, from the brightest to the faintest.
inline constexpr Color kBright{245, 245, 245, 255};   // titles, names, the values in a table
inline constexpr Color kText{236, 238, 242, 255};
inline constexpr Color kSoft{200, 205, 215, 255};     // a heading over a column, a notice
inline constexpr Color kDim{140, 148, 165, 255};      // details and captions
inline constexpr Color kFaint{110, 116, 132, 255};    // key hints, small print
inline constexpr Color kDisabled{96, 100, 112, 255};
// What text says about something.
inline constexpr Color kAccent{238, 196, 108, 255};   // the selection, and anything won or gained
inline constexpr Color kStatus{224, 206, 150, 255};   // the status line
inline constexpr Color kWarn{235, 120, 105, 255};     // something wrong, or about to be lost
inline constexpr Color kGood{110, 220, 120, 255};     // ready, ahead, beaten
inline constexpr Color kPlace{150, 200, 140, 255};    // where something is used or found
// Marks down a row's left edge, by what the row is.
inline constexpr Color kMarkSetup{150, 190, 110, 255};
inline constexpr Color kMarkYou{110, 140, 190, 255};
inline constexpr Color kMarkHost{90, 170, 120, 255};
inline constexpr Color kMarkAddress{90, 120, 170, 255};
inline constexpr Color kMarkEmpty{60, 64, 75, 255};
// Surfaces.
inline constexpr Color kRow{20, 23, 31, 226};
inline constexpr Color kRowSelected{40, 46, 62, 244};
inline constexpr Color kRowStrong{32, 40, 30, 236};   // a row that sets something, like the mode
inline constexpr Color kRowTaken{30, 36, 50, 235};    // a seat someone has
inline constexpr Color kRowOpen{18, 20, 27, 210};     // a seat waiting for someone
inline constexpr Color kCard{12, 14, 19, 225};        // a card over the arena
inline constexpr Color kPanel{14, 16, 22, 242};
inline constexpr Color kSidebar{12, 13, 18, 235};     // a panel down the side of a tool
inline constexpr Color kEdge{62, 68, 86, 255};
inline constexpr Color kTrack{40, 44, 56, 255};       // a bar's empty part
inline constexpr Color kShadow{0, 0, 0, 160};         // under a banner's letters
inline constexpr Color kBackdrop{14, 15, 20, 255};    // behind a tool with no arena
inline constexpr Color kScrim{0, 0, 0, 170};          // across the screen behind a count or a warning
inline constexpr Color kStripe{255, 255, 255, 6};     // every other row of a table

// `color` at `alpha`, for a token laid over something faintly.
constexpr Color alpha(Color color, unsigned char alpha) { return Color{color.r, color.g, color.b, alpha}; }

// The veil over the arena behind a screen, from 0 (none) to 255.
void veil(unsigned char alpha);
// A dark band across the screen that fades in at its edges, ruled in gold
// that fades out toward the sides.
void band(int top, int height, unsigned char alpha);
// A panel: a shadow, a fill, and an edge.
void frame(Rectangle box);
// A row to choose: selected rows get a lighter fill, an accent edge, and an
// accent bar down the left.
void row(Rectangle box, bool selected, bool enabled = true, Color fill = kRow);
// Text centred across the screen.
void centered(const std::string& text, int y, Type type, Color color);
// A screen's title, the status line, and the key hints, in their usual
// places. The status line sits over the hints, `hint_lines` of them, and
// when given a column, at its left rather than centred.
void title(const std::string& text, int y = 40);
void status(const std::string& text, int hint_lines = 1, const Rectangle* column = nullptr);
void hints(const std::string& text);

}  // namespace style

}  // namespace keyumi::client
