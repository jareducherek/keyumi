#include "ui.hpp"

#include <algorithm>
#include <cmath>

#include "view.hpp"
#include "wrap.hpp"

namespace keyumi::client {
namespace {

float preference = 1.0f;
const Font* font = nullptr;
// Between begin_ui and end_ui, where text is drawn in the interface's units.
bool in_ui = false;

// Display pixels to a unit of what is being drawn: the interface's in it,
// the window's points outside.
float text_scale() { return in_ui ? ui_scale() * display_density() : display_density(); }

// Each size's height, in interface units, and raylib's own font's size near it.
struct TypeSize {
    float height;
    int fallback;
};
constexpr TypeSize kTypeSizes[] = {{13.5f, 13}, {18.0f, 17}, {22.5f, 22}, {31.5f, 32}, {54.0f, 54}};

const TypeSize& size_of(Type type) { return kTypeSizes[static_cast<int>(type)]; }

// Display pixels to a pixel of the font: the whole number nearest the size's
// height, rounding a quarter step down rather than running over, and then
// grown by whole pixels for text that pops in.
int font_unit(Type type, float grow = 1.0f) {
    const float pixels = size_of(type).height * text_scale() / static_cast<float>(font->baseSize);
    const int unit = std::max(1, static_cast<int>(std::floor(pixels + 0.25f)));
    return grow == 1.0f ? unit : std::max(1, static_cast<int>(std::lround(static_cast<float>(unit) * grow)));
}

}  // namespace

void draw_text(const std::string& text, Vector2 at, Type type, Color color, float grow) {
    if (font == nullptr) {
        const int size = std::max(1, static_cast<int>(static_cast<float>(size_of(type).fallback) * grow));
        DrawText(text.c_str(), static_cast<int>(at.x), static_cast<int>(at.y), size, color);
        return;
    }
    const float scale = text_scale();
    const float unit = static_cast<float>(font_unit(type, grow)) / scale;
    // On whole display pixels, so every pixel of the font is a whole square of them.
    const Vector2 snapped{std::round(at.x * scale) / scale, std::round(at.y * scale) / scale};
    DrawTextEx(*font, text.c_str(), snapped, unit * static_cast<float>(font->baseSize), unit, color);
}

void draw_text(const std::string& text, int x, int y, Type type, Color color) {
    draw_text(text, Vector2{static_cast<float>(x), static_cast<float>(y)}, type, color);
}

int text_width(const std::string& text, Type type, float grow) {
    if (font == nullptr) {
        return MeasureText(text.c_str(), std::max(1, static_cast<int>(static_cast<float>(size_of(type).fallback) * grow)));
    }
    const float unit = static_cast<float>(font_unit(type, grow)) / text_scale();
    const Vector2 extent = MeasureTextEx(*font, text.c_str(), unit * static_cast<float>(font->baseSize), unit);
    return static_cast<int>(std::ceil(extent.x));
}

int text_height(Type type) {
    if (font == nullptr) return size_of(type).fallback;
    return static_cast<int>(std::ceil(static_cast<float>(font_unit(type) * font->baseSize) / text_scale()));
}

void set_pixel_font(const Font* given) { font = given; }
const Font* pixel_font() { return font; }

void set_ui_preference(float scale) { preference = std::clamp(scale, 0.5f, 2.0f); }
float ui_preference() { return preference; }

float ui_scale() {
    const float fit = std::min(static_cast<float>(GetScreenWidth()) / 1280.0f, static_cast<float>(GetScreenHeight()) / 720.0f);
    const float scale = std::max(fit, 1.0f) * preference;
    return std::max(0.5f, std::floor(scale * 4.0f) / 4.0f);
}

int ui_width() { return static_cast<int>(static_cast<float>(GetScreenWidth()) / ui_scale()); }
int ui_height() { return static_cast<int>(static_cast<float>(GetScreenHeight()) / ui_scale()); }

Vector2 ui_mouse() {
    const Vector2 mouse = GetMousePosition();
    const float scale = ui_scale();
    return Vector2{mouse.x / scale, mouse.y / scale};
}

void begin_ui() {
    // raylib's camera replaces the scale it draws a Retina screen's points
    // to its pixels with, so the camera carries that scale too.
    Camera2D camera{};
    camera.zoom = ui_scale() * display_density();
    in_ui = true;
    BeginMode2D(camera);
}

void end_ui() {
    EndMode2D();
    in_ui = false;
}

std::string fit_text(const std::string& text, Type type, int width) {
    if (text_width(text, type) <= width) return text;
    // The longest start that fits with the dots after it, found by halving,
    // since a longer start is never narrower.
    std::size_t fits = 0;
    std::size_t lo = 0;
    std::size_t hi = text.size();
    std::string tried;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo + 1) / 2;
        tried.assign(text, 0, mid);
        tried += "...";
        if (text_width(tried, type) <= width) {
            fits = mid;
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return text.substr(0, fits) + "...";
}

std::array<Rectangle, 2> arrow_boxes(float x, float y, float height, const std::string& text, Type type) {
    const float gap = static_cast<float>(text_width("  ", type));
    const float left_width = static_cast<float>(text_width("<", type));
    const float right_x = x + left_width + gap + static_cast<float>(text_width(text, type)) + gap;
    return {Rectangle{x - 6.0f, y, left_width + 12.0f, height},
            Rectangle{right_x - 6.0f, y, static_cast<float>(text_width(">", type)) + 12.0f, height}};
}

int arrow_pointed(float x, float y, float height, const std::string& text, Type type) {
    const std::array<Rectangle, 2> boxes = arrow_boxes(x, y, height, text, type);
    if (CheckCollisionPointRec(ui_mouse(), boxes[0])) return -1;
    if (CheckCollisionPointRec(ui_mouse(), boxes[1])) return 1;
    return 0;
}

void draw_arrow_text(float x, int text_y, float box_y, float box_height, const std::string& text, Type type, Color ink) {
    const std::array<Rectangle, 2> boxes = arrow_boxes(x, box_y, box_height, text, type);
    const int pointed = arrow_pointed(x, box_y, box_height, text, type);
    const float gap = static_cast<float>(text_width("  ", type));
    if (pointed != 0) {
        const Rectangle& lit = boxes[pointed < 0 ? 0 : 1];
        DrawRectangleRec(lit, style::alpha(style::kAccent, 45));
    }
    draw_text("<", static_cast<int>(x), text_y, type, pointed < 0 ? style::kAccent : ink);
    const float text_x = x + static_cast<float>(text_width("<", type)) + gap;
    draw_text(text, static_cast<int>(text_x), text_y, type, ink);
    draw_text(">", static_cast<int>(text_x + static_cast<float>(text_width(text, type)) + gap), text_y, type,
              pointed > 0 ? style::kAccent : ink);
}

std::vector<std::string> wrap_text(const std::string& text, Type type, int width) {
    return wrap_words(text, width, [type](const std::string& line) { return text_width(line, type); });
}

ListInput list_input(const MenuInput& nav, const ListView& list, const std::function<Rectangle(int)>& box, bool across) {
    ListInput input;
    const bool back = across ? nav.left : nav.up;
    const bool on = across ? nav.right : nav.down;
    input.step = (on ? 1 : 0) - (back ? 1 : 0);
    input.confirm = nav.confirm;
    const float wheel = GetMouseWheelMove();
    input.wheel = wheel > 0.0f ? 1 : wheel < 0.0f ? -1 : 0;
    const Vector2 mouse = ui_mouse();
    const Vector2 moved = GetMouseDelta();
    input.pointer_moved = moved.x != 0.0f || moved.y != 0.0f;
    for (int place = 0; place < list.shown(); ++place) {
        if (CheckCollisionPointRec(mouse, box(place))) input.pointed = list.row_at(place);
    }
    input.clicked = input.pointed >= 0 && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    return input;
}

namespace style {

void veil(unsigned char alpha) {
    const int width = ui_width();
    const int height = ui_height();
    const Color base{8, 9, 12, alpha};
    DrawRectangle(0, 0, width, height, base);
    const unsigned char deep = static_cast<unsigned char>(std::min(255, (255 - alpha) * 3 / 5));
    const Color edge{8, 9, 12, deep};
    const Color clear{8, 9, 12, 0};
    const int band = height / 4;
    DrawRectangleGradientV(0, 0, width, band, edge, clear);
    DrawRectangleGradientV(0, height - band, width, band, clear, edge);
    DrawRectangleGradientH(0, 0, width / 6, height, edge, clear);
    DrawRectangleGradientH(width - width / 6, 0, width / 6, height, clear, edge);
}

void band(int top, int height, unsigned char alpha) {
    const int width = ui_width();
    constexpr int kFeather = 14;
    const Color dark{0, 0, 0, alpha};
    const Color none{0, 0, 0, 0};
    DrawRectangleGradientV(0, top - kFeather, width, kFeather, none, dark);
    DrawRectangle(0, top, width, height, dark);
    DrawRectangleGradientV(0, top + height, width, kFeather, dark, none);
    const Color gold{kAccent.r, kAccent.g, kAccent.b, 150};
    const Color clear{kAccent.r, kAccent.g, kAccent.b, 0};
    for (const int rule : {top + 2, top + height - 4}) {
        DrawRectangleGradientH(0, rule, width / 2, 2, clear, gold);
        DrawRectangleGradientH(width / 2, rule, width - width / 2, 2, gold, clear);
    }
}

void frame(Rectangle box) {
    DrawRectangleRec(Rectangle{box.x + 4.0f, box.y + 5.0f, box.width, box.height}, Color{0, 0, 0, 110});
    DrawRectangleRec(box, kPanel);
    DrawRectangleLinesEx(box, 1.0f, kEdge);
}

void row(Rectangle box, bool selected, bool enabled, Color fill) {
    const int x = static_cast<int>(box.x);
    const int y = static_cast<int>(box.y);
    const int w = static_cast<int>(box.width);
    const int h = static_cast<int>(box.height);
    if (!selected) {
        // A faint lit top and a shadowed bottom, so a row sits on the screen.
        DrawRectangleRec(box, fill);
        DrawRectangle(x, y, w, 1, Color{255, 255, 255, 12});
        DrawRectangle(x, y + h - 1, w, 1, Color{0, 0, 0, 70});
        return;
    }
    // The selection: warm light from the left fading across the row, an
    // accent bar, and an outline that breathes slowly.
    const Color accent = enabled ? kAccent : kDisabled;
    DrawRectangleRec(box, kRowSelected);
    DrawRectangleGradientH(x, y, w * 2 / 3, h, Color{accent.r, accent.g, accent.b, 46}, Color{accent.r, accent.g, accent.b, 0});
    DrawRectangle(x, y, w, 1, Color{255, 255, 255, 30});
    const float breath = 0.75f + 0.25f * std::sin(static_cast<float>(GetTime()) * 3.0f);
    DrawRectangleLinesEx(box, 2.0f, Color{accent.r, accent.g, accent.b, static_cast<unsigned char>(255.0f * breath)});
    DrawRectangleRec(Rectangle{box.x, box.y, 5.0f, box.height}, accent);
    DrawRectangleRec(Rectangle{box.x + 5.0f, box.y, 2.0f, box.height}, Color{accent.r, accent.g, accent.b, 90});
}

void centered(const std::string& text, int y, Type type, Color color) {
    draw_text(text, ui_width() / 2 - text_width(text, type) / 2, y, type, color);
}

void title(const std::string& text, int y) { centered(text, y, Type::Title, kBright); }

void status(const std::string& text, int hint_lines, const Rectangle* column) {
    if (text.empty()) return;
    const int y = ui_height() - 70 - 26 * (std::max(hint_lines, 1) - 1);
    if (column != nullptr) {
        draw_text(fit_text(text, Type::Body, static_cast<int>(column->width)), static_cast<int>(column->x), y, Type::Body,
                  kStatus);
        return;
    }
    centered(fit_text(text, Type::Body, ui_width() - 40), y, Type::Body, kStatus);
}

void hints(const std::string& text) { centered(text, ui_height() - 40, Type::Body, kFaint); }

}  // namespace style

}  // namespace keyumi::client
