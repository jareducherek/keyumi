#include <algorithm>
#include <cstdlib>

#include "sim_internal.hpp"

namespace keyumi {
namespace detail {
namespace {

Arrow* allocate_arrow(GameState& state) {
    for (int offset = 0; offset < kMaxArrows; ++offset) {
        const auto index = (state.arrow_cursor + static_cast<std::uint32_t>(offset)) % kMaxArrows;
        if (state.arrows[index].active == 0) {
            state.arrow_cursor = (index + 1) % kMaxArrows;
            return &state.arrows[index];
        }
    }
    // Full: arrows lying about are only kept until the pool needs room, the
    // one the cursor reaches first going. Revives refill quivers in a long
    // PvM stage, so without this the pool could fill with spent arrows.
    for (int offset = 0; offset < kMaxArrows; ++offset) {
        const auto index = (state.arrow_cursor + static_cast<std::uint32_t>(offset)) % kMaxArrows;
        if (state.arrows[index].resting()) {
            state.arrow_cursor = (index + 1) % kMaxArrows;
            return &state.arrows[index];
        }
    }
    // Everything is in flight. Dropping the shot keeps the state bounded.
    return nullptr;
}

bool is_player_id(int id) { return id >= 0 && id < kMaxPlayers; }

// An arrow taken into the quiver, however it was had: a special one adds a
// charge of its kind when the quiver holds none or the same kind.
void stow_arrow(PlayerState& player, ArrowKind kind) {
    ++player.ammo;
    if (kind != ArrowKind::Normal && (player.special_ammo == 0 || player.special_kind == kind)) {
        player.special_kind = kind;
        ++player.special_ammo;
    }
}

// A player's arrows outlast their flight, to be picked up again, unless
// their quiver refills by itself or nothing is picked up. Explosive ones are
// spent in the burst, and monsters' arrows break.
bool keeps(const Arrow& arrow, const GameConfig& config) {
    if (!is_player_id(arrow.owner) || arrow.kind == ArrowKind::Explosive) return false;
    const PlayerRules& rules = config.player(arrow.owner);
    return rules.bow_regen == 0 && rules.arrow_pickup != 0;
}

// The ground holds only three arrows, ever: when another would land, one
// already lying breaks where it lies, the one the pool's cursor reaches
// first going, as allocate_arrow evicts them. The arrow landing is never
// the one broken, so the arrow that just struck a body is always there to
// be picked back up. A rule of the game rather than a ruleset field, so a
// replay recorded before it still reads back as the ruleset it was played
// under.
constexpr int kMaxGroundArrows = 3;

void cap_ground_arrows(GameState& state, const Arrow& landing) {
    int resting = 0;
    for (const Arrow& arrow : state.arrows) resting += arrow.resting() && &arrow != &landing ? 1 : 0;
    for (int offset = 0; offset < kMaxArrows && resting >= kMaxGroundArrows; ++offset) {
        Arrow& arrow = state.arrows[(state.arrow_cursor + static_cast<std::uint32_t>(offset)) % kMaxArrows];
        if (!arrow.resting() || &arrow == &landing) continue;
        arrow.active = 0;
        --resting;
        emit_fx(state, FxKind::ArrowBroke, arrow.owner, arrow.position, angle_from_vec(arrow.velocity));
    }
}

// Stuck where it met a wall or edge, its head a little way in, pointing the
// way it flew.
void stick_arrow(GameState& state, Arrow& arrow, const Vec2& at) {
    cap_ground_arrows(state, arrow);
    constexpr fx kDepth = kFxOne / 4;
    arrow.state = ArrowState::Stuck;
    arrow.position = wrap_position(at + arrow.velocity.normalized().scaled(kDepth), state.world);
    emit_fx(state, FxKind::ArrowStuck, arrow.owner, arrow.position, angle_from_vec(arrow.velocity), 0,
            static_cast<int>(arrow.kind));
}

// Loose at `at`, to fall from there.
void drop_arrow(GameState& state, Arrow& arrow, const Vec2& at, const Vec2& velocity) {
    cap_ground_arrows(state, arrow);
    arrow.state = ArrowState::Loose;
    arrow.position = wrap_position(at, state.world);
    arrow.velocity = velocity;
    arrow.bounces = 0;
}

// A loose arrow falls with the pull on bodies and comes to rest on whatever
// it lands on, ledges included, sliding to a stop.
void fall_loose(GameState& state, const GameConfig& config, Arrow& arrow) {
    const World& world = state.world;
    apply_gravity(arrow.velocity, world.gravity_player, world);
    const Vec2 previous = arrow.position;
    arrow.position += per_tick(arrow.velocity);
    const Contact contact = resolve_body(arrow.position, arrow.velocity, previous, Shape::circle(config.arrow_radius),
                                         true, true, false, world);
    if (contact.grounded || !world.platforming()) {
        arrow.velocity = arrow.velocity.scaled(kLooseArrowFriction);
        if (arrow.velocity.length_sq() < fx_sq(kLooseArrowRestSpeed)) arrow.velocity = Vec2();
    }
}

// ---------------------------------------------------------------------------
// Arrows
// ---------------------------------------------------------------------------

// Reflects an arrow off a solid wall on one axis, spending a bounce. Returns
// false when the arrow has no bounces left and should expire.
bool bounce_arrow_axis(fx& position, fx& velocity, std::int32_t& bounces, fx half, fx radius, fx retain) {
    const fx limit = half - radius;
    if (position >= -limit && position <= limit) return true;
    if (bounces <= 0) return false;

    --bounces;
    // Mirror the overshoot back inside rather than parking the arrow on the
    // wall, so a steep ricochet keeps the distance it had already earned.
    position = position < -limit ? (-limit + (-limit - position)) : (limit - (position - limit));
    velocity = fx_mul(-velocity, retain);
    return true;
}

// Everyone inside the burst takes damage falling off linearly with distance,
// its owner included at explosion_self_scale. Distance is measured to the
// edge of the body, so a direct hit is a full-strength burst.
void explode(GameState& state, const GameConfig& config, int owner, const Vec2& center) {
    emit_fx(state, FxKind::Explosion, owner, center);
    if (config.explosion_radius <= 0) return;

    for (int id = 0; id < kMaxCombatants; ++id) {
        Vec2 position;
        Shape shape;
        if (!combatant_body(state, config, id, position, shape)) continue;
        if (id != owner && !can_hurt(config, owner, id)) continue;
        if (is_invulnerable(state, config, id)) continue;

        const Vec2 offset = shortest_delta(center, position, state.world);
        const fx edge = shape_distance(shape, -offset);
        if (edge >= config.explosion_radius) continue;

        const fx falloff = fx_div(config.explosion_radius - edge, config.explosion_radius);
        std::int32_t amount = fx_floor_int(fx_mul(fx_from_int(config.explosion_damage), falloff) + kFxHalf);
        if (id == owner) amount = fx_floor_int(fx_mul(fx_from_int(amount), config.explosion_self_scale));

        const std::int32_t dealt = apply_damage(state, config, owner, id, amount, &offset);
        if (dealt <= 0) continue;
        if (id != owner && is_player_id(owner)) ++state.events.arrow_hits[owner];
        emit_fx(state, FxKind::ArrowHit, owner, position, angle_from_vec(offset), dealt, id);
    }
}

// An arrow that met something it cannot get past: explosive ones go off,
// the rest break.
void retire_arrow(GameState& state, const GameConfig& config, Arrow& arrow, const Vec2& at) {
    arrow.active = 0;
    const Vec2 where = wrap_position(at, state.world);
    if (arrow.kind == ArrowKind::Explosive) {
        explode(state, config, arrow.owner, where);
    } else {
        emit_fx(state, FxKind::ArrowBroke, arrow.owner, where, angle_from_vec(arrow.velocity));
    }
}

// Reflects an arrow off the face of an interior wall it struck and leaves it
// just outside that face, so the next sweep starts clear of the wall rather
// than detecting the same contact again. Writes the post-bounce endpoint of
// this tick's step into `next`.
void bounce_off_wall(Arrow& arrow, const Vec2& previous, const Vec2& step, const WallHit& hit,
                     const GameConfig& config, const World& world, Vec2& next) {
    constexpr fx kClearance = kFxOne / 256;
    const WallBox& box = *hit.box;
    const Vec2 start = shortest_delta(box.center, previous, world);
    Vec2 contact = start + step.scaled(hit.t);
    Vec2 remaining = step.scaled(kFxOne - hit.t);

    // The side the arrow came from decides which way is out. Setting the
    // sign rather than negating also frees an arrow that started inside.
    if (hit.axis == 0) {
        const int side = start.x >= 0 ? 1 : -1;
        contact.x = side * (box.half.x + config.arrow_radius + kClearance);
        arrow.velocity.x = side * fx_abs(arrow.velocity.x);
        remaining.x = side * fx_abs(remaining.x);
    } else {
        const int side = start.y >= 0 ? 1 : -1;
        contact.y = side * (box.half.y + config.arrow_radius + kClearance);
        arrow.velocity.y = side * fx_abs(arrow.velocity.y);
        remaining.y = side * fx_abs(remaining.y);
    }

    arrow.velocity = arrow.velocity.scaled(config.arrow_bounce_scale);
    next = box.center + contact + remaining.scaled(config.arrow_bounce_scale);
}

// The body an arrow reaches first along its step this tick, if any.
struct ArrowStrike {
    int id = -1;
    Vec2 at;       // where the body stands
    Vec2 contact;  // where the arrow touches it, from `at`
};

// Swept against the whole step, not just the endpoint. A full-draw arrow
// covers more than twice a player's radius per frame, so an endpoint-only
// test would let shots pass through targets. `reach` is the step, or as much
// of it as comes before a wall, since a body standing behind one is safe.
//
// The sweep runs in each target's own frame: taking the wrapped offset to the
// arrow and then adding the straight step keeps the segment continuous even
// when the arrow crosses the seam this tick. In a crowd the arrow stops at
// whoever it reaches first along the step, with ties going to the lower id.
ArrowStrike sweep_targets(const GameState& state, const GameConfig& config, const Arrow& arrow, const Vec2& previous,
                          const Vec2& reach) {
    ArrowStrike strike;
    std::int64_t struck_along = 0;
    for (int id = 0; id < kMaxCombatants; ++id) {
        Vec2 position;
        Shape shape;
        if (!combatant_body(state, config, id, position, shape)) continue;
        if (!can_hurt(config, arrow.owner, id)) continue;
        if (is_invulnerable(state, config, id) && !can_catch(state, config, id, arrow)) continue;

        const Vec2 from = shortest_delta(position, previous, state.world);
        const Vec2 to = from + reach;
        std::int64_t along = 0;
        Vec2 closest;
        if (!shape_swept_by(shape, from, to, config.arrow_radius, along, closest)) continue;
        if (strike.id < 0 || along < struck_along) {
            strike = ArrowStrike{id, position, closest};
            struck_along = along;
        }
    }
    return strike;
}

// An arrow meeting the body it reached: caught by a dash in its window,
// bursting on it, or hitting it and dropping where it stood.
void strike_target(GameState& state, const GameConfig& config, Arrow& arrow, const ArrowStrike& strike) {
    const World& world = state.world;
    if (can_catch(state, config, strike.id, arrow)) {
        // Dashed into at the right moment: caught, into the quiver.
        ++state.events.catches[strike.id];
        stow_arrow(state.players[strike.id], arrow.kind);
        arrow.active = 0;
        emit_fx(state, FxKind::ArrowCaught, strike.id, wrap_position(strike.at + strike.contact, world),
                angle_from_vec(arrow.velocity), 0, static_cast<int>(arrow.kind));
        return;
    }

    if (arrow.kind == ArrowKind::Explosive) {
        // Bursts where it touched, so the target takes the full blast.
        arrow.active = 0;
        explode(state, config, arrow.owner, wrap_position(strike.at + strike.contact, world));
        return;
    }
    // It drops where the body it hit stood, before the hit, which can spill
    // that body's quiver into the pool.
    const Vec2 flight = arrow.velocity;
    const angle_t heading = angle_from_vec(flight);
    if (keeps(arrow, config)) {
        drop_arrow(state, arrow, strike.at, Vec2());
    } else {
        arrow.active = 0;
    }
    const std::int32_t dealt = apply_damage(state, config, arrow.owner, strike.id, arrow.damage, &flight);
    if (is_player_id(arrow.owner)) ++state.events.arrow_hits[arrow.owner];
    emit_fx(state, FxKind::ArrowHit, arrow.owner, strike.at, heading, dealt, strike.id);
}

// The rest of the step against the interior wall that cut it short, when
// one did, and then the arena's solid edges. The arrow bounces off what it
// can, spending a bounce each time, and sticks in or breaks on what it
// cannot. Returns false when it stopped; otherwise `next` is where its step
// ends.
bool meet_walls(GameState& state, const GameConfig& config, Arrow& arrow, const Vec2& previous, const Vec2& step,
                const Vec2& reach, const WallHit* wall_hit, Vec2& next) {
    const World& world = state.world;
    if (wall_hit != nullptr) {
        if (arrow.kind == ArrowKind::Explosive || arrow.bounces <= 0) {
            if (keeps(arrow, config)) {
                stick_arrow(state, arrow, previous + reach);
            } else {
                retire_arrow(state, config, arrow, previous + reach);
            }
            return false;
        }
        --arrow.bounces;
        bounce_off_wall(arrow, previous, step, *wall_hit, config, world, next);
        emit_fx(state, FxKind::WallBounce, arrow.owner, wrap_position(previous + reach, world),
                angle_from_vec(arrow.velocity));
    }

    // The arena edge, on solid axes only: a wrapping axis has no wall.
    const std::int32_t bounces_before = arrow.bounces;
    bool survives = true;
    if (world.wrap_x == 0) {
        survives = bounce_arrow_axis(next.x, arrow.velocity.x, arrow.bounces, world.half_width, config.arrow_radius,
                                     config.arrow_bounce_scale);
    }
    if (survives && world.wrap_y == 0) {
        survives = bounce_arrow_axis(next.y, arrow.velocity.y, arrow.bounces, world.half_height, config.arrow_radius,
                                     config.arrow_bounce_scale);
    }
    if (!survives) {
        const Vec2 at(fx_clamp(next.x, -world.half_width, world.half_width),
                      fx_clamp(next.y, -world.half_height, world.half_height));
        if (keeps(arrow, config)) {
            stick_arrow(state, arrow, at);
        } else {
            retire_arrow(state, config, arrow, at);
        }
        return false;
    }
    if (arrow.bounces != bounces_before) {
        emit_fx(state, FxKind::WallBounce, arrow.owner, next, angle_from_vec(arrow.velocity));
    }
    return true;
}

// One tick of an arrow in flight: its time runs down, gravity bends it, and
// its step ends at the first body or wall in the way.
void fly_arrow(GameState& state, const GameConfig& config, Arrow& arrow) {
    const World& world = state.world;
    if (--arrow.life <= 0) {
        // An explosive arrow that runs out of time still goes off, and a
        // player's arrow falls out of the air.
        if (keeps(arrow, config)) {
            drop_arrow(state, arrow, arrow.position, arrow.velocity.scaled(kFxHalf));
            return;
        }
        arrow.active = 0;
        if (arrow.kind == ArrowKind::Explosive) explode(state, config, arrow.owner, arrow.position);
        return;
    }

    apply_gravity(arrow.velocity, world.gravity_arrow, world);

    const Vec2 previous = arrow.position;
    const Vec2 step = per_tick(arrow.velocity);
    Vec2 next = arrow.position + step;

    // An interior wall can cut the step short, and a body standing behind it
    // is safe.
    WallHit wall_hit;
    const bool hits_wall = first_wall_hit(previous, step, config.arrow_radius, world, wall_hit);
    const Vec2 reach = hits_wall ? step.scaled(wall_hit.t) : step;

    const ArrowStrike strike = sweep_targets(state, config, arrow, previous, reach);
    if (strike.id >= 0) {
        strike_target(state, config, arrow, strike);
        return;
    }
    if (!meet_walls(state, config, arrow, previous, step, reach, hits_wall ? &wall_hit : nullptr, next)) return;
    arrow.position = wrap_position(next, world);
}

// ---------------------------------------------------------------------------
// Pickups
// ---------------------------------------------------------------------------

static_assert(kMaxPickups == 2, "pickups spawn as one pair mirrored left to right");

// Spawns a pair mirrored left to right, as side-on levels are, so neither
// side is favored. Returns false when no clear spot turned up, and the
// caller retries shortly.
bool spawn_pickups(GameState& state, const GameConfig& config) {
    const World& world = state.world;
    const fx range_x = world.half_width - fx_from_int(2);
    const fx range_y = world.half_height - fx_lit(1.5);
    if (range_x <= 0 || range_y <= 0) return false;

    const fx clearance = config.pickup_radius + fx_lit(0.4);
    const std::int64_t too_close = fx_sq(fx_from_int(2));

    for (int attempt = 0; attempt < 8; ++attempt) {
        const Vec2 spot(state.rng.range(-range_x, range_x), state.rng.range(-range_y, range_y));
        const Vec2 spots[kMaxPickups] = {spot, Vec2(-spot.x, spot.y)};

        // Too near the middle and the two halves of the pair would overlap.
        if (fx_abs(spot.x) < fx_from_int(1)) continue;
        if (overlaps_wall(spots[0], clearance, world) || overlaps_wall(spots[1], clearance, world)) continue;
        // Landing on a player would hand it out with no contest.
        bool crowded = false;
        for (const Vec2& candidate : spots) {
            for (int seat = 0; seat < config.active_players(); ++seat) {
                const PlayerState& player = state.players[seat];
                if (player.alive && shortest_delta(candidate, player.position, world).length_sq() < too_close) {
                    crowded = true;
                }
            }
        }
        if (crowded) continue;

        // What the pair holds, by the chest weights, and special arrows
        // ricochet or explosive alike.
        constexpr std::uint32_t kShieldFrom = kChestQuiverWeight;
        constexpr std::uint32_t kWingsFrom = kShieldFrom + kChestShieldWeight;
        constexpr std::uint32_t kArrowsFrom = kWingsFrom + kChestWingsWeight;
        const std::uint32_t roll = state.rng.below(kChestWeightTotal);
        const PickupType type = roll < kShieldFrom   ? PickupType::Quiver
                                : roll < kWingsFrom  ? PickupType::Shield
                                : roll < kArrowsFrom ? PickupType::Wings
                                                     : PickupType::Arrows;
        const ArrowKind kind = roll % 2 == 0 ? ArrowKind::Ricochet : ArrowKind::Explosive;
        for (int i = 0; i < kMaxPickups; ++i) {
            Pickup& pickup = state.pickups[i];
            pickup.position = spots[i];
            pickup.velocity = Vec2();
            pickup.life = config.pickup_lifetime;
            pickup.kind = kind;
            pickup.type = type;
            pickup.active = 1;
            emit_fx(state, FxKind::PickupSpawned, 0, spots[i]);
        }
        return true;
    }
    return false;
}

// Whoever takes what lies at `at`: of the living seats that `wants` it, the
// one whose body comes within pickup_radius of it, the nearest if several
// do, an exact tie going to the lower seat. -1 for nobody. Arrows lying about
// and chests both go this way.
template <typename Wants>
int nearest_taker(const GameState& state, const GameConfig& config, const Vec2& at, Wants wants) {
    // Out of reach along either axis needs no square root to tell. The
    // margin is far above the rounding in shape_distance.
    const fx reach = config.pickup_radius + kFxOne / 256;
    int taker = -1;
    std::int64_t best = 0;
    for (int seat = 0; seat < config.active_players(); ++seat) {
        const PlayerState& player = state.players[seat];
        if (!player.alive || !wants(seat)) continue;
        const Shape body = config.player(seat).body();
        const Vec2 offset = shortest_delta(player.position, at, state.world);
        if (fx_abs(offset.x) > shape_extent(body, 0) + reach || fx_abs(offset.y) > shape_extent(body, 1) + reach) {
            continue;
        }
        if (shape_distance(body, offset) > config.pickup_radius) continue;
        const std::int64_t distance_sq = offset.length_sq();
        if (taker < 0 || distance_sq < best) {
            best = distance_sq;
            taker = seat;
        }
    }
    return taker;
}

}  // namespace

// ---------------------------------------------------------------------------
// Combatants
// ---------------------------------------------------------------------------

bool combatant_body(const GameState& state, const GameConfig& config, int id, Vec2& position, Shape& shape) {
    if (is_player_id(id)) {
        const PlayerState& player = state.players[id];
        if (player.present == 0 || player.alive == 0) return false;
        position = player.position;
        shape = config.player(id).body();
        return true;
    }
    const int slot = id - kMonsterIdBase;
    if (slot < 0 || slot >= kMaxMonsters) return false;
    const Monster& monster = state.monsters[slot];
    if (monster.active == 0 || monster.emerging > 0) return false;
    position = monster.position;
    shape = config.monster_kinds[monster.kind].body();
    return true;
}

bool can_catch(const GameState& state, const GameConfig& config, int id, const Arrow& arrow) {
    if (!is_player_id(id)) return false;
    const PlayerRules& rules = config.player(id);
    const PlayerState& player = state.players[id];
    // Catching one of your own counted arrows only moves it to the quiver.
    const int counted = rules.bow_regen > 0 && arrow.owner == id ? 1 : 0;
    return rules.has_bow != 0 && arrows_held(state, config, id) - counted < rules.bow_max_ammo &&
           player.dash_timer > 0 && rules.dash_duration - player.dash_timer < rules.dash_catch;
}

bool is_invulnerable(const GameState& state, const GameConfig& config, int id) {
    if (!is_player_id(id)) return false;
    const PlayerRules& rules = config.player(id);
    const PlayerState& player = state.players[id];
    if (player.shield_timer > 0) return true;
    // dash_timer counts down from dash_duration, so this is the frames
    // since the dash began, from 0 on the frame it starts.
    return player.dash_timer > 0 && rules.dash_duration - player.dash_timer < rules.dash_invulnerable;
}

bool charging(const GameState& state, const GameConfig& config, int id) {
    if (is_player_id(id)) return state.players[id].dash_timer > 0;
    const int slot = id - kMonsterIdBase;
    if (slot < 0 || slot >= kMaxMonsters) return false;
    const Monster& monster = state.monsters[slot];
    if (monster.active == 0 || monster.phase != MonsterPhase::Active || monster.ability == 0) return false;
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    if (monster.ability > kind.ability_count) return false;
    return config.ability_of(kind, monster.ability - 1).type == kAbilityLunge;
}

void spill_quiver(GameState& state, const GameConfig& config, int seat) {
    PlayerState& player = state.players[seat];
    const PlayerRules& rules = config.player(seat);
    if (rules.has_bow == 0 || rules.bow_regen > 0 || rules.arrow_pickup == 0 || player.ammo <= 0) {
        player.ammo = 0;
        player.special_ammo = 0;
        player.special_kind = ArrowKind::Normal;
        return;
    }
    // Fanned out and up from where they fell, special arrows first. Never
    // more than the pool holds: past that, each would only take the place of
    // one spilled a moment before.
    const Vec2 up = state.world.platforming() ? -state.world.down() : Vec2(0, kFxOne);
    const angle_t center = angle_from_vec(up);
    const int count = std::min(player.ammo, kMaxArrows);
    for (int i = 0; i < count; ++i) {
        Arrow* arrow = allocate_arrow(state);
        if (arrow == nullptr) break;
        const int step = i - (count - 1) / 2;
        const angle_t heading = static_cast<angle_t>(center + step * static_cast<int>(kSpillFan));
        *arrow = Arrow{};
        arrow->active = 1;
        arrow->owner = static_cast<std::uint8_t>(seat);
        arrow->kind = i < player.special_ammo ? player.special_kind : ArrowKind::Normal;
        drop_arrow(state, *arrow, player.position, vec_from_angle(heading, kSpillSpeed));
    }
    player.ammo = 0;
    player.special_ammo = 0;
    player.special_kind = ArrowKind::Normal;
}

std::int32_t apply_damage(GameState& state, const GameConfig& config, int attacker, int victim, std::int32_t amount,
                          const Vec2* blow) {
    if (amount <= 0) return 0;

    std::int32_t* hp = nullptr;
    Vec2 at;
    if (is_player_id(victim)) {
        PlayerState& target = state.players[victim];
        if (!target.alive) return 0;
        if (target.shield > 0) {
            // The shield takes it, whatever it was, and pops.
            --target.shield;
            target.shield_timer = config.player(victim).shield_invulnerable;
            emit_fx(state, FxKind::ShieldBroke, victim, target.position, 0, 0, attacker);
            return 0;
        }
        hp = &target.hp;
        at = target.position;
    } else {
        Monster& target = state.monsters[victim - kMonsterIdBase];
        if (target.active == 0) return 0;
        hp = &target.hp;
        at = target.position;
        // A kind that counts hits takes one from anything.
        if (config.monster_kinds[target.kind].hits > 0) amount = 1;
        // Brains can hold a grudge against whoever hurt them last.
        if (attacker >= 0 && attacker < kMaxCombatants) target.last_attacker = static_cast<std::uint8_t>(attacker);
    }

    // Credit only damage that actually landed, so overkill does not inflate
    // the reward signal. Hurting yourself or a teammate is damage taken,
    // never dealt.
    const std::int32_t dealt = amount < *hp ? amount : *hp;
    *hp -= dealt;
    const bool credited = is_player_id(attacker) && combatant_team(config, attacker) != combatant_team(config, victim);
    if (credited) state.events.damage_dealt[attacker] += dealt;
    if (is_player_id(victim)) state.events.damage_taken[victim] += dealt;

    if (*hp <= 0) {
        *hp = 0;
        if (is_player_id(victim)) {
            state.players[victim].alive = 0;
            spill_quiver(state, config, victim);
            if (config.kills_to_win > 0 && !config.pvm()) {
                // Headhunters: a kill scores, and one of yourself or a
                // teammate, or by the arena, costs one.
                if (credited) {
                    ++state.scores[attacker];
                } else {
                    --state.scores[is_player_id(attacker) ? attacker : victim];
                }
                state.respawn_timers[victim] = std::max(config.respawn_time, 1);
            }
        } else {
            state.monsters[victim - kMonsterIdBase].active = 0;
        }
        if (credited) ++state.events.kills[attacker];
        emit_fx(state, FxKind::Death, victim, at, 0, dealt, attacker);
    } else if (!is_player_id(victim) && dealt > 0) {
        hurt_monster(state, config, victim - kMonsterIdBase, attacker, blow);
    }
    return dealt;
}

// ---------------------------------------------------------------------------
// Arrows
// ---------------------------------------------------------------------------

Arrow* launch_arrow(GameState& state, const GameConfig& config, int owner, const Vec2& position, angle_t direction,
                    fx speed, std::int32_t damage, ArrowKind kind) {
    Arrow* arrow = allocate_arrow(state);
    if (arrow == nullptr) return nullptr;

    arrow->position = wrap_position(position, state.world);
    arrow->velocity = vec_from_angle(direction).scaled(speed);
    arrow->life = config.arrow_lifetime;
    arrow->damage = damage;
    arrow->kind = kind;
    switch (kind) {
        case ArrowKind::Normal: arrow->bounces = config.arrow_bounces; break;
        case ArrowKind::Ricochet: arrow->bounces = config.ricochet_bounces; break;
        case ArrowKind::Explosive: arrow->bounces = 0; break;
    }
    arrow->owner = static_cast<std::uint8_t>(owner);
    arrow->active = 1;
    arrow->state = ArrowState::Flying;
    emit_fx(state, FxKind::ArrowFired, owner, arrow->position, direction, damage, static_cast<int>(kind));
    return arrow;
}

// Two arrows from different shooters that meet in the air knock each other
// down, as loose arrows anyone can pick up; a bomb arrow bursts where it is
// met. Each pair is tested over the whole tick, from where both started it
// to where both ended, so arrows closing faster than they are wide still
// meet.
void clash_arrows(GameState& state, const GameConfig& config, const Vec2* before, const bool* was_flying) {
    const World& world = state.world;
    const fx reach = config.arrow_radius * 2 + kClashSlack;
    // Few of the slots held an arrow in flight, so the pairs come from a list
    // of those, in slot order as before.
    int flew[kMaxArrows];
    int flown = 0;
    for (int slot = 0; slot < kMaxArrows; ++slot) {
        if (was_flying[slot]) flew[flown++] = slot;
    }
    for (int i = 0; i < flown; ++i) {
        const int a = flew[i];
        Arrow& first = state.arrows[a];
        if (first.active == 0 || first.state != ArrowState::Flying) continue;
        for (int j = i + 1; j < flown; ++j) {
            const int b = flew[j];
            Arrow& second = state.arrows[b];
            if (second.active == 0 || second.state != ArrowState::Flying) continue;
            // A volley leaves one point together; one shooter's arrows never meet.
            if (first.owner == second.owner) continue;
            const Vec2 start = shortest_delta(before[b], before[a], world);
            const Vec2 end = shortest_delta(second.position, first.position, world);
            const Vec2 change = end - start;
            const std::int64_t span = change.length_sq();
            Vec2 closest = end;
            if (span > 0) {
                const std::int64_t toward = -(static_cast<std::int64_t>(start.x) * change.x + static_cast<std::int64_t>(start.y) * change.y);
                const std::int64_t t = std::clamp<std::int64_t>((toward << 16) / span, 0, kFxOne);
                closest = start + change.scaled(static_cast<fx>(t));
            }
            if (closest.length_sq() > fx_sq(reach)) continue;

            const Vec2 at = wrap_position(second.position + end.scaled(kFxHalf), world);
            emit_fx(state, FxKind::ArrowClash, first.owner, at, angle_from_vec(first.velocity), 0, second.owner);
            const Vec2 up = world.platforming() ? -world.down() : Vec2(0, kFxOne);
            for (Arrow* arrow : {&first, &second}) {
                if (arrow->kind == ArrowKind::Explosive || !keeps(*arrow, config)) {
                    arrow->active = 0;
                    if (arrow->kind == ArrowKind::Explosive) explode(state, config, arrow->owner, arrow->position);
                    continue;
                }
                // Knocked back a little and up, to fall where it can be had.
                const Vec2 knock = -arrow->velocity.scaled(kClashRecoil) + up.scaled(kClashPop);
                drop_arrow(state, *arrow, arrow->position, knock);
            }
            break;
        }
    }
}

void advance_arrows(GameState& state, const GameConfig& config) {
    // Where every arrow in flight started the tick, for the clashes after.
    Vec2 before[kMaxArrows];
    bool was_flying[kMaxArrows] = {};
    for (int i = 0; i < kMaxArrows; ++i) {
        was_flying[i] = state.arrows[i].active != 0 && state.arrows[i].state == ArrowState::Flying;
        before[i] = state.arrows[i].position;
    }
    for (Arrow& arrow : state.arrows) {
        if (arrow.active == 0 || arrow.state == ArrowState::Stuck) continue;
        if (arrow.state == ArrowState::Loose) {
            fall_loose(state, config, arrow);
        } else {
            fly_arrow(state, config, arrow);
        }
    }

    if (config.arrow_clash != 0) clash_arrows(state, config, before, was_flying);
}

// ---------------------------------------------------------------------------
// Sword
// ---------------------------------------------------------------------------

void resolve_swords(GameState& state, const GameConfig& config) {
    // Who is swinging is settled before any blade lands, so two swings on
    // one frame both land whichever seat goes first: a trade, not a win for
    // the lower seat.
    bool swinging[kMaxPlayers] = {};
    for (int seat = 0; seat < config.active_players(); ++seat) {
        swinging[seat] = state.players[seat].alive != 0 && state.players[seat].sword_phase == SwordPhase::Active;
    }
    for (int seat = 0; seat < config.active_players(); ++seat) {
        PlayerState& player = state.players[seat];
        if (!swinging[seat]) continue;
        const PlayerRules& rules = config.player(seat);

        // Parrying is independent of landing a hit: one swing can clear
        // several arrows and still connect. Only an arrow that could hurt
        // you can be parried, so a teammate's shot is left alone.
        for (Arrow& arrow : state.arrows) {
            if (!arrow.flying() || !can_hurt(config, arrow.owner, seat)) continue;
            if (!sword_arc_contains(player.position, player.sword_aim, rules, state.world, arrow.position,
                                    Shape::circle(config.arrow_radius))) {
                continue;
            }
            ++state.events.arrows_parried[seat];

            // Knocked out of the air into the quiver, a special arrow keeping
            // its kind, as a dash catches one, while there is room for it.
            if (rules.parry_catch != 0 && rules.has_bow != 0 &&
                arrows_held(state, config, seat) < rules.bow_max_ammo) {
                stow_arrow(player, arrow.kind);
                arrow.active = 0;
                emit_fx(state, FxKind::Parry, seat, arrow.position, player.sword_aim, 0, 1);
                continue;
            }

            // Otherwise deflected. The arrow leaves along the committed swing
            // direction and changes hands, so the parry is an attack: it can
            // kill whoever fired it, and the kill is credited to whoever sent
            // it back. Damage carries over from the original draw, so
            // returning a full-draw shot returns a full-draw shot.
            const fx speed = fx_mul(arrow.velocity.length(), rules.parry_deflect_scale);
            arrow.velocity = vec_from_angle(player.sword_aim, speed);
            arrow.owner = static_cast<std::uint8_t>(seat);
            arrow.life = rules.parry_deflect_life;
            // Position is left alone. The new owner cannot be hit by it and
            // cannot parry it again, so there is nothing to push it clear of.
            emit_fx(state, FxKind::Parry, seat, arrow.position, player.sword_aim);
        }

    }

    // Every blade picks its targets before any damage lands, so two players
    // who connect on the same frame trade: neither swing is cancelled by the
    // other killing first, and a mutual kill is a draw rather than a win for
    // whichever seat happens to be resolved first.
    struct Strike {
        int attacker;
        int victim;
        Vec2 at;
    };
    Strike strikes[kMaxPlayers * kMaxCombatants];
    int strike_count = 0;

    for (int seat = 0; seat < config.active_players(); ++seat) {
        if (!swinging[seat]) continue;
        PlayerState& player = state.players[seat];
        const PlayerRules& rules = config.player(seat);

        // Each body is hit at most once per swing, and a swing stops after
        // sword_max_targets of them. Lower ids are tried first.
        for (int id = 0; id < kMaxCombatants && player.sword_hit_count < rules.sword_max_targets; ++id) {
            if ((player.sword_hits & (std::uint64_t{1} << id)) != 0) continue;
            Vec2 position;
            Shape shape;
            if (!combatant_body(state, config, id, position, shape)) continue;
            if (!can_hurt(config, seat, id) || is_invulnerable(state, config, id)) continue;
            if (!sword_arc_contains(player.position, player.sword_aim, rules, state.world, position, shape)) continue;

            player.sword_hits |= std::uint64_t{1} << id;
            ++player.sword_hit_count;
            strikes[strike_count++] = Strike{seat, id, position};
        }
    }

    for (int i = 0; i < strike_count; ++i) {
        const Strike& strike = strikes[i];
        const PlayerState& player = state.players[strike.attacker];
        const Vec2 swing = vec_from_angle(player.sword_aim);
        const std::int32_t dealt =
            apply_damage(state, config, strike.attacker, strike.victim, config.player(strike.attacker).sword_damage, &swing);
        ++state.events.sword_hits[strike.attacker];
        emit_fx(state, FxKind::SwordHit, strike.attacker, strike.at, player.sword_aim, dealt, strike.victim);
    }
}

// ---------------------------------------------------------------------------
// Pickups
// ---------------------------------------------------------------------------

void collect_arrows(GameState& state, const GameConfig& config) {
    for (Arrow& arrow : state.arrows) {
        if (!arrow.resting()) continue;
        // Only a body with room in its quiver takes it; a full quiver leaves
        // it lying.
        const int taker = nearest_taker(state, config, arrow.position, [&](int seat) {
            const PlayerRules& rules = config.player(seat);
            return rules.has_bow != 0 && rules.arrow_pickup != 0 &&
                   arrows_held(state, config, seat) < rules.bow_max_ammo;
        });
        if (taker < 0) continue;

        stow_arrow(state.players[taker], arrow.kind);
        arrow.active = 0;
        emit_fx(state, FxKind::ArrowCollected, taker, arrow.position, 0, 0, static_cast<int>(arrow.kind));
    }
}

void update_pickups(GameState& state, const GameConfig& config) {
    collect_arrows(state, config);
    bool any_active = false;

    for (Pickup& pickup : state.pickups) {
        if (pickup.active == 0) continue;
        if (--pickup.life <= 0) {
            pickup.active = 0;
            continue;
        }
        // A chest falls with the pull on bodies and lands on walls and ledges.
        const World& world = state.world;
        apply_gravity(pickup.velocity, world.gravity_player, world);
        const Vec2 previous = pickup.position;
        pickup.position += per_tick(pickup.velocity);
        const Contact contact = resolve_body(pickup.position, pickup.velocity, previous,
                                             Shape::circle(config.pickup_radius), true, true, false, world);
        if (contact.grounded || !world.platforming()) pickup.velocity = Vec2();

        // Pickups spawning as a mirrored pair makes a tie on one pickup
        // vanishingly rare. A rival leaves chests alone, and a player
        // without a bow has no use for arrows and walks over them.
        const int taker = nearest_taker(state, config, pickup.position, [&](int seat) {
            return !config.is_rival(seat) && can_open(pickup, state.players[seat], config.player(seat));
        });
        if (taker < 0) {
            any_active = true;
            continue;
        }

        // Opened. Special arrows replace whatever special arrows were held,
        // and a quiver spills its arrows out, fanned up, to be picked up by
        // whoever gets to them.
        PlayerState& player = state.players[taker];
        int detail = static_cast<int>(pickup.kind);
        if (pickup.type == PickupType::Shield) {
            player.shield = 1;
            detail = kArrowKindCount;
        } else if (pickup.type == PickupType::Wings) {
            player.wings = 1;
            detail = kArrowKindCount + 2;
        } else if (pickup.type == PickupType::Quiver && config.player(taker).bow_regen > 0) {
            // A refilling quiver is topped up rather than showered with arrows.
            player.ammo += std::max(config.player(taker).bow_max_ammo - arrows_held(state, config, taker), 0);
            detail = kArrowKindCount + 1;
        } else if (pickup.type == PickupType::Quiver) {
            const Vec2 up = state.world.platforming() ? -state.world.down() : Vec2(0, kFxOne);
            for (int i = 0; i < 3; ++i) {
                Arrow* arrow = allocate_arrow(state);
                if (arrow == nullptr) break;
                *arrow = Arrow{};
                arrow->active = 1;
                arrow->owner = static_cast<std::uint8_t>(taker);
                const auto heading = static_cast<angle_t>(angle_from_vec(up) + (i - 1) * static_cast<int>(kSpillFan));
                drop_arrow(state, *arrow, pickup.position, vec_from_angle(heading, kChestSpillSpeed));
            }
            detail = kArrowKindCount + 1;
        } else {
            player.special_kind = pickup.kind;
            player.special_ammo = config.pickup_charges;
        }
        pickup.active = 0;
        ++state.events.pickups_taken[taker];
        emit_fx(state, FxKind::PickupTaken, taker, pickup.position, 0, 0, detail);
    }

    // The clock only runs while the field is empty, so the next pair arrives
    // a fixed time after the last one was taken or expired.
    if (config.pickup_interval <= 0 || any_active) return;
    if (--state.pickup_timer > 0) return;
    state.pickup_timer = spawn_pickups(state, config) ? config.pickup_interval : kTickRate / 2;
}

}  // namespace detail

// ---------------------------------------------------------------------------
// Public
// ---------------------------------------------------------------------------

int combatant_team(const GameConfig& config, int id) {
    if (id >= 0 && id < kMaxPlayers) return config.team_of_player(id);
    return kTeamMonsters;
}

bool can_open(const Pickup& chest, const PlayerState& player, const PlayerRules& rules) {
    if (chest.type == PickupType::Shield) return player.shield == 0;
    if (chest.type == PickupType::Wings) return player.wings == 0 && rules.has_jump != 0;
    return rules.has_bow != 0;
}

bool can_hurt(const GameConfig& config, int attacker, int victim) {
    if (attacker == victim) return false;
    if (combatant_team(config, attacker) != combatant_team(config, victim)) return true;
    // Friendly fire is between players; monsters never hurt each other.
    return config.friendly_fire != 0 && attacker < kMaxPlayers && victim < kMaxPlayers;
}

int arrows_held(const GameState& state, const GameConfig& config, int seat) {
    int held = state.players[seat].ammo;
    if (config.player(seat).bow_regen == 0) return held;
    for (const Arrow& arrow : state.arrows) held += arrow.flying() && arrow.owner == seat ? 1 : 0;
    return held;
}

int monsters_alive(const GameState& state) {
    int count = 0;
    for (const Monster& monster : state.monsters) count += monster.active != 0 ? 1 : 0;
    return count;
}

int summons_alive(const GameState& state, int summoner, int kind) {
    int count = 0;
    for (const Monster& monster : state.monsters) {
        count += monster.active != 0 && monster.summoner == summoner && monster.kind == kind ? 1 : 0;
    }
    return count;
}

bool sword_arc_contains(const Vec2& origin, angle_t facing, const PlayerRules& rules, const World& world,
                        const Vec2& target, const Shape& shape) {
    // Takes the seam when that is nearer, so a blade reaches across a
    // wrapping edge exactly as far as it reaches anywhere else.
    return shape_in_sector(shape, shortest_delta(origin, target, world), facing, rules.sword_arc, rules.sword_reach);
}

}  // namespace keyumi
