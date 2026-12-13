#include "vfx.hpp"

#include <algorithm>
#include <cmath>
#include <string>

#include "palette.hpp"
#include "sprites.hpp"
#include "ui.hpp"

namespace keyumi::client {
namespace {

constexpr std::size_t kMaxParticles = 3000;
constexpr float kPi = 3.14159265f;

constexpr Color kSpark = Color{255, 240, 200, 255};
constexpr Color kSplinter = Color{190, 160, 120, 255};
constexpr Color kRicochet = Color{120, 230, 255, 255};
constexpr Color kFire = Color{255, 150, 60, 255};
constexpr Color kSmoke = Color{90, 90, 100, 255};

float radians(angle_t angle) { return static_cast<float>(angle) * (2.0f * kPi / 65536.0f); }

constexpr Color kShield{150, 220, 255, 255};

Color kind_color(int kind) {
    if (kind == kArrowKindCount) return kShield;
    if (kind == kArrowKindCount + 2) return Color{236, 240, 255, 255};
    if (kind > kArrowKindCount) return Color{254, 210, 110, 255};
    switch (static_cast<ArrowKind>(kind)) {
        case ArrowKind::Ricochet: return kRicochet;
        case ArrowKind::Explosive: return kFire;
        case ArrowKind::Normal: break;
    }
    return Color{235, 220, 150, 255};
}

// Callouts carry a number: a positive one is damage, zero a parry, minus
// one a catch, from minus two down what a chest held, and then a rival.
constexpr int kRivalCallout = -20;

std::string callout_text(int number) {
    if (number > 0) return std::to_string(number);
    switch (number) {
        case 0: return "PARRY";
        case -1: return "CATCH";
        case -2 - static_cast<int>(ArrowKind::Ricochet): return "RICOCHET";
        case -2 - static_cast<int>(ArrowKind::Explosive): return "BOMB ARROWS";
        case -2 - kArrowKindCount: return "SHIELD";
        case -3 - kArrowKindCount: return "ARROWS";
        case -4 - kArrowKindCount: return "WINGS";
        case kRivalCallout: return "RIVAL";
        default: return "";
    }
}

Color with_alpha(Color color, float alpha) {
    color.a = static_cast<unsigned char>(std::clamp(alpha, 0.0f, 1.0f) * static_cast<float>(color.a));
    return color;
}

Color mix(Color color, Color toward, float amount) {
    const auto channel = [amount](unsigned char from, unsigned char to) {
        const float a = static_cast<float>(from);
        return static_cast<unsigned char>(a + (static_cast<float>(to) - a) * amount);
    };
    return Color{channel(color.r, toward.r), channel(color.g, toward.g), channel(color.b, toward.b), color.a};
}

// Whole steps of something fading, so alpha moves in a few clear levels.
float stepped(float t, float steps) { return std::ceil(std::clamp(t, 0.0f, 1.0f) * steps) / steps; }

// A smooth step from 0 to 1, for easing between noise samples.
float ease(float t) { return t * t * (3.0f - 2.0f * t); }

// How fast the shake's noise is sampled, and how far it can throw the scene.
constexpr float kShakeRate = 24.0f;
constexpr float kShakeArtPixels = 5.0f;

}  // namespace

// ---- Shapes on the art grid -----------------------------------------------

namespace {

// One art pixel, or a block of them, at whole art-pixel coordinates.
void plot(float x, float y, float w, float h, Color color, float unit) {
    DrawRectangleRec(Rectangle{x * unit, y * unit, w * unit, h * unit}, color);
}

float grid(float screen, float unit) { return std::floor(screen / unit + 0.5f); }

}  // namespace

void pixel_dot(Vector2 at, int size, Color color, float unit) {
    if (color.a == 0 || size <= 0) return;
    const float half = static_cast<float>(size / 2);
    const auto side = static_cast<float>(size);
    plot(grid(at.x, unit) - half, grid(at.y, unit) - half, side, side, color, unit);
}

void pixel_line(Vector2 from, Vector2 to, Color color, float unit) {
    if (color.a == 0) return;
    // Bresenham's walk, so each step is one pixel and none is drawn twice.
    int x0 = static_cast<int>(grid(from.x, unit));
    int y0 = static_cast<int>(grid(from.y, unit));
    const int x1 = static_cast<int>(grid(to.x, unit));
    const int y1 = static_cast<int>(grid(to.y, unit));
    const int dx = std::abs(x1 - x0);
    const int dy = -std::abs(y1 - y0);
    const int sx = x0 < x1 ? 1 : -1;
    const int sy = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    for (int guard = 0; guard < 4096; ++guard) {
        plot(static_cast<float>(x0), static_cast<float>(y0), 1.0f, 1.0f, color, unit);
        if (x0 == x1 && y0 == y1) break;
        const int twice = 2 * error;
        if (twice >= dy) {
            error += dy;
            x0 += sx;
        }
        if (twice <= dx) {
            error += dx;
            y0 += sy;
        }
    }
}

void pixel_circle(Vector2 center, float radius, Color color, float unit) {
    if (color.a == 0) return;
    const float cx = grid(center.x, unit);
    const float cy = grid(center.y, unit);
    const int r = static_cast<int>(std::floor(radius / unit + 0.5f));
    if (r <= 0) {
        plot(cx, cy, 1.0f, 1.0f, color, unit);
        return;
    }
    // The midpoint circle: an eighth of it walked and mirrored, a pixel a
    // step, with the points where the eighths meet drawn once.
    int x = r;
    int y = 0;
    int error = 1 - r;
    while (x >= y) {
        const int points[8][2] = {{x, y}, {y, x}, {-y, x}, {-x, y}, {-x, -y}, {-y, -x}, {y, -x}, {x, -y}};
        for (int k = 0; k < 8; ++k) {
            bool repeat = false;
            for (int j = 0; j < k; ++j) repeat = repeat || (points[j][0] == points[k][0] && points[j][1] == points[k][1]);
            if (repeat) continue;
            plot(cx + static_cast<float>(points[k][0]), cy + static_cast<float>(points[k][1]), 1.0f, 1.0f, color, unit);
        }
        ++y;
        if (error < 0) {
            error += 2 * y + 1;
        } else {
            --x;
            error += 2 * (y - x) + 1;
        }
    }
}

void pixel_disc(Vector2 center, float radius, Color color, float unit) {
    if (color.a == 0) return;
    const float cx = grid(center.x, unit);
    const float cy = grid(center.y, unit);
    const float r = radius / unit;
    const int rows = static_cast<int>(std::floor(r));
    // A span a row, so a translucent disc is drawn without overlaps.
    for (int y = -rows; y <= rows; ++y) {
        const float across = std::floor(std::sqrt(std::max(0.0f, r * r - static_cast<float>(y * y))) + 0.5f);
        plot(cx - across, cy + static_cast<float>(y), across * 2.0f + 1.0f, 1.0f, color, unit);
    }
}

void pixel_arc(Vector2 center, float inner, float outer, float from, float to, Color color, float unit) {
    if (color.a == 0 || outer <= 0.0f) return;
    const float cx = grid(center.x, unit);
    const float cy = grid(center.y, unit);
    // A pixel is in when its centre is: past the inner radius, short of the outer.
    const float outer_edge = outer / unit + 0.5f;
    const float inner_edge = inner > 0.0f ? inner / unit + 0.5f : 0.0f;
    const float span = to - from;
    const int rows = static_cast<int>(std::ceil(outer_edge));
    for (int y = -rows; y <= rows; ++y) {
        const float fy = static_cast<float>(y);
        const float reach = outer_edge * outer_edge - fy * fy;
        if (reach <= 0.0f) continue;
        const int across = static_cast<int>(std::ceil(std::sqrt(reach)));
        for (int x = -across; x <= across; ++x) {
            const float fx = static_cast<float>(x);
            const float distance_sq = fx * fx + fy * fy;
            if (distance_sq >= outer_edge * outer_edge || distance_sq < inner_edge * inner_edge) continue;
            if (span < 360.0f) {
                // Screen y is down, world angles turn up from +x.
                const float angle = std::atan2(-fy, fx) * 180.0f / kPi;
                if (std::fmod(std::fmod(angle - from, 360.0f) + 360.0f, 360.0f) > span) continue;
            }
            plot(cx + fx, cy + fy, 1.0f, 1.0f, color, unit);
        }
    }
}

Color ramp(Color color, float t) {
    if (t > 0.8f) return mix(color, WHITE, 0.55f);
    if (t > 0.45f) return color;
    const Color dark = mix(color, BLACK, t > 0.2f ? 0.3f : 0.5f);
    return with_alpha(dark, t > 0.2f ? 0.85f : 0.55f);
}

float Vfx::random(float lo, float hi) {
    seed_ = seed_ * 1664525u + 1013904223u;
    const float unit = static_cast<float>(seed_ >> 8) / static_cast<float>(1u << 24);
    return lo + (hi - lo) * unit;
}

void Vfx::burst(float x, float y, int count, float direction, float spread, float speed_min, float speed_max,
                float life, float size, Color color, Shape shape, float drag, float gravity) {
    for (int i = 0; i < count && particles_.size() < kMaxParticles; ++i) {
        const float angle = direction + random(-spread, spread);
        const float speed = random(speed_min, speed_max);
        Particle particle;
        particle.x = x;
        particle.y = y;
        particle.vx = std::cos(angle) * speed;
        particle.vy = std::sin(angle) * speed;
        particle.max_life = particle.life = life * random(0.6f, 1.0f);
        particle.size = size * random(0.6f, 1.2f);
        particle.drag = drag;
        particle.gravity = gravity;
        particle.color = color;
        particle.shape = shape;
        particle.above = shape != Shape::Decal;
        particles_.push_back(particle);
    }
}

void Vfx::monster_falls(const MonsterRules& kind, float x, float y) {
    const std::string name = kind.name;
    const float reach = fx_to_float(shape_bounding_radius(kind.body()));
    if (name == "bat") {
        // Feathers, drifting.
        burst(x, y, 12, 0.0f, kPi, 1.0f, 3.5f, 0.9f, 0.08f, Color{210, 205, 220, 230}, Shape::Spark, 4.0f, 3.0f);
    } else if (name == "slime") {
        // A splash that falls back.
        burst(x, y, 22, kPi / 2.0f, 1.2f, 3.0f, 8.0f, 0.7f, 0.12f, Color{110, 200, 255, 230}, Shape::Dot, 0.5f, 22.0f);
        Particle puddle;
        puddle.x = x;
        puddle.y = y - reach;
        puddle.size = reach * 1.4f;
        puddle.max_life = puddle.life = 2.0f;
        puddle.color = Color{90, 170, 230, 120};
        puddle.shape = Shape::Decal;
        puddle.above = false;
        if (particles_.size() < kMaxParticles) particles_.push_back(puddle);
    } else if (name == "totem") {
        // Carved stone, breaking into chunks that tumble.
        burst(x, y, 16, kPi / 2.0f, 1.4f, 2.0f, 7.0f, 0.9f, 0.22f, Color{150, 140, 125, 255}, Shape::Dot, 0.6f, 24.0f);
        burst(x, y - reach, 10, 0.0f, kPi, 0.5f, 2.5f, 0.6f, 0.18f, Color{120, 110, 100, 160}, Shape::Dot, 2.0f);
        kick(5.0f, kPi * 1.5f);
    } else if (name == "imp" || name == "shaman") {
        // Embers rising off it.
        burst(x, y, 16, kPi / 2.0f, 0.9f, 1.5f, 5.0f, 0.9f, 0.07f, Color{255, 150, 60, 240}, Shape::Spark, 1.5f, -4.0f);
    } else if (name == "brute" || name == "warlord") {
        // Something heavy hitting the floor: dust along it and a jolt.
        for (const float along : {0.0f, kPi}) {
            burst(x, y - reach, 14, along, 0.35f, 2.0f, 6.0f, 0.7f, 0.18f, Color{170, 160, 150, 170}, Shape::Dot, 3.0f);
        }
        ring(x, y, reach * 0.6f, reach * 2.6f, 0.45f, with_alpha(Color{255, 220, 170, 255}, 0.6f));
        kick(name == "warlord" ? 14.0f : 8.0f, kPi * 1.5f);
        hold(0.06f);
    }
}

void Vfx::ring(float x, float y, float from, float to, float life, Color color, bool above) {
    if (particles_.size() >= kMaxParticles) return;
    Particle particle;
    particle.x = x;
    particle.y = y;
    particle.size = from;
    particle.end_size = to;
    particle.max_life = particle.life = life;
    particle.color = color;
    particle.shape = Shape::Ring;
    particle.above = above;
    particles_.push_back(particle);
}

void Vfx::load(Assets& assets, const SpriteSet* sprites) {
    sprites_ = sprites;
    const struct {
        Effect effect;
        const char* file;
    } kFiles[] = {{kHit, "hit"}, {kPuff, "puff"}, {kSpawn, "spawn"}, {kSparkle, "sparkle"}, {kDust, "dust"}, {kChest, "chest"}};
    for (const auto& entry : kFiles) {
        Strip& strip = strips_[entry.effect];
        strip.texture = assets.texture(std::string("sprites/fx/") + entry.file + ".png");
        strip.frames = 1;
        if (strip.texture == nullptr || strip.texture->height <= 0) continue;
        strip.frames = std::max(1, strip.texture->width / strip.texture->height);
    }
}

bool Vfx::play(Effect effect, float x, float y, float life, bool above, float rotation) {
    const Texture2D* texture = strips_[effect].texture;
    if (texture == nullptr || particles_.size() >= kMaxParticles) return false;
    Particle particle;
    particle.x = x;
    particle.y = y;
    // A pixel of the strip to an art pixel, so its details land on the grid.
    particle.size = static_cast<float>(texture->height) / kArtPixels;
    particle.max_life = particle.life = life;
    particle.shape = Shape::Anim;
    particle.effect = effect;
    particle.rotation = rotation;
    particle.above = above;
    particles_.push_back(particle);
    return true;
}

void Vfx::callout(float x, float y, int number, Color color) {
    if (particles_.size() >= kMaxParticles) return;
    Particle particle;
    particle.x = x + random(-0.25f, 0.25f);
    particle.y = y + 0.4f;
    particle.vy = 1.8f;
    particle.drag = 2.5f;
    particle.max_life = particle.life = number > 0 ? 0.75f : 0.9f;
    particle.size = number > 0 ? 0.55f + std::min(static_cast<float>(number), 40.0f) * 0.008f : 0.65f;
    particle.color = color;
    particle.shape = Shape::Callout;
    particle.number = number;
    particles_.push_back(particle);
}

bool Vfx::show_icon(float x, float y, int kind) {
    if (sprites_ == nullptr || sprites_->pickup_icon_pixels(kind) <= 0 || particles_.size() >= kMaxParticles) return false;
    Particle particle;
    particle.x = x;
    particle.y = y + 0.9f;
    particle.vy = 2.4f;
    particle.drag = 3.0f;
    particle.max_life = particle.life = 1.0f;
    particle.shape = Shape::Icon;
    particle.effect = static_cast<std::uint8_t>(kind);
    particles_.push_back(particle);
    return true;
}

void Vfx::kick(float pixels, float direction) {
    if (!shake_on_) return;
    const float added = pixels / 10.0f;
    // The shake leans along a blow that is most of what shakes it now.
    if (added >= trauma_ * 0.5f) {
        shake_bias_ = direction == kNoDirection ? 0.0f : 0.75f;
        if (direction != kNoDirection) shake_axis_ = Vector2{std::cos(direction), -std::sin(direction)};
    }
    trauma_ = std::min(1.0f, trauma_ + added);
}

void Vfx::hold(float seconds) {
    if (hit_pauses_) hitstop_ = std::max(hitstop_, std::min(seconds, 0.16f));
}

namespace {

// Whether a hit on this combatant takes some of its health rather than its
// life, which is when a damage number says anything. A monster that counts
// hits loses one at a time, which says nothing as a number either.
bool counts_health(int id, const GameConfig& config, float amount) {
    return id >= kMaxPlayers ? amount > 1.0f : config.player(id).max_hp > 1;
}

}  // namespace

float Vfx::floor_under(float x, float feet) const {
    constexpr float kNowhere = -1.0e9f;
    // Bodies fall down the screen, so only a level that pulls that way has
    // floors for them.
    if (!world_known_ || !world_.platforming() || world_.down().y >= 0) return kNowhere;
    constexpr float kTouch = 0.02f;
    float floor = world_.wrap_y == 0 ? -fx_to_float(world_.half_height) : kNowhere;
    for (const WallBox& wall : arena_walls(world_)) {
        const float top = fx_to_float(wall.center.y + wall.half.y);
        if (std::fabs(x - fx_to_float(wall.center.x)) <= fx_to_float(wall.half.x) && top <= feet + kTouch) {
            floor = std::max(floor, top);
        }
    }
    for (const Platform& platform : arena_platforms(world_)) {
        if (platform.vertical != 0) continue;
        const float top = fx_to_float(platform.center.y);
        if (std::fabs(x - fx_to_float(platform.center.x)) <= fx_to_float(platform.half_width) && top <= feet + kTouch) {
            floor = std::max(floor, top);
        }
    }
    return floor;
}

bool Vfx::in_block(float x, float y) const {
    if (!world_known_ || !world_.platforming()) return false;
    for (const WallBox& wall : arena_walls(world_)) {
        if (std::fabs(x - fx_to_float(wall.center.x)) < fx_to_float(wall.half.x) &&
            std::fabs(y - fx_to_float(wall.center.y)) < fx_to_float(wall.half.y)) {
            return true;
        }
    }
    return false;
}

void Vfx::on_event(const FxEvent& event, const GameConfig& config, const GameState* state) {
    if (state != nullptr) {
        world_ = state->world;
        world_known_ = true;
    }
    Spot spot;
    spot.x = fx_to_float(event.position.x);
    spot.y = fx_to_float(event.position.y);
    spot.direction = radians(event.direction);
    spot.amount = static_cast<float>(event.amount);
    spot.seat = combatant_color(event.seat);
    spot.monster_slot = event.seat >= kMaxPlayers && event.seat < kMaxCombatants ? event.seat - kMaxPlayers : -1;
    const float direction = spot.direction;

    // The blow that felled a player, which follows the fall, says which way
    // the burst goes.
    if (event.kind == FxKind::ArrowHit || event.kind == FxKind::SwordHit || event.kind == FxKind::MonsterStrike) {
        for (Fall& fall : falls_) {
            if (fall.seat != event.detail) continue;
            burst_death(fall.x, fall.y, direction, combatant_color(fall.seat), fall.killer);
            fall.seat = -1;
        }
    }
    // The blow that felled a monster, which follows its death, throws its body.
    if ((event.kind == FxKind::ArrowHit || event.kind == FxKind::SwordHit) && event.detail >= kMaxPlayers) {
        for (Corpse& corpse : corpses_) {
            if (corpse.id != event.detail) continue;
            corpse.vx += std::cos(direction) * 5.0f;
            corpse.vy += std::sin(direction) * 5.0f;
            corpse.id = -1;
        }
    }

    // Each kind of event to its own kind of effect.
    switch (event.kind) {
        case FxKind::ArrowFired:
        case FxKind::ArrowHit:
        case FxKind::ArrowBroke:
        case FxKind::ArrowStuck:
        case FxKind::ArrowCaught:
        case FxKind::ArrowClash:
        case FxKind::ArrowCollected:
        case FxKind::WallBounce:
            arrow_event(event, spot, config);
            break;
        case FxKind::SwordSwing:
        case FxKind::SwordHit:
        case FxKind::Parry:
            blade_event(event, spot, config);
            break;
        case FxKind::Stomp:
        case FxKind::HeadClash:
        case FxKind::DashJump:
        case FxKind::ShieldBroke:
        case FxKind::Respawn:
        case FxKind::Dash:
        case FxKind::Jump:
        case FxKind::Land:
            body_event(event, spot, config);
            break;
        case FxKind::Death:
            death_event(event, spot, config, state);
            break;
        case FxKind::Explosion:
        case FxKind::PickupSpawned:
        case FxKind::PickupTaken:
            item_event(event, spot, config, state);
            break;
        case FxKind::MonsterSpawned:
        case FxKind::MonsterWindup:
        case FxKind::MonsterStrike:
        case FxKind::MonsterHurt:
        case FxKind::MonsterDazed:
            monster_event(event, spot, config);
            break;
        case FxKind::StageStarted:
        case FxKind::StageCleared:
        case FxKind::WorldChanged:
            world_event(event, spot, config);
            break;
    }
}

// Arrows: fired, landing, breaking, caught, clashing, and picked up.
void Vfx::arrow_event(const FxEvent& event, const Spot& spot, const GameConfig& config) {
    const float x = spot.x;
    const float y = spot.y;
    const float direction = spot.direction;
    const float amount = spot.amount;
    const Color seat = spot.seat;
    switch (event.kind) {
        case FxKind::ArrowFired:
            burst(x, y, 5, direction, 0.5f, 1.0f, 3.0f, 0.18f, 0.06f, with_alpha(WHITE, 0.6f), Shape::Dot);
            break;
        case FxKind::ArrowHit: {
            const int victim = event.detail;
            const bool killed = victim < kMaxPlayers && bodies_[victim].fresh;
            knock_body(victim, direction, true);
            play(kHit, x, y, 0.22f);
            if (damage_numbers_ && amount > 0.0f && counts_health(victim, config, amount)) {
                callout(x, y, event.amount, victim < kMaxPlayers ? Color{255, 120, 100, 255} : Color{255, 214, 120, 255});
            }
            if (victim < kMaxPlayers && hit_flashes_) flash_[victim] = 1.0f;
            // A blow that fells a player is drawn by the fall it causes.
            if (killed) break;
            burst(x, y, 6 + static_cast<int>(amount / 6.0f), direction, 0.6f, 3.0f, 8.0f, 0.35f, 0.09f,
                  combatant_color(victim), Shape::Spark);
            burst(x, y, 3, direction, 1.0f, 1.0f, 4.0f, 0.25f, 0.1f, kSpark, Shape::Dot);
            if (victim < kMaxPlayers) hold(0.02f + amount * 0.0015f);
            kick(2.0f + amount * 0.12f, direction);
            break;
        }
        case FxKind::ArrowBroke:
            burst(x, y, 7, direction + kPi, 1.1f, 1.5f, 5.0f, 0.3f, 0.06f, kSplinter, Shape::Spark);
            break;
        case FxKind::ArrowStuck:
            // Chips kicked back off the face it went into.
            burst(x, y, 5, direction + kPi, 0.9f, 1.0f, 4.0f, 0.25f, 0.05f, kSplinter, Shape::Spark);
            break;
        case FxKind::ArrowCaught:
            // Snatched out of the air: as loud on screen as a parry.
            if (parry_marks_) callout(x, y, -1, Color{170, 235, 255, 255});
            ring(x, y, 0.1f, 1.0f, 0.22f, Color{170, 235, 255, 255});
            burst(x, y, 12, direction + kPi, 0.9f, 3.0f, 9.0f, 0.3f, 0.07f, Color{170, 235, 255, 255}, Shape::Spark);
            if (hit_flashes_ && event.seat < kMaxPlayers) flash_[event.seat] = 0.6f;
            kick(3.0f, direction);
            hold(0.06f);
            break;
        case FxKind::ArrowClash:
            // Two shots meeting: a bright spark both ways along the line.
            burst(x, y, 10, direction, 0.6f, 2.0f, 7.0f, 0.25f, 0.06f, Color{255, 236, 170, 255}, Shape::Spark);
            burst(x, y, 10, direction + kPi, 0.6f, 2.0f, 7.0f, 0.25f, 0.06f, Color{255, 236, 170, 255}, Shape::Spark);
            ring(x, y, 0.1f, 0.9f, 0.2f, with_alpha(WHITE, 0.9f));
            kick(3.0f);
            break;
        case FxKind::ArrowCollected:
            burst(x, y, 6, kPi / 2.0f, 0.9f, 1.0f, 3.0f, 0.3f, 0.06f, with_alpha(seat, 0.8f), Shape::Dot, 2.0f);
            break;
        case FxKind::WallBounce:
            burst(x, y, 8, direction, 0.9f, 2.0f, 7.0f, 0.25f, 0.06f, kRicochet, Shape::Spark);
            ring(x, y, 0.05f, 0.5f, 0.2f, with_alpha(kRicochet, 0.8f));
            break;
        default: break;
    }
}

// Blades: a swing, a blow that lands, and a parry.
void Vfx::blade_event(const FxEvent& event, const Spot& spot, const GameConfig& config) {
    const float x = spot.x;
    const float y = spot.y;
    const float direction = spot.direction;
    const float amount = spot.amount;
    const Color seat = spot.seat;
    switch (event.kind) {
        case FxKind::SwordSwing:
            burst(x, y, 3, direction, 0.6f, 4.0f, 7.0f, 0.12f, 0.05f, with_alpha(seat, 0.5f), Shape::Spark, 6.0f);
            break;
        case FxKind::SwordHit: {
            const int victim = event.detail;
            const bool killed = victim < kMaxPlayers && bodies_[victim].fresh;
            knock_body(victim, direction, false);
            play(kHit, x, y, 0.25f);
            if (damage_numbers_ && amount > 0.0f && counts_health(victim, config, amount)) {
                callout(x, y, event.amount, victim < kMaxPlayers ? Color{255, 120, 100, 255} : Color{255, 214, 120, 255});
            }
            if (victim < kMaxPlayers && hit_flashes_) flash_[victim] = 1.0f;
            if (killed) break;
            burst(x, y, 10, direction, 0.6f, 4.0f, 11.0f, 0.4f, 0.1f, kSpark, Shape::Spark);
            burst(x, y, 5, direction, 1.0f, 2.0f, 6.0f, 0.45f, 0.14f, combatant_color(victim), Shape::Dot);
            if (victim < kMaxPlayers) hold(0.05f + amount * 0.002f);
            kick(4.0f + amount * 0.15f, direction);
            break;
        }
        case FxKind::Parry:
            if (parry_marks_) callout(x, y, 0, Color{255, 230, 140, 255});
            ring(x, y, 0.1f, 1.1f, 0.22f, Color{255, 230, 140, 255});
            burst(x, y, 12, direction, 0.8f, 4.0f, 10.0f, 0.3f, 0.07f, Color{255, 230, 140, 255}, Shape::Spark);
            kick(4.0f, direction);
            hold(0.06f);
            break;
        default: break;
    }
}

// How a body moves and comes back: stomps, dashes, jumps, landings, a shield breaking, and a respawn.
void Vfx::body_event(const FxEvent& event, const Spot& spot, const GameConfig& config) {
    const float x = spot.x;
    const float y = spot.y;
    const float direction = spot.direction;
    const Color seat = spot.seat;
    const int monster_slot = spot.monster_slot;
    switch (event.kind) {
        case FxKind::Stomp: {
            // Flattened from above: dust out along the ground either side.
            const float along = direction + kPi / 2.0f;
            burst(x, y, 8, along, 0.4f, 2.0f, 6.0f, 0.3f, 0.08f, with_alpha(Color{220, 220, 230, 255}, 0.7f),
                  Shape::Dot, 3.0f);
            burst(x, y, 8, along + kPi, 0.4f, 2.0f, 6.0f, 0.3f, 0.08f, with_alpha(Color{220, 220, 230, 255}, 0.7f),
                  Shape::Dot, 3.0f);
            ring(x, y, 0.2f, 1.4f, 0.25f, with_alpha(seat, 0.8f));
            kick(6.0f, direction);
            break;
        }
        case FxKind::HeadClash: {
            // Two bodies meeting head on and thrown apart: sparks up and
            // down where they met, and a white ring, no dust.
            burst(x, y, 8, direction, 0.5f, 3.0f, 8.0f, 0.25f, 0.07f, Color{255, 244, 210, 255}, Shape::Spark);
            burst(x, y, 8, direction + kPi, 0.5f, 3.0f, 8.0f, 0.25f, 0.07f, Color{255, 244, 210, 255}, Shape::Spark);
            ring(x, y, 0.15f, 1.2f, 0.22f, with_alpha(WHITE, 0.85f));
            kick(4.0f, direction);
            hold(0.04f);
            break;
        }
        case FxKind::DashJump: {
            // Kicked off the ground out of a dash: the stomp's dust either
            // side, and a ring in the seat's color, a touch lighter.
            const float along = direction + kPi / 2.0f;
            burst(x, y, 7, along, 0.4f, 2.0f, 6.5f, 0.28f, 0.08f, with_alpha(Color{220, 220, 230, 255}, 0.7f),
                  Shape::Dot, 3.0f);
            burst(x, y, 7, along + kPi, 0.4f, 2.0f, 6.5f, 0.28f, 0.08f, with_alpha(Color{220, 220, 230, 255}, 0.7f),
                  Shape::Dot, 3.0f);
            ring(x, y, 0.2f, 1.2f, 0.22f, with_alpha(seat, 0.8f));
            kick(4.0f, direction + kPi);
            break;
        }
        case FxKind::ShieldBroke:
            // A bubble bursting: rings out, glints, and a beat to see it.
            ring(x, y, 0.5f, 1.8f, 0.3f, kShield);
            ring(x, y, 0.3f, 1.1f, 0.2f, with_alpha(WHITE, 0.8f));
            burst(x, y, 18, 0.0f, kPi, 3.0f, 9.0f, 0.4f, 0.07f, kShield, Shape::Spark);
            if (hit_flashes_ && event.seat < kMaxPlayers) flash_[event.seat] = 0.8f;
            kick(6.0f);
            hold(0.08f);
            break;
        case FxKind::Respawn:
            // Back in headhunters: a column of the seat's colour, and the
            // last life's body cleared away.
            if (!play(kSpawn, x, y, 0.5f)) ring(x, y, 1.6f, 0.2f, 0.4f, seat);
            burst(x, y, 16, kPi / 2.0f, 0.5f, 2.0f, 7.0f, 0.5f, 0.07f, seat, Shape::Spark);
            if (event.seat < kMaxPlayers) bodies_[event.seat] = Body{};
            // A rival's arrival is announced: it is the stage's boss.
            if (config.is_rival(event.seat)) {
                callout(x, y + 0.8f, kRivalCallout, seat);
                kick(5.0f);
            }
            break;
        case FxKind::Dash:
            play(kDust, x - std::cos(direction) * 0.4f, y - std::sin(direction) * 0.4f, 0.3f, false,
                 -direction * 180.0f / kPi - 90.0f);
            burst(x, y, 9, direction + kPi, 0.8f, 1.0f, 3.5f, 0.35f, 0.12f, with_alpha(Color{200, 200, 210, 255}, 0.5f),
                  Shape::Dot, 4.0f);
            ring(x, y, 0.3f, 0.9f, 0.18f, with_alpha(seat, 0.5f), false);
            break;
        case FxKind::Jump: {
            // A puff from the feet, bigger off the ground than in the air. A
            // jump points up, whichever way gravity has made up. A monster
            // springing up stretches as it goes.
            if (monster_slot >= 0) monster_squash_[monster_slot] = -0.7f;
            if (event.seat < kMaxPlayers && event.detail != 3) squash_[event.seat] = event.detail == 0 ? -0.6f : -0.45f;
            const float feet_x = x - std::cos(direction) * 0.4f;
            const float feet_y = y - std::sin(direction) * 0.4f;
            if (event.detail == 0) play(kDust, feet_x, feet_y, 0.28f, false, 90.0f - direction * 180.0f / kPi);
            burst(feet_x, feet_y, event.detail != 0 ? 6 : 10, direction + kPi, 1.0f, 1.0f, 3.5f, 0.3f, 0.09f,
                  with_alpha(Color{200, 200, 210, 255}, 0.45f), Shape::Dot, 4.0f);
            if (event.detail != 0 && event.detail != 3) ring(x, y, 0.2f, 0.8f, 0.2f, with_alpha(seat, 0.6f));
            // A wing beat sheds a few feathers.
            if (event.detail == 3) {
                burst(x, y, 5, direction + kPi, 1.4f, 0.8f, 2.5f, 0.45f, 0.05f, with_alpha(Color{240, 244, 255, 255}, 0.8f),
                      Shape::Spark, 1.0f);
            }
            break;
        }
        case FxKind::Land: {
            if (event.seat < kMaxPlayers) squash_[event.seat] = 1.0f;
            if (monster_slot >= 0) monster_squash_[monster_slot] = 1.0f;
            // A landing points down; the dust spreads along the ground.
            const float feet_x = x + std::cos(direction) * 0.4f;
            const float feet_y = y + std::sin(direction) * 0.4f;
            play(kDust, feet_x, feet_y, 0.3f, false, -direction * 180.0f / kPi - 90.0f);
            for (const float along : {direction + kPi / 2.0f, direction - kPi / 2.0f}) {
                burst(feet_x, feet_y, 4, along, 0.3f, 1.0f, 2.5f, 0.25f, 0.07f,
                      with_alpha(Color{200, 200, 210, 255}, 0.35f), Shape::Dot, 5.0f);
            }
            break;
        }
        default: break;
    }
}

// A death: a monster thrown down, or a player's fall waiting for the blow that felled them.
void Vfx::death_event(const FxEvent& event, const Spot& spot, const GameConfig& config, const GameState* state) {
    const float x = spot.x;
    const float y = spot.y;
    const Color seat = spot.seat;
    const int monster_slot = spot.monster_slot;
    switch (event.kind) {
        case FxKind::Death: {
            // A player's body is knocked along the blow that felled it,
            // whose event follows this one.
            if (event.seat < kMaxPlayers) {
                bodies_[event.seat] = Body{};
                bodies_[event.seat].fresh = true;
                bodies_[event.seat].age = 0.0f;
            }
            // Which way the killer was, for a fall no blow follows.
            float from_killer = kNoDirection;
            if (state != nullptr && event.detail != event.seat) {
                const int slot = event.detail - kMonsterIdBase;
                const Vec2* at = event.detail < kMaxPlayers ? &state->players[event.detail].position
                                 : slot >= 0 && slot < kMaxMonsters ? &state->monsters[slot].position
                                                                    : nullptr;
                if (at != nullptr) {
                    const Vec2 away = shortest_delta(*at, event.position, state->world);
                    if (away.length_sq() > 0) from_killer = std::atan2(fx_to_float(away.y), fx_to_float(away.x));
                }
            }
            if (event.seat >= kMaxPlayers) {
                // A monster going down is routine in PvM, so it shakes far
                // less than a player does, and does not stop the match. Its
                // puff stays behind the bodies, so it never hides who fell
                // beside it.
                play(kPuff, x, y, 0.55f, false);
                const float away = from_killer == kNoDirection ? kPi / 2.0f : from_killer;
                burst(x, y, 8, away, from_killer == kNoDirection ? kPi : 0.9f, 2.0f, 8.0f, 0.7f, 0.16f, seat,
                      Shape::Dot, 2.5f, 6.0f);
                kick(3.0f, from_killer);
                if (state != nullptr && monster_slot >= 0) {
                    const Monster& fallen = state->monsters[monster_slot];
                    const MonsterRules& kind = config.monster_kinds[fallen.kind];
                    monster_falls(kind, x, y);
                    Corpse corpse;
                    corpse.kind = fallen.kind;
                    corpse.x = x;
                    corpse.y = y;
                    corpse.vy = 2.0f;
                    corpse.facing = fallen.facing;
                    corpse.id = event.seat;
                    corpse.life = kind.hits > 1 ? 1.2f : 0.8f;
                    corpse.feet = fx_to_float(shape_extent(kind.body(), 1));
                    if (corpses_.size() < kMaxMonsters) corpses_.push_back(corpse);
                }
                break;
            }
            // A player's fall waits for the blow, so its burst can fly the
            // way the blow went; the beat it holds for starts now.
            Fall fall;
            fall.seat = event.seat;
            fall.x = x;
            fall.y = y;
            fall.direction = from_killer;
            fall.killer = combatant_color(event.detail);
            falls_.push_back(fall);
            hold(0.12f);
            break;
        }
        default: break;
    }
}

// What the level holds: chests, and explosions.
void Vfx::item_event(const FxEvent& event, const Spot& spot, const GameConfig& config, const GameState* state) {
    const float x = spot.x;
    const float y = spot.y;
    switch (event.kind) {
        case FxKind::Explosion: {
            const float radius = fx_to_float(config.explosion_radius);
            ring(x, y, 0.2f, radius, 0.3f, Color{255, 220, 150, 255});
            ring(x, y, 0.1f, radius * 0.7f, 0.45f, with_alpha(kFire, 0.7f));
            burst(x, y, 36, 0.0f, kPi, 2.0f, radius * 6.0f, 0.5f, 0.12f, kFire, Shape::Spark, 4.0f);
            burst(x, y, 20, 0.0f, kPi, 0.5f, radius * 2.0f, 1.1f, 0.35f, with_alpha(kSmoke, 0.55f), Shape::Dot, 2.5f);
            // A scorch mark that outlives the fight around it for a while.
            Particle scorch;
            scorch.x = x;
            scorch.y = y;
            scorch.size = radius * 0.55f;
            scorch.max_life = scorch.life = 5.0f;
            scorch.color = Color{12, 10, 10, 120};
            scorch.shape = Shape::Decal;
            scorch.above = false;
            if (particles_.size() < kMaxParticles) particles_.push_back(scorch);
            kick(14.0f);
            break;
        }
        case FxKind::PickupSpawned: {
            // A chest appears in a puff of gold.
            const Color gold{254, 210, 110, 255};
            if (!play(kPuff, x, y, 0.4f)) ring(x, y, 1.2f, 0.2f, 0.4f, gold);
            burst(x, y, 10, 0.0f, kPi, 0.5f, 2.0f, 0.5f, 0.06f, gold, Shape::Dot, 1.0f);
            break;
        }
        case FxKind::PickupTaken: {
            // Opens with a spray of light the colour of what it held, and
            // shows what that was over whoever took it, since nobody could
            // see inside: its picture, or its name without one.
            const Color color = kind_color(event.detail);
            // The chest breaks open where it stood: the strip's chest stands
            // three of its pixels above its foot, on the chest's own foot.
            const float foot = y - fx_to_float(config.pickup_radius);
            play(kChest, x, foot + 9.0f / kArtPixels, 0.5f, false);
            play(kSparkle, x, y, 0.4f);
            ring(x, y, 0.2f, 1.4f, 0.3f, color);
            burst(x, y, 10, kPi / 2.0f, 1.2f, 2.0f, 6.0f, 0.45f, 0.1f, color, Shape::Spark);
            float over_x = x;
            float over_y = y;
            if (state != nullptr && event.seat < kMaxPlayers) {
                over_x = fx_to_float(state->players[event.seat].position.x);
                over_y = fx_to_float(state->players[event.seat].position.y);
            }
            if (!show_icon(over_x, over_y, event.detail)) callout(x, y + 0.4f, -2 - event.detail, color);
            break;
        }
        default: break;
    }
}

// A monster arriving, winding up, striking, hurt, or dazed.
void Vfx::monster_event(const FxEvent& event, const Spot& spot, const GameConfig& config) {
    const float x = spot.x;
    const float y = spot.y;
    const float direction = spot.direction;
    const float amount = spot.amount;
    const int monster_slot = spot.monster_slot;
    switch (event.kind) {
        case FxKind::MonsterSpawned: {
            const Color color = monster_color(event.detail);
            if (!play(kSpawn, x, y, 0.5f)) ring(x, y, 1.6f, 0.2f, 0.45f, color);
            burst(x, y, 14, 0.0f, kPi, 0.5f, 3.0f, 0.6f, 0.1f, with_alpha(color, 0.7f), Shape::Dot, 1.5f);
            break;
        }
        case FxKind::MonsterWindup:
            // The renderer draws the telegraph from the monster's own state;
            // this is only a glint at the moment it begins.
            ring(x, y, 0.2f, 0.9f, 0.18f, with_alpha(Color{255, 90, 70, 255}, 0.6f));
            break;
        case FxKind::MonsterStrike:
            if (damage_numbers_ && amount > 0.0f && event.detail < kMaxPlayers && counts_health(event.detail, config, amount)) {
                callout(x, y, event.amount, Color{255, 120, 100, 255});
            }
            burst(x, y, 14, direction, 0.7f, 3.0f, 9.0f, 0.35f, 0.09f, Color{255, 90, 70, 255}, Shape::Spark);
            if (event.detail < kMaxPlayers) {
                if (hit_flashes_) flash_[event.detail] = 1.0f;
                hold(0.04f);
            }
            kick(5.0f);
            break;
        case FxKind::MonsterHurt:
            // Lived through it: a flash, chips off it along the blow, and a
            // nudge to the screen, more for a hit that staggers it.
            if (monster_slot >= 0 && hit_flashes_) monster_flash_[monster_slot] = 1.0f;
            burst(x, y, 10, direction, 0.6f, 3.0f, 8.0f, 0.3f, 0.08f, Color{255, 235, 200, 255}, Shape::Spark);
            ring(x, y, 0.3f, 1.2f, 0.2f, with_alpha(WHITE, 0.6f));
            kick(event.amount > 0 ? 6.0f : 3.0f);
            if (event.amount > 0) hold(0.05f);
            break;
        case FxKind::MonsterDazed: {
            // Run into a wall: stars wheeling over its head while it is dazed.
            const float seconds = std::max(amount / static_cast<float>(kTickRate), 0.3f);
            burst(x, y, 16, direction + kPi, 0.8f, 2.0f, 6.0f, 0.4f, 0.12f, Color{200, 190, 170, 200}, Shape::Dot, 3.0f);
            for (int k = 0; k < 5; ++k) {
                Particle star;
                const float angle = static_cast<float>(k) * 2.0f * kPi / 5.0f;
                star.x = x + std::cos(angle) * 0.6f;
                star.y = y + 1.1f + std::sin(angle) * 0.2f;
                star.vx = -std::sin(angle) * 2.0f;
                star.vy = std::cos(angle) * 0.6f;
                star.max_life = star.life = seconds;
                star.size = 0.14f;
                star.color = Color{255, 230, 120, 255};
                star.shape = Shape::Dot;
                if (particles_.size() < kMaxParticles) particles_.push_back(star);
            }
            kick(10.0f);
            hold(0.08f);
            break;
        }
        default: break;
    }
}

// The stage starting and ending, and the level changing.
void Vfx::world_event(const FxEvent& event, const Spot& spot, const GameConfig& config) {
    const float x = spot.x;
    const float y = spot.y;
    switch (event.kind) {
        case FxKind::StageStarted:
        case FxKind::StageCleared: {
            const Color color =
                event.kind == FxKind::StageCleared ? Color{255, 230, 140, 255} : Color{255, 120, 100, 255};
            const float reach = fx_to_float(config.arena_half_width);
            ring(0.0f, 0.0f, 0.5f, reach, 0.8f, with_alpha(color, 0.6f));
            break;
        }
        case FxKind::WorldChanged: {
            // The whole level lurches. A wall or platform that moved also
            // throws up dust where it landed.
            const Color color{170, 200, 255, 255};
            const float reach = fx_to_float(config.arena_half_width);
            ring(0.0f, 0.0f, reach * 0.9f, 0.5f, 0.6f, with_alpha(color, 0.5f));
            if (event.detail == kWorldMoveWall || event.detail == kWorldMovePlatform) {
                burst(x, y, 24, 0.0f, kPi, 1.0f, 6.0f, 0.5f, 0.12f, with_alpha(color, 0.7f), Shape::Dot, 2.0f);
            }
            kick(9.0f);
            break;
        }
        default: break;
    }
}

void Vfx::burst_death(float x, float y, float direction, Color victim, Color killer) {
    // Few pieces, big and slow enough to follow: the killer's colour flying
    // the way the blow went, so who did it and from where reads at a
    // glance, and a few pieces of the fallen thrown after it.
    const bool aimed = direction != kNoDirection;
    const float away = aimed ? direction : kPi / 2.0f;
    const float spread = aimed ? 0.5f : kPi;
    burst(x, y, 12, away, spread, 4.0f, 11.0f, 0.8f, 0.2f, killer, Shape::Dot, 2.2f, 7.0f);
    burst(x, y, 6, away, spread * 0.7f, 2.0f, 6.0f, 1.0f, 0.16f, victim, Shape::Dot, 2.0f, 10.0f);
    // One ring in their colour, and a mark where they fell that fades over
    // the next few seconds.
    ring(x, y, 0.3f, 2.2f, 0.45f, victim);
    Particle mark;
    mark.x = x;
    mark.y = y;
    mark.size = 0.45f;
    mark.max_life = mark.life = 4.0f;
    mark.color = with_alpha(victim, 0.25f);
    mark.shape = Shape::Decal;
    mark.above = false;
    if (particles_.size() < kMaxParticles) particles_.push_back(mark);
    kick(9.0f, aimed ? direction : kNoDirection);
}

void Vfx::knock_body(int seat, float direction, bool arrow) {
    if (seat < 0 || seat >= kMaxPlayers || !bodies_[seat].fresh) return;
    Body& body = bodies_[seat];
    body.fresh = false;
    body.velocity = Vector2{std::cos(direction) * 7.0f, std::sin(direction) * 7.0f + 2.0f};
    body.arrow = arrow;
    body.arrow_angle = direction;
}

void Vfx::update(float seconds, bool held) {
    // A fall no blow followed (a burst, a stomp, the level) bursts every way
    // the killer was not.
    for (const Fall& fall : falls_) {
        if (fall.seat >= 0) burst_death(fall.x, fall.y, fall.direction, combatant_color(fall.seat), fall.killer);
    }
    falls_.clear();
    for (float& flash : flash_) flash = std::max(0.0f, flash - seconds * 7.0f);
    for (float& flash : monster_flash_) flash = std::max(0.0f, flash - seconds * 8.0f);
    hitstop_ = std::max(0.0f, hitstop_ - seconds);
    if (held) return;

    for (float& squash : squash_) {
        squash = squash > 0.0f ? std::max(0.0f, squash - seconds * 7.0f) : std::min(0.0f, squash + seconds * 5.0f);
    }
    for (float& squash : monster_squash_) {
        squash = squash > 0.0f ? std::max(0.0f, squash - seconds * 6.0f) : std::min(0.0f, squash + seconds * 5.0f);
    }
    for (Corpse& corpse : corpses_) {
        corpse.age += seconds;
        const float feet_before = corpse.y - corpse.feet;
        const float x_before = corpse.x;
        corpse.x += corpse.vx * seconds;
        // Thrown against the side of a block, it stops there.
        if (in_block(corpse.x, feet_before + 0.1f)) {
            corpse.x = x_before;
            corpse.vx = 0.0f;
        }
        corpse.y += corpse.vy * seconds;
        corpse.vy -= 18.0f * seconds;
        const float keep = std::exp(-2.5f * seconds);
        corpse.vx *= keep;
        // It comes to rest on the block or the ledge it falls onto.
        const float floor = floor_under(corpse.x, feet_before);
        if (corpse.vy < 0.0f && corpse.y - corpse.feet < floor) {
            corpse.y = floor + corpse.feet;
            corpse.vy = 0.0f;
            corpse.vx *= 0.5f;
        }
    }
    corpses_.erase(std::remove_if(corpses_.begin(), corpses_.end(),
                                  [](const Corpse& corpse) { return corpse.age >= corpse.life; }),
                   corpses_.end());
    for (Body& body : bodies_) {
        if (body.age >= 0.0f) body.age += seconds;
        body.offset.x += body.velocity.x * seconds;
        body.offset.y += body.velocity.y * seconds;
        const float keep = std::exp(-7.0f * seconds);
        body.velocity.x *= keep;
        body.velocity.y *= keep;
    }
    for (Particle& particle : particles_) {
        particle.life -= seconds;
        particle.x += particle.vx * seconds;
        particle.y += particle.vy * seconds;
        particle.vy -= particle.gravity * seconds;
        const float keep = std::max(0.0f, 1.0f - particle.drag * seconds);
        particle.vx *= keep;
        particle.vy *= keep;
    }
    particles_.erase(std::remove_if(particles_.begin(), particles_.end(),
                                    [](const Particle& particle) { return particle.life <= 0.0f; }),
                     particles_.end());

    // The shake: smooth noise between samples taken at a fixed rate, scaled
    // by the square of the trauma, which wears off steadily.
    trauma_ = std::max(0.0f, trauma_ - seconds * 1.5f);
    noise_clock_ += seconds * kShakeRate;
    if (noise_clock_ >= 4.0f) noise_clock_ = 1.0f;
    while (noise_clock_ >= 1.0f) {
        noise_clock_ -= 1.0f;
        noise_from_ = noise_to_;
        noise_to_ = Vector2{random(-1.0f, 1.0f), random(-1.0f, 1.0f)};
    }
    const float between = ease(noise_clock_);
    const Vector2 noise{noise_from_.x + (noise_to_.x - noise_from_.x) * between,
                        noise_from_.y + (noise_to_.y - noise_from_.y) * between};
    // Along the blow at full strength, across it with what the lean leaves.
    const float amount = trauma_ * trauma_ * kShakeArtPixels;
    const Vector2 across{-shake_axis_.y, shake_axis_.x};
    const float side = 1.0f - shake_bias_;
    shake_offset_ = Vector2{(shake_axis_.x * noise.x + across.x * noise.y * side) * amount,
                            (shake_axis_.y * noise.x + across.y * noise.y * side) * amount};
}

void Vfx::clear() {
    particles_.clear();
    corpses_.clear();
    falls_.clear();
    for (float& squash : squash_) squash = 0.0f;
    for (float& squash : monster_squash_) squash = 0.0f;
    for (float& flash : monster_flash_) flash = 0.0f;
    for (Body& body : bodies_) body = Body{};
    trauma_ = 0.0f;
    hitstop_ = 0.0f;
    shake_offset_ = Vector2{0.0f, 0.0f};
    for (float& flash : flash_) flash = 0.0f;
}

void Vfx::draw(const View& view, bool above, const Rectangle* within) const {
    const float unit = view.art_pixel();
    for (const Particle& particle : particles_) {
        if (particle.above != above || particle.shape == Shape::Callout) continue;
        const float t = particle.max_life > 0.0f ? particle.life / particle.max_life : 0.0f;  // 1 to 0
        const Vector2 center{view.origin_x + particle.x * view.pixels_per_unit,
                             view.origin_y - particle.y * view.pixels_per_unit};
        if (within != nullptr) {
            // As far as any shape reaches from its centre, and more: a spark's
            // tail, a ring at its widest, a strip turned on its corner, an icon.
            const int icon = particle.shape == Shape::Icon && sprites_ != nullptr
                                 ? sprites_->pickup_icon_pixels(particle.effect)
                                 : 0;
            const float reach = std::fmax(particle.size, particle.end_size) * view.pixels_per_unit * 1.5f +
                                std::hypot(particle.vx, particle.vy) * 0.035f * view.pixels_per_unit +
                                static_cast<float>(icon + 4) * unit;
            if (center.x + reach < within->x || center.x - reach > within->x + within->width ||
                center.y + reach < within->y || center.y - reach > within->y + within->height) {
                continue;
            }
        }

        switch (particle.shape) {
            case Shape::Dot: {
                // A square of art pixels, shrinking a pixel at a time.
                const float across = particle.size * kArtPixels * (0.4f + 0.6f * t);
                const int size = std::max(1, static_cast<int>(std::lround(across)));
                pixel_dot(center, size, ramp(particle.color, t), unit);
                break;
            }
            case Shape::Spark: {
                // A streak along the direction of travel, shortening as it slows.
                const float stretch = 0.035f;
                const Vector2 tail{center.x - particle.vx * stretch * view.pixels_per_unit,
                                   center.y + particle.vy * stretch * view.pixels_per_unit};
                const Color color = ramp(particle.color, t);
                pixel_line(tail, center, color, unit);
                if (particle.size * kArtPixels >= 1.6f && t > 0.45f) pixel_dot(center, 2, color, unit);
                break;
            }
            case Shape::Ring: {
                const float radius = (particle.end_size + (particle.size - particle.end_size) * t) * view.pixels_per_unit;
                pixel_circle(center, radius, ramp(particle.color, t), unit);
                break;
            }
            case Shape::Decal:
                pixel_disc(center, particle.size * view.pixels_per_unit,
                           with_alpha(particle.color, stepped(std::min(1.0f, t * 2.0f), 3.0f)), unit);
                break;
            case Shape::Anim: {
                const Strip& strip = strips_[particle.effect];
                if (strip.texture == nullptr) break;
                const int frame = std::min(strip.frames - 1, static_cast<int>((1.0f - t) * static_cast<float>(strip.frames)));
                const float cell = static_cast<float>(strip.texture->height);
                const float size = particle.size * view.pixels_per_unit;
                const Vector2 at{std::floor(center.x / unit + 0.5f) * unit, std::floor(center.y / unit + 0.5f) * unit};
                DrawTexturePro(*strip.texture, Rectangle{cell * static_cast<float>(frame), 0.0f, cell, cell},
                               Rectangle{at.x, at.y, size, size}, Vector2{size / 2.0f, size / 2.0f},
                               particle.rotation, WHITE);
                break;
            }
            case Shape::Icon: {
                // Pops up over whoever opened the chest, lit white for a
                // moment, and blinks out.
                const int pixels = sprites_ != nullptr ? sprites_->pickup_icon_pixels(particle.effect) : 0;
                if (pixels <= 0 || (t < 0.25f && static_cast<int>(t * 24.0f) % 2 == 1)) break;
                // Its corner on a whole art pixel, a pixel of it to each.
                const float half = static_cast<float>(pixels) / 2.0f;
                const Vector2 at{(std::floor(center.x / unit + 0.5f) - std::floor(half) + half) * unit,
                                 (std::floor(center.y / unit + 0.5f) - std::floor(half) + half) * unit};
                const float size = static_cast<float>(pixels) * unit;
                sprites_->draw_pickup_icon(particle.effect, at, size);
                if (t > 0.85f) {
                    BeginBlendMode(BLEND_ADDITIVE);
                    sprites_->draw_pickup_icon(particle.effect, at, size);
                    EndBlendMode();
                }
                break;
            }
            case Shape::Callout: break;
        }
    }
}

void Vfx::draw_text(const View& view) const {
    const Font* font = pixel_font();
    const float density = display_density();
    // The font's pixels are the art's pixels at this scale, in whole display pixels.
    const int unit = std::max(1, static_cast<int>(std::lround(view.art_pixel() * density)));
    for (const Particle& particle : particles_) {
        if (particle.shape != Shape::Callout) continue;
        const float t = particle.max_life > 0.0f ? particle.life / particle.max_life : 0.0f;  // 1 to 0
        const Vector2 center{view.origin_x + particle.x * view.pixels_per_unit,
                             view.origin_y - particle.y * view.pixels_per_unit};
        // Pops in, rises, and fades over the back half of its life.
        const float age = 1.0f - t;
        const std::string text = callout_text(particle.number);
        const float fade = stepped(std::min(1.0f, t * 2.0f), 4.0f);
        const Color shadow = with_alpha(Color{10, 10, 14, 255}, fade * 0.8f);
        if (font != nullptr) {
            const int scale = unit + (age < 0.12f ? std::max(1, unit / 2) : 0);
            const float size = static_cast<float>(font->baseSize * scale) / density;
            const float spacing = static_cast<float>(scale) / density;
            const Vector2 extent = MeasureTextEx(*font, text.c_str(), size, spacing);
            const float x = std::round((center.x - extent.x / 2.0f) * density) / density;
            const float y = std::round((center.y - extent.y / 2.0f) * density) / density;
            DrawTextEx(*font, text.c_str(), Vector2{x + spacing, y + spacing}, size, spacing, shadow);
            DrawTextEx(*font, text.c_str(), Vector2{x, y}, size, spacing, with_alpha(particle.color, fade));
            continue;
        }
        const float pop = age < 0.12f ? 1.0f + (0.12f - age) * 4.0f : 1.0f;
        const int size = std::clamp(static_cast<int>(particle.size * view.pixels_per_unit * pop), 10, 40);
        const int width = MeasureText(text.c_str(), size);
        const auto x = static_cast<int>(center.x) - width / 2;
        const auto y = static_cast<int>(center.y) - size / 2;
        DrawText(text.c_str(), x + 2, y + 2, size, shadow);
        DrawText(text.c_str(), x, y, size, with_alpha(particle.color, fade));
    }
}

void draw_vfx_below(const Vfx& vfx, const View& view, const Rectangle* within) { vfx.draw(view, false, within); }
void draw_vfx_above(const Vfx& vfx, const View& view, const Rectangle* within) { vfx.draw(view, true, within); }

}  // namespace keyumi::client
