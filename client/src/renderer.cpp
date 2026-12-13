#include "renderer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <utility>
#include <vector>
#include <cstdio>

#include "keyumi/brains.hpp"
#include "keyumi/simulation.hpp"
#include "rlgl.h"
#include "sprites.hpp"
#include "theme.hpp"
#include "run_log.hpp"
#include "ui.hpp"
#include "vfx.hpp"

namespace keyumi::client {
namespace {

constexpr Color kBackground = Color{18, 20, 26, 255};
constexpr Color kArenaFill = Color{28, 32, 42, 255};
constexpr Color kArenaEdge = Color{72, 82, 104, 255};
constexpr Color kSeam = Color{108, 138, 190, 255};
constexpr Color kGrid = Color{38, 43, 56, 255};
constexpr Color kDebug = Color{120, 255, 180, 255};
constexpr Color kPlatform = Color{150, 160, 185, 255};
constexpr Color kDim = style::kDim;
constexpr Color kWorldShift = Color{170, 200, 255, 255};

constexpr float kPi = 3.14159265f;

// World angles run counter-clockwise from +x; raylib's arc angles run
// clockwise because screen y points down, so the sign flips on the way out.
float to_screen_degrees(angle_t angle) { return -static_cast<float>(angle) * (360.0f / 65536.0f); }

// One copy of what is in the arena, shifted by whole arenas across the
// wrapping edges so that something on a seam shows on both sides of it. Copy
// (0, 0) is the arena itself, where everything is drawn; any other is drawn
// only where it could show inside the arena, which for most things on most
// frames is nowhere.
struct Copy {
    float dx = 0.0f;  // world units
    float dy = 0.0f;
    float half_width = 0.0f;
    float half_height = 0.0f;
    bool everything = true;
    // A little over every reach, for positions rounded to whole pixels, the
    // scissor's rounding of the arena's edges, and lines a few pixels wide.
    float slack = 0.25f;

    // Whether anything drawn within `reach` world units of (x, y) could show.
    [[nodiscard]] bool shows(float x, float y, float reach) const {
        if (everything) return true;
        reach += slack;
        x += dx;
        y += dy;
        return x + reach > -half_width && x - reach < half_width && y + reach > -half_height && y - reach < half_height;
    }
    [[nodiscard]] bool shows(const Vec2& at, float reach) const {
        return shows(fx_to_float(at.x), fx_to_float(at.y), reach);
    }
    // The same for a box `half` either side of `center`, and `margin` round it.
    [[nodiscard]] bool shows_box(const Vec2& center, float half_x, float half_y, float margin) const {
        if (everything) return true;
        const float x = fx_to_float(center.x) + dx;
        const float y = fx_to_float(center.y) + dy;
        margin += slack;
        return x + half_x + margin > -half_width && x - half_x - margin < half_width &&
               y + half_y + margin > -half_height && y - half_y - margin < half_height;
    }
};

Color fade(Color color, float alpha) {
    color.a = static_cast<unsigned char>(255.0f * alpha);
    return color;
}

// raylib fills a triangle only with its corners in one winding and culls
// the other, so both are drawn and whichever is wrong for these corners
// draws nothing.
void fill_triangle(Vector2 a, Vector2 b, Vector2 c, Color color) {
    DrawTriangle(a, b, c, color);
    DrawTriangle(a, c, b, color);
}

void draw_health_bar(Vector2 center, float lift, float fraction, Color color) {
    const float width = 56.0f;
    const float height = 6.0f;
    const float top = center.y - lift - 22.0f;
    const float left = center.x - width / 2.0f;

    DrawRectangle(static_cast<int>(left), static_cast<int>(top), static_cast<int>(width),
                  static_cast<int>(height), Color{10, 12, 16, 220});
    DrawRectangle(static_cast<int>(left), static_cast<int>(top), static_cast<int>(width * std::clamp(fraction, 0.0f, 1.0f)),
                  static_cast<int>(height), color);
    DrawRectangleLines(static_cast<int>(left), static_cast<int>(top), static_cast<int>(width),
                       static_cast<int>(height), kArenaEdge);
}

void draw_player_bar(const PlayerState& player, const PlayerRules& rules, const View& view, int seat) {
    if (player.present == 0 || player.alive == 0) return;
    const Vector2 center = view.to_screen(player.position);
    const float lift = view.to_pixels(shape_extent(rules.body(), 1));
    // Under one-hit rules there is no health to show.
    if (rules.max_hp > 1) {
        const float fraction = static_cast<float>(player.hp) / static_cast<float>(rules.max_hp);
        draw_health_bar(center, lift, fraction, seat_color(seat));
    }
    if (presentation().seat_marks) {
        draw_seat_mark(Vector2{center.x - 36.0f, center.y - lift - 19.0f}, 11.0f, seat, seat_color(seat));
    }

    // Ammo pips sit just above the bar so both read at a glance.
    if (rules.has_bow == 0) return;
    const float top = center.y - lift - 22.0f;
    const float left = center.x - 28.0f;
    for (int i = 0; i < rules.bow_max_ammo && i < 8; ++i) {
        const float x = left + 4.0f + static_cast<float>(i) * 9.0f;
        const bool loaded = i < player.ammo;
        const Vector2 pip{x, top - 7.0f};
        DrawCircleV(pip, 3.0f, loaded ? Color{235, 220, 150, 255} : Color{70, 72, 80, 255});
        // The next arrow fills in as it comes back.
        if (i == player.ammo && rules.bow_regen > 0 && player.ammo_timer > 0) {
            const float filled = std::fmin(1.0f, static_cast<float>(player.ammo_timer) / static_cast<float>(rules.bow_regen));
            DrawCircleSector(pip, 3.0f, -90.0f, -90.0f + 360.0f * filled, 16, Color{170, 160, 115, 255});
        }
    }
}

Color lighter(Color color, float amount) {
    const auto channel = [amount](unsigned char value) {
        return static_cast<unsigned char>(static_cast<float>(value) + (255.0f - static_cast<float>(value)) * amount);
    };
    return Color{channel(color.r), channel(color.g), channel(color.b), color.a};
}

// The sword's hitbox outline, for F1: the sector the simulation tests.
void draw_sword_hitbox(const PlayerState& player, const PlayerRules& rules, const View& view) {
    if (player.sword_phase == SwordPhase::Idle) return;
    const float half_arc = static_cast<float>(rules.sword_arc) * (360.0f / 65536.0f) / 2.0f;
    const float facing = to_screen_degrees(player.sword_aim);
    DrawCircleSectorLines(view.to_screen(player.position), view.to_pixels(rules.sword_reach), facing - half_arc,
                          facing + half_arc, 32, kDebug);
}

// One arc of art pixels, as far out as the blade reaches and as wide as it
// swings, so what it shows is what it can hit: a faint line along it in the
// windup, firming as the swing nears; while it is live, the whole arc in
// white over the seat's colour with the hit area faint inside it and the
// blade a thicker band sweeping from the end nearer the sky; and in the
// recovery the arc thinning away.
void draw_sword(const PlayerState& player, const PlayerRules& rules, const View& view, int seat, bool debug) {
    if (player.sword_phase == SwordPhase::Idle) return;

    const float unit = view.art_pixel();
    const Vector2 center = view.to_screen(player.position);
    const float reach = view.to_pixels(rules.sword_reach);
    const float arc = static_cast<float>(rules.sword_arc) * (360.0f / 65536.0f);
    const float aim = static_cast<float>(player.sword_aim) * (360.0f / 65536.0f);
    // World degrees, counter-clockwise: the swing starts at the higher end.
    const float high = aim + arc / 2.0f;
    const float low = aim - arc / 2.0f;
    const bool downward = std::sin(high * kPi / 180.0f) >= std::sin(low * kPi / 180.0f);
    const float start = downward ? high : low;
    const float turn = downward ? -1.0f : 1.0f;
    const Color color = seat_color(seat);
    const auto phase_left = [&](std::int32_t length) {
        if (length <= 0) return 0.0f;
        return std::clamp(static_cast<float>(player.sword_timer) / static_cast<float>(length), 0.0f, 1.0f);
    };

    // The part of the arc from `from` to `to` of the swing (0 its start, 1
    // its end), `depth` art pixels in from the reach.
    const auto band = [&](float from, float to, float depth, Color shade) {
        from = std::fmax(from, 0.0f);
        to = std::fmin(to, 1.0f);
        if (to <= from) return;
        const float a = start + turn * arc * from;
        const float b = start + turn * arc * to;
        pixel_arc(center, reach - depth * unit, reach, std::fmin(a, b), std::fmax(a, b), shade, unit);
    };

    switch (player.sword_phase) {
        case SwordPhase::Startup: {
            const float near = 1.0f - phase_left(rules.sword_startup);
            band(0.0f, 1.0f, 1.0f, fade(color, near < 0.5f ? 0.3f : 0.55f));
            break;
        }
        case SwordPhase::Active: {
            const float sweep = 1.0f - phase_left(rules.sword_active);
            DrawCircleSector(center, reach - 3.0f * unit, -(aim + arc / 2.0f), -(aim - arc / 2.0f), 24,
                             fade(WHITE, 0.14f));
            band(0.0f, 1.0f, 3.0f, fade(color, 0.8f));
            band(sweep - 0.35f, sweep + 0.15f, 4.0f, lighter(color, 0.6f));
            band(0.0f, 1.0f, 1.0f, WHITE);
            break;
        }
        case SwordPhase::Recovery: {
            const float left = phase_left(rules.sword_recovery);
            if (left > 0.5f) band(0.0f, 1.0f, 2.0f, fade(color, 0.55f));
            band(0.0f, 1.0f, 1.0f, fade(lighter(color, 0.5f), left > 0.25f ? 0.7f : 0.35f));
            break;
        }
        case SwordPhase::Idle: break;
    }

    if (debug) draw_sword_hitbox(player, rules, view);
}

// Dash availability ring: filled when ready, draining while on cooldown.
void draw_dash_ring(const PlayerState& player, const PlayerRules& rules, Vector2 center, float radius, Color color,
                    float unit) {
    if (rules.has_dash == 0) return;
    const float total = static_cast<float>(rules.dash_duration + rules.dash_cooldown);
    const float ring = radius + 2.0f * unit;
    if (player.dash_lockout > 0 && total > 0.0f) {
        const float remaining = static_cast<float>(player.dash_lockout) / total;
        pixel_arc(center, ring - unit, ring, 90.0f - 360.0f * (1.0f - remaining), 90.0f, fade(color, 0.7f), unit);
    } else {
        pixel_circle(center, ring, fade(WHITE, 0.5f), unit);
    }
}

// Rings around the player for a held special arrow: one pip per charge, in
// the arrow kind's color, so an opponent can see a loaded explosive coming.
Color arrow_kind_color(ArrowKind kind) {
    switch (kind) {
        case ArrowKind::Ricochet: return Color{120, 230, 255, 255};
        case ArrowKind::Explosive: return Color{255, 150, 60, 255};
        case ArrowKind::Normal: break;
    }
    return Color{235, 220, 150, 255};
}

// A shield is a bubble around its bearer; once it pops, the bubble's ghost
// flickers out over the frames nothing can hit them.
constexpr Color kShieldColor{150, 220, 255, 255};

void draw_shield(const PlayerState& player, const PlayerRules& rules, Vector2 center, float radius,
                 const View& view, const RenderContext& context) {
    const float unit = view.art_pixel();
    const float bubble = radius + 4.0f * unit;
    // The art's bubble is 24 art pixels across a 1.7-unit circle, drawn at
    // the view's own scale.
    if (player.shield > 0 && context.sprites != nullptr &&
        context.sprites->draw_shield(center, view.pixels_per_unit * 24.0f / 14.0f, 1.0f)) {
        return;
    }
    if (player.shield > 0) {
        const bool bright = std::fmod(GetTime() * 2.5, 2.0) < 1.0;
        pixel_disc(center, bubble, fade(kShieldColor, bright ? 0.16f : 0.1f), unit);
        pixel_circle(center, bubble, fade(kShieldColor, 0.8f), unit);
        // A glint up and to the left, where the light comes from.
        pixel_dot(Vector2{center.x - bubble * 0.45f, center.y - bubble * 0.5f}, 1, fade(WHITE, 0.85f), unit);
    } else if (player.shield_timer > 0 && rules.shield_invulnerable > 0 && (player.shield_timer / 4) % 2 == 0) {
        const float left = static_cast<float>(player.shield_timer) / static_cast<float>(rules.shield_invulnerable);
        pixel_circle(center, bubble + (1.0f - left) * 2.0f * unit, fade(kShieldColor, left > 0.5f ? 0.6f : 0.3f), unit);
    }
}

void draw_special_pips(const PlayerState& player, Vector2 center, float radius, float unit) {
    if (player.special_ammo <= 0 || player.special_kind == ArrowKind::Normal) return;
    const Color color = arrow_kind_color(player.special_kind);
    for (int i = 0; i < player.special_ammo && i < 8; ++i) {
        const float angle = (200.0f + static_cast<float>(i) * 22.0f) * kPi / 180.0f;
        const float out = radius + 5.0f * unit;
        const Vector2 at{center.x + std::cos(angle) * out, center.y - std::sin(angle) * out};
        pixel_dot(at, 3, Color{10, 12, 16, 200}, unit);
        pixel_dot(at, 2, color, unit);
    }
}

// Air jumps and air dashes left, as small marks under the player, so the
// platforming resources read as clearly as ammo does: a chevron a jump and
// a bar a dash, in art pixels.
void draw_air_marks(const PlayerState& player, const PlayerRules& rules, const World& world, Vector2 center,
                    float radius, Color color, float unit) {
    if (!world.platforming() || player.grounded != 0) return;
    const int jumps = rules.has_jump != 0 ? std::min(player.air_jumps_left, 4) : 0;
    const int dashes = rules.has_dash != 0 ? std::min(player.air_dashes_left, 4) : 0;
    const float step = 4.0f * unit;
    float x = center.x - static_cast<float>(jumps + dashes - 1) * step / 2.0f;
    const float y = center.y + radius + 3.0f * unit;
    for (int i = 0; i < jumps; ++i, x += step) {
        pixel_dot(Vector2{x, y - unit}, 1, color, unit);
        pixel_dot(Vector2{x - unit, y}, 1, color, unit);
        pixel_dot(Vector2{x, y}, 1, color, unit);
        pixel_dot(Vector2{x + unit, y}, 1, color, unit);
    }
    for (int i = 0; i < dashes; ++i, x += step) {
        pixel_line(Vector2{x - unit, y}, Vector2{x + unit, y}, fade(WHITE, 0.85f), unit);
    }
}

// Speed lines behind a dashing player, along the way the dash goes, which
// the art cannot know: three streaks of art pixels, the middle one longest.
void draw_dash_streaks(const PlayerState& player, const PlayerRules& rules, const View& view) {
    if (player.present == 0 || player.alive == 0 || player.dash_timer <= 0 || rules.dash_duration <= 0) return;
    const Vec2 heading = player.dash_direction;
    if (heading.length_sq() == 0) return;
    const float unit = view.art_pixel();
    const float left =
        std::clamp(static_cast<float>(player.dash_timer) / static_cast<float>(rules.dash_duration), 0.0f, 1.0f);
    const Vector2 center = view.to_screen(player.position);
    const float hx = fx_to_float(heading.x);
    const float hy = -fx_to_float(heading.y);
    const float length = std::hypot(hx, hy);
    const Vector2 back{-hx / length, -hy / length};
    const Vector2 side{-back.y, back.x};
    const Color color = fade(WHITE, left > 0.5f ? 0.55f : 0.3f);
    for (int k = -1; k <= 1; ++k) {
        const float offset = static_cast<float>(k) * 3.0f * unit;
        const float from = (k == 0 ? 5.0f : 7.0f) * unit;
        const float to = from + (k == 0 ? 9.0f : 5.0f) * unit * (0.5f + 0.5f * left);
        pixel_line(Vector2{center.x + side.x * offset + back.x * from, center.y + side.y * offset + back.y * from},
                   Vector2{center.x + side.x * offset + back.x * to, center.y + side.y * offset + back.y * to}, color,
                   unit);
    }
}

// A hitbox as the simulation sees it: a circle, a box with rounded corners,
// or a capsule, filled or outlined.
void draw_shape(Vector2 center, const Shape& shape, const View& view, Color color, bool filled,
                float thickness = 2.0f) {
    const float radius = view.to_pixels(shape.radius);
    switch (shape.kind) {
        case kShapeBox: {
            const float half_x = view.to_pixels(shape.half.x) + radius;
            const float half_y = view.to_pixels(shape.half.y) + radius;
            const Rectangle rect{center.x - half_x, center.y - half_y, half_x * 2.0f, half_y * 2.0f};
            const float smaller = std::fmin(half_x, half_y);
            const float roundness = smaller > 0.0f ? std::fmin(1.0f, radius / smaller) : 0.0f;
            if (filled) {
                DrawRectangleRounded(rect, roundness, 6, color);
            } else {
                DrawRectangleRoundedLinesEx(rect, roundness, 6, thickness, color);
            }
            break;
        }
        case kShapeCapsule: {
            // World +y is screen -y, so the far end of the segment is up.
            const Vector2 a{center.x - view.to_pixels(shape.half.x), center.y + view.to_pixels(shape.half.y)};
            const Vector2 b{center.x + view.to_pixels(shape.half.x), center.y - view.to_pixels(shape.half.y)};
            if (filled) {
                DrawLineEx(a, b, radius * 2.0f, color);
                DrawCircleV(a, radius, color);
                DrawCircleV(b, radius, color);
                break;
            }
            const float length = std::hypot(b.x - a.x, b.y - a.y);
            DrawCircleLinesV(a, radius, color);
            DrawCircleLinesV(b, radius, color);
            if (length > 0.0f) {
                const Vector2 side{-(b.y - a.y) / length * radius, (b.x - a.x) / length * radius};
                DrawLineEx(Vector2{a.x + side.x, a.y + side.y}, Vector2{b.x + side.x, b.y + side.y}, thickness, color);
                DrawLineEx(Vector2{a.x - side.x, a.y - side.y}, Vector2{b.x - side.x, b.y - side.y}, thickness, color);
            }
            break;
        }
        default:
            if (filled) {
                DrawCircleV(center, radius, color);
            } else {
                DrawCircleLinesV(center, radius, color);
            }
            break;
    }
}

// Who is who, over each head, drawn over the scene at the screen's
// resolution: the seat's shape all match long when three or more play, and
// its name on a tag in the pixel font through the count-in and the first
// second of the round, and for a second after coming back in headhunters.
void draw_seat_tag(const PlayerState& player, const GameConfig& config, const View& view, int seat,
                   const RenderContext& context, std::uint32_t tick) {
    // Only in a match: a preview has no one to tell apart.
    const int players = config.active_players();
    if (player.present == 0 || player.alive == 0 || players < 2 || context.vfx == nullptr) return;
    const PlayerRules& rules = config.player(seat);
    const Vector2 center = view.to_screen(player.position);
    const float lift = view.to_pixels(shape_extent(rules.body(), 1));
    const Color color = seat_color(seat);
    // The setting puts the shape beside the bars instead, over the arena.
    if (players >= 3 && !presentation().seat_marks) {
        draw_seat_mark(Vector2{center.x - 36.0f, center.y - lift - 19.0f}, 11.0f, seat, color);
    }
    bool shown = tick < static_cast<std::uint32_t>(kTickRate);
    if (!shown && config.kills_to_win > 0) {
        const float back = static_cast<float>(config.respawn_time) / static_cast<float>(kTickRate);
        const float fallen = context.vfx->fallen_for(seat);
        shown = fallen >= back && fallen < back + 1.0f;
    }
    if (!shown) return;
    const std::string name = is_rival_seat(seat) ? std::string("rival") : "P" + std::to_string(seat + 1);
    const Color ink = legible(color);
    // In the pixel font, a pixel of it two thirds of an art pixel in whole
    // display pixels; raylib's own at a whole multiple of its ten without it.
    const float density = display_density();
    const Font* font = pixel_font();
    const int unit = std::max(1, static_cast<int>(std::lround(view.art_pixel() * density * 2.0f / 3.0f)));
    float size = 0.0f;
    float spacing = 0.0f;
    Vector2 extent{0.0f, 0.0f};
    if (font != nullptr) {
        size = static_cast<float>(font->baseSize * unit) / density;
        spacing = static_cast<float>(unit) / density;
        extent = MeasureTextEx(*font, name.c_str(), size, spacing);
    } else {
        size = 10.0f * static_cast<float>(std::max(1, static_cast<int>(std::lround(view.pixels_per_unit * 0.36f / 10.0f))));
        extent = Vector2{static_cast<float>(MeasureText(name.c_str(), static_cast<int>(size))), size};
    }
    const auto whole = [density](float at) { return std::round(at * density) / density; };
    const float pad = 4.0f;
    const Rectangle plate{whole(center.x - extent.x / 2.0f - pad), whole(center.y - lift - 33.0f - extent.y),
                          whole(extent.x + pad * 2.0f), whole(extent.y + pad)};
    DrawRectangleRec(plate, Color{10, 12, 16, 210});
    DrawRectangleLinesEx(plate, 1.0f, ink);
    fill_triangle(Vector2{center.x - 3.0f, plate.y + plate.height}, Vector2{center.x + 3.0f, plate.y + plate.height},
                  Vector2{center.x, plate.y + plate.height + 4.0f}, ink);
    if (font != nullptr) {
        DrawTextEx(*font, name.c_str(), Vector2{plate.x + pad, plate.y + pad / 2.0f}, size, spacing, ink);
    } else {
        DrawText(name.c_str(), static_cast<int>(plate.x + pad), static_cast<int>(plate.y + 2.0f), static_cast<int>(size), ink);
    }
}

void draw_player(const PlayerState& player, const GameConfig& config, const World& world, const View& view, int seat,
                 const RenderContext& context, std::uint32_t tick, bool debug) {
    if (player.present == 0) return;
    const PlayerRules& rules = config.player(seat);
    const Shape body = rules.body();
    const Vector2 center = view.to_screen(player.position);
    const fx reach = shape_bounding_radius(body);
    const float radius = view.to_pixels(reach);
    const Color color = seat_color(seat);
    const float flash = context.flash[seat % kMaxPlayers];

    // A fallen body lies where the blow knocked it, with the arrow that
    // felled it still in it, going over backward away from the blow; a
    // living one flattens for a moment on landing.
    PlayerState drawn = player;
    float squash = 0.0f;
    int dead_ticks = -1;
    if (context.vfx != nullptr) {
        if (!player.alive) {
            const Vector2 knock = context.vfx->knock(seat);
            drawn.position += Vec2(fx_from_double(knock.x), fx_from_double(knock.y));
            if (std::fabs(knock.x) > 0.05f) drawn.aim = knock.x > 0.0f ? static_cast<angle_t>(32768) : 0;
            const float fallen = context.vfx->fallen_for(seat);
            if (fallen >= 0.0f) dead_ticks = static_cast<int>(fallen * static_cast<float>(kTickRate));
        } else {
            squash = context.vfx->squash(seat);
        }
    } else if (!player.alive) {
        // Without the effects, as in the sprite viewer, a body falls on the
        // clock, over and over.
        dead_ticks = static_cast<int>(tick % static_cast<std::uint32_t>(kPlayerFallTicks + kTickRate / 2));
    }
    // Wings from a chest, behind the body: beating in the air, folded on
    // the ground. The beat follows the tick, so it is the same in a replay.
    if (player.alive && player.wings != 0) {
        const float unit = view.pixels_per_unit;
        const Vector2 back{center.x, center.y - 0.25f * unit};
        const float beat = player.grounded != 0 ? -0.9f : std::sin(static_cast<float>(tick) * 0.45f);
        for (const float side : {-1.0f, 1.0f}) {
            const float spread = (0.55f + 0.35f * beat) * unit;
            const Vector2 tip{back.x + side * spread, back.y - (0.35f + 0.45f * beat) * unit};
            const Vector2 low{back.x + side * spread * 0.7f, back.y + 0.15f * unit};
            fill_triangle(back, tip, low, Color{236, 240, 255, 235});
            DrawTriangleLines(back, tip, low, Color{150, 160, 190, 255});
        }
    }
    // Each seat breathes a little out of step with the next.
    const std::uint32_t phase = static_cast<std::uint32_t>(seat_index(seat)) * 13u;
    const bool sprite = context.sprites != nullptr && context.sprites->draw_player(drawn, rules, world, view, seat,
                                                                                     tick + phase, color, flash, squash,
                                                                                     dead_ticks);

    if (!player.alive) {
        if (!sprite) draw_shape(view.to_screen(drawn.position), body, view, fade(color, 0.35f), false);
        float angle = 0.0f;
        if (context.vfx != nullptr && context.sprites != nullptr && context.vfx->arrow_in(seat, angle)) {
            Arrow in_body;
            in_body.velocity = Vec2(fx_from_double(std::cos(angle)), fx_from_double(std::sin(angle)));
            in_body.position = drawn.position + in_body.velocity.scaled(fx_from_double(0.25));
            context.sprites->draw_arrow(in_body, view, Color{236, 226, 196, 255});
        }
        return;
    }

    if (!sprite) {
        if (player.dash_timer > 0) DrawCircleV(center, radius + 5.0f, fade(WHITE, 0.18f));
        draw_shape(center, body, view, color, true);
        draw_shape(center, body, view, fade(WHITE, 0.5f), false, 1.0f);
        if (flash > 0.0f) draw_shape(center, body, view, fade(WHITE, std::fmin(flash, 1.0f) * 0.85f), true);

        // Facing indicator.
        const Vec2 nose = player.position + vec_from_angle(player.aim, reach + fx_from_double(0.35));
        DrawLineEx(center, view.to_screen(nose), 3.0f, WHITE);
    } else {
        // A sheet faces at most eight ways; the live aim is finer than that,
        // so a small pip shows exactly where the next shot goes.
        const Vec2 pip = player.position + vec_from_angle(player.aim, reach + fx_from_double(0.5));
        DrawCircleV(view.to_screen(pip), view.art_pixel(), fade(WHITE, 0.85f));
    }

    // The air marks show the dash side-on; the ring is for the shapes.
    if (!sprite) draw_dash_ring(player, rules, center, radius, color, view.art_pixel());
    draw_shield(player, rules, center, radius, view, context);
    draw_special_pips(player, center, radius, view.art_pixel());

    // The leader's crown, over the arrows: nine art pixels across, three
    // points over a band, a darker row along its foot.
    if ((context.crowned & (1u << (seat % kMaxPlayers))) != 0) {
        const float art = view.art_pixel();
        const float lift = view.to_pixels(shape_extent(rules.body(), 1));
        const Color gold{254, 210, 80, 255};
        const Color shade{200, 140, 40, 255};
        const char* const rows[] = {"X...X...X", "XX.XXX.XX", "XXXXXXXXX", "ooooooooo"};
        const Vector2 corner{center.x - 4.0f * art, center.y - lift - 12.0f * art};
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 9; ++column) {
                const char cell = rows[row][column];
                if (cell == '.') continue;
                pixel_dot(Vector2{corner.x + static_cast<float>(column) * art, corner.y + static_cast<float>(row) * art}, 1,
                          cell == 'X' ? gold : shade, art);
            }
        }
    }
    draw_air_marks(player, rules, world, center, radius, color, view.art_pixel());

    if (debug) {
        draw_shape(center, body, view, kDebug, false, 1.0f);
        const Vec2 velocity_tip = player.position + player.velocity.scaled(fx_from_double(0.15));
        DrawLineEx(center, view.to_screen(velocity_tip), 1.0f, kDebug);
    }
}

// The windup is the tell, so it is drawn loudest, in the shape of what is
// coming: the arc a strike will cover, the ring a slam will fill, the lines
// a volley will fly along, the path of a lunge. Each fills in as it gets
// closer to landing, in a few clear steps, with rims of art pixels. The
// areas go under the bodies; the rims, lines, and dots (`above`) over
// everything, effects included, so the next threat reads in a crowd.
void draw_telegraph(const Monster& monster, const MonsterRules& kind, const AbilityRules& ability, const World& world,
                    const View& view, Vector2 center, bool above) {
    const Color warn = Color{255, 90, 70, 255};
    const float unit = view.art_pixel();
    const float body = view.to_pixels(shape_bounding_radius(kind.body()));
    const float facing = to_screen_degrees(monster.facing);
    const bool winding = monster.phase == MonsterPhase::Startup;
    const float smooth =
        winding ? 1.0f - static_cast<float>(monster.timer) / static_cast<float>(std::max(ability.startup, 1)) : 1.0f;
    const float progress = std::ceil(std::clamp(smooth, 0.0f, 1.0f) * 4.0f) / 4.0f;
    const Color fill = winding ? fade(warn, 0.10f + 0.25f * progress) : fade(WHITE, 0.45f);
    const Color rim = fade(warn, winding ? 0.4f + 0.5f * progress : 0.9f);

    switch (ability.type) {
        case kAbilityMelee: {
            const float reach = body + view.to_pixels(ability.reach);
            const float half = static_cast<float>(ability.arc) * (360.0f / 65536.0f) / 2.0f;
            if (!above) {
                DrawCircleSector(center, reach, facing - half, facing + half, 24, fill);
                break;
            }
            const float world_facing = -facing;
            if (winding) pixel_arc(center, reach - unit, reach, world_facing - half, world_facing + half, rim, unit);
            break;
        }
        case kAbilitySlam: {
            const float reach = body + view.to_pixels(ability.reach);
            if (!above) {
                DrawCircleV(center, reach, fill);
                break;
            }
            pixel_circle(center, reach, rim, unit);
            if (winding) pixel_circle(center, reach * progress, fade(warn, 0.5f), unit);
            break;
        }
        case kAbilityProjectile: {
            if (!winding || !above) break;
            const int count = std::max(ability.count, 1);
            for (int shot = 0; shot < count; ++shot) {
                const std::int32_t offset = (2 * shot - (count - 1)) * static_cast<std::int32_t>(ability.spread) / 2;
                const Vec2 tip =
                    monster.position + vec_from_angle(static_cast<angle_t>(monster.facing + offset), fx_from_double(6.0));
                pixel_line(center, view.to_screen(tip), fade(warn, 0.25f + 0.5f * progress), unit);
            }
            break;
        }
        case kAbilityLunge: {
            const fx distance = fx_mul(per_tick(ability.speed), fx_from_int(std::max(ability.active, 1)));
            const Color line = winding ? fade(warn, 0.2f + 0.3f * progress) : fade(WHITE, 0.3f);
            const bool gravity = world.platforming();
            if (gravity && ability.lunge == kLungeLeap) {
                if (!above) break;
                // The arc it will fly, as dots that grow as the leap nears.
                Vec2 at = monster.position;
                Vec2 velocity = vec_from_angle(monster.facing, ability.speed);
                const Vec2 pull = world.down().scaled(per_tick(world.gravity_player));
                const Color dots = winding ? fade(warn, 0.45f + 0.45f * progress) : fade(WHITE, 0.45f);
                const int size = progress > 0.5f ? 2 : 1;
                for (int tick = 1; tick <= std::max(ability.active, 1); ++tick) {
                    at += per_tick(velocity);
                    velocity += pull;
                    if (tick % 2 == 0) pixel_dot(view.to_screen(at), size, dots, unit);
                }
                break;
            }
            Vec2 heading = vec_from_angle(monster.facing);
            if (gravity && ability.lunge == kLungeGround) {
                // Along the floor, the way the facing leans.
                const Vec2 down = world.down();
                const Vec2 across(-down.y, down.x);
                heading = heading.dot(across) >= 0 ? across : -across;
            }
            const Vec2 tip = monster.position + heading.scaled(distance);
            if (!above) DrawLineEx(center, view.to_screen(tip), body * (winding ? 0.6f + 0.6f * progress : 1.2f), line);
            break;
        }
        case kAbilitySummon: {
            if (!winding || !above) break;
            for (int i = 0; i < 6; ++i) {
                const float angle = (static_cast<float>(i) * 60.0f + smooth * 120.0f) * kPi / 180.0f;
                const float orbit = body + 3.0f * unit;
                pixel_dot(Vector2{center.x + std::cos(angle) * orbit, center.y - std::sin(angle) * orbit},
                          progress > 0.5f ? 2 : 1, fade(Color{200, 140, 255, 255}, 0.4f + 0.5f * progress), unit);
            }
            break;
        }
        default: break;
    }
}

// A monster's windup, if it is winding up or striking: its areas, or its
// rims and lines when `above`.
void draw_monster_telegraph(const Monster& monster, const GameConfig& config, const World& world, const View& view,
                            bool above) {
    if (monster.active == 0) return;
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    const bool attacking = monster.ability > 0 && monster.ability <= kind.ability_count &&
                           (monster.phase == MonsterPhase::Startup || monster.phase == MonsterPhase::Active);
    if (!attacking) return;
    draw_telegraph(monster, kind, config.ability_of(kind, monster.ability - 1), world, view,
                   view.to_screen(monster.position), above);
}

void draw_monster(const Monster& monster, const GameConfig& config, const World& world, const View& view,
                  const RenderContext& context, std::uint32_t tick, bool debug, int slot = -1) {
    if (monster.active == 0) return;
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    const Shape body = kind.body();
    const Vector2 center = view.to_screen(monster.position);
    const float reach = view.to_pixels(shape_bounding_radius(body));
    const Color color = monster_color(monster.kind);

    const bool attacking = monster.ability > 0 && monster.ability <= kind.ability_count &&
                           (monster.phase == MonsterPhase::Startup || monster.phase == MonsterPhase::Active);

    // Each slot runs its loops a little out of step, so a crowd of one kind
    // does not move as one.
    const std::uint32_t phase = slot >= 0 ? static_cast<std::uint32_t>(slot) * 37u % 64u : 0u;
    Vector2 drawn = center;
    if (kind.flies()) {
        // A slow bob: it is held up by its wings, not standing.
        const float bob =
            std::sin(static_cast<float>(tick + phase) * 0.2f + static_cast<float>(monster.kind)) * view.art_pixel();
        drawn.y -= bob;
    }
    // The last fifth of a windup trembles, the moment before it lets go.
    if (attacking && monster.phase == MonsterPhase::Startup) {
        const AbilityRules& ability = config.ability_of(kind, monster.ability - 1);
        const float left = static_cast<float>(monster.timer) / static_cast<float>(std::max(ability.startup, 1));
        if (left < 0.2f) {
            const float shake = (0.2f - left) * 5.0f * std::max(view.art_pixel(), reach * 0.08f);
            drawn.x += std::sin(static_cast<float>(tick) * 2.7f) * shake;
        }
    }
    // Dazed: it sways where it stands.
    if (monster.stun > 0) drawn.x += std::sin(static_cast<float>(tick) * 0.5f) * std::max(view.art_pixel(), reach * 0.06f);
    const float flash = context.vfx != nullptr ? context.vfx->monster_flash(slot) : 0.0f;
    const float squash = context.vfx != nullptr ? context.vfx->monster_squash(slot) : 0.0f;
    // Coming out of its portal: a swirl that opens and then closes behind
    // it, and the monster fading in through it.
    float alpha = 1.0f;
    if (monster.emerging > 0 && config.portal_time > 0) {
        const float left = static_cast<float>(monster.emerging) / static_cast<float>(config.portal_time);
        alpha = 1.0f - left;
        const float open = std::sin(std::fmin(1.0f, (1.0f - left) * 1.4f) * kPi);
        const float tall = (reach + view.pixels_per_unit * 0.4f) * (0.4f + 0.8f * open);
        const float wide = tall * 0.55f;
        const Color rim{200, 120, 255, 255};
        DrawEllipse(static_cast<int>(center.x), static_cast<int>(center.y), wide, tall, fade(Color{60, 20, 90, 255}, 0.6f));
        DrawEllipseLines(static_cast<int>(center.x), static_cast<int>(center.y), wide, tall, rim);
        for (int k = 0; k < 8; ++k) {
            const float angle = static_cast<float>(k) / 8.0f * 2.0f * kPi + static_cast<float>(tick) * 0.15f;
            DrawCircleV(Vector2{center.x + std::cos(angle) * wide, center.y + std::sin(angle) * tall},
                        view.pixels_per_unit / 14.0f, fade(WHITE, 0.8f));
        }
    }
    if (context.sprites != nullptr && context.sprites->draw_monster(monster, config, world, drawn, view.pixels_per_unit,
                                                                    tick + phase, color, alpha, flash, squash)) {
        if (debug) draw_shape(center, body, view, kDebug, false, 1.0f);
        return;
    }
    if (kind.flies()) {
        const float wing = reach * 1.6f;
        DrawTriangle(drawn, Vector2{drawn.x - wing, drawn.y - reach},
                     Vector2{drawn.x - wing * 0.6f, drawn.y + reach * 0.5f}, fade(color, 0.8f));
        DrawTriangle(drawn, Vector2{drawn.x + wing * 0.6f, drawn.y + reach * 0.5f},
                     Vector2{drawn.x + wing, drawn.y - reach}, fade(color, 0.8f));
    }
    draw_shape(drawn, body, view, color, true);
    draw_shape(drawn, body, view, fade(BLACK, 0.45f), false);
    if (kind.locomotion == kLocomotionStill) draw_shape(drawn, body, view, fade(WHITE, 0.25f), false, 4.0f);

    // Eyes toward the target.
    const Vec2 eye_offset = vec_from_angle(monster.facing, fx_mul(shape_bounding_radius(body), fx_from_double(0.45)));
    const Vector2 eye{drawn.x + view.to_pixels(eye_offset.x), drawn.y - view.to_pixels(eye_offset.y)};
    DrawCircleV(eye, std::max(2.0f, reach * 0.16f), Color{255, 240, 200, 255});
    if (flash > 0.0f) draw_shape(drawn, body, view, fade(WHITE, std::fmin(flash, 1.0f) * 0.85f), true);

    if (debug) draw_shape(center, body, view, kDebug, false, 1.0f);
}

// Fallen monsters' bodies, from the effects: each kind's dead animation, or
// its shape, sinking and fading. The fall takes under half a second, a
// boss's a little more, and the body rests on its last frame as it fades.
void draw_corpses(const Vfx& vfx, const GameConfig& config, const View& view, const RenderContext& context,
                  const Copy& copy = {}, float reach = 0.0f) {
    for (const Vfx::Corpse& corpse : vfx.corpses()) {
        if (corpse.kind < 0 || corpse.kind >= config.monster_kind_count) continue;
        if (!copy.shows(corpse.x, corpse.y, reach)) continue;
        const MonsterRules& kind = config.monster_kinds[corpse.kind];
        const float t = corpse.life > 0.0f ? corpse.age / corpse.life : 1.0f;
        const float alpha = t < 0.6f ? 1.0f : std::max(0.0f, 1.0f - (t - 0.6f) / 0.4f);
        const Vector2 center{view.origin_x + corpse.x * view.pixels_per_unit, view.origin_y - corpse.y * view.pixels_per_unit};
        const float fall = std::fmin(corpse.life * 0.6f, kind.hits > 1 ? 0.6f : 0.45f);
        const int duration = std::max(static_cast<int>(fall * static_cast<float>(kTickRate)), 1);
        const int elapsed = static_cast<int>(corpse.age * kTickRate);
        const Color color = monster_color(corpse.kind);
        if (context.sprites != nullptr &&
            context.sprites->draw_corpse(kind, corpse.facing, center, view.pixels_per_unit, elapsed, duration, color, alpha)) {
            continue;
        }
        draw_shape(center, kind.body(), view, fade(color, alpha * 0.7f), true);
    }
}

void draw_monster_bar(const Monster& monster, const GameConfig& config, const View& view) {
    if (monster.active == 0) return;
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    if (kind.hits > 0) {
        // A boss counts hits: a pip for each it can still take, always shown,
        // since how many are left is the fight. One-hit kinds show nothing.
        if (kind.hits < 2) return;
        const Vector2 center = view.to_screen(monster.position);
        const float lift = view.to_pixels(shape_extent(kind.body(), 1));
        const float spacing = 10.0f;
        const float left = center.x - spacing * static_cast<float>(kind.hits - 1) / 2.0f;
        for (int i = 0; i < kind.hits; ++i) {
            const Vector2 pip{left + spacing * static_cast<float>(i), center.y - lift - 12.0f};
            DrawCircleV(pip, 4.0f, Color{10, 12, 16, 220});
            if (i < monster.hp) DrawCircleV(pip, 3.0f, Color{255, 90, 70, 255});
        }
        return;
    }
    if (monster.hp >= kind.hp) return;  // untouched monsters stay uncluttered
    const float fraction = kind.hp > 0 ? static_cast<float>(monster.hp) / static_cast<float>(kind.hp) : 0.0f;
    draw_health_bar(view.to_screen(monster.position), view.to_pixels(shape_extent(kind.body(), 1)), fraction,
                    monster_color(monster.kind));
}

void draw_arrows(const GameState& state, const GameConfig& config, const View& view, const RenderContext& context,
                 bool debug, bool stuck, const Copy& copy = {}, float reach = 0.0f) {
    for (const Arrow& source : state.arrows) {
        if (source.active == 0) continue;
        // Stuck ones are drawn before the walls, so their heads are in them.
        if ((source.state == ArrowState::Stuck) != stuck) continue;
        if (!copy.shows(source.position, reach)) continue;

        // One lying about is drawn plainly, in bone rather than its owner's
        // colour, so it reads as something to pick up: stuck the way it flew,
        // or flat along the ground once it has come to rest.
        Arrow arrow = source;
        const bool resting = arrow.resting();
        if (arrow.state == ArrowState::Loose && arrow.velocity.length_sq() < fx_sq(kFxOne)) {
            const Vec2 down = state.world.platforming() ? state.world.down() : Vec2(0, -kFxOne);
            arrow.velocity = Vec2(-down.y, down.x);
        }
        const Color owner = resting ? Color{236, 226, 196, 255} : combatant_color(state, arrow.owner);
        const Vector2 head = view.to_screen(arrow.position);
        if (!resting) {
            // A streak behind it in its shooter's colour, fading out.
            const Vec2 back = arrow.velocity.normalized();
            for (int k = 1; k <= 4; ++k) {
                const Vector2 from = view.to_screen(arrow.position - back.scaled(fx_from_double(0.3 + 0.25 * (k - 1))));
                const Vector2 to = view.to_screen(arrow.position - back.scaled(fx_from_double(0.3 + 0.25 * k)));
                DrawLineEx(from, to, view.pixels_per_unit / 14.0f, fade(owner, 0.32f - 0.07f * static_cast<float>(k)));
            }
        }
        if (resting) {
            const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(GetTime()) * 4.0f + head.x * 0.05f);
            DrawCircleV(head, view.to_pixels(fx_from_double(0.32)), fade(Color{255, 240, 200, 255}, 0.05f + 0.07f * pulse));
        }
        const bool sprite = context.sprites != nullptr && context.sprites->draw_arrow(arrow, view, owner);

        if (!sprite) {
            // Draw a short shaft along the direction of travel rather than a
            // dot, so the arrow reads as a projectile with a heading.
            const Vec2 tail_world = arrow.position - arrow.velocity.normalized().scaled(fx_from_double(0.45));
            const Vector2 tail = view.to_screen(tail_world);

            const Color color = fade(owner, 0.85f);
            DrawLineEx(tail, head, 2.5f, color);
            DrawCircleV(head, view.to_pixels(config.arrow_radius) + 1.0f,
                        arrow.kind == ArrowKind::Normal ? color : arrow_kind_color(arrow.kind));
        }

        // An arrow that can still come off a wall is worth tracking after it
        // passes you, and an explosive one is worth knowing about early.
        if (arrow.bounces > 0 && !resting) {
            DrawCircleLinesV(head, view.to_pixels(config.arrow_radius) + 1.5f * view.art_pixel(), fade(RAYWHITE, 0.55f));
        }
        if (arrow.kind == ArrowKind::Explosive && !resting) {
            DrawCircleLinesV(head, view.to_pixels(config.explosion_radius),
                             fade(arrow_kind_color(ArrowKind::Explosive), 0.18f));
        }

        if (debug) {
            DrawCircleLinesV(head, view.to_pixels(config.arrow_radius), kDebug);
        }
    }
}

void draw_pickups(const GameState& state, const GameConfig& config, const View& view, const RenderContext& context,
                  const Copy& copy = {}, float reach = 0.0f) {
    for (const Pickup& pickup : state.pickups) {
        if (pickup.active == 0 || !copy.shows(pickup.position, reach)) continue;
        const Vector2 center = view.to_screen(pickup.position);
        const float radius = view.to_pixels(config.pickup_radius);
        // Stands on the bottom of its body, so it sits on the floor it fell to.
        const Vector2 bottom{center.x, center.y + radius};

        // Blinks for its last two seconds so nobody is surprised when it goes.
        if (pickup.life < 2 * kTickRate && (pickup.life / 6) % 2 == 0) continue;

        // A glint sweeps over it now and then, and it rocks while it falls.
        // Both follow the tick so they are identical on every replay.
        const bool falling = pickup.velocity != Vec2();
        const float tilt = falling ? std::sin(static_cast<float>(state.tick) * 0.5f) * 8.0f : 0.0f;
        const float glint = static_cast<float>(state.tick % 90) / 90.0f;
        DrawCircleV(Vector2{center.x, center.y + radius * 0.3f}, radius * 1.3f, fade(Color{255, 220, 120, 255}, 0.12f));
        if (context.sprites == nullptr || !context.sprites->draw_chest(bottom, view.pixels_per_unit, tilt)) {
            const Rectangle body{bottom.x - radius, bottom.y - radius * 1.6f, radius * 2.0f, radius * 1.6f};
            DrawRectangleRec(body, Color{150, 90, 50, 255});
            DrawRectangleLinesEx(body, 2.0f, Color{254, 174, 52, 255});
            DrawRectangle(static_cast<int>(bottom.x - 2.0f), static_cast<int>(body.y + radius * 0.5f), 4, 5,
                          Color{254, 231, 97, 255});
        }
        if (glint < 0.25f) {
            const float sweep = glint / 0.25f;
            const Vector2 at{bottom.x - radius + sweep * radius * 2.0f, bottom.y - radius * 1.2f};
            DrawCircleV(at, std::max(1.5f, radius * 0.12f), fade(WHITE, 0.8f * (1.0f - sweep)));
        }
    }
}

// A texture repeated over `area`, one copy every `tile` world units, lined
// up with the world rather than with the area so neighbouring pieces meet.
void draw_tiles(const Texture2D& texture, Rectangle area, float pixels_per_unit, float tile, Vector2 world_origin) {
    const float scale = static_cast<float>(texture.width) / (tile * pixels_per_unit);
    const Rectangle source{(area.x - world_origin.x) * scale, (area.y - world_origin.y) * scale, area.width * scale,
                           area.height * scale};
    DrawTexturePro(texture, source, area, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
}

// The stretches of one side of a wall that no other wall touches, as
// fractions along it. `side` is 0 top, 1 bottom, 2 left, 3 right.
std::vector<std::pair<float, float>> exposed_side(const World& world, const WallBox& box, int side) {
    const bool horizontal = side < 2;
    const float from = fx_to_float(horizontal ? box.center.x - box.half.x : box.center.y - box.half.y);
    const float to = fx_to_float(horizontal ? box.center.x + box.half.x : box.center.y + box.half.y);
    std::vector<std::pair<float, float>> open{{from, to}};
    for (const WallBox& other : arena_walls(world)) {
        if (&other == &box) continue;
        // Where the other wall sits, the short way round a wrapping edge.
        const Vec2 offset = shortest_delta(box.center, other.center, world);
        const float ox = fx_to_float(box.center.x + offset.x);
        const float oy = fx_to_float(box.center.y + offset.y);
        const float bx = fx_to_float(box.center.x);
        const float by = fx_to_float(box.center.y);
        const float hx = fx_to_float(box.half.x);
        const float hy = fx_to_float(box.half.y);
        const float ohx = fx_to_float(other.half.x);
        const float ohy = fx_to_float(other.half.y);
        constexpr float kTouch = 0.02f;
        bool touches = false;
        float lo = 0.0f;
        float hi = 0.0f;
        switch (side) {
            case 0: touches = std::fabs((oy - ohy) - (by + hy)) < kTouch; lo = ox - ohx; hi = ox + ohx; break;
            case 1: touches = std::fabs((oy + ohy) - (by - hy)) < kTouch; lo = ox - ohx; hi = ox + ohx; break;
            case 2: touches = std::fabs((ox + ohx) - (bx - hx)) < kTouch; lo = oy - ohy; hi = oy + ohy; break;
            default: touches = std::fabs((ox - ohx) - (bx + hx)) < kTouch; lo = oy - ohy; hi = oy + ohy; break;
        }
        if (!touches) continue;
        std::vector<std::pair<float, float>> left;
        for (const auto& [a, b] : open) {
            if (hi <= a || lo >= b) {
                left.emplace_back(a, b);
                continue;
            }
            if (lo > a) left.emplace_back(a, lo);
            if (hi < b) left.emplace_back(hi, b);
        }
        open = std::move(left);
    }
    return open;
}

// Which stretches of each wall's sides are open, worked out once for a
// level's walls and kept while they stay where they are: finding them looks
// at every pair of walls, and the walls only move when a world event moves
// them. A few levels are kept, since the menu can show one behind another.
struct WallLayout {
    fx half_width = 0;
    fx half_height = 0;
    std::int32_t wrap_x = 0;
    std::int32_t wrap_y = 0;
    std::vector<WallBox> walls;
    // For each wall, each side's open stretches, as exposed_side gives them.
    std::vector<std::array<std::vector<std::pair<float, float>>, 4>> open;

    [[nodiscard]] bool fits(const World& world, std::span<const WallBox> boxes) const {
        return half_width == world.half_width && half_height == world.half_height && wrap_x == world.wrap_x &&
               wrap_y == world.wrap_y && walls.size() == boxes.size() &&
               std::equal(walls.begin(), walls.end(), boxes.begin(), [](const WallBox& a, const WallBox& b) {
                   return a.center == b.center && a.half == b.half;
               });
    }
};

const WallLayout& wall_layout(const World& world) {
    static std::vector<WallLayout> kept;  // the latest first
    const std::span<const WallBox> boxes = arena_walls(world);
    for (std::size_t index = 0; index < kept.size(); ++index) {
        if (!kept[index].fits(world, boxes)) continue;
        if (index > 0) {
            std::rotate(kept.begin(), kept.begin() + static_cast<std::ptrdiff_t>(index),
                        kept.begin() + static_cast<std::ptrdiff_t>(index) + 1);
        }
        return kept.front();
    }
    WallLayout layout;
    layout.half_width = world.half_width;
    layout.half_height = world.half_height;
    layout.wrap_x = world.wrap_x;
    layout.wrap_y = world.wrap_y;
    layout.walls.assign(boxes.begin(), boxes.end());
    layout.open.resize(boxes.size());
    for (std::size_t index = 0; index < boxes.size(); ++index) {
        for (int side = 0; side < 4; ++side) {
            layout.open[index][static_cast<std::size_t>(side)] = exposed_side(world, boxes[index], side);
        }
    }
    constexpr std::size_t kKept = 4;
    if (kept.size() >= kKept) kept.pop_back();
    kept.insert(kept.begin(), std::move(layout));
    return kept.front();
}

// How far anything drawn for a wall can stand out from it, in world units:
// the lit top's overhang and its strip, the faces, the corners, the shadow.
float wall_margin(const Theme* theme) {
    return 0.5f + (theme != nullptr ? theme->top_size * 6.0f / 14.0f : 0.0f);
}

// Copies of the `source` region of `texture` along `area`, one every `step`
// pixels across it (or down it when `vertical`), lined up so that a copy
// starts at `start` and cut short where the area ends.
void draw_repeated(const Texture2D& texture, Rectangle source, Rectangle area, float step, bool vertical, float start) {
    const float from = vertical ? area.y : area.x;
    const float to = from + (vertical ? area.height : area.width);
    if (step <= 0.0f || to <= from) return;
    for (float at = start + std::floor((from - start) / step) * step; at < to; at += step) {
        const float lo = std::fmax(at, from);
        const float hi = std::fmin(at + step, to);
        if (hi <= lo) continue;
        Rectangle src = source;
        Rectangle dst = area;
        const float t0 = (lo - at) / step;
        const float t1 = (hi - at) / step;
        if (vertical) {
            src.y = source.y + t0 * source.height;
            src.height = (t1 - t0) * source.height;
            dst.y = lo;
            dst.height = hi - lo;
        } else {
            src.x = source.x + t0 * source.width;
            src.width = (t1 - t0) * source.width;
            dst.x = lo;
            dst.width = hi - lo;
        }
        DrawTexturePro(texture, src, dst, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
    }
}

// Which of a theme's wall variants the tile at grid cell (x, y) wears: the
// first one for two in five, each other for one in five, the same every
// frame and on every machine.
int wall_variant(int x, int y, int variants) {
    if (variants <= 1) return 0;
    auto hash = static_cast<std::uint32_t>(x) * 73856093u ^ static_cast<std::uint32_t>(y) * 19349663u;
    hash ^= hash >> 13;
    hash *= 0x5bd1e995u;
    hash ^= hash >> 15;
    const int pick = static_cast<int>(hash % 5u);
    return std::min(pick < 2 ? 0 : pick - 1, variants - 1);
}

// The inside of a block, tile by tile on the world's grid, each tile one of
// the theme's variants.
void draw_wall_cells(const Theme& theme, Rectangle rect, float pixels_per_unit, Vector2 world_origin) {
    const Texture2D& texture = *theme.wall_tile;
    const float step = theme.wall_size * pixels_per_unit;
    const auto cell = static_cast<float>(texture.height);
    if (step <= 0.0f) return;
    const float first_x = world_origin.x + std::floor((rect.x - world_origin.x) / step) * step;
    const float first_y = world_origin.y + std::floor((rect.y - world_origin.y) / step) * step;
    for (float y = first_y; y < rect.y + rect.height; y += step) {
        const float top = std::fmax(y, rect.y);
        const float bottom = std::fmin(y + step, rect.y + rect.height);
        if (bottom <= top) continue;
        for (float x = first_x; x < rect.x + rect.width; x += step) {
            const float left = std::fmax(x, rect.x);
            const float right = std::fmin(x + step, rect.x + rect.width);
            if (right <= left) continue;
            const int variant = wall_variant(static_cast<int>(std::lround((x - world_origin.x) / step)),
                                             static_cast<int>(std::lround((y - world_origin.y) / step)), theme.wall_variants);
            const Rectangle source{static_cast<float>(variant) * cell + (left - x) / step * cell, (top - y) / step * cell,
                                   (right - left) / step * cell, (bottom - top) / step * cell};
            DrawTexturePro(texture, source, Rectangle{left, top, right - left, bottom - top}, Vector2{0.0f, 0.0f}, 0.0f,
                           WHITE);
        }
    }
}

void draw_walls(const World& world, const View& view, const RenderContext& context, const Copy& copy) {
    const Theme* theme = context.theme;
    const Vector2 origin = view.to_screen(Vec2());
    const bool side_on = theme != nullptr && theme->top_tile != nullptr;
    const WallLayout& layout = wall_layout(world);
    const float margin = wall_margin(theme);
    for (std::size_t index = 0; index < layout.walls.size(); ++index) {
        const WallBox& box = layout.walls[index];
        if (!copy.shows_box(box.center, fx_to_float(box.half.x), fx_to_float(box.half.y), margin)) continue;
        const Vector2 top_left = view.to_screen(Vec2(box.center.x - box.half.x, box.center.y + box.half.y));
        const Rectangle rect{top_left.x, top_left.y, view.to_pixels(box.half.x) * 2.0f,
                             view.to_pixels(box.half.y) * 2.0f};
        const bool standard = theme == nullptr || theme->name == "standard";
        if (theme != nullptr && theme->wall_tile != nullptr) {
            draw_wall_cells(*theme, rect, view.pixels_per_unit, origin);
        } else if (standard && context.sprites != nullptr && context.sprites->draw_wall(rect, view.pixels_per_unit)) {
        } else if (theme != nullptr) {
            DrawRectangleRec(rect, theme->wall);
            // A lighter top edge, so walls read as raised blocks.
            DrawRectangleRec(Rectangle{rect.x, rect.y, rect.width, std::fmin(4.0f, rect.height)},
                             fade(theme->edge, 0.55f));
        } else {
            DrawRectangleRec(rect, Color{58, 64, 82, 255});
        }
        if (!side_on) {
            DrawRectangleLinesEx(rect, 2.0f, theme != nullptr ? theme->edge : kArenaEdge);
            continue;
        }
        // Side-on, a block is one solid mass with its neighbours: faces only
        // where it meets the air, a lit top wherever it is open to the sky,
        // overhanging a little, and corners where two of those meet.
        const float art = view.pixels_per_unit / 14.0f;  // one art pixel
        const float tile = 14.0f * art;
        const Color edge = theme->edge;
        const float left = fx_to_float(box.center.x - box.half.x);
        const float right = fx_to_float(box.center.x + box.half.x);
        const float bottom = fx_to_float(box.center.y - box.half.y);
        const float top = fx_to_float(box.center.y + box.half.y);
        constexpr float kEnd = 0.02f;
        bool open_at[4][2] = {};  // each side: open at its low end, open at its high end
        for (int side = 0; side < 4; ++side) {
            const float low = side < 2 ? left : bottom;
            const float high = side < 2 ? right : top;
            for (const auto& [a, b] : layout.open[index][static_cast<std::size_t>(side)]) {
                open_at[side][0] = open_at[side][0] || std::fabs(a - low) < kEnd;
                open_at[side][1] = open_at[side][1] || std::fabs(b - high) < kEnd;
                if (side < 2) {
                    const float x0 = view.to_screen(Vec2(fx_from_double(a), 0)).x;
                    const float x1 = view.to_screen(Vec2(fx_from_double(b), 0)).x;
                    if (side == 0) {
                        const float height = view.pixels_per_unit * theme->top_size * 6.0f / 14.0f;
                        const Rectangle strip{x0, rect.y - art * 2.0f, x1 - x0, height};
                        draw_tiles(*theme->top_tile, strip, view.pixels_per_unit, theme->top_size,
                                   Vector2{origin.x, rect.y - art * 2.0f});
                    } else if (theme->bottom_tile != nullptr) {
                        const auto& under = *theme->bottom_tile;
                        draw_repeated(under, Rectangle{0.0f, 0.0f, static_cast<float>(under.width), static_cast<float>(under.height)},
                                      Rectangle{x0, rect.y + rect.height - art * 2.0f, x1 - x0, art * 4.0f}, tile, false,
                                      origin.x);
                    } else {
                        DrawRectangleRec(Rectangle{x0, rect.y + rect.height - art, x1 - x0, art}, fade(BLACK, 0.45f));
                    }
                } else {
                    const float y_top = view.to_screen(Vec2(0, fx_from_double(b))).y;
                    const float y_bottom = view.to_screen(Vec2(0, fx_from_double(a))).y;
                    if (theme->side_tile != nullptr) {
                        // The left face in the strip's left half, the right in
                        // its right, each with its outer column just outside.
                        const auto& face = *theme->side_tile;
                        const float half = static_cast<float>(face.width) / 2.0f;
                        const float x = side == 2 ? rect.x - art : rect.x + rect.width - art * 3.0f;
                        draw_repeated(face, Rectangle{side == 2 ? 0.0f : half, 0.0f, half, static_cast<float>(face.height)},
                                      Rectangle{x, y_top, art * 4.0f, y_bottom - y_top}, tile, true, origin.y);
                    } else {
                        const float x = side == 2 ? rect.x : rect.x + rect.width - art;
                        DrawRectangleRec(Rectangle{x, y_top, art, y_bottom - y_top},
                                         side == 2 ? fade(edge, 0.7f) : fade(BLACK, 0.35f));
                    }
                }
            }
        }
        if (theme->corner_tile == nullptr) continue;
        // Top left, top right, bottom left, bottom right: where the top or
        // the underside and a face are open at the same corner.
        const bool corners[4] = {open_at[0][0] && open_at[2][1], open_at[0][1] && open_at[3][1],
                                 open_at[1][0] && open_at[2][0], open_at[1][1] && open_at[3][0]};
        const Vector2 at[4] = {{rect.x - art * 2.0f, rect.y - art * 2.0f},
                               {rect.x + rect.width - art * 4.0f, rect.y - art * 2.0f},
                               {rect.x - art * 2.0f, rect.y + rect.height - art * 4.0f},
                               {rect.x + rect.width - art * 4.0f, rect.y + rect.height - art * 4.0f}};
        const float cell = static_cast<float>(theme->corner_tile->height);
        for (int corner = 0; corner < 4; ++corner) {
            if (!corners[corner]) continue;
            DrawTexturePro(*theme->corner_tile, Rectangle{static_cast<float>(corner) * cell, 0.0f, cell, cell},
                           Rectangle{at[corner].x, at[corner].y, art * 6.0f, art * 6.0f}, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
        }
    }
}

// Side-on, blocks and ledges stand a little in front of the back layer: a
// soft shadow down and to the right of each, drawn before any of them so
// it only ever falls on the back.
void draw_shadows(const World& world, const View& view, const RenderContext& context, const Copy& copy) {
    if (context.theme == nullptr || context.theme->top_tile == nullptr) return;
    const float art = view.pixels_per_unit / 14.0f;
    const Color shade{0, 0, 0, 70};
    const float margin = wall_margin(context.theme);
    for (const WallBox& box : arena_walls(world)) {
        if (!copy.shows_box(box.center, fx_to_float(box.half.x), fx_to_float(box.half.y), margin)) continue;
        const Vector2 top_left = view.to_screen(Vec2(box.center.x - box.half.x, box.center.y + box.half.y));
        DrawRectangleRec(Rectangle{top_left.x + art * 2.0f, top_left.y + art * 3.0f, view.to_pixels(box.half.x) * 2.0f,
                                   view.to_pixels(box.half.y) * 2.0f},
                         shade);
    }
    if (!world.platforming()) return;
    for (const Platform& platform : arena_platforms(world)) {
        if (platform.vertical != 0) continue;
        if (!copy.shows_box(platform.center, fx_to_float(platform.half_width), 0.0f, 1.0f)) continue;
        const Vector2 from = view.to_screen(platform.center - Vec2(platform.half_width, 0));
        const Vector2 to = view.to_screen(platform.center + Vec2(platform.half_width, 0));
        DrawRectangleRec(Rectangle{std::fmin(from.x, to.x) + art * 2.0f, from.y + art * 3.0f, std::fabs(to.x - from.x),
                                   art * 5.0f},
                         Color{0, 0, 0, 55});
    }
}

void draw_dashed(Vector2 from, Vector2 to, float thickness, Color color, float dash = 11.0f, float gap = 9.0f) {
    const float span = std::hypot(to.x - from.x, to.y - from.y);
    if (span <= 0.0f) return;
    const Vector2 unit{(to.x - from.x) / span, (to.y - from.y) / span};
    for (float travelled = 0.0f; travelled < span; travelled += dash + gap) {
        const float end = std::fmin(travelled + dash, span);
        DrawLineEx(Vector2{from.x + unit.x * travelled, from.y + unit.y * travelled},
                   Vector2{from.x + unit.x * end, from.y + unit.y * end}, thickness, color);
    }
}

// One-way ledges are drawn thin, with a lip on the side you can land on and
// the slab hanging toward gravity, so the face you can stand on is the face
// that looks solid. A ledge gravity runs along catches nothing, and is drawn
// dashed until gravity turns to meet it.
void draw_platforms(const World& world, const View& view, const RenderContext& context, const Copy& copy) {
    const Color ledge = context.theme != nullptr ? context.theme->ledge : kPlatform;
    const Vec2 down = world.down();
    for (const Platform& platform : arena_platforms(world)) {
        const bool vertical = platform.vertical != 0;
        // The slab, its brackets, or its dashes, a little either side of it.
        const float length = fx_to_float(platform.half_width);
        if (!copy.shows_box(platform.center, vertical ? 0.0f : length, vertical ? length : 0.0f, 1.0f)) continue;
        const Vec2 along = vertical ? Vec2(0, platform.half_width) : Vec2(platform.half_width, 0);
        const Vector2 from = view.to_screen(platform.center - along);
        const Vector2 to = view.to_screen(platform.center + along);
        const fx pull = vertical ? down.x : down.y;
        if (!world.platforming() || fx_abs(pull) < fx_from_double(0.7)) {
            draw_dashed(from, to, 3.0f, fade(ledge, 0.45f));
            continue;
        }
        // As deep as the theme's ledge tile is drawn: five art pixels.
        const float kDepth = context.theme != nullptr && context.theme->ledge_tile != nullptr
                                 ? view.pixels_per_unit * 5.0f / 14.0f
                                 : 7.0f;
        const Vector2 slab = vertical ? Vector2{pull > 0 ? kDepth : -kDepth, 0.0f}
                                      : Vector2{0.0f, pull < 0 ? kDepth : -kDepth};
        const Rectangle rect{std::fmin(from.x, to.x) + std::fmin(slab.x, 0.0f),
                             std::fmin(from.y, to.y) + std::fmin(slab.y, 0.0f),
                             std::fabs(to.x - from.x) + std::fabs(slab.x), std::fabs(to.y - from.y) + std::fabs(slab.y)};
        const Theme* theme = context.theme;
        // A small bracket under each end of a ledge that hangs below its
        // face, so it reads as held up rather than floating.
        if (!vertical && theme != nullptr && theme->ledge_tile != nullptr) {
            const float art = view.pixels_per_unit / 14.0f;
            const float hang = pull < 0 ? 1.0f : -1.0f;
            const float face = pull < 0 ? rect.y + rect.height : rect.y;
            const Color iron = Color{static_cast<unsigned char>(ledge.r / 3), static_cast<unsigned char>(ledge.g / 3),
                                     static_cast<unsigned char>(ledge.b / 3), 255};
            for (const float end : {std::fmin(from.x, to.x) + art * 2.0f, std::fmax(from.x, to.x) - art * 2.0f}) {
                const float inward = end < (from.x + to.x) / 2.0f ? art * 3.0f : -art * 3.0f;
                fill_triangle(Vector2{end, face}, Vector2{end + inward, face}, Vector2{end, face + hang * art * 4.0f}, iron);
            }
        }
        if (theme != nullptr && theme->ledge_tile != nullptr) {
            // Lined up with the world along the ledge, but from the ledge's
            // own top down it, so the lip is always its top row.
            draw_tiles(*theme->ledge_tile, rect, view.pixels_per_unit, theme->ledge_size,
                       Vector2{view.to_screen(Vec2()).x, rect.y});
        } else {
            DrawRectangleRec(rect, theme != nullptr ? fade(theme->wall, 0.9f) : Color{60, 66, 86, 230});
            DrawLineEx(from, to, 3.0f, ledge);
        }
    }
}

}  // namespace

void draw_seat_mark(Vector2 center, float size, int seat, Color color) {
    const float r = size / 2.0f;
    const Color outline{10, 12, 16, 230};
    switch (((seat % kMaxPlayers) + kMaxPlayers) % kMaxPlayers) {
        case 0:
            DrawCircleV(center, r + 1.0f, outline);
            DrawCircleV(center, r, color);
            break;
        case 1:
            DrawRectangleV(Vector2{center.x - r - 1.0f, center.y - r - 1.0f}, Vector2{size + 2.0f, size + 2.0f}, outline);
            DrawRectangleV(Vector2{center.x - r, center.y - r}, Vector2{size, size}, color);
            break;
        case 2:
            DrawPoly(center, 3, r + 2.0f, -90.0f, outline);
            DrawPoly(center, 3, r + 0.5f, -90.0f, color);
            break;
        case 3:
            DrawPoly(center, 4, r + 1.5f, 0.0f, outline);
            DrawPoly(center, 4, r + 0.3f, 0.0f, color);
            break;
        case 4:
            DrawPoly(center, 5, r + 1.0f, -90.0f, outline);
            DrawPoly(center, 5, r, -90.0f, color);
            DrawPoly(center, 5, r * 0.45f, 90.0f, outline);
            break;
        case 5:
            DrawRectangleV(Vector2{center.x - r - 1.0f, center.y - r * 0.35f - 1.0f}, Vector2{size + 2.0f, r * 0.7f + 2.0f}, outline);
            DrawRectangleV(Vector2{center.x - r * 0.35f - 1.0f, center.y - r - 1.0f}, Vector2{r * 0.7f + 2.0f, size + 2.0f}, outline);
            DrawRectangleV(Vector2{center.x - r, center.y - r * 0.35f}, Vector2{size, r * 0.7f}, color);
            DrawRectangleV(Vector2{center.x - r * 0.35f, center.y - r}, Vector2{r * 0.7f, size}, color);
            break;
        case 6:
            DrawPoly(center, 3, r + 2.0f, 90.0f, outline);
            DrawPoly(center, 3, r + 0.5f, 90.0f, color);
            break;
        default:
            DrawPoly(center, 6, r + 1.0f, 0.0f, outline);
            DrawPoly(center, 6, r, 0.0f, color);
            break;
    }
}

bool has_teams(const GameConfig& config) {
    if (config.pvm()) return config.active_players() > 1;
    for (int a = 0; a < config.active_players(); ++a) {
        for (int b = a + 1; b < config.active_players(); ++b) {
            if (config.team_of_player(a) == config.team_of_player(b)) return true;
        }
    }
    return false;
}

namespace {

// The arena at the largest whole multiple of the art's scale, counted in the
// display's own pixels so every art pixel is a square of them, that fits
// `room`, centred in it; the rest of the window is letterbox. A room too
// small for even one multiple gets the fractional fit to `fallback`.
View fit_in(const GameConfig& config, Rectangle room, Rectangle fallback) {
    const float world_width = fx_to_float(config.arena_half_width) * 2.0f;
    const float world_height = fx_to_float(config.arena_half_height) * 2.0f;
    const float density = display_density();
    View view;
    const float scale =
        std::floor(std::fmin(room.width / world_width, room.height / world_height) * density / kArtPixels);
    if (scale >= 1.0f) {
        view.pixels_per_unit = scale * kArtPixels / density;
    } else {
        view.pixels_per_unit = std::fmin(fallback.width / world_width, fallback.height / world_height);
        room = fallback;
    }
    // The world's origin on a whole display pixel, so the art's grid is the display's.
    view.origin_x = std::round((room.x + room.width / 2.0f) * density) / density;
    view.origin_y = std::round((room.y + room.height / 2.0f) * density) / density;
    return view;
}

}  // namespace

View View::fit(const GameConfig& config, int screen_width, int screen_height, float margin_px) {
    const auto width = static_cast<float>(screen_width);
    const auto height = static_cast<float>(screen_height);
    const float tight = margin_px * 0.4f;
    return fit_in(config, Rectangle{tight, tight, width - tight * 2.0f, height - tight * 2.0f},
                  Rectangle{margin_px, margin_px, width - margin_px * 2.0f, height - margin_px * 2.0f});
}

View View::fit(const GameConfig& config, int screen_width, int screen_height, const Bands& bands) {
    const Rectangle room{bands.side, bands.top, static_cast<float>(screen_width) - bands.side * 2.0f,
                         static_cast<float>(screen_height) - bands.top - bands.bottom};
    return fit_in(config, room, room);
}

float display_density() {
    const int width = GetScreenWidth();
    const int render = GetRenderWidth();
    return width > 0 && render > 0 ? static_cast<float>(render) / static_cast<float>(width) : 1.0f;
}

namespace {

Rectangle arena_rect(const World& world, const View& view) {
    const Vector2 top_left = view.to_screen(Vec2(-world.half_width, world.half_height));
    return Rectangle{top_left.x, top_left.y, view.to_pixels(world.half_width) * 2.0f,
                     view.to_pixels(world.half_height) * 2.0f};
}

// A wrapping edge is a seam you can walk through, so it is drawn as a dashed
// portal rather than as the solid wall a non-wrapping edge is: an art
// pixel wide, the dashes four long with gaps of three.
void draw_edge(Vector2 from, Vector2 to, bool wraps, float unit, Color solid = kArenaEdge) {
    const float thickness = std::fmax(unit, 1.0f);
    if (!wraps) {
        DrawLineEx(from, to, thickness, solid);
        return;
    }
    draw_dashed(from, to, thickness, kSeam, 4.0f * unit, 3.0f * unit);
}

// An arrow on screen pointing along a world angle; world y is up, screen y down.
void draw_heading(Vector2 center, angle_t angle, float length, Color color) {
    const float radians = static_cast<float>(angle) * (2.0f * kPi / 65536.0f);
    const Vector2 unit{std::cos(radians), -std::sin(radians)};
    const Vector2 side{-unit.y, unit.x};
    const Vector2 tip{center.x + unit.x * length, center.y + unit.y * length};
    const Vector2 tail{center.x - unit.x * length, center.y - unit.y * length};
    DrawLineEx(tail, tip, 3.0f, color);
    const float barb = length * 0.55f;
    // raylib skips a triangle wound the wrong way, so the head is drawn in
    // both orders to show whichever way it points.
    DrawTriangle(tip, Vector2{tip.x - unit.x * barb - side.x * barb * 0.6f, tip.y - unit.y * barb - side.y * barb * 0.6f},
                 Vector2{tip.x - unit.x * barb + side.x * barb * 0.6f, tip.y - unit.y * barb + side.y * barb * 0.6f},
                 color);
    DrawTriangle(tip, Vector2{tip.x - unit.x * barb + side.x * barb * 0.6f, tip.y - unit.y * barb + side.y * barb * 0.6f},
                 Vector2{tip.x - unit.x * barb - side.x * barb * 0.6f, tip.y - unit.y * barb - side.y * barb * 0.6f},
                 color);
}

// What a world event is about to do, in a few words.
std::string describe_world_event(const WorldEvent& event, const World& world) {
    const auto wrap_change = [&](std::int32_t now, const char* edges) {
        const bool opens = event.value == 2 ? now == 0 : event.value != 0;
        return std::string(edges) + (opens ? " OPEN" : " CLOSE");
    };
    switch (event.action) {
        case kWorldGravity:
            return event.angle == world.gravity_angle ? std::string("GRAVITY HOLDS") : std::string("GRAVITY SHIFTS");
        case kWorldTurnGravity: return event.angle == kAngleHalf ? "GRAVITY FLIPS" : "GRAVITY TURNS";
        case kWorldPlayerGravity: return event.amount == 0 ? "GRAVITY LETS GO" : "GRAVITY CHANGES";
        case kWorldArrowGravity: return "ARROW DROP CHANGES";
        case kWorldWrapX: return wrap_change(world.wrap_x, "SIDES");
        case kWorldWrapY: return wrap_change(world.wrap_y, "TOP AND BOTTOM");
        case kWorldMoveWall: return "WALLS SHIFT";
        case kWorldMovePlatform: return "LEDGES SHIFT";
        default: return "THE LEVEL SHIFTS";
    }
}

// Under the clock in any match whose level can change: which way gravity
// pulls, and the next change while it is being telegraphed, counting down,
// with where gravity will point once it lands.
void draw_world_hud(const GameState& state, const GameConfig& config, int screen_width, int top) {
    if (config.world_event_count <= 0) return;
    const World& world = state.world;
    const float middle = static_cast<float>(screen_width) / 2.0f;
    const bool pulls = world.platforming() || world.gravity_arrow != 0;
    if (pulls) draw_heading(Vector2{middle, static_cast<float>(top) + 14.0f}, world.gravity_angle, 10.0f, kDim);

    int ticks = 0;
    const int index = next_world_event(config, state.tick, ticks);
    if (index < 0) return;
    const WorldEvent& event = config.world_events[index];
    if (event.warn <= 0 || ticks > event.warn) return;

    const float pulse = 0.6f + 0.4f * std::sin(static_cast<float>(state.tick) * 0.35f);
    char line[96];
    std::snprintf(line, sizeof(line), "%s  %d", describe_world_event(event, world).c_str(),
                  (ticks + kTickRate - 1) / kTickRate);
    const int text_top = top + 30;
    draw_text(line, static_cast<int>(middle) - text_width(line, Type::Label) / 2, text_top, Type::Label, fade(kWorldShift, pulse));
    if (event.action == kWorldGravity || event.action == kWorldTurnGravity) {
        const angle_t coming = event.action == kWorldGravity ? event.angle
                                                             : static_cast<angle_t>(world.gravity_angle + event.angle);
        draw_heading(Vector2{middle, static_cast<float>(text_top) + 40.0f}, coming, 14.0f, fade(kWorldShift, pulse));
    }
}

// In the arena, where a telegraphed change will land: an outline where a wall
// or ledge is about to appear, and a glow along edges about to open or close.
void draw_world_warnings(const GameState& state, const GameConfig& config, const View& view) {
    const World& world = state.world;
    const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(state.tick) * 0.35f);
    const Color color = fade(kWorldShift, 0.35f + 0.5f * pulse);
    for (int index = 0; index < std::clamp(config.world_event_count, 0, kMaxWorldEvents); ++index) {
        const WorldEvent& event = config.world_events[index];
        const int ticks = ticks_until(event, state.tick);
        if (event.warn <= 0 || ticks < 0 || ticks > event.warn) continue;
        switch (event.action) {
            case kWorldMoveWall: {
                if (event.target >= world.wall_count) break;
                const Vec2 half = event.size != Vec2() ? event.size : world.walls[event.target].half;
                const Vector2 top_left = view.to_screen(Vec2(event.position.x - half.x, event.position.y + half.y));
                DrawRectangleLinesEx(
                    Rectangle{top_left.x, top_left.y, view.to_pixels(half.x) * 2.0f, view.to_pixels(half.y) * 2.0f},
                    std::fmax(view.art_pixel(), 1.0f), color);
                break;
            }
            case kWorldMovePlatform: {
                if (event.target >= world.platform_count) break;
                const Platform& platform = world.platforms[event.target];
                const fx length = event.size.x != 0 ? event.size.x : platform.half_width;
                const Vec2 along = platform.vertical != 0 ? Vec2(0, length) : Vec2(length, 0);
                draw_dashed(view.to_screen(event.position - along), view.to_screen(event.position + along),
                            std::fmax(view.art_pixel(), 1.0f), color, 4.0f * view.art_pixel(), 3.0f * view.art_pixel());
                break;
            }
            case kWorldWrapX:
            case kWorldWrapY: {
                const bool sides = event.action == kWorldWrapX;
                const fx w = world.half_width;
                const fx h = world.half_height;
                const Vec2 ends[2][2] = {{Vec2(-w, -h), sides ? Vec2(-w, h) : Vec2(w, -h)},
                                         {sides ? Vec2(w, -h) : Vec2(-w, h), Vec2(w, h)}};
                for (const auto& edge : ends) {
                    DrawLineEx(view.to_screen(edge[0]), view.to_screen(edge[1]), 2.0f * view.art_pixel(), color);
                }
                break;
            }
            default: break;
        }
    }
}

}  // namespace

void draw_signal(Vector2 at, Signal signal) {
    if (signal == Signal::None) return;
    const int lit = signal == Signal::Good ? 3 : signal == Signal::Fair ? 2 : signal == Signal::Poor ? 1 : 0;
    const Color tone = signal == Signal::Good   ? Color{110, 220, 120, 255}
                       : signal == Signal::Fair ? Color{238, 196, 108, 255}
                                                : Color{235, 110, 100, 255};
    const Color unlit = signal == Signal::Measuring ? Color{96, 102, 118, 255} : Color{58, 62, 74, 255};
    for (int bar = 0; bar < 3; ++bar) {
        const float height = 4.0f + 4.0f * static_cast<float>(bar);
        DrawRectangleRec(Rectangle{at.x + 5.0f * static_cast<float>(bar), at.y - height, 3.0f, height},
                         bar < lit ? tone : unlit);
    }
    // Gone quiet: the bars struck through.
    if (signal == Signal::Lost) DrawLineEx(Vector2{at.x - 1.0f, at.y}, Vector2{at.x + 14.0f, at.y - 12.0f}, 2.0f, tone);
}

namespace {

// Pictures in the HUD, seven cells square, each cell two of the UI's
// pixels: a sword, point up and to the right over its guard, and a bow with
// an arrow on its string.
constexpr const char* kSwordIcon[7] = {"......X", ".....XX", "....XX.", "X..XX..", ".XXX...", ".XX....", "X.X...."};
constexpr const char* kBowIcon[7] = {".XX....", "X..X...", "X...X..", "XXXXXXX", "X...X..", "X..X...", ".XX...."};

void draw_hud_icon(const char* const (&rows)[7], int x, int y, Color color) {
    for (int row = 0; row < 7; ++row) {
        for (int column = 0; column < 7; ++column) {
            if (rows[row][column] == 'X') DrawRectangle(x + column * 2, y + row * 2, 2, 2, color);
        }
    }
}

void draw_seat_panel(const GameState& state, const GameConfig& config, const HudInfo& info, int seat, Rectangle area) {
    const PlayerState& player = state.players[seat];
    const PlayerRules& rules = config.player(seat);
    const Color color = seat_color(seat);
    const int x = static_cast<int>(area.x) + 8;
    const int y = static_cast<int>(area.y);

    // A quiet panel under the seat's lines, edged in its colour.
    const float panel_width = std::fmin(area.width - 4.0f, 240.0f);
    const float panel_height = std::fmin(area.height, 40.0f);
    DrawRectangleRec(Rectangle{area.x - 2.0f, area.y - 3.0f, panel_width, panel_height}, Color{8, 10, 14, 96});
    DrawRectangleRec(Rectangle{area.x - 2.0f, area.y - 3.0f, 3.0f, panel_height}, fade(color, player.alive ? 0.9f : 0.35f));

    char line[192];
    // The seat's number and who plays it, in the room left beside the round
    // pips and the link's bars. A crowded row drops what does not fit rather
    // than cutting it short: "P3 bot 0.75", then "P3 bot", then "P3".
    const std::string& who = info.seat_labels[seat];
    const int label_x = presentation().seat_marks ? x + 16 : x;
    const bool linked = info.signal[seat] != Signal::None;
    const int room = static_cast<int>(area.x + area.width) - label_x - info.rounds_to_win * 14 - (linked ? 24 : 0) - 12;
    const std::string number = "P" + std::to_string(seat + 1);
    const std::string first_word = who.substr(0, who.find(' '));
    std::string label = number + (who.empty() ? "" : " " + who);
    for (const std::string& shorter : {number + (first_word.empty() ? "" : " " + first_word), number}) {
        if (text_width(label, Type::Body) <= room) break;
        label = shorter;
    }
    label = fit_text(label, Type::Body, std::max(room, 24));
    // Deep seat colours are lightened to read on the dark panel.
    const Color ink = legible(color);
    if (presentation().seat_marks) {
        draw_seat_mark(Vector2{static_cast<float>(x) + 6.0f, static_cast<float>(y) + 9.0f}, 12.0f, seat, color);
    }
    draw_text(label, label_x, y, Type::Body, player.alive ? ink : fade(ink, 0.4f));
    if (linked) {
        draw_signal(Vector2{static_cast<float>(label_x + text_width(label, Type::Body) + 8), static_cast<float>(y) + 15.0f},
                    info.signal[seat]);
    }

    // What the seat fights with, as small pictures: a sword and a bow, each
    // only when it carries one.
    int text_x = x;
    if (rules.has_sword != 0) {
        draw_hud_icon(kSwordIcon, text_x, y + 22, style::kBright);
        text_x += 18;
    }
    if (rules.has_bow != 0) {
        draw_hud_icon(kBowIcon, text_x, y + 22, style::kBright);
        text_x += 18;
    }
    text_x += 4;
    if (rules.max_hp > 1) {
        std::snprintf(line, sizeof(line), "hp %d", player.hp);
        draw_text(line, text_x, y + 22, Type::Caption, kDim);
        text_x += 56;
    }
    if (rules.has_bow != 0) {
        // The quiver as arrows, special ones first in their colour; past
        // eight, a count.
        const int shown = std::min(player.ammo, 8);
        for (int i = 0; i < shown; ++i) {
            const bool special = i < player.special_ammo && player.special_kind != ArrowKind::Normal;
            const Color shaft = special ? arrow_kind_color(player.special_kind) : Color{226, 214, 186, 255};
            const float ax = static_cast<float>(text_x + i * 8);
            const float ay = static_cast<float>(y + 22);
            DrawRectangleRec(Rectangle{ax + 2.0f, ay + 3.0f, 2.0f, 10.0f}, shaft);
            fill_triangle(Vector2{ax, ay + 4.0f}, Vector2{ax + 6.0f, ay + 4.0f}, Vector2{ax + 3.0f, ay}, style::kBright);
            DrawRectangleRec(Rectangle{ax + 1.0f, ay + 12.0f, 4.0f, 2.0f}, fade(color, 0.9f));
        }
        if (player.ammo == 0) draw_text("0", text_x, y + 22, Type::Caption, fade(kDim, 0.8f));
        if (player.ammo > 8) {
            std::snprintf(line, sizeof(line), "+%d", player.ammo - 8);
            draw_text(line, text_x + 66, y + 22, Type::Caption, kDim);
        }
        text_x += std::max(shown * 8 + (player.ammo > 8 ? 26 : 0), 16) + 10;
    }
    // A shield pip: a small bubble per shield held.
    for (int i = 0; i < player.shield && i < 4; ++i) {
        const Vector2 pip{static_cast<float>(text_x + 6 + i * 14), static_cast<float>(y + 29)};
        DrawCircleV(pip, 5.0f, fade(kShieldColor, 0.35f));
        DrawCircleLinesV(pip, 5.0f, kShieldColor);
    }
    if (player.shield > 0) text_x += 14 * std::min(player.shield, std::uint8_t{4}) + 8;
    // Wings: a small white pair.
    if (player.wings != 0) {
        const Vector2 at{static_cast<float>(text_x + 8), static_cast<float>(y + 29)};
        fill_triangle(Vector2{at.x - 8, at.y - 5}, at, Vector2{at.x - 4, at.y + 3}, Color{236, 240, 255, 255});
        fill_triangle(at, Vector2{at.x + 8, at.y - 5}, Vector2{at.x + 4, at.y + 3}, Color{236, 240, 255, 255});
        text_x += 24;
    }

    // Headhunters: kills toward the goal, and how soon a fallen seat is back.
    if (config.kills_to_win > 0 && !config.pvm()) {
        std::snprintf(line, sizeof(line), "kills %d/%d", state.scores[seat], config.kills_to_win);
        draw_text(line, text_x, y + 22, Type::Caption, style::kBright);
        text_x += text_width(line, Type::Caption) + 10;
        if (player.alive == 0 && state.respawn_timers[seat] > 0) {
            std::snprintf(line, sizeof(line), "back in %.1f", static_cast<double>(state.respawn_timers[seat]) / kTickRate);
            draw_text(line, text_x, y + 22, Type::Caption, fade(ink, 0.8f));
        }
    }

    // Round pips for the team this seat plays on.
    const int team = config.team_of_player(seat);
    for (int pip = 0; pip < info.rounds_to_win; ++pip) {
        const Vector2 center{area.x + area.width - 16.0f - static_cast<float>(pip) * 14.0f, area.y + 9.0f};
        if (pip < info.team_wins[team]) {
            DrawCircleV(center, 5.0f, color);
        } else {
            DrawCircleLinesV(center, 5.0f, fade(color, 0.6f));
        }
    }
}

}  // namespace

GameState between_ticks(const GameState& previous, const GameState& current, float alpha) {
    GameState drawn = current;
    if (previous.tick + 1 != current.tick || alpha >= 1.0f) return drawn;
    const fx behind = fx_from_double(static_cast<double>(1.0f - std::fmax(alpha, 0.0f)));
    // Further than this in a tick is a teleport, a respawn, or a wrap the
    // world does not have, and is drawn where it landed.
    const fx teleport = fx_from_double(3.0);
    const auto blend = [&](Vec2& position, const Vec2& from) {
        const Vec2 step = shortest_delta(from, position, current.world);
        if (fx_abs(step.x) > teleport || fx_abs(step.y) > teleport) return;
        position = wrap_position(position - step.scaled(behind), current.world);
    };
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        PlayerState& player = drawn.players[seat];
        const PlayerState& before = previous.players[seat];
        if (player.present != 0 && player.alive != 0 && before.present != 0 && before.alive != 0) {
            blend(player.position, before.position);
        }
    }
    for (int index = 0; index < kMaxMonsters; ++index) {
        if (drawn.monsters[index].active != 0 && previous.monsters[index].active != 0) {
            blend(drawn.monsters[index].position, previous.monsters[index].position);
        }
    }
    for (int index = 0; index < kMaxArrows; ++index) {
        if (drawn.arrows[index].active != 0 && previous.arrows[index].active != 0) {
            blend(drawn.arrows[index].position, previous.arrows[index].position);
        }
    }
    return drawn;
}

void draw_arena(const World& world, const View& view, const RenderContext& context) {
    const Theme* theme = context.theme;
    ClearBackground(theme != nullptr ? theme->backdrop : kBackground);

    const Rectangle arena = arena_rect(world, view);
    bool floor = false;
    if (theme != nullptr && theme->back_tile != nullptr) {
        // Side-on, the arena is a place: its back layer, lined up with the
        // world so a wrapping edge meets itself.
        draw_tiles(*theme->back_tile, arena, view.pixels_per_unit, theme->back_size, Vector2{arena.x, arena.y});
        floor = true;
    } else if (theme != nullptr && theme->floor_tile != nullptr) {
        draw_tiles(*theme->floor_tile, arena, view.pixels_per_unit, theme->floor_size, view.to_screen(Vec2()));
        floor = true;
    } else if (theme == nullptr || theme->name == "standard") {
        floor = context.sprites != nullptr && context.sprites->draw_floor(arena, view.pixels_per_unit);
    }

    if (floor && theme != nullptr && theme->back_tile != nullptr) {
        // Light from above falling off toward the floor and the sides, so
        // the back layer recedes behind the blocks without any more detail.
        const int x = static_cast<int>(arena.x);
        const int y = static_cast<int>(arena.y);
        const int w = static_cast<int>(arena.width);
        const int h = static_cast<int>(arena.height);
        DrawRectangleGradientV(x, y, w, h / 3, Color{255, 255, 255, 14}, Color{255, 255, 255, 0});
        DrawRectangleGradientV(x, y + h / 2, w, h - h / 2, Color{0, 0, 0, 0}, Color{0, 0, 0, 70});
        DrawRectangleGradientH(x, y, w / 6, h, Color{0, 0, 0, 60}, Color{0, 0, 0, 0});
        DrawRectangleGradientH(x + w - w / 6, y, w / 6, h, Color{0, 0, 0, 0}, Color{0, 0, 0, 60});
    }
    if (floor && theme != nullptr && theme->back_tile != nullptr) {
        // A few motes drifting through the air: fireflies in the forest,
        // snow on ice, embers over lava, dust elsewhere. Few, slow, and
        // faint, and from the clock rather than the match, since they are
        // only for looking at.
        const double now = GetTime();
        const bool snow = theme->name == "ice";
        const bool embers = theme->name == "lava";
        const bool flies = theme->name == "forest";
        const Color tint = snow ? Color{230, 240, 255, 255}
                           : embers ? Color{255, 150, 70, 255}
                           : flies ? Color{200, 230, 120, 255}
                                   : Color{200, 205, 220, 255};
        const float mote = std::fmax(view.art_pixel(), 1.0f);
        for (int i = 0; i < 16; ++i) {
            const float seed_x = std::fmod(static_cast<float>(i) * 0.6180339f, 1.0f);
            const float seed_y = std::fmod(static_cast<float>(i) * 0.4142135f + 0.3f, 1.0f);
            const float speed = 0.012f + 0.008f * std::fmod(static_cast<float>(i) * 0.37f, 1.0f);
            const float travel = std::fmod(static_cast<float>(now) * speed + seed_y, 1.0f);
            const float fall = snow ? travel : 1.0f - travel;  // snow falls, the rest rise
            const float sway = std::sin(static_cast<float>(now) * 0.7f + static_cast<float>(i)) * 0.015f;
            const float mx = arena.x + std::fmod(seed_x + sway + 1.0f, 1.0f) * arena.width;
            const float my = arena.y + fall * arena.height;
            float alpha = 0.14f + 0.1f * std::sin(static_cast<float>(now) * 1.3f + static_cast<float>(i) * 2.1f);
            if (flies) alpha *= 1.6f;
            DrawRectangleRec(Rectangle{std::round(mx / mote) * mote, std::round(my / mote) * mote, mote, mote},
                             fade(tint, std::fmax(alpha, 0.0f)));
        }
    }
    // A quiet frame around the arena, set into the backdrop: an art pixel
    // wide, two out.
    const float art = view.art_pixel();
    DrawRectangleLinesEx(
        Rectangle{arena.x - 3.0f * art, arena.y - 3.0f * art, arena.width + 6.0f * art, arena.height + 6.0f * art},
        std::fmax(art, 1.0f), Color{0, 0, 0, 90});

    if (!floor) {
        DrawRectangleRec(arena, theme != nullptr ? theme->floor : kArenaFill);
        const Color grid = theme != nullptr ? theme->grid : kGrid;

        // One grid line per world unit, as a scale reference while tuning speeds.
        const int half_x = fx_floor_int(world.half_width);
        for (int x = -half_x; x <= half_x; ++x) {
            const Vector2 from = view.to_screen(Vec2(fx_from_int(x), -world.half_height));
            const Vector2 to = view.to_screen(Vec2(fx_from_int(x), world.half_height));
            DrawLineV(from, to, grid);
        }
        const int half_y = fx_floor_int(world.half_height);
        for (int y = -half_y; y <= half_y; ++y) {
            const Vector2 from = view.to_screen(Vec2(-world.half_width, fx_from_int(y)));
            const Vector2 to = view.to_screen(Vec2(world.half_width, fx_from_int(y)));
            DrawLineV(from, to, grid);
        }
    }

    const Vector2 corner[4] = {
        view.to_screen(Vec2(-world.half_width, world.half_height)),   // top left
        view.to_screen(Vec2(world.half_width, world.half_height)),    // top right
        view.to_screen(Vec2(world.half_width, -world.half_height)),   // bottom right
        view.to_screen(Vec2(-world.half_width, -world.half_height)),  // bottom left
    };
    const Color edge = theme != nullptr ? theme->edge : kArenaEdge;
    draw_edge(corner[0], corner[1], world.wrap_y != 0, art, edge);  // top
    draw_edge(corner[1], corner[2], world.wrap_x != 0, art, edge);  // right
    draw_edge(corner[2], corner[3], world.wrap_y != 0, art, edge);  // bottom
    draw_edge(corner[3], corner[0], world.wrap_x != 0, art, edge);  // left
}

bool draw_look_preview(const SpriteSet& sprites, const PlayerLook& look, int seat, Vector2 center,
                       float pixels_per_unit) {
    const SpriteSpec* sprite = sprites.manifest().player(seat, look.kit);
    const AnimSpec* idle = sprite != nullptr ? sprite->find("idle") : nullptr;
    if (idle == nullptr) return false;
    sprites.draw_frame(*sprite, *idle, 0, 0, center, pixels_per_unit, hue_color(look.hue));
    return true;
}

void draw_look_swatch(const PlayerLook& look, Rectangle box) {
    DrawRectangleRec(Rectangle{box.x - 1.0f, box.y - 1.0f, box.width + 2.0f, box.height + 2.0f}, Color{8, 9, 12, 255});
    DrawRectangleRec(box, hue_color(look.hue));
    DrawRectangleLinesEx(box, 1.0f, Color{255, 255, 255, 60});
}

void draw_arena_thumbnail(const GameState& state, const Rectangle& box, const Theme* theme) {
    const World& world = state.world;
    const float half_w = fx_to_float(world.half_width);
    const float half_h = fx_to_float(world.half_height);
    if (half_w <= 0.0f || half_h <= 0.0f) return;
    View view;
    view.pixels_per_unit = std::fmin((box.width - 8.0f) / (half_w * 2.0f), (box.height - 8.0f) / (half_h * 2.0f));
    view.origin_x = box.x + box.width / 2.0f;
    view.origin_y = box.y + box.height / 2.0f;

    DrawRectangleRec(box, fade(theme != nullptr ? theme->backdrop : kBackground, 0.92f));
    const Rectangle arena = arena_rect(world, view);
    if (theme != nullptr) {
        // The arena lit from above, falling off toward its floor.
        DrawRectangleRec(arena, theme->floor);
        DrawRectangleGradientV(static_cast<int>(arena.x), static_cast<int>(arena.y + arena.height / 2.0f),
                               static_cast<int>(arena.width), static_cast<int>(arena.height / 2.0f), Color{0, 0, 0, 0},
                               Color{0, 0, 0, 60});
    } else {
        DrawRectangleRec(arena, kArenaFill);
    }
    const Color wall_color = theme != nullptr ? theme->wall : Color{88, 98, 122, 255};
    for (const WallBox& wall : arena_walls(world)) {
        const Vector2 corner = view.to_screen(Vec2(wall.center.x - wall.half.x, wall.center.y + wall.half.y));
        const Vector2 size{view.to_pixels(wall.half.x) * 2.0f, view.to_pixels(wall.half.y) * 2.0f};
        if (theme != nullptr) DrawRectangleV(Vector2{corner.x + 1.0f, corner.y + 2.0f}, size, Color{0, 0, 0, 60});
        DrawRectangleV(corner, size, wall_color);
        if (theme != nullptr) DrawRectangleV(corner, Vector2{size.x, std::fmin(2.0f, size.y)}, theme->edge);
    }
    for (const Platform& platform : arena_platforms(world)) {
        const Vec2 along = platform.vertical != 0 ? Vec2(0, platform.half_width) : Vec2(platform.half_width, 0);
        DrawLineEx(view.to_screen(platform.center - along), view.to_screen(platform.center + along), 2.0f,
                   theme != nullptr ? theme->ledge : kPlatform);
    }
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        const PlayerState& player = state.players[seat];
        if (player.present != 0) DrawCircleV(view.to_screen(player.position), 3.0f, seat_color(seat));
    }
    const Vector2 corner[4] = {
        view.to_screen(Vec2(-world.half_width, world.half_height)),
        view.to_screen(Vec2(world.half_width, world.half_height)),
        view.to_screen(Vec2(world.half_width, -world.half_height)),
        view.to_screen(Vec2(-world.half_width, -world.half_height)),
    };
    for (int side = 0; side < 4; ++side) {
        const bool wraps = side % 2 == 0 ? world.wrap_y != 0 : world.wrap_x != 0;
        const Vector2 from = corner[side];
        const Vector2 to = corner[(side + 1) % 4];
        if (wraps) {
            draw_dashed(from, to, 2.0f, kSeam);
        } else {
            DrawLineEx(from, to, 2.0f, kArenaEdge);
        }
    }
    // Which way players fall, from the corner, when they fall at all.
    if (world.platforming()) draw_heading(Vector2{box.x + box.width - 14.0f, box.y + 14.0f}, world.gravity_angle, 8.0f, kWorldShift);
}

namespace {

// How far from its position anything drawn for a body, an arrow, or a chest
// can reach, in world units, and generously: the largest sprite there is,
// squashed or stretched about any anchor, with what is drawn about it
// (wings, a shield, pips, a crown, a sword's arc, a portal, a fallen body
// knocked aside with the arrow still in it).
struct Reach {
    float player = 0.0f;
    float monster = 0.0f;
    float arrow = 0.0f;
    float pickup = 0.0f;
};

Reach reach_of(const GameConfig& config, const RenderContext& context) {
    float sprite = 0.0f;
    float chest = 0.0f;
    if (context.sprites != nullptr) {
        const SpriteManifest& manifest = context.sprites->manifest();
        for (const SpriteSpec& spec : manifest.sprites) {
            const float tall = spec.frame_width > 0
                                   ? static_cast<float>(spec.frame_height) / static_cast<float>(spec.frame_width)
                                   : 1.0f;
            sprite = std::fmax(sprite, spec.size * std::fmax(tall, 1.0f));
        }
        chest = manifest.pickup_size;
    }
    float body = 0.0f;
    float sword = 0.0f;
    for (int seat = 0; seat < config.active_players(); ++seat) {
        body = std::fmax(body, fx_to_float(shape_bounding_radius(config.player(seat).body())));
        sword = std::fmax(sword, fx_to_float(config.player(seat).sword_reach));
    }
    float knocked = 0.0f;
    if (context.vfx != nullptr) {
        for (int seat = 0; seat < kMaxPlayers; ++seat) {
            const Vector2 knock = context.vfx->knock(seat);
            knocked = std::fmax(knocked, std::hypot(knock.x, knock.y));
        }
    }
    float beast = 0.0f;
    for (int kind = 0; kind < config.monster_kind_count && kind < kMaxMonsterKinds; ++kind) {
        beast = std::fmax(beast, fx_to_float(shape_bounding_radius(config.monster_kinds[kind].body())));
    }
    Reach reach;
    reach.player = std::fmax(body + 1.5f * sprite + 3.0f + knocked, sword + 0.5f);
    reach.monster = 1.6f * beast + 1.5f * sprite + 1.0f;
    reach.arrow = std::fmax(4.0f, fx_to_float(config.explosion_radius) + 0.5f);
    reach.pickup = 2.0f * fx_to_float(config.pickup_radius) + 1.5f * chest + 0.5f;
    return reach;
}

// How far a monster's windup can be drawn from it. A lunge's path is drawn
// however far it goes, so it shows in every copy.
float telegraph_reach(const Monster& monster, const GameConfig& config) {
    constexpr float kEverywhere = 1e9f;
    if (monster.active == 0) return 0.0f;
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    if (monster.ability <= 0 || monster.ability > kind.ability_count) return 0.0f;
    const AbilityRules& ability = config.ability_of(kind, monster.ability - 1);
    const float body = fx_to_float(shape_bounding_radius(kind.body()));
    switch (ability.type) {
        case kAbilityMelee:
        case kAbilitySlam: return body + fx_to_float(ability.reach) + 0.5f;
        case kAbilityProjectile: return 6.5f;  // each shot's line runs six units out
        case kAbilitySummon: return body + 1.0f;
        default: return kEverywhere;
    }
}

// Everything in the arena, clipped to it: drawn again shifted by one arena on
// a wrapping axis, so something standing on the seam is visible from both
// sides. Each shifted copy holds only what could show inside the arena from
// it, which is usually nothing but the walls along an edge and whoever is
// near one: drawing all of it nine times over was most of a frame. `debug`
// outlines hitboxes as they are drawn, for a scene drawn straight to the
// screen, and then every copy is drawn whole, its velocity lines and all.
void draw_world_layer(const GameState& state, const GameConfig& config, const View& view, const RenderContext& context,
                      bool debug) {
    const World& world = state.world;
    const int span_x = world.wrap_x != 0 ? 1 : 0;
    const int span_y = world.wrap_y != 0 ? 1 : 0;
    const float shift_x = view.to_pixels(world.half_width) * 2.0f;
    const float shift_y = view.to_pixels(world.half_height) * 2.0f;
    const int players = config.active_players();
    const Reach reach = span_x + span_y > 0 ? reach_of(config, context) : Reach{};

    const Rectangle arena = arena_rect(world, view);
    BeginScissorMode(static_cast<int>(arena.x), static_cast<int>(arena.y), static_cast<int>(arena.width),
                     static_cast<int>(arena.height));

    // Copy (tile_x, tile_y), drawn through `shifted`; screen y runs down, so a
    // copy below the arena is one arena lower in the world.
    const auto copy_at = [&](int tile_x, int tile_y, View& shifted) {
        shifted = view;
        shifted.origin_x += static_cast<float>(tile_x) * shift_x;
        shifted.origin_y += static_cast<float>(tile_y) * shift_y;
        Copy copy;
        copy.dx = static_cast<float>(tile_x) * fx_to_float(world.half_width) * 2.0f;
        copy.dy = -static_cast<float>(tile_y) * fx_to_float(world.half_height) * 2.0f;
        copy.half_width = fx_to_float(world.half_width);
        copy.half_height = fx_to_float(world.half_height);
        copy.everything = debug || (tile_x == 0 && tile_y == 0);
        copy.slack = 0.25f + 3.0f / std::fmax(view.pixels_per_unit, 1.0f);
        return copy;
    };
    View shifted;
    for (int tile_x = -span_x; tile_x <= span_x; ++tile_x) {
        for (int tile_y = -span_y; tile_y <= span_y; ++tile_y) {
            const Copy copy = copy_at(tile_x, tile_y, shifted);
            draw_shadows(world, shifted, context, copy);
        }
    }
    for (int tile_x = -span_x; tile_x <= span_x; ++tile_x) {
        for (int tile_y = -span_y; tile_y <= span_y; ++tile_y) {
            const Copy copy = copy_at(tile_x, tile_y, shifted);
            // The arena on the screen, for the effects, which cull themselves.
            const Rectangle within{arena.x - 2.0f, arena.y - 2.0f, arena.width + 4.0f, arena.height + 4.0f};
            const Rectangle* clip = copy.everything ? nullptr : &within;
            const auto telegraphs = [&](bool above) {
                for (const Monster& monster : state.monsters) {
                    if (monster.active == 0) continue;
                    if (!copy.shows(monster.position, telegraph_reach(monster, config))) continue;
                    draw_monster_telegraph(monster, config, world, shifted, above);
                }
            };

            draw_arrows(state, config, shifted, context, debug, true, copy, reach.arrow);
            draw_walls(world, shifted, context, copy);
            draw_platforms(world, shifted, context, copy);
            draw_pickups(state, config, shifted, context, copy, reach.pickup);
            if (context.vfx != nullptr) draw_vfx_below(*context.vfx, shifted, clip);
            if (context.vfx != nullptr) draw_corpses(*context.vfx, config, shifted, context, copy, reach.monster);
            telegraphs(false);
            for (int slot = 0; slot < kMaxMonsters; ++slot) {
                const Monster& monster = state.monsters[slot];
                if (monster.active == 0 || !copy.shows(monster.position, reach.monster)) continue;
                draw_monster(monster, config, world, shifted, context, state.tick, debug, slot);
            }
            draw_arrows(state, config, shifted, context, debug, false, copy, reach.arrow);
            for (int seat = 0; seat < players; ++seat) {
                if (!copy.shows(state.players[seat].position, reach.player)) continue;
                draw_sword(state.players[seat], config.player(seat), shifted, seat, debug);
            }
            for (int seat = 0; seat < players; ++seat) {
                if (!copy.shows(state.players[seat].position, reach.player)) continue;
                draw_dash_streaks(state.players[seat], config.player(seat), shifted);
                draw_player(state.players[seat], config, world, shifted, seat, context, state.tick, debug);
            }
            if (context.vfx != nullptr) draw_vfx_above(*context.vfx, shifted, clip);
            // The next threat over everything, so a burst never hides it.
            telegraphs(true);
        }
    }

    draw_world_warnings(state, config, view);
    EndScissorMode();
}

// Every hitbox as the simulation tests it, at the screen's resolution over
// the scene: bodies, the velocity they carry, live swords, and arrows.
void draw_hitboxes(const GameState& state, const GameConfig& config, const View& view) {
    const World& world = state.world;
    const int span_x = world.wrap_x != 0 ? 1 : 0;
    const int span_y = world.wrap_y != 0 ? 1 : 0;
    const Rectangle arena = arena_rect(world, view);
    BeginScissorMode(static_cast<int>(arena.x), static_cast<int>(arena.y), static_cast<int>(arena.width),
                     static_cast<int>(arena.height));
    for (int tile_x = -span_x; tile_x <= span_x; ++tile_x) {
        for (int tile_y = -span_y; tile_y <= span_y; ++tile_y) {
            View shifted = view;
            shifted.origin_x += static_cast<float>(tile_x) * view.to_pixels(world.half_width) * 2.0f;
            shifted.origin_y += static_cast<float>(tile_y) * view.to_pixels(world.half_height) * 2.0f;
            for (int seat = 0; seat < config.active_players(); ++seat) {
                const PlayerState& player = state.players[seat];
                if (player.present == 0 || player.alive == 0) continue;
                const Vector2 center = shifted.to_screen(player.position);
                draw_shape(center, config.player(seat).body(), shifted, kDebug, false, 1.0f);
                const Vec2 velocity_tip = player.position + player.velocity.scaled(fx_from_double(0.15));
                DrawLineEx(center, shifted.to_screen(velocity_tip), 1.0f, kDebug);
                draw_sword_hitbox(player, config.player(seat), shifted);
            }
            for (const Monster& monster : state.monsters) {
                if (monster.active == 0) continue;
                draw_shape(shifted.to_screen(monster.position), config.monster_kinds[monster.kind].body(), shifted, kDebug,
                           false, 1.0f);
            }
            for (const Arrow& arrow : state.arrows) {
                if (arrow.active == 0) continue;
                DrawCircleLinesV(shifted.to_screen(arrow.position), shifted.to_pixels(config.arrow_radius), kDebug);
            }
        }
    }
    EndScissorMode();
}

// Health bars sit above the body and would be clipped by the arena, so
// they are drawn once, unshifted, outside it, at the screen's resolution.
void draw_bars(const GameState& state, const GameConfig& config, const View& view, const RenderContext& context) {
    for (const Monster& monster : state.monsters) draw_monster_bar(monster, config, view);
    for (int seat = 0; seat < config.active_players(); ++seat) {
        draw_player_bar(state.players[seat], config.player(seat), view, seat);
        draw_seat_tag(state.players[seat], config, view, seat, context, state.tick);
    }
}

// The textures the scene is drawn through: the world at an art pixel to a
// pixel, and a layer for what is laid over it faintly. Kept from frame to
// frame, and made again when the arena changes size.
RenderTexture2D scene_target{};
RenderTexture2D faint_target{};

bool fit_target(RenderTexture2D& target, int width, int height) {
    if (target.id != 0 && target.texture.width == width && target.texture.height == height) return true;
    if (target.id != 0) UnloadRenderTexture(target);
    target = LoadRenderTexture(width, height);
    if (target.id == 0) return false;
    SetTextureFilter(target.texture, TEXTURE_FILTER_POINT);
    return true;
}

// Art pixels of backdrop around the arena in the scene's texture, room for
// the frame set into it.
constexpr int kSceneMargin = 4;

}  // namespace

void draw_match(const GameState& state, const GameConfig& config, const View& view, const RenderContext& context,
                bool debug) {
    const PresentationScope presented(context.presentation);
    draw_world_layer(state, config, view, context, debug);
    if (context.vfx != nullptr) context.vfx->draw_text(view);
    draw_bars(state, config, view, context);
}

View draw_scene(const GameState& state, const GameConfig& config, const View& view, const RenderContext& context,
                bool debug, const Framing& framing, const std::function<void(const View&)>& faint) {
    const PresentationScope presented(context.presentation);
    const World& world = state.world;
    const float density = display_density();
    // Display pixels to an art pixel, which the view was fitted to make whole.
    const float scale = view.pixels_per_unit * density / kArtPixels;
    const int whole = static_cast<int>(std::lround(scale));
    const float art_width = fx_to_float(world.half_width) * 2.0f * kArtPixels;
    const float art_height = fx_to_float(world.half_height) * 2.0f * kArtPixels;
    const int width = static_cast<int>(std::ceil(art_width - 0.01f)) + 2 * kSceneMargin;
    const int height = static_cast<int>(std::ceil(art_height - 0.01f)) + 2 * kSceneMargin;
    const bool on_grid = whole >= 1 && std::fabs(scale - static_cast<float>(whole)) < 0.01f && width > 0 && height > 0 &&
                         fit_target(scene_target, width, height);

    if (!on_grid) {
        // A window too small for the art at even its own size: the scene
        // goes straight to the screen at the fractional fit, shaken and
        // closed in on by the same amounts.
        View shown = view;
        shown.origin_x += std::round(framing.shake.x) * view.art_pixel();
        shown.origin_y += std::round(framing.shake.y) * view.art_pixel();
        if (framing.close > 0.0f) {
            const float cx = fx_to_float(framing.focus.x);
            const float cy = fx_to_float(framing.focus.y);
            const float on_x = shown.origin_x + cx * shown.pixels_per_unit;
            const float on_y = shown.origin_y - cy * shown.pixels_per_unit;
            const float to_x = on_x + (static_cast<float>(GetScreenWidth()) / 2.0f - on_x) * framing.close;
            const float to_y = on_y + (static_cast<float>(GetScreenHeight()) / 2.0f - on_y) * framing.close;
            shown.pixels_per_unit *= 1.0f + 0.6f * framing.close;
            shown.origin_x = to_x - cx * shown.pixels_per_unit;
            shown.origin_y = to_y + cy * shown.pixels_per_unit;
        }
        const int screen_width = GetScreenWidth();
        const int screen_height = GetScreenHeight();
        const bool layer = faint && fit_target(faint_target, screen_width, screen_height);
        if (layer) {
            BeginTextureMode(faint_target);
            ClearBackground(BLANK);
            faint(shown);
            EndTextureMode();
        }
        draw_arena(world, shown, context);
        if (layer) {
            DrawTextureRec(faint_target.texture,
                           Rectangle{0.0f, 0.0f, static_cast<float>(screen_width), -static_cast<float>(screen_height)},
                           Vector2{0.0f, 0.0f}, Fade(WHITE, 0.35f));
        }
        draw_match(state, config, shown, context, debug);
        return shown;
    }

    // The scene at an art pixel to a pixel, the world's origin on a whole one.
    View art;
    art.pixels_per_unit = kArtPixels;
    art.origin_x = static_cast<float>(kSceneMargin) + std::round(art_width / 2.0f);
    art.origin_y = static_cast<float>(kSceneMargin) + std::round(art_height / 2.0f);
    art.snap = true;
    // Rendered textures come out upside down, hence the negative heights.
    const Rectangle whole_texture{0.0f, 0.0f, static_cast<float>(width), -static_cast<float>(height)};
    const bool faint_ready = faint && fit_target(faint_target, width, height);
    if (faint_ready) {
        BeginTextureMode(faint_target);
        ClearBackground(BLANK);
        faint(art);
        EndTextureMode();
    }
    BeginTextureMode(scene_target);
    draw_arena(world, art, context);
    // The faint layer, whole, at a third, as sprites draw opaque.
    if (faint_ready) DrawTextureRec(faint_target.texture, whole_texture, Vector2{0.0f, 0.0f}, Fade(WHITE, 0.35f));
    draw_world_layer(state, config, art, context, false);
    EndTextureMode();

    // On the screen at the whole multiple, or more in the final blow's
    // close-up, which steps in by whole multiples as it eases toward the
    // middle; the shake moves it by whole art pixels.
    int zoom = whole;
    float origin_x = view.origin_x * density;
    float origin_y = view.origin_y * density;
    if (framing.close > 0.0f) {
        const int extra = std::max(1, static_cast<int>(std::lround(static_cast<float>(whole) * 0.6f)));
        zoom = whole + static_cast<int>(std::lround(static_cast<float>(extra) * std::clamp(framing.close, 0.0f, 1.0f)));
        const float cx = fx_to_float(framing.focus.x) * kArtPixels;
        const float cy = fx_to_float(framing.focus.y) * kArtPixels;
        const float on_x = origin_x + cx * static_cast<float>(whole);
        const float on_y = origin_y - cy * static_cast<float>(whole);
        const float to_x = on_x + (static_cast<float>(GetRenderWidth()) / 2.0f - on_x) * framing.close;
        const float to_y = on_y + (static_cast<float>(GetRenderHeight()) / 2.0f - on_y) * framing.close;
        origin_x = to_x - cx * static_cast<float>(zoom);
        origin_y = to_y + cy * static_cast<float>(zoom);
    }
    origin_x = std::round(origin_x + std::round(framing.shake.x) * static_cast<float>(zoom));
    origin_y = std::round(origin_y + std::round(framing.shake.y) * static_cast<float>(zoom));
    const float left = origin_x - art.origin_x * static_cast<float>(zoom);
    const float top = origin_y - art.origin_y * static_cast<float>(zoom);

    const Theme* theme = context.theme;
    ClearBackground(theme != nullptr ? theme->backdrop : kBackground);
    // Laid down as it is: what the texture holds is already blended, and
    // blending it again would let the backdrop through its alpha.
    rlSetBlendFactors(RL_ONE, RL_ZERO, RL_FUNC_ADD);
    BeginBlendMode(BLEND_CUSTOM);
    DrawTexturePro(scene_target.texture, whole_texture,
                   Rectangle{left / density, top / density, static_cast<float>(width * zoom) / density,
                             static_cast<float>(height * zoom) / density},
                   Vector2{0.0f, 0.0f}, 0.0f, WHITE);
    EndBlendMode();

    // Where the world landed, for what goes over it at the screen's resolution.
    View shown;
    shown.pixels_per_unit = kArtPixels * static_cast<float>(zoom) / density;
    shown.origin_x = origin_x / density;
    shown.origin_y = origin_y / density;
    if (debug) draw_hitboxes(state, config, shown);
    if (context.vfx != nullptr) context.vfx->draw_text(shown);
    draw_bars(state, config, shown, context);
    return shown;
}

void release_scene() {
    if (scene_target.id != 0) UnloadRenderTexture(scene_target);
    if (faint_target.id != 0) UnloadRenderTexture(faint_target);
    scene_target = RenderTexture2D{};
    faint_target = RenderTexture2D{};
}

void draw_player_preview(const PlayerState& player, const GameConfig& config, const View& view, int seat,
                         const RenderContext& context, std::uint32_t tick, bool debug) {
    const PresentationScope presented(context.presentation);
    draw_sword(player, config.player(seat), view, seat, debug);
    draw_player(player, config, world_from_config(config), view, seat, context, tick, debug);
}

void draw_monster_preview(const Monster& monster, const GameConfig& config, const View& view,
                          const RenderContext& context, std::uint32_t tick, bool debug) {
    if (monster.active == 0) {
        // A body, falling on the clock.
        const Vector2 center = view.to_screen(monster.position);
        const MonsterRules& kind = config.monster_kinds[monster.kind];
        const SpriteSpec* sprite = context.sprites != nullptr ? context.sprites->monster_sprite(kind) : nullptr;
        if (sprite != nullptr) {
            const Pose pose = monster_pose(*sprite, monster, config, world_from_config(config), tick);
            if (pose.anim != nullptr) {
                context.sprites->draw_frame(*sprite, *pose.anim, pose.frame, pose.facing, center, view.pixels_per_unit,
                                            monster_color(monster.kind));
                return;
            }
        }
        draw_shape(center, kind.body(), view, fade(monster_color(monster.kind), 0.6f), true);
        return;
    }
    draw_monster_telegraph(monster, config, world_from_config(config), view, false);
    draw_monster(monster, config, world_from_config(config), view, context, tick, debug);
    draw_monster_telegraph(monster, config, world_from_config(config), view, true);
}

namespace {
// "0:54" from ticks, rounded up, for the time a run has left.
std::string format_ticks_short(int ticks) {
    const int seconds = (ticks + kTickRate - 1) / kTickRate;
    char text[16];
    std::snprintf(text, sizeof(text), "%d:%02d", seconds / 60, seconds % 60);
    return text;
}
}  // namespace

View::Bands hud_bands(const GameConfig& config, bool run_clock, bool footer, bool timeline) {
    // These follow draw_hud's layout, in the UI's units.
    const bool clock_shown = config.round_time > 0 || run_clock;
    const int clock_bottom = run_clock && config.round_time > 0 ? 62 : 50;
    const int under_clock = clock_shown ? clock_bottom : 16;
    const bool stages = config.pvm() && config.stage_count > 0;
    int top = clock_shown ? std::max(48, clock_bottom) : 48;
    if (stages) top = std::max(top, under_clock + 40);
    if (config.world_event_count > 0) top = std::max(top, under_clock + (stages ? 44 : 0) + 26);
    int bottom = footer ? 52 : 34;
    if (timeline) bottom = 82;
    const float scale = ui_scale();
    return View::Bands{static_cast<float>(top + 4) * scale, static_cast<float>(bottom) * scale, 8.0f * scale};
}

void draw_hud(const GameState& state, const GameConfig& config, const View& view, const HudInfo& info) {
    (void)view;
    const PresentationScope presented(info.presentation);
    const int screen_width = ui_width();
    const int screen_height = ui_height();
    const int players = config.active_players();

    // One panel per seat across the top. A duel keeps its two panels in the
    // corners with the clock between them; a lobby shares the row.
    // Without a clock the stage line takes its place in this row, and it is wider.
    const bool clock_shown = config.round_time > 0 || info.run_ticks >= 0;
    const bool stage_in_row = config.pvm() && config.stage_count > 0 && !clock_shown;
    const float clock_gap = stage_in_row          ? static_cast<float>(text_width("STAGE 8 / 8", Type::Label) + 64)
                            : info.run_ticks >= 0 ? static_cast<float>(text_width("0:00.00", Type::Heading) + 64)
                                                  : 140.0f;
    if (players <= 2) {
        const float width = (static_cast<float>(screen_width) - clock_gap) / 2.0f;
        for (int seat = 0; seat < players; ++seat) {
            const float x = seat == 0 ? 10.0f : static_cast<float>(screen_width) / 2.0f + clock_gap / 2.0f;
            draw_seat_panel(state, config, info, seat, Rectangle{x, 10.0f, width - 10.0f, 56.0f});
        }
    } else {
        const int per_row = players <= 4 ? 2 : 4;
        const float width = (static_cast<float>(screen_width) - clock_gap) / 2.0f / static_cast<float>(per_row);
        for (int seat = 0; seat < players; ++seat) {
            const int half = seat % 2;  // alternate sides, so seat 1 and seat 2 face off across the clock
            const int column = seat / 2 % per_row;
            const int row = seat / (2 * per_row);
            const float base = half == 0 ? 10.0f : static_cast<float>(screen_width) / 2.0f + clock_gap / 2.0f;
            draw_seat_panel(state, config, info, seat,
                            Rectangle{base + static_cast<float>(column) * width, 6.0f + static_cast<float>(row) * 40.0f,
                                      width - 6.0f, 38.0f});
        }
    }

    // Round clock, centered. A round with no limit shows nothing here.
    // A run against the clock counts up, to the hundredth, with the time left
    // small under it and each split's gain or loss beside it as it is made.
    int clock_bottom = 50;
    if (info.run_ticks >= 0) {
        const std::string clock = format_run(info.run_ticks);
        const int clock_width = text_width(clock, Type::Heading);
        draw_text(clock, screen_width / 2 - clock_width / 2, 14, Type::Heading, style::kBright);
        if (config.round_time > 0) {
            const int remaining = std::max(config.round_time - static_cast<int>(state.tick), 0);
            const std::string left = format_ticks_short(remaining) + " left";
            draw_text(left, screen_width / 2 - text_width(left, Type::Caption) / 2, 46, Type::Caption, kDim);
            clock_bottom = 62;
        }
        if (!info.split.empty() && info.split_shown > 0.0f) {
            const Color tone = info.split_ahead ? Color{110, 220, 120, 255} : Color{235, 110, 100, 255};
            draw_text(info.split, screen_width / 2 + clock_width / 2 + 14, 20, Type::Label,
                     fade(tone, std::clamp(info.split_shown * 2.0f, 0.0f, 1.0f)));
        }
    } else if (config.round_time > 0) {
        const int remaining_ticks = config.round_time - static_cast<int>(state.tick);
        const int seconds = remaining_ticks > 0 ? (remaining_ticks + kTickRate - 1) / kTickRate : 0;
        char clock[32];
        std::snprintf(clock, sizeof(clock), "%d", seconds);
        draw_text(clock, screen_width / 2 - text_width(clock, Type::Heading) / 2, 14, Type::Heading, style::kBright);
    }

    // Stage progress in PvM, under the clock.
    if (config.pvm() && config.stage_count > 0) {
        char line[96];
        // One stage is counted in its waves instead, and a single wave not
        // at all.
        const int shown = std::min(state.stage.index + 1, config.stage_count);
        const StageRules& rules = config.stages[std::min(state.stage.index, std::max(config.stage_count - 1, 0))];
        const int waves = std::clamp(rules.wave_count, 1, kMaxStageWaves);
        int started = 0;
        for (int wave = 0; wave < waves; ++wave) started += state.stage.wave_started[wave] >= 0 ? 1 : 0;
        if (config.stage_count > 1) {
            std::snprintf(line, sizeof(line), "STAGE %d / %d", shown, config.stage_count);
        } else if (waves > 1) {
            std::snprintf(line, sizeof(line), "WAVE %d / %d", std::max(started, 1), waves);
        } else {
            line[0] = '\0';
        }
        const int top = clock_shown ? clock_bottom : 16;
        draw_text(line, screen_width / 2 - text_width(line, Type::Label) / 2, top, Type::Label, style::kStatus);
        if (state.stage.intermission > 0) {
            std::snprintf(line, sizeof(line), "next stage in %d", (state.stage.intermission + kTickRate - 1) / kTickRate);
        } else {
            // Targets are counted as what they are.
            bool targets = monsters_alive(state) > 0;
            for (const Monster& monster : state.monsters) {
                if (monster.active != 0 && config.monster_kinds[monster.kind].name != std::string_view("target")) targets = false;
            }
            const int left = monsters_alive(state);
            const char* noun = targets ? (left == 1 ? "target" : "targets") : (left == 1 ? "monster" : "monsters");
            if (left == 0 && state.finished()) {
                // Over: nothing is coming any more.
                line[0] = '\0';
            } else if (left == 0) {
                std::snprintf(line, sizeof(line), "here they come");
            } else {
                std::snprintf(line, sizeof(line), "%d %s", left, noun);
            }
        }
        draw_text(line, screen_width / 2 - text_width(line, Type::Caption) / 2, top + 24, Type::Caption, kDim);
    }

    const int world_top = (clock_shown ? clock_bottom : 16) + (config.pvm() && config.stage_count > 0 ? 44 : 0);
    draw_world_hud(state, config, screen_width, world_top);

    style::status(info.status);

    if (!info.banner.empty()) {
        const int width = text_width(info.banner, Type::Title);
        // The words cast a little shadow.
        style::band(screen_height / 2 - 48, info.count > 0 ? 150 : 96, info.settled ? 228 : 150);
        draw_text(info.banner, screen_width / 2 - width / 2 + 3, screen_height / 2 - 21, Type::Title, style::kShadow);
        draw_text(info.banner, screen_width / 2 - width / 2, screen_height / 2 - 24, Type::Title, style::kBright);
        if (!info.subbanner.empty()) {
            draw_text(info.subbanner, screen_width / 2 - text_width(info.subbanner, Type::Body) / 2,
                     screen_height / 2 + 30, Type::Body, style::kSoft);
        }
        if (info.count > 0) {
            // Each number lands big and settles, fading as its second ends.
            const float t = std::clamp(info.count_progress, 0.0f, 1.0f);
            const float pop = t < 0.15f ? 1.6f - t / 0.15f * 0.6f : 1.0f;
            const auto size = static_cast<int>(static_cast<float>(text_height(Type::Title)) * pop);
            const std::string number = std::to_string(info.count);
            const auto alpha = static_cast<unsigned char>(255.0f * (t < 0.8f ? 1.0f : (1.0f - t) / 0.2f));
            const Color gold{style::kAccent.r, style::kAccent.g, style::kAccent.b, alpha};
            draw_text(number,
                      Vector2{static_cast<float>(screen_width / 2 - text_width(number, Type::Title, pop) / 2),
                              static_cast<float>(screen_height / 2 + 70 - size / 2)},
                      Type::Title, gold, pop);
        }
    }

    if (info.starting_in > 0) {
        // Over the results, above the banner: the rematch is coming.
        const std::string text = "STARTING IN " + std::to_string(info.starting_in);
        const int width = text_width(text, Type::Heading);
        const int top = screen_height / 2 - 100;
        DrawRectangle(screen_width / 2 - width / 2 - 18, top - 8, width + 36, 44, style::alpha(style::kPanel, 220));
        DrawRectangleLines(screen_width / 2 - width / 2 - 18, top - 8, width + 36, 44, style::alpha(style::kAccent, 160));
        draw_text(text, screen_width / 2 - width / 2, top, Type::Heading, style::kAccent);
    }

    if (!info.alert.empty()) {
        const int width = text_width(info.alert, Type::Body);
        const int top = screen_height - 104;
        DrawRectangle(screen_width / 2 - width / 2 - 14, top - 6, width + 28, 30, Color{40, 14, 12, 210});
        draw_text(info.alert, screen_width / 2 - width / 2, top, Type::Body, style::kWarn);
    }

    if (info.paused) {
        const char* text = "PAUSED   ] steps one frame";
        draw_text(text, screen_width / 2 - text_width(text, Type::Label) / 2, screen_height - 96, Type::Label,
                 Color{255, 220, 120, 255});
    }

    char keys[192];
    if (!info.hints.empty()) {
        std::snprintf(keys, sizeof(keys), "%s", info.hints.c_str());
    } else if (info.volume >= 0.0f) {
        std::snprintf(keys, sizeof(keys),
                      "F1 debug   F2 reload ruleset   F3 brains   P pause   ] frame step   R restart   - = volume %d%%   Esc menu",
                      static_cast<int>(info.volume * 100.0f + 0.5f));
    } else {
        std::snprintf(keys, sizeof(keys),
                      "F1 debug   F2 reload ruleset   F3 brains   P pause   ] frame step   R restart   Esc menu");
    }
    // A duel's human seats have their controls along the bottom while the
    // round starts, the first seat's at the left and the second's at the
    // right, in place of the key hints.
    const bool controls = players <= 2 && (!info.controls[0].empty() || !info.controls[1].empty());
    if (controls) {
        const Color hint = style::kDim;
        if (!info.controls[0].empty()) draw_text(info.controls[0], 18, screen_height - 28, Type::Caption, hint);
        if (!info.controls[1].empty()) {
            draw_text(info.controls[1], screen_width - 18 - text_width(info.controls[1], Type::Caption),
                     screen_height - 28, Type::Caption, hint);
        }
    } else {
        draw_text(keys, 18, screen_height - 28, Type::Caption, style::kFaint);
    }

    int debug_line = screen_height - 48;
    if (!info.footer.empty()) {
        draw_text(fit_text(info.footer, Type::Body, screen_width - 36), 18, screen_height - 48, Type::Body, style::kStatus);
        debug_line -= 20;
    }

    if (info.debug) {
        char stats[256];
        std::snprintf(stats, sizeof(stats), "tick %u   state hash %016llx   sim %.3f ms   %d fps", state.tick,
                      static_cast<unsigned long long>(state.hash()), static_cast<double>(info.simulation_ms),
                      GetFPS());
        draw_text(stats, 18, debug_line, Type::Caption, kDebug);
    }
}

namespace {

const char* const kPresetNames[] = {"brute", "skirmisher", "swarm", "sniper", "turret", "support"};

const char* verdict_text(AbilityVerdict verdict) {
    switch (verdict) {
        case AbilityVerdict::Chosen: return "GO";
        case AbilityVerdict::Ready: return "ready";
        case AbilityVerdict::Cooling: return "cooling";
        case AbilityVerdict::TooClose: return "too close";
        case AbilityVerdict::TooFar: return "too far";
        case AbilityVerdict::NoLine: return "no line";
        case AbilityVerdict::AtCap: return "at cap";
    }
    return "?";
}

Color verdict_color(AbilityVerdict verdict) {
    switch (verdict) {
        case AbilityVerdict::Chosen: return Color{255, 230, 120, 255};
        case AbilityVerdict::Ready: return Color{170, 230, 170, 255};
        case AbilityVerdict::Cooling: return Color{130, 140, 160, 255};
        default: return Color{230, 150, 130, 255};
    }
}

// Writes `text` at `x`, returning where the next piece starts.
int draw_piece(const char* text, int x, int y, Color color) {
    constexpr int kSize = 10;
    DrawText(text, x, y, kSize, color);
    return x + MeasureText(text, kSize) + 6;
}

}  // namespace

void draw_brain_overlay(const GameState& state, const GameConfig& config, const View& view) {
    const Color intent = Color{110, 220, 255, 230};
    for (int slot = 0; slot < kMaxMonsters; ++slot) {
        const Monster& monster = state.monsters[slot];
        if (monster.active == 0) continue;
        const MonsterRules& kind = config.monster_kinds[monster.kind];
        BrainTrace trace;
        scripted_brain(state, config, slot, &trace);

        const Vector2 center = view.to_screen(monster.position);
        const fx my_reach = shape_bounding_radius(kind.body());

        // Who it is after, and the band around them it is trying to stand in.
        if (trace.target >= 0) {
            const PlayerState& target = state.players[trace.target];
            const Vec2 to_target = shortest_delta(monster.position, target.position, state.world);
            const Vector2 aimed_at = view.to_screen(monster.position + to_target);
            DrawLineEx(center, aimed_at, 1.0f, fade(monster_color(monster.kind), 0.45f));
            const fx band = trace.preferred + my_reach + shape_bounding_radius(config.player(trace.target).body());
            DrawRing(aimed_at, view.to_pixels(band) - 1.0f, view.to_pixels(band), 0.0f, 360.0f, 48,
                     fade(monster_color(monster.kind), 0.35f));
        }

        // The heading it asked for, as an arrow from its body.
        if (trace.move.length_sq() > 0) {
            const Vector2 tip = view.to_screen(monster.position + trace.move.scaled(fx_from_double(1.8)));
            DrawLineEx(center, tip, 2.0f, intent);
            DrawCircleV(tip, 3.0f, intent);
        }

        // What it is, and why each ability was or was not picked.
        int x = static_cast<int>(center.x) - 40;
        int y = static_cast<int>(center.y - view.to_pixels(shape_extent(kind.body(), 1))) - 42;
        char line[64];
        std::snprintf(line, sizeof(line), "%s  %s", kind.name,
                      kind.brain >= 0 && kind.brain < 6 ? kPresetNames[kind.brain] : "?");
        x = draw_piece(line, x, y, RAYWHITE);
        if (trace.staggered) x = draw_piece("STAGGERED", x, y, Color{255, 240, 140, 255});
        if (trace.fleeing) x = draw_piece("FLEE", x, y, Color{255, 110, 100, 255});
        if (trace.backing_off) x = draw_piece("BACK OFF", x, y, Color{255, 180, 90, 255});
        if (trace.dropping) x = draw_piece("DROP", x, y, intent);
        if (trace.ledge != 0) x = draw_piece("CLIMB", x, y, intent);
        if (trace.dodging) draw_piece("DODGE", x, y, intent);

        // The ledge it is making for: a line to the spot and a mark on it.
        if (trace.ledge != 0) {
            const Vector2 spot = view.to_screen(trace.ledge_at);
            DrawLineEx(center, spot, 1.0f, fade(intent, 0.6f));
            DrawRectangleLinesEx(Rectangle{spot.x - 5.0f, spot.y - 5.0f, 10.0f, 10.0f}, 1.5f, intent);
        }

        x = static_cast<int>(center.x) - 40;
        y += 12;
        static const char* const kLungeNames[] = {"", " (ground)", " (leap)"};
        for (int i = 0; i < trace.ability_count && i < kMaxMonsterAbilities; ++i) {
            const AbilityRules& ability = config.ability_of(kind, i);
            const char* style = ability.type == kAbilityLunge && ability.lunge >= 0 && ability.lunge < 3
                                    ? kLungeNames[ability.lunge]
                                    : "";
            std::snprintf(line, sizeof(line), "%s%s: %s", ability.name, style, verdict_text(trace.verdicts[i]));
            x = draw_piece(line, x, y, verdict_color(trace.verdicts[i]));
        }
    }
}

}  // namespace keyumi::client
