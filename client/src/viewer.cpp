#include "viewer.hpp"

#include "ui.hpp"
#include "wrap.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "controls.hpp"
#include "palette.hpp"
#include "raylib.h"
#include "ui.hpp"

namespace keyumi::client {
namespace {

constexpr const char* kFacingNames[8] = {"E", "NE", "N", "NW", "W", "SW", "S", "SE"};
constexpr int kRestTicks = 24;  // pause between loops of a timed animation
constexpr int kListRow = 20;
constexpr int kStateCell = 84;
constexpr int kFrameCell = 72;
constexpr int kFacingCell = 72;

const Color kText = RAYWHITE;
const Color kDim = Color{130, 138, 155, 255};
const Color kWarn = Color{255, 170, 90, 255};
const Color kBad = Color{255, 110, 100, 255};
const Color kPanel = Color{18, 20, 27, 255};
const Color kHighlight = Color{255, 220, 120, 255};

// Where tick `t` falls in a startup, active, recovery sequence followed by a
// rest, looping. `phase` is -1 during the rest.
struct Phased {
    int phase = -1;
    int timer = 0;    // ticks left in the phase
    int elapsed = 0;  // ticks into the phase
};

Phased phased_at(int t, const std::int32_t (&lengths)[3]) {
    const int total = std::max(lengths[0], 0) + std::max(lengths[1], 0) + std::max(lengths[2], 0);
    int at = t % (total + kRestTicks);
    Phased out;
    for (int phase = 0; phase < 3; ++phase) {
        const int length = std::max(lengths[phase], 0);
        if (at < length) {
            out.phase = phase;
            out.elapsed = at;
            out.timer = length - at;
            return out;
        }
        at -= length;
    }
    return out;
}

std::string phase_text(const Phased& at, const std::int32_t (&lengths)[3]) {
    static const char* names[3] = {"startup", "active", "recovery"};
    if (at.phase < 0) return "resting before the next loop";
    return std::string(names[at.phase]) + " " + std::to_string(at.elapsed + 1) + "/" + std::to_string(lengths[at.phase]);
}

// The viewer's text. Its dense small print is raylib's own font at its own
// ten points, which keeps the tool's tight layout and stays crisp at any
// whole density; anything larger is the interface's type.
void text(const std::string& line, int x, int y, int size, Color color) {
    if (size <= 12) {
        DrawText(line.c_str(), x, y, 10, color);
        return;
    }
    draw_text(line, x, y, size <= 16 ? Type::Body : Type::Label, color);
}

bool clicked(Rectangle area) { return IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(GetMousePosition(), area); }

void draw_background(int style, Rectangle area, const SpriteSet& sprites, float pixels_per_unit) {
    switch (style) {
        case 0:
            if (!sprites.draw_floor(area, pixels_per_unit)) DrawRectangleRec(area, Color{30, 34, 44, 255});
            break;
        case 1: DrawRectangleRec(area, Color{14, 15, 20, 255}); break;
        case 2: DrawRectangleRec(area, Color{120, 124, 132, 255}); break;
        case 3: DrawRectangleRec(area, Color{226, 228, 232, 255}); break;
        default: {
            // A checker shows where a frame is transparent and where it is not.
            const int step = 16;
            for (int y = 0; y * step < static_cast<int>(area.height); ++y) {
                for (int x = 0; x * step < static_cast<int>(area.width); ++x) {
                    const float w = std::min(static_cast<float>(step), area.width - static_cast<float>(x * step));
                    const float h = std::min(static_cast<float>(step), area.height - static_cast<float>(y * step));
                    DrawRectangleRec(Rectangle{area.x + static_cast<float>(x * step), area.y + static_cast<float>(y * step), w, h},
                                     (x + y) % 2 == 0 ? Color{90, 90, 96, 255} : Color{130, 130, 138, 255});
                }
            }
            break;
        }
    }
}

const char* kBackgroundNames[] = {"floor tile", "dark", "grey", "light", "checker"};
constexpr int kBackgrounds = 5;

// Dresses a seat in an outfit, as a player or as a rival, while it lives, so
// a preview goes through the same lookup and colours a match does.
class Dressed {
public:
    Dressed(int seat, int kit, int hue, bool rival) : shown_(presentation()), scope_(kit >= 0 ? &shown_ : nullptr) {
        if (kit < 0) return;
        const auto index = static_cast<std::size_t>(seat_index(seat));
        shown_.looks[index] = PlayerLook{kit, hue};
        shown_.rival_from = kMaxPlayers;
        if (!rival) return;
        // The rival whose look wears this outfit.
        for (int look = 0; look < kKitCount; ++look) {
            if (rival_look(look).kit == kit && static_cast<int>(index) >= look) {
                shown_.rival_from = static_cast<int>(index) - look;
                break;
            }
        }
    }
    Dressed(const Dressed&) = delete;
    Dressed& operator=(const Dressed&) = delete;

private:
    // A copy of what is shown, dressed so, installed while this lives.
    Presentation shown_;
    PresentationScope scope_;
};

}  // namespace

void SpriteViewer::open(const GameConfig& bestiary) {
    config_ = bestiary;
    // Jump and fall only exist under gravity, and the viewer shows them all.
    if (config_.gravity_player == 0) config_.gravity_player = fx_from_int(30);
    blade_config_ = config_;
    for (PlayerRules& rules : blade_config_.players) rules.has_bow = 0;
    clock_ = 0.0;
}

void SpriteViewer::rebuild_actors(const SpriteSet& sprites) {
    actors_.clear();
    notes_.clear();
    const SpriteManifest& manifest = sprites.manifest();

    // Every outfit, then each one's rival and bow-less sheets, then any seat's
    // own sheet.
    for (const char* stem : {"player", "rival", "player_blade"}) {
        for (int kit = 0; kit < kKitCount; ++kit) {
            const std::string name = std::string(stem) + (kit > 0 ? " kit=" + std::to_string(kit) : std::string());
            if (manifest.find(name) == nullptr && !(kit == 0 && std::string(stem) == "player")) continue;
            Actor actor{name, true, kMaxPlayers - 1, -1, false};
            actor.kit = kit;
            actor.rival = std::string(stem) == "rival";
            actor.blade = std::string(stem) == "player_blade";
            actors_.push_back(actor);
        }
    }
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        const std::string name = "player " + std::to_string(seat + 1);
        if (manifest.find(name) != nullptr) actors_.push_back(Actor{name, true, seat, -1, false});
    }
    for (int kind = 0; kind < config_.monster_kind_count; ++kind) {
        actors_.push_back(Actor{config_.monster_kinds[kind].name, false, 0, kind, false});
    }
    for (const SpriteSpec& sprite : manifest.sprites) {
        const bool known = std::any_of(actors_.begin(), actors_.end(),
                                       [&](const Actor& actor) { return actor.label == sprite.name; });
        if (known) continue;
        actors_.push_back(Actor{sprite.name, false, 0, -1, true});
        notes_.push_back("[" + sprite.name + "] matches no player seat or monster kind, so the game never draws it");
    }
    actor_ = std::clamp(actor_, 0, static_cast<int>(actors_.size()) - 1);
}

std::vector<WantedAnim> SpriteViewer::wanted_for(const Actor& actor) const {
    if (actor.player) return player_anims();
    if (actor.kind >= 0) return monster_anims(config_.monster_kinds[actor.kind], config_);
    return {};
}

const SpriteSpec* SpriteViewer::sprite_for(const SpriteSet& sprites, const Actor& actor) const {
    if (actor.player) {
        const Dressed dressed(actor.seat, actor.kit, default_look(tint_).hue, actor.rival);
        return sprites.player_sprite(actor.seat, actor.blade);
    }
    if (actor.kind >= 0) return sprites.monster_sprite(config_.monster_kinds[actor.kind]);
    return sprites.manifest().find(actor.label);
}

angle_t SpriteViewer::facing() const { return static_cast<angle_t>(facing_ * 8192); }

SpriteViewer::Preview SpriteViewer::preview(const Actor& actor, const WantedAnim& wanted, int t, angle_t facing) const {
    Preview out;
    const std::string& name = wanted.name;
    const Vec2 up = vec_from_angle(static_cast<angle_t>(config_.gravity_angle + 32768), fx_from_int(8));

    if (actor.player) {
        const PlayerRules& rules = (actor.blade ? blade_config_ : config_).player(actor.seat);
        PlayerState& p = out.player;
        p.present = 1;
        p.alive = 1;
        p.hp = rules.max_hp;
        p.ammo = rules.bow_max_ammo;
        p.aim = facing;
        p.grounded = 1;
        if (name == "run") {
            p.velocity = vec_from_angle(facing, rules.move_speed);
        } else if (name == "jump" || name == "fall") {
            p.grounded = 0;
            p.velocity = name == "jump" ? up : Vec2() - up;
        } else if (name == "swing") {
            const std::int32_t lengths[3] = {rules.sword_startup, rules.sword_active, rules.sword_recovery};
            const Phased at = phased_at(t, lengths);
            if (at.phase >= 0) {
                p.sword_phase = static_cast<SwordPhase>(at.phase + 1);
                p.sword_timer = at.timer;
                p.sword_aim = facing;
            }
            out.phase = phase_text(at, lengths);
        } else if (name == "dash") {
            const int duration = std::max(rules.dash_duration, 1);
            const int at = t % (duration + kRestTicks);
            if (at < duration) {
                p.dash_timer = duration - at;
                p.dash_direction = vec_from_angle(facing, kFxOne);
                p.velocity = vec_from_angle(facing, rules.dash_speed);
                out.phase = "dash " + std::to_string(at + 1) + "/" + std::to_string(duration);
            } else {
                out.phase = "resting before the next loop";
            }
        } else if (name == "shoot" || name == "shoot_air") {
            // A shot loosed, over and over, on the ground or in the air.
            const int cooldown = std::max(rules.bow_cooldown, 1);
            const int at = t % (cooldown + kRestTicks);
            if (at < cooldown) {
                p.bow_timer = cooldown - at;
                out.phase = "cooldown " + std::to_string(at + 1) + "/" + std::to_string(cooldown);
            } else {
                out.phase = "resting before the next shot";
            }
            if (name == "shoot_air") {
                p.grounded = 0;
                p.velocity = up;
            }
        } else if (name == "dead") {
            p.alive = 0;
            p.hp = 0;
        }
        return out;
    }

    if (actor.kind < 0) return out;
    const MonsterRules& kind = config_.monster_kinds[actor.kind];
    Monster& m = out.monster;
    m.active = 1;
    m.kind = static_cast<std::uint8_t>(actor.kind);
    m.hp = kind.full_health();
    m.facing = facing;
    m.grounded = 1;
    if (name == "move") {
        m.velocity = vec_from_angle(facing, kind.move_speed);
    } else if (name == "jump" || name == "fall") {
        m.grounded = 0;
        m.velocity = name == "jump" ? up : Vec2() - up;
    } else if (name == "hurt") {
        m.stun = std::max(kind.stagger, 1);
    } else if (name == "land") {
        m.move_timer = std::max(kind.hop_interval, 1);
    } else if (name == "dead") {
        m.active = 0;
        m.hp = 0;
    } else {
        for (int i = 0; i < kind.ability_count && i < kMaxMonsterAbilities; ++i) {
            const AbilityRules& ability = config_.ability_of(kind, i);
            if (name != ability.name) continue;
            const std::int32_t lengths[3] = {ability.startup, ability.active, ability.recovery};
            const Phased at = phased_at(t, lengths);
            if (at.phase >= 0) {
                m.ability = static_cast<std::uint8_t>(i + 1);
                m.phase = static_cast<MonsterPhase>(at.phase + 1);
                m.timer = at.timer;
            }
            out.phase = phase_text(at, lengths);
        }
    }
    return out;
}

void SpriteViewer::select(const std::string& sprite, const std::string& anim) {
    pick_sprite_ = sprite;
    pick_anim_ = anim;
}

bool SpriteViewer::update(float seconds, const SpriteSet& sprites) {
    rebuild_actors(sprites);
    if (IsKeyPressed(KEY_ESCAPE) || pad_pressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT) ||
        pad_pressed(GAMEPAD_BUTTON_MIDDLE_LEFT)) {
        return false;
    }

    if (!pick_sprite_.empty()) {
        for (std::size_t i = 0; i < actors_.size(); ++i) {
            if (actors_[i].label == pick_sprite_) actor_ = static_cast<int>(i);
        }
        const std::vector<WantedAnim> wanted = wanted_for(actors_[static_cast<std::size_t>(actor_)]);
        for (std::size_t i = 0; i < wanted.size(); ++i) {
            if (wanted[i].name == pick_anim_) state_ = static_cast<int>(i);
        }
        pick_sprite_.clear();
    }

    const int actor_count = static_cast<int>(actors_.size());
    const int before_actor = actor_;
    const int before_state = state_;
    if (IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_S) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN)) actor_ = (actor_ + 1) % actor_count;
    if (IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_W) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_UP)) actor_ = (actor_ + actor_count - 1) % actor_count;
    for (int i = 0; i < actor_count; ++i) {
        if (clicked(Rectangle{0.0f, static_cast<float>(60 + i * kListRow), 200.0f, static_cast<float>(kListRow)})) actor_ = i;
    }

    const Actor& actor = actors_[static_cast<std::size_t>(actor_)];
    const int states = std::max(1, actor.orphan ? static_cast<int>(sprites.manifest().find(actor.label)->anims.size())
                                                : static_cast<int>(wanted_for(actor).size()));
    if (actor_ != before_actor) state_ = 0;
    if (IsKeyPressed(KEY_RIGHT) || IsKeyPressed(KEY_D) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_RIGHT)) state_ = (state_ + 1) % states;
    if (IsKeyPressed(KEY_LEFT) || IsKeyPressed(KEY_A) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_LEFT)) state_ = (state_ + states - 1) % states;
    const int strip_y = GetScreenHeight() - 160;
    for (int i = 0; i < states; ++i) {
        if (clicked(Rectangle{static_cast<float>(210 + i * (kStateCell + 6)), static_cast<float>(strip_y),
                              static_cast<float>(kStateCell), static_cast<float>(kStateCell + 26)})) {
            state_ = i;
        }
    }
    state_ = std::clamp(state_, 0, states - 1);
    if (state_ != before_state || actor_ != before_actor) clock_ = 0.0;

    if (IsKeyPressed(KEY_Q) || pad_pressed(GAMEPAD_BUTTON_LEFT_TRIGGER_1)) facing_ = (facing_ + 1) % 8;
    if (IsKeyPressed(KEY_E) || pad_pressed(GAMEPAD_BUTTON_RIGHT_TRIGGER_1)) facing_ = (facing_ + 7) % 8;
    if (IsKeyPressed(KEY_R)) spin_ = !spin_;
    if (IsKeyPressed(KEY_SPACE) || pad_pressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN)) paused_ = !paused_;
    if (IsKeyPressed(KEY_H)) hitboxes_ = !hitboxes_;
    if (IsKeyPressed(KEY_B)) background_ = (background_ + 1) % kBackgrounds;
    if (IsKeyPressed(KEY_T)) tint_ = (tint_ + 1) % kMaxPlayers;
    if (IsKeyPressed(KEY_COMMA)) speed_ = std::max(speed_ / 2.0f, 0.125f);
    if (IsKeyPressed(KEY_PERIOD)) speed_ = std::min(speed_ * 2.0f, 4.0f);
    if (IsKeyPressed(KEY_LEFT_BRACKET)) {
        paused_ = true;
        clock_ = std::max(0.0, std::floor(clock_) - 1.0);
    }
    if (IsKeyPressed(KEY_RIGHT_BRACKET)) {
        paused_ = true;
        clock_ = std::floor(clock_) + 1.0;
    }
    // Zoom is on the keys, not the wheel: the wheel only moves selections.
    if (IsKeyPressed(KEY_EQUAL) || IsKeyPressed(KEY_KP_ADD)) zoom_ = std::clamp(zoom_ * 1.15f, 0.25f, 8.0f);
    if (IsKeyPressed(KEY_MINUS) || IsKeyPressed(KEY_KP_SUBTRACT)) zoom_ = std::clamp(zoom_ / 1.15f, 0.25f, 8.0f);
    if (IsKeyPressed(KEY_ZERO)) zoom_ = 1.0f;

    if (!paused_) clock_ += static_cast<double>(seconds) * kTickRate * static_cast<double>(speed_);
    if (spin_) {
        spin_clock_ += static_cast<double>(seconds);
        if (spin_clock_ >= 0.6) {
            spin_clock_ = 0.0;
            facing_ = (facing_ + 1) % 8;
        }
    }
    return true;
}

void SpriteViewer::draw_actor(const SpriteSet& sprites, const Actor& actor, const Preview& shown, Vector2 center,
                              float pixels_per_unit, bool debug) const {
    View view;
    view.pixels_per_unit = pixels_per_unit;
    view.origin_x = center.x;
    view.origin_y = center.y;
    const RenderContext context{&sprites, nullptr, {}};
    if (actor.player) {
        const Dressed dressed(actor.seat, actor.kit, default_look(tint_).hue, actor.rival);
        draw_player_preview(shown.player, actor.blade ? blade_config_ : config_, view, actor.seat, context,
                            static_cast<std::uint32_t>(tick()), debug);
    } else if (actor.kind >= 0) {
        draw_monster_preview(shown.monster, config_, view, context, static_cast<std::uint32_t>(tick()), debug);
    }
    if (debug) {
        DrawLineEx(Vector2{center.x - 6.0f, center.y}, Vector2{center.x + 6.0f, center.y}, 1.0f, kHighlight);
        DrawLineEx(Vector2{center.x, center.y - 6.0f}, Vector2{center.x, center.y + 6.0f}, 1.0f, kHighlight);
    }
}

void SpriteViewer::draw(const SpriteSet& sprites) const {
    const int width = GetScreenWidth();
    const int height = GetScreenHeight();
    ClearBackground(kPanel);
    if (actors_.empty()) return;

    const Actor& actor = actors_[static_cast<std::size_t>(actor_)];
    const SpriteSpec* sprite = sprite_for(sprites, actor);
    // The section that describes it, even when its sheet failed to load.
    const SpriteSpec* section = sprites.manifest().find(actor.label);
    Color tint = monster_color(actor.kind);
    if (actor.player) {
        const Dressed dressed(actor.seat, actor.kit, default_look(tint_).hue, actor.rival);
        tint = actor.kit >= 0 ? seat_color(actor.seat) : seat_color(actor.seat == 0 ? tint_ : actor.seat);
    }

    // The animation being shown: one the game asks for, or for a sheet that
    // matches nothing, one of its own.
    std::vector<WantedAnim> wanted = wanted_for(actor);
    if (actor.orphan && section != nullptr) {
        for (const AnimSpec& anim : section->anims) wanted.push_back(WantedAnim{anim.name, {}, 0});
    }
    const WantedAnim current = wanted.empty() ? WantedAnim{} : wanted[static_cast<std::size_t>(state_) % wanted.size()];
    const Preview shown = preview(actor, current, tick(), facing());
    bool timed = false;
    const AnimSpec* anim = sprite != nullptr ? resolve(*sprite, current, &timed) : nullptr;

    // ---- The sprite list ----
    text("SPRITES", 16, 24, 20, kText);
    for (std::size_t i = 0; i < actors_.size(); ++i) {
        const Actor& entry = actors_[i];
        const int y = 60 + static_cast<int>(i) * kListRow;
        const bool selected = static_cast<int>(i) == actor_;
        if (selected) DrawRectangle(0, y - 2, 200, kListRow, Color{40, 48, 66, 255});
        const bool drawn = sprite_for(sprites, entry) != nullptr;
        text(entry.label, 16, y, 16, selected ? kHighlight : (drawn ? kText : kDim));
        if (!drawn) text(entry.orphan ? "unused" : "shape", 140, y + 2, 12, entry.orphan ? kWarn : kDim);
    }

    // ---- The main preview ----
    const Rectangle stage{210.0f, 50.0f, static_cast<float>(width - 210 - 320), static_cast<float>(height - 50 - 260)};
    const float ppu = stage.height / 5.0f * zoom_;
    BeginScissorMode(static_cast<int>(stage.x), static_cast<int>(stage.y), static_cast<int>(stage.width),
                     static_cast<int>(stage.height));
    draw_background(background_, stage, sprites, ppu);
    if (actor.orphan) {
        if (section != nullptr && anim != nullptr) {
            sprites.draw_frame(*section, *anim, clock_frame(*anim, static_cast<std::uint32_t>(tick())), facing(),
                               Vector2{stage.x + stage.width / 2.0f, stage.y + stage.height / 2.0f}, ppu, tint);
        }
    } else {
        draw_actor(sprites, actor, shown, Vector2{stage.x + stage.width / 2.0f, stage.y + stage.height / 2.0f}, ppu,
                   hitboxes_);
    }
    EndScissorMode();
    DrawRectangleLinesEx(stage, 1.0f, Color{60, 66, 82, 255});
    text(actor.label + "  /  " + current.name + "  /  facing " + kFacingNames[facing_], 210, 24, 20, kText);

    // ---- Frames of the animation in use ----
    const int frames_y = height - 250;
    int current_frame = -1;
    if (sprite != nullptr && anim != nullptr) {
        if (actor.player) {
            const Pose pose = player_pose(*sprite, shown.player, (actor.blade ? blade_config_ : config_).player(actor.seat),
                                          world_from_config(config_), static_cast<std::uint32_t>(tick()));
            if (pose.anim == anim) current_frame = pose.frame;
        } else if (actor.kind >= 0) {
            const Pose pose = monster_pose(*sprite, shown.monster, config_, world_from_config(config_),
                                           static_cast<std::uint32_t>(tick()));
            if (pose.anim == anim) current_frame = pose.frame;
        } else {
            current_frame = clock_frame(*anim, static_cast<std::uint32_t>(tick()));
        }
        const float cell_ppu = static_cast<float>(kFrameCell) /
                               std::max(sprite->size, sprite->size * static_cast<float>(sprite->frame_height) /
                                                          static_cast<float>(sprite->frame_width));
        const int given = anim->phases[0] + anim->phases[1] + anim->phases[2];
        for (int f = 0; f < anim->frames; ++f) {
            const Rectangle cell{static_cast<float>(210 + f * (kFrameCell + 6)), static_cast<float>(frames_y),
                                 static_cast<float>(kFrameCell), static_cast<float>(kFrameCell)};
            draw_background(background_ == 0 ? 1 : background_, cell, sprites, cell_ppu);
            const float anchor_x = cell.x + cell.width / 2.0f;
            const float anchor_y = cell.y + cell.height / 2.0f;
            sprites.draw_frame(*sprite, *anim, f, facing(), Vector2{anchor_x, anchor_y}, cell_ppu, tint);
            DrawRectangleLinesEx(cell, f == current_frame ? 2.0f : 1.0f, f == current_frame ? kHighlight : Color{60, 66, 82, 255});
            std::string label = std::to_string(f);
            if (given > 0) {
                label += f < anim->phases[0] ? " S" : (f < anim->phases[0] + anim->phases[1] ? " A" : " R");
            }
            text(label, static_cast<int>(cell.x) + 3, static_cast<int>(cell.y + cell.height) + 2, 10, kDim);
        }
    } else {
        text(sprite == nullptr ? "No usable sheet: the game draws this as a shape."
                               : "The sheet has nothing for this, and nothing to fall back to.",
             210, frames_y + 24, 16, kDim);
    }

    // ---- Every animation the game can ask for ----
    const int states_y = height - 160;
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        const Rectangle cell{static_cast<float>(210 + static_cast<int>(i) * (kStateCell + 6)), static_cast<float>(states_y),
                             static_cast<float>(kStateCell), static_cast<float>(kStateCell)};
        if (cell.x + cell.width > static_cast<float>(width - 320)) break;
        BeginScissorMode(static_cast<int>(cell.x), static_cast<int>(cell.y), static_cast<int>(cell.width),
                         static_cast<int>(cell.height));
        draw_background(background_ == 0 ? 1 : background_, cell, sprites, cell.height / 3.0f);
        if (!actor.orphan) {
            draw_actor(sprites, actor, preview(actor, wanted[i], tick(), facing()),
                       Vector2{cell.x + cell.width / 2.0f, cell.y + cell.height / 2.0f}, cell.height / 3.0f, false);
        }
        EndScissorMode();
        const bool selected = static_cast<int>(i) == state_;
        DrawRectangleLinesEx(cell, selected ? 2.0f : 1.0f, selected ? kHighlight : Color{60, 66, 82, 255});
        text(wanted[i].name, static_cast<int>(cell.x) + 2, static_cast<int>(cell.y + cell.height) + 2, 12,
             selected ? kHighlight : kText);
        const AnimSpec* used = sprite != nullptr ? resolve(*sprite, wanted[i]) : nullptr;
        if (sprite != nullptr && used == nullptr) {
            text("missing", static_cast<int>(cell.x) + 2, static_cast<int>(cell.y + cell.height) + 15, 10, kBad);
        } else if (used != nullptr && used->name != wanted[i].name) {
            text("uses " + used->name, static_cast<int>(cell.x) + 2, static_cast<int>(cell.y + cell.height) + 15, 10, kWarn);
        }
    }

    // ---- Details ----
    const int panel_x = width - 310;
    int y = 24;
    const auto line = [&](const std::string& content, Color color = kText, int size = 14) {
        text(content, panel_x, y, size, color);
        y += size + 6;
    };
    if (section == nullptr) {
        line("No [" + actor.label + "] in sprites.txt", kDim);
        line("drawn as its hitbox shape", kDim);
    } else {
        char buffer[160];
        line("[" + section->name + "]  " + section->sheet, kText);
        std::snprintf(buffer, sizeof(buffer), "frame %dx%d   size %.2f   anchor %.2f %.2f", section->frame_width,
                      section->frame_height, static_cast<double>(section->size), static_cast<double>(section->anchor_x),
                      static_cast<double>(section->anchor_y));
        line(buffer, kDim, 12);
        std::snprintf(buffer, sizeof(buffer), "%d facings%s%s   sheet at least %dx%d", section->facings,
                      section->mirror ? ", mirrored" : "", section->tint ? ", tinted" : "", section->needed_width(),
                      section->needed_height());
        line(buffer, kDim, 12);
        if (sprite == nullptr) line("the sheet did not load; see below", kBad, 12);
    }
    y += 8;
    if (anim != nullptr) {
        char buffer[160];
        line(current.name == anim->name ? "anim " + anim->name : current.name + " uses " + anim->name, kText);
        std::snprintf(buffer, sizeof(buffer), "row %d, %d frame%s, %s", anim->row, anim->frames,
                      anim->frames == 1 ? "" : "s",
                      timed ? "follows frame data" : (anim->loop ? "loops" : "plays once"));
        line(buffer, kDim, 12);
        if (!timed) {
            std::snprintf(buffer, sizeof(buffer), "%.1f fps", static_cast<double>(anim->fps));
            line(buffer, kDim, 12);
        } else if (anim->phases[0] + anim->phases[1] + anim->phases[2] > 0) {
            std::snprintf(buffer, sizeof(buffer), "frames per phase: %d startup, %d active, %d recovery",
                          anim->phases[0], anim->phases[1], anim->phases[2]);
            line(buffer, kDim, 12);
        } else {
            line("frames spread evenly over the whole duration", kDim, 12);
        }
        if (current_frame >= 0) line("frame " + std::to_string(current_frame) + " of " + std::to_string(anim->frames), kText, 12);
    }
    if (!shown.phase.empty()) line(shown.phase, kHighlight, 12);
    char clock[96];
    std::snprintf(clock, sizeof(clock), "tick %d   %.3gx%s   %s", tick(), static_cast<double>(speed_),
                  paused_ ? "   PAUSED" : "", kBackgroundNames[background_]);
    line(clock, kDim, 12);

    // Every facing at once, which is where inconsistencies between rows show.
    y += 6;
    const int grid_y = y;
    for (int f = 0; f < 8; ++f) {
        const Rectangle cell{static_cast<float>(panel_x + (f % 4) * (kFacingCell + 4)),
                             static_cast<float>(grid_y + (f / 4) * (kFacingCell + 16)), static_cast<float>(kFacingCell),
                             static_cast<float>(kFacingCell)};
        BeginScissorMode(static_cast<int>(cell.x), static_cast<int>(cell.y), static_cast<int>(cell.width),
                         static_cast<int>(cell.height));
        draw_background(background_ == 0 ? 1 : background_, cell, sprites, cell.height / 3.0f);
        const angle_t direction = static_cast<angle_t>(f * 8192);
        const Vector2 middle{cell.x + cell.width / 2.0f, cell.y + cell.height / 2.0f};
        if (actor.orphan) {
            if (section != nullptr && anim != nullptr) {
                sprites.draw_frame(*section, *anim, clock_frame(*anim, static_cast<std::uint32_t>(tick())), direction,
                                   middle, cell.height / 3.0f, tint);
            }
        } else {
            draw_actor(sprites, actor, preview(actor, current, tick(), direction), middle, cell.height / 3.0f, false);
        }
        EndScissorMode();
        DrawRectangleLinesEx(cell, f == facing_ ? 2.0f : 1.0f, f == facing_ ? kHighlight : Color{60, 66, 82, 255});
        std::string label = kFacingNames[f];
        if (section != nullptr) {
            const FacingCell stored = facing_cell(*section, direction);
            label += "  row +" + std::to_string(stored.row) + (stored.flip ? " flip" : "");
        }
        text(label, static_cast<int>(cell.x) + 2, static_cast<int>(cell.y + cell.height) + 2, 10, kDim);
    }
    y = grid_y + 2 * (kFacingCell + 16) + 8;

    // Problems with the files.
    std::vector<std::string> problems = sprites.warnings();
    problems.insert(problems.end(), notes_.begin(), notes_.end());
    if (!problems.empty()) line(std::to_string(problems.size()) + " problem" + (problems.size() == 1 ? "" : "s"), kWarn);
    for (const std::string& problem : problems) {
        if (y > height - 50) break;
        // Long lines wrap at the panel's edge.
        const auto measure = [](const std::string& piece) { return MeasureText(piece.c_str(), 10); };
        for (const std::string& piece : wrap_words(problem, 300, measure)) {
            if (y > height - 50) break;
            line(piece, kWarn, 10);
        }
    }

    const char* hints = "Up/Down sprite   Left/Right animation   Q/E turn   R spin   Space pause   [ ] tick   , . speed"
                        "   + - zoom (0 resets)   H hitbox   B background   T tint   F5 reload   Esc back";
    text(hints, 16, height - 24, 12, kDim);
}

}  // namespace keyumi::client
