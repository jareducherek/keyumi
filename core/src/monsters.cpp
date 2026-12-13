// Monster bodies: carrying out what a brain decided.
//
// Nothing here decides anything. A brain (brains.cpp, or a trained policy on
// the host) hands over a MonsterInput each frame - where to go, where to
// face, which ability to start - and this file plays it out under the kind's
// rules: its locomotion style, its abilities' frame data, its hitbox.

#include <algorithm>
#include <cstdlib>

#include "sim_internal.hpp"

namespace keyumi::detail {
namespace {

const AbilityRules* current_ability(const GameConfig& config, const Monster& monster) {
    if (monster.ability == 0) return nullptr;
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    const int slot = monster.ability - 1;
    if (slot >= kind.ability_count) return nullptr;
    return &config.ability_of(kind, slot);
}

// Hits each player at most once per use of an ability: `body` is the area
// the ability covers this frame, centered on the monster.
void hit_players(GameState& state, const GameConfig& config, Monster& monster, int slot, const AbilityRules& ability,
                 const Shape& area, bool sector) {
    const int id = monster_id(slot);
    const fx sector_reach = shape_bounding_radius(config.monster_kinds[monster.kind].body()) + ability.reach;
    for (int seat = 0; seat < config.active_players(); ++seat) {
        if ((monster.hit_mask & (1u << seat)) != 0) continue;
        Vec2 position;
        Shape shape;
        if (!combatant_body(state, config, seat, position, shape)) continue;
        if (!can_hurt(config, id, seat) || is_invulnerable(state, config, seat)) continue;
        // Landed on mid-lunge, it throws the player off rather than striking.
        if (ability.type == kAbilityLunge && landing_on_head(state, config, seat, id)) continue;

        const Vec2 offset = shortest_delta(monster.position, position, state.world);
        const bool hit = sector ? shape_in_sector(shape, offset, monster.facing, ability.arc, sector_reach)
                                : shape_contact(area, offset, shape).touching;
        if (!hit) continue;

        monster.hit_mask = static_cast<std::uint8_t>(monster.hit_mask | (1u << seat));
        const std::int32_t dealt = apply_damage(state, config, id, seat, ability.damage);
        emit_fx(state, FxKind::MonsterStrike, id, position, monster.facing, dealt, seat);
    }
}

// The moment a windup ends. Projectiles and summons happen all at once
// here; melee, slams, and lunges play out over their active frames.
void release(GameState& state, const GameConfig& config, Monster& monster, int slot, const AbilityRules& ability) {
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    const fx body_reach = shape_bounding_radius(kind.body());

    if (ability.type == kAbilityProjectile) {
        // A volley fans out evenly around the facing. Once the pool is full
        // of arrows in flight it stays full for the rest of the volley.
        const int count = std::max(ability.count, 1);
        for (int shot = 0; shot < count; ++shot) {
            const std::int32_t offset = (2 * shot - (count - 1)) * static_cast<std::int32_t>(ability.spread) / 2;
            const auto direction = static_cast<angle_t>(monster.facing + offset);
            const Vec2 muzzle = monster.position + vec_from_angle(direction).scaled(body_reach + config.arrow_radius);
            if (launch_arrow(state, config, monster_id(slot), muzzle, direction, ability.speed, ability.damage,
                             ArrowKind::Normal) == nullptr) {
                break;
            }
        }
    } else if (ability.type == kAbilitySummon && ability.summon_kind >= 0) {
        const int room = ability.summon_cap - summons_alive(state, slot, ability.summon_kind);
        const int count = std::min(ability.count, room);
        const fx distance =
            body_reach + shape_bounding_radius(config.monster_kinds[ability.summon_kind].body()) + fx_lit(0.3);
        // Likewise a full pool of monsters, the one way a summon can fail.
        for (int i = 0; i < count; ++i) {
            const auto around = static_cast<angle_t>(monster.facing + static_cast<std::uint32_t>(i) * (kAngleSteps / static_cast<std::uint32_t>(count)));
            if (place_monster(state, config, ability.summon_kind, monster.position + vec_from_angle(around, distance),
                              kNoWave, static_cast<std::uint8_t>(slot)) < 0) {
                break;
            }
        }
    }
}

// Walks the ability's state machine forward past any phase whose duration
// has run out, the same way a sword swing settles.
void advance_ability(GameState& state, const GameConfig& config, Monster& monster, int slot) {
    if (monster.phase == MonsterPhase::Idle) return;
    const AbilityRules* ability = current_ability(config, monster);
    if (ability == nullptr) {
        monster.phase = MonsterPhase::Idle;
        monster.ability = 0;
        return;
    }
    --monster.timer;
    while (monster.timer <= 0 && monster.phase != MonsterPhase::Idle) {
        switch (monster.phase) {
            case MonsterPhase::Startup:
                release(state, config, monster, slot, *ability);
                monster.phase = MonsterPhase::Active;
                monster.timer = ability->active;
                monster.hit_mask = 0;
                break;
            case MonsterPhase::Active:
                monster.phase = MonsterPhase::Recovery;
                monster.timer = ability->recovery;
                break;
            case MonsterPhase::Recovery:
                monster.cooldowns[monster.ability - 1] = ability->cooldown;
                monster.phase = MonsterPhase::Idle;
                monster.ability = 0;
                monster.timer = 0;
                return;
            case MonsterPhase::Idle: return;
        }
    }
}

// What an active ability does on each of its active frames.
void play_active(GameState& state, const GameConfig& config, Monster& monster, int slot) {
    if (monster.phase != MonsterPhase::Active) return;
    const AbilityRules* ability = current_ability(config, monster);
    if (ability == nullptr) return;
    const Shape body = config.monster_kinds[monster.kind].body();

    switch (ability->type) {
        case kAbilityMelee: hit_players(state, config, monster, slot, *ability, body, true); break;
        case kAbilitySlam: {
            Shape area = body;
            area.radius += ability->reach;
            hit_players(state, config, monster, slot, *ability, area, false);
            break;
        }
        case kAbilityLunge: {
            Shape area = body;
            area.radius += fx_lit(0.1);
            hit_players(state, config, monster, slot, *ability, area, false);
            break;
        }
        default: break;
    }
}

// Turns the facing toward `aim`, at once or by the kind's turn rate, and says
// whether it is now near enough to strike that way.
bool turn_toward(const MonsterRules& kind, Monster& monster, angle_t aim) {
    const auto difference = static_cast<std::int16_t>(static_cast<angle_t>(aim - monster.facing));
    if (kind.turn_time <= 0) {
        monster.facing = aim;
        return true;
    }
    const int step = (static_cast<int>(kAngleSteps / 2) + kind.turn_time - 1) / kind.turn_time;
    const int turn = std::clamp(static_cast<int>(difference), -step, step);
    monster.facing = static_cast<angle_t>(monster.facing + turn);
    return std::abs(static_cast<int>(difference) - turn) <= static_cast<int>(kAngleSteps / 8);
}

void begin_ability(GameState& state, const GameConfig& config, Monster& monster, int slot, const MonsterInput& input) {
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    const int index = input.ability - 1;
    if (input.ability == 0 || index >= kind.ability_count || monster.cooldowns[index] > 0) return;
    const AbilityRules& ability = config.ability_of(kind, index);

    monster.ability = input.ability;
    monster.phase = MonsterPhase::Startup;
    monster.timer = std::max(ability.startup, 1);
    monster.facing = input.aim;
    monster.hit_mask = 0;
    emit_fx(state, FxKind::MonsterWindup, monster_id(slot), monster.position, monster.facing, ability.startup,
            ability.type);
}

void steer_toward(Vec2& velocity, const Vec2& target, fx rate) {
    const Vec2 delta = target - velocity;
    velocity = delta.length_sq() <= fx_sq(rate) ? target : velocity + delta.normalized().scaled(rate);
}

// A lunge's velocity this tick, by its style. A leap is launched on its first
// active frame and falls from then on; a ground lunge runs along the floor
// the way the facing leans and falls off ledges as it goes.
void drive_lunge(const AbilityRules& ability, const World& world, Monster& monster) {
    const bool gravity = world.platforming();
    const Vec2 down = world.down();
    const Vec2 across(-down.y, down.x);
    if (!gravity || ability.lunge == kLungeStraight) {
        monster.velocity = vec_from_angle(monster.facing, ability.speed);
    } else if (ability.lunge == kLungeGround) {
        const fx side = vec_from_angle(monster.facing).dot(across) >= 0 ? kFxOne : -kFxOne;
        monster.velocity = across.scaled(fx_mul(side, ability.speed)) + down.scaled(monster.velocity.dot(down));
        apply_gravity(monster.velocity, world.gravity_player, world);
    } else {
        if (monster.timer >= ability.active) monster.velocity = vec_from_angle(monster.facing, ability.speed);
        apply_gravity(monster.velocity, world.gravity_player, world);
    }
}

// After a lunge's step: a leap that has come down is over, and a lunge whose
// way was blocked by a wall stops dead, dazed for the ability's wall_stun.
void end_lunge_on_contact(GameState& state, const AbilityRules& ability, Monster& monster, int slot,
                          const Vec2& intended, const Vec2& moved, const Contact& contact) {
    const World& world = state.world;
    const bool gravity = world.platforming();
    const Vec2 down = world.down();
    const Vec2 across(-down.y, down.x);
    const bool airborne_style = gravity && ability.lunge == kLungeLeap;
    if (airborne_style && contact.grounded && monster.timer < ability.active - 2) {
        monster.phase = MonsterPhase::Recovery;
        monster.timer = ability.recovery;
        return;
    }
    // Along the floor under gravity, otherwise along the way it was going.
    Vec2 along = gravity && ability.lunge != kLungeStraight ? across : intended;
    if (along.length_sq() == 0) return;
    along = along.normalized();
    fx wanted = intended.dot(along);
    fx got = moved.dot(along);
    if (wanted < 0) {
        wanted = -wanted;
        got = -got;
    }
    if (wanted < kLungeMinStep || got * kLungeBlockedDenominator > wanted * kLungeBlockedNumerator) return;
    monster.phase = MonsterPhase::Recovery;
    monster.timer = ability.recovery;
    monster.velocity = Vec2();
    if (ability.wall_stun > 0) {
        monster.stun = std::max(monster.stun, ability.wall_stun);
        emit_fx(state, FxKind::MonsterDazed, monster_id(slot), monster.position,
                angle_from_vec(intended), ability.wall_stun);
    }
}

// Moves the body by its locomotion style toward `move`, which is zero while
// it is committed to an ability.
void locomote(GameState& state, const GameConfig& config, Monster& monster, int slot, const MonsterInput& input,
              const Vec2& move) {
    const World& world = state.world;
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    const fx rate = per_tick(kind.move_accel);
    const bool gravity = world.platforming();
    const Vec2 down = world.down();
    const Vec2 across(-down.y, down.x);
    const AbilityRules* ability = current_ability(config, monster);
    const bool lunging = ability != nullptr && ability->type == kAbilityLunge && monster.phase == MonsterPhase::Active;

    if (lunging) {
        drive_lunge(*ability, world, monster);
    } else {
        switch (kind.locomotion) {
            case kLocomotionStill: monster.velocity = Vec2(); return;

            case kLocomotionHover: steer_toward(monster.velocity, move.scaled(kind.move_speed), rate); break;

            case kLocomotionHop: {
                const bool can_launch = !gravity || monster.grounded != 0;
                if (monster.move_timer > 0) --monster.move_timer;
                if (monster.move_timer == 0 && can_launch && move.length_sq() > 0) {
                    // A bound: a burst toward the heading, up off the ground
                    // under gravity, then a rest before the next.
                    if (gravity) {
                        monster.velocity = across.scaled(fx_mul(move.dot(across), kind.move_speed)) -
                                           down.scaled(kind.jump_speed);
                        emit_fx(state, FxKind::Jump, monster_id(slot), monster.position, angle_from_vec(-down));
                    } else {
                        monster.velocity = move.scaled(kind.move_speed);
                    }
                    monster.move_timer = std::max(kind.hop_interval, 1);
                } else if (!gravity || monster.grounded != 0) {
                    // Resting slows it to a stop, faster than walking would.
                    steer_toward(monster.velocity, Vec2(), rate * 2);
                }
                if (gravity) apply_gravity(monster.velocity, world.gravity_player, world);
                break;
            }

            case kLocomotionWalk:
            default: {
                if (!gravity) {
                    steer_toward(monster.velocity, move.scaled(kind.move_speed), rate);
                    break;
                }
                const fx falling = monster.velocity.dot(down);
                fx lateral = monster.velocity.dot(across);
                const fx target = fx_mul(move.dot(across), kind.move_speed);
                const fx difference = target - lateral;
                lateral = fx_abs(difference) <= rate ? target : lateral + (difference > 0 ? rate : -rate);
                monster.velocity = across.scaled(lateral) + down.scaled(falling);
                if (input.jump != 0 && monster.grounded != 0 && kind.jump_speed > 0) {
                    monster.velocity -= down.scaled(monster.velocity.dot(down) + kind.jump_speed);
                    emit_fx(state, FxKind::Jump, monster_id(slot), monster.position, angle_from_vec(-down));
                }
                apply_gravity(monster.velocity, world.gravity_player, world);
                break;
            }
        }
    }

    const Vec2 previous = monster.position;
    const Vec2 intended = per_tick(monster.velocity);
    const fx falling = monster.velocity.dot(down);
    const bool was_grounded = monster.grounded != 0;
    monster.position += intended;
    const Contact contact = resolve_body(monster.position, monster.velocity, previous, kind.body(), !kind.flies(),
                                         monster.drop_timer == 0, false, world);
    monster.grounded = contact.grounded ? 1 : 0;
    if (gravity && !kind.flies() && !was_grounded && contact.grounded && falling > fx_from_int(4)) {
        emit_fx(state, FxKind::Land, monster_id(slot), monster.position, angle_from_vec(down));
    }
    if (lunging) end_lunge_on_contact(state, *ability, monster, slot, intended, monster.position - previous, contact);
}

// A body that hurts to touch, at most once a second per monster.
void touch(GameState& state, const GameConfig& config, Monster& monster, int slot) {
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    if (kind.contact_damage <= 0 || monster.contact_timer > 0) return;
    Shape area = kind.body();
    area.radius += fx_lit(0.05);
    const int id = monster_id(slot);
    bool hurt = false;
    for (int seat = 0; seat < config.active_players(); ++seat) {
        Vec2 position;
        Shape shape;
        if (!combatant_body(state, config, seat, position, shape)) continue;
        if (!can_hurt(config, id, seat) || is_invulnerable(state, config, seat)) continue;
        if (!shape_contact(area, shortest_delta(monster.position, position, state.world), shape).touching) continue;
        const std::int32_t dealt = apply_damage(state, config, id, seat, kind.contact_damage);
        emit_fx(state, FxKind::MonsterStrike, id, position, monster.facing, dealt, seat);
        hurt = true;
    }
    if (hurt) monster.contact_timer = kContactCooldown;
}

}  // namespace

int place_monster(GameState& state, const GameConfig& config, int kind_index, const Vec2& at, std::uint8_t wave,
                  std::uint8_t summoner) {
    int slot = -1;
    for (int i = 0; i < kMaxMonsters; ++i) {
        if (state.monsters[i].active == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return -1;

    const MonsterRules& kind = config.monster_kinds[kind_index];
    Monster& monster = state.monsters[slot];
    monster = Monster{};
    monster.position = wrap_position(at, state.world);
    monster.hp = kind.full_health();
    monster.kind = static_cast<std::uint8_t>(kind_index);
    monster.active = 1;
    monster.phase = MonsterPhase::Idle;
    monster.wave = wave;
    monster.summoner = summoner;
    monster.emerging = static_cast<std::uint8_t>(std::clamp(config.portal_time, 0, 255));
    // It comes out of its portal facing the nearest player, rather than
    // turning to them the moment it can.
    std::int64_t nearest = -1;
    for (int seat = 0; seat < config.active_players(); ++seat) {
        const PlayerState& player = state.players[seat];
        if (player.present == 0 || player.alive == 0) continue;
        const Vec2 offset = shortest_delta(monster.position, player.position, state.world);
        if (nearest >= 0 && offset.length_sq() >= nearest) continue;
        nearest = offset.length_sq();
        monster.facing = angle_from_vec(offset);
    }
    // A moment of grace, so nothing strikes on the frame it appears.
    for (int i = 0; i < kind.ability_count; ++i) monster.cooldowns[i] = config.ability_of(kind, i).cooldown / 2;
    emit_fx(state, FxKind::MonsterSpawned, monster_id(slot), monster.position, 0, 0, kind_index);
    return slot;
}

void hurt_monster(GameState& state, const GameConfig& config, int slot, int attacker, const Vec2* blow) {
    Monster& monster = state.monsters[slot];
    const MonsterRules& kind = config.monster_kinds[monster.kind];

    // Thrown along the blow, else away from whoever dealt it, else back from
    // where it faces.
    Vec2 from;
    Shape shape;
    Vec2 away;
    if (blow != nullptr) {
        away = *blow;
    } else if (attacker >= 0 && attacker < kMaxCombatants && attacker != monster_id(slot) &&
               combatant_body(state, config, attacker, from, shape)) {
        away = shortest_delta(from, monster.position, state.world);
    }
    away = away.length_sq() > 0 ? away.normalized() : -vec_from_angle(monster.facing);

    const bool armored = kind.armor == kArmorStartup && monster.phase == MonsterPhase::Startup;
    const AbilityRules* ability = current_ability(config, monster);
    const bool lunging = ability != nullptr && ability->type == kAbilityLunge && monster.phase == MonsterPhase::Active;
    const std::int32_t stagger = armored ? 0 : kind.stagger;
    if (stagger > 0) {
        // Cut off mid-attack: it can try again sooner than if it had landed.
        if (ability != nullptr && (monster.phase == MonsterPhase::Startup || monster.phase == MonsterPhase::Active)) {
            monster.cooldowns[monster.ability - 1] = ability->cooldown / 2;
            monster.phase = MonsterPhase::Idle;
            monster.ability = 0;
            monster.timer = 0;
        }
        monster.stun = std::max(monster.stun, stagger);
    }
    if (kind.knockback > 0 && kind.locomotion != kLocomotionStill && !armored && !(lunging && stagger == 0)) {
        Vec2 push = away.scaled(kind.knockback);
        // Off its feet a little, under gravity, so it is thrown rather than slid.
        if (state.world.platforming() && monster.grounded != 0 && kind.locomotion != kLocomotionHover) {
            push -= state.world.down().scaled(fx_mul(kind.knockback, fx_lit(0.5)));
        }
        monster.velocity = push;
    }
    emit_fx(state, FxKind::MonsterHurt, monster_id(slot), monster.position, angle_from_vec(away), stagger, attacker);
}

void stop_lunge(GameState& state, const GameConfig& config, int slot) {
    Monster& monster = state.monsters[slot];
    const AbilityRules* ability = current_ability(config, monster);
    if (ability == nullptr || ability->type != kAbilityLunge || monster.phase != MonsterPhase::Active) return;
    monster.phase = MonsterPhase::Recovery;
    monster.timer = ability->recovery;
}

void update_monsters(GameState& state, const GameConfig& config, const MonsterInput* inputs) {
    const MonsterInput idle;
    // A monster summoned during this loop sits out the rest of the tick, so it
    // spends its whole portal time emerging whichever slot it lands in, before
    // its summoner's or after it.
    static_assert(kMaxMonsters <= 64);
    std::uint64_t here_before = 0;
    for (int slot = 0; slot < kMaxMonsters; ++slot) {
        if (state.monsters[slot].active != 0) here_before |= std::uint64_t{1} << slot;
    }
    for (int slot = 0; slot < kMaxMonsters; ++slot) {
        Monster& monster = state.monsters[slot];
        if (monster.active == 0 || (here_before & (std::uint64_t{1} << slot)) == 0) continue;
        const MonsterInput& input = inputs != nullptr ? inputs[slot] : idle;
        if (monster.emerging > 0) {
            --monster.emerging;
            continue;
        }

        for (std::int32_t& cooldown : monster.cooldowns) {
            if (cooldown > 0) --cooldown;
        }
        if (monster.contact_timer > 0) --monster.contact_timer;
        if (monster.stun > 0) --monster.stun;
        if (monster.drop_timer > 0) --monster.drop_timer;
        for (int i = 0; i < kBrainMemory; ++i) monster.memory[i] = input.memory[i];
        const MonsterRules& kind = config.monster_kinds[monster.kind];
        const bool stunned = monster.stun > 0;

        advance_ability(state, config, monster, slot);

        if (monster.phase == MonsterPhase::Idle && !stunned) {
            // It turns to face the way it means to strike before it begins.
            if (turn_toward(kind, monster, input.aim)) begin_ability(state, config, monster, slot, input);
        } else if (monster.phase == MonsterPhase::Startup) {
            const AbilityRules* ability = current_ability(config, monster);
            if (ability != nullptr && ability->track != 0) monster.facing = input.aim;
        }
        play_active(state, config, monster, slot);

        // Committed to a windup or a strike, a monster plants its feet; a
        // stunned one goes where it was thrown.
        const bool committed =
            stunned || monster.phase == MonsterPhase::Startup || monster.phase == MonsterPhase::Active;
        Vec2 move = committed ? Vec2() : input.move.clamped_length(kFxOne);
        if (monster.phase == MonsterPhase::Recovery) move = move.scaled(kFxHalf);
        MonsterInput order = input;
        if (committed) order.jump = 0;
        if (!committed && input.drop != 0 && monster.grounded != 0 && monster.drop_timer == 0) {
            monster.drop_timer = kMonsterDropFrames;
        }
        locomote(state, config, monster, slot, order, move);
        touch(state, config, monster, slot);
    }
}

}  // namespace keyumi::detail
