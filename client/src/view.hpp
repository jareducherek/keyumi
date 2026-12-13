// Mapping between world units and screen pixels.
//
// The simulation knows nothing about pixels; this is the only place the two
// coordinate systems meet. World space has its origin at the arena center with
// +y pointing up, so the y axis flips on the way to the screen.

#pragma once

#include <cmath>

#include "keyumi/config.hpp"
#include "keyumi/fixed.hpp"
#include "raylib.h"

namespace keyumi::client {

// The art is drawn at 14 pixels to a world unit.
inline constexpr float kArtPixels = 14.0f;

// The display's own pixels to one unit of window coordinates: 2 on a Retina
// screen, where raylib's coordinates stay in points, and 1 elsewhere.
float display_density();

struct View {
    float pixels_per_unit = 40.0f;
    float origin_x = 0.0f;
    float origin_y = 0.0f;
    // Positions land on whole pixels. Set where a pixel is an art pixel (the
    // scene's own texture), so whatever moves, moves on the art's grid.
    bool snap = false;

    // Bands along the window's edges the arena keeps clear of, in window
    // units: the HUD's across the top and along the bottom.
    struct Bands {
        float top = 0.0f;
        float bottom = 0.0f;
        float side = 0.0f;
    };

    // Fits the arena into the window with a margin around it, which tightens
    // to two fifths of itself before settling for a smaller multiple of the
    // art's scale (for a backdrop, where nothing is drawn over the edges).
    static View fit(const GameConfig& config, int screen_width, int screen_height, float margin_px);
    // Fits the arena between `bands`, as large as it goes at a whole multiple
    // of the art's scale in display pixels, and centred in the room left.
    static View fit(const GameConfig& config, int screen_width, int screen_height, const Bands& bands);

    [[nodiscard]] Vector2 to_screen(const Vec2& world) const {
        const float x = fx_to_float(world.x) * pixels_per_unit;
        const float y = fx_to_float(world.y) * pixels_per_unit;
        if (snap) return Vector2{origin_x + std::floor(x + 0.5f), origin_y - std::floor(y + 0.5f)};
        return Vector2{origin_x + x, origin_y - y};
    }

    [[nodiscard]] Vec2 to_world(Vector2 screen) const {
        return Vec2(fx_from_double(static_cast<double>((screen.x - origin_x) / pixels_per_unit)),
                    fx_from_double(static_cast<double>((origin_y - screen.y) / pixels_per_unit)));
    }

    [[nodiscard]] float to_pixels(fx length) const { return fx_to_float(length) * pixels_per_unit; }

    // Screen pixels to one art pixel at this view's scale.
    [[nodiscard]] float art_pixel() const { return pixels_per_unit / kArtPixels; }
};

}  // namespace keyumi::client
