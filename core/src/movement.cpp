#include <algorithm>

#include "sim_internal.hpp"

namespace keyumi::detail {
namespace {

constexpr void countdown(std::int32_t& timer) {
    if (timer > 0) --timer;
}

// Walks the swing state machine forward past any phase whose duration has run
// out. Looping rather than stepping once keeps zero-length phases working, so
// a config with sword_startup = 0 behaves as written instead of off by a frame.
void sword_settle(PlayerState& player, const PlayerRules& rules) {
    while (player.sword_timer <= 0 && player.sword_phase != SwordPhase::Idle) {
        switch (player.sword_phase) {
            case SwordPhase::Startup:
                player.sword_phase = SwordPhase::Active;
                player.sword_timer = rules.sword_active;
                break;
            case SwordPhase::Active:
                player.sword_phase = SwordPhase::Recovery;
                player.sword_timer = rules.sword_recovery;
                break;
            case SwordPhase::Recovery:
                player.sword_phase = SwordPhase::Idle;
                player.sword_timer = 0;
                player.sword_lockout = rules.sword_cooldown;
                return;
            case SwordPhase::Idle:
                return;
        }
    }
}

Vec2 wish_direction(const PlayerInput& input) {
    return Vec2(fx_from_int(input.move_x), fx_from_int(input.move_y)).normalized();
}

void steer(PlayerState& player, const PlayerInput& input, const PlayerRules& rules, const World& world) {
    const bool steering = input.move_x != 0 || input.move_y != 0;
    const fx top_speed = rules.move_speed;
    fx rate = per_tick(steering ? rules.move_accel : rules.move_friction);

    if (!world.platforming()) {
        // Top-down: the stick steers both axes directly.
        Vec2 target;
        // Normalizing means diagonals are not faster than cardinals.
        if (steering) target = wish_direction(input).scaled(top_speed);

        const Vec2 delta = target - player.velocity;
        if (delta.length_sq() <= fx_sq(rate)) {
            player.velocity = target;
        } else {
            player.velocity += delta.normalized().scaled(rate);
        }
        return;
    }

    // Under gravity, steering only authors the axis across gravity. The
    // gravity axis belongs to physics, the jump, and the dash, which is what
    // makes the mode read as platforming rather than as flying.
    if (player.grounded == 0) rate = fx_mul(rate, rules.air_control);
    const Vec2 down = world.down();
    const Vec2 across(-down.y, down.x);

    const fx falling = player.velocity.dot(down);
    fx lateral = player.velocity.dot(across);

    fx target_lateral = 0;
    if (steering) target_lateral = fx_mul(wish_direction(input).dot(across), top_speed);

    const fx difference = target_lateral - lateral;
    lateral = fx_abs(difference) <= rate ? target_lateral : lateral + (difference > 0 ? rate : -rate);

    player.velocity = across.scaled(lateral) + down.scaled(falling);
}

// Where a jump goes from, which sets its height and the puff it makes: the
// values are the Jump effect's detail.
enum class JumpKind : int { Ground = 0, Air = 1, Head = 4 };

// Replaces the velocity along gravity with an upward launch. A jump out of a
// dash ends the dash and keeps the speed it would have kept anyway, except a
// ground jump in the dash's first frames: a dash-jump, which goes higher and
// keeps most of the dash's speed, steering held off for the rest of the dash
// so the boost carries.
void launch_jump(GameState& state, PlayerState& player, const PlayerRules& rules, int seat, JumpKind kind) {
    const Vec2 down = state.world.down();
    fx lift = kind == JumpKind::Head ? rules.stomp_jump_speed : rules.jump_speed;
    bool dash_jump = false;
    if (player.dash_timer > 0) {
        const std::int32_t left = player.dash_timer;
        dash_jump = kind == JumpKind::Ground && rules.dash_duration - left <= rules.dash_jump_window;
        player.dash_timer = 0;
        if (dash_jump) {
            player.velocity = player.dash_direction.scaled(fx_mul(rules.dash_speed, rules.dash_jump_carry));
            player.wall_lock = left;
            lift += rules.dash_jump_lift;
            ++state.events.dash_jumps[seat];
            emit_fx(state, FxKind::DashJump, seat, player.position, angle_from_vec(down));
        } else {
            player.velocity = player.velocity.scaled(rules.dash_end_scale);
        }
    }
    // A plain jump off the ground can still become a dash-jump, if a dash
    // follows it closely enough.
    const bool graced = kind == JumpKind::Ground && !dash_jump && rules.dash_jump_window > 0;
    player.dash_jump_grace = static_cast<std::uint8_t>(graced ? std::clamp(rules.dash_jump_grace, 0, 255) : 0);
    player.velocity -= down.scaled(player.velocity.dot(down) + lift);
    player.jumping = 1;
    player.jump_buffer = 0;
    player.coyote_timer = 0;
    player.stomp_timer = 0;
    player.grounded = 0;
    player.on_platform = 0;
    emit_fx(state, FxKind::Jump, seat, player.position, angle_from_vec(-down), 0, static_cast<int>(kind));
}

// Where a stomper's feet meet a head, as a stomp reads it.
struct HeadContact {
    Vec2 position;  // the head's body
    Vec2 offset;    // from it to the stomper
    fx stacked = 0;  // apart along gravity when the two touch
};

// `seat`'s feet coming down on `id`'s head: mostly above it, over it rather
// than off to one side, and touching, or as near as `frames` more frames at
// the speed they are closing would bring them.
bool coming_down_on(const GameState& state, const GameConfig& config, int seat, int id, std::int32_t frames,
                    HeadContact& contact) {
    // Most ids are empty slots, so that is settled before working out
    // gravity's axes, which costs a sine and a cosine.
    Shape head;
    if (!combatant_body(state, config, id, contact.position, head)) return false;

    const World& world = state.world;
    const Vec2 down = world.down();
    const Vec2 up = -down;
    const Vec2 across(-down.y, down.x);
    const int vertical = fx_abs(up.y) > fx_abs(up.x) ? 1 : 0;
    const PlayerState& stomper = state.players[seat];
    const Vec2 victim_velocity =
        is_monster_id(id) ? state.monsters[id - kMonsterIdBase].velocity : state.players[id].velocity;
    // Coming down onto it, not rising past or walking into it.
    const fx closing = (stomper.velocity - victim_velocity).dot(down);
    if (closing <= 0) return false;
    contact.offset = shortest_delta(contact.position, stomper.position, world);
    const Shape feet = config.player(seat).body();
    const fx height = contact.offset.dot(up);
    contact.stacked = shape_extent(feet, vertical) + shape_extent(head, vertical);
    const fx beside = fx_abs(contact.offset.dot(across));
    const fx widths = shape_extent(feet, 1 - vertical) + shape_extent(head, 1 - vertical);
    const fx reach = kStompSlack + fx_mul(closing, fx_ratio(frames, kTickRate));
    if (height < contact.stacked / 2 || height > contact.stacked + reach) return false;
    return beside <= fx_mul(widths, kStompWidthShare);
}

// What coming down on `id` does to it.
enum class Landing {
    Stand,   // a teammate, or someone untouchable: only stood on
    Kill,    // it dies, and the stomper bounces off
    Bounce,  // it shrugs, and throws the stomper off
    Clash,   // it is dashing or charging: the two are thrown apart, both unhurt
};

Landing landing_on(const GameState& state, const GameConfig& config, int seat, int id) {
    if (!can_hurt(config, seat, id)) return Landing::Stand;
    if (charging(state, config, id)) return Landing::Clash;
    if (is_invulnerable(state, config, id)) return Landing::Stand;
    if (is_monster_id(id) && config.monster_kinds[state.monsters[id - kMonsterIdBase].kind].stomp == kStompBounce) {
        return Landing::Bounce;
    }
    return Landing::Kill;
}

// A head `seat` will come down on within the stomp-jump window, so a jump
// pressed now can wait for it.
bool head_coming(const GameState& state, const GameConfig& config, int seat) {
    const PlayerRules& rules = config.player(seat);
    if (rules.stomp_bounce <= 0 || rules.stomp_jump_speed <= 0) return false;
    for (int id = 0; id < kMaxCombatants; ++id) {
        HeadContact contact;
        if (id != seat && coming_down_on(state, config, seat, id, rules.stomp_jump_window, contact) &&
            landing_on(state, config, seat, id) != Landing::Stand) {
            return true;
        }
    }
    return false;
}

// Thrown back down off the stomper, out of the dash or charge it was in.
void knock_off_head(GameState& state, const GameConfig& config, int id) {
    const Vec2 down = state.world.down();
    if (is_monster_id(id)) {
        stop_lunge(state, config, id - kMonsterIdBase);
        Monster& monster = state.monsters[id - kMonsterIdBase];
        monster.velocity = down.scaled(kHeadClashKnock);
        return;
    }
    PlayerState& player = state.players[id];
    const PlayerRules& rules = config.player(id);
    if (player.dash_timer > 0) {
        player.dash_timer = 0;
        player.velocity = player.velocity.scaled(rules.dash_end_scale);
    }
    const fx falling = player.velocity.dot(down);
    if (falling < kHeadClashKnock) player.velocity += down.scaled(kHeadClashKnock - falling);
    player.jumping = 0;
}

// A dash across just after a ground jump: the jump becomes the dash-jump it
// would have been with the dash pressed first, the dash spent on it and the
// air dash it took given back.
void late_dash_jump(GameState& state, PlayerState& player, const PlayerRules& rules, int seat, bool airborne) {
    const Vec2 down = state.world.down();
    const fx rising = -player.velocity.dot(down);
    player.velocity = player.dash_direction.scaled(fx_mul(rules.dash_speed, rules.dash_jump_carry));
    player.velocity -= down.scaled(player.velocity.dot(down) + std::max(rising, fx{0}) + rules.dash_jump_lift);
    player.wall_lock = rules.dash_duration;
    player.dash_timer = 0;
    player.dash_jump_grace = 0;
    if (airborne) ++player.air_dashes_left;
    ++state.events.dash_jumps[seat];
    emit_fx(state, FxKind::DashJump, seat, player.position, angle_from_vec(down));
}

void update_jump(GameState& state, const GameConfig& config, PlayerState& player, const PlayerInput& input,
                 std::uint8_t pressed, const PlayerRules& rules, int seat) {
    // Landing refills everything the air spends.
    if (player.grounded != 0) {
        player.coyote_timer = rules.coyote_time;
        player.stomp_timer = 0;
        player.air_jumps_left = rules.air_jumps;
        player.air_dashes_left = rules.air_dashes;
    } else {
        countdown(player.coyote_timer);
        countdown(player.stomp_timer);
    }

    if (rules.has_jump == 0) {
        player.jump_buffer = 0;
        player.jumping = 0;
        return;
    }

    if ((pressed & kButtonJump) != 0) player.jump_buffer = std::max(rules.input_buffer, 1);

    if (player.jump_buffer > 0) {
        const Vec2 down = state.world.down();
        const bool toward_floor = wish_direction(input).dot(down) > kFxHalf;
        if (toward_floor && player.on_platform != 0) {
            // Down plus jump on a platform drops through it instead.
            player.drop_timer = rules.drop_through;
            player.jump_buffer = 0;
            player.coyote_timer = 0;
            player.grounded = 0;
            player.on_platform = 0;
        } else if (player.grounded != 0 || player.coyote_timer > 0) {
            launch_jump(state, player, rules, seat, JumpKind::Ground);
        } else if (player.stomp_timer > 0) {
            // Just off a head: the jump still counts as off it, as coyote
            // time counts one off a ledge.
            launch_jump(state, player, rules, seat, JumpKind::Head);
        } else if (player.wall_side != 0 && rules.wall_jump_speed > 0) {
            // Off the wall: up and away from it, with steering held off for
            // a moment so the push is not cancelled by still pressing in.
            const Vec2 across(-down.y, down.x);
            if (player.dash_timer > 0) player.dash_timer = 0;
            player.velocity = across.scaled(player.wall_side > 0 ? -rules.wall_jump_push : rules.wall_jump_push) -
                              down.scaled(rules.wall_jump_speed);
            player.wall_lock = rules.wall_jump_lockout;
            if (rules.wall_jump_dash != 0) player.air_dashes_left = rules.air_dashes;
            player.jumping = 1;
            player.jump_buffer = 0;
            player.coyote_timer = 0;
            emit_fx(state, FxKind::Jump, seat, player.position, angle_from_vec(player.velocity), 0, 2);
        } else if (head_coming(state, config, seat)) {
            // About to land on a head: the press waits to jump off it
            // instead of spending an air jump and rising away from it.
            --player.jump_buffer;
        } else if (player.air_jumps_left > 0) {
            --player.air_jumps_left;
            launch_jump(state, player, rules, seat, JumpKind::Air);
        } else if (player.wings != 0 && rules.wing_flap > 0) {
            // A wing beat: up at the flap's speed, as often as it is pressed,
            // never cut short by letting go.
            if (player.dash_timer > 0) player.dash_timer = 0;
            player.velocity -= down.scaled(player.velocity.dot(down) + rules.wing_flap);
            player.jumping = 0;
            player.jump_buffer = 0;
            emit_fx(state, FxKind::Jump, seat, player.position, angle_from_vec(-down), 0, 3);
        } else {
            // Held for a landing that may come within the buffer window.
            --player.jump_buffer;
        }
    }

    // Letting go while still rising cuts the jump, which is what turns how
    // long the button is held into how high the jump goes.
    if (player.jumping != 0) {
        const Vec2 down = state.world.down();
        const fx rising = -player.velocity.dot(down);
        if (rising <= 0) {
            player.jumping = 0;
        } else if (!input.pressed(kButtonJump)) {
            player.velocity += down.scaled(rising - fx_mul(rising, rules.jump_cut));
            player.jumping = 0;
        }
    }
}

void release_arrow(GameState& state, const GameConfig& config, int seat) {
    PlayerState& player = state.players[seat];
    const PlayerRules& rules = config.player(seat);

    // A held special arrow goes first; the quiver only ever refills plain ones.
    ArrowKind kind = ArrowKind::Normal;
    if (player.special_ammo > 0 && player.special_kind != ArrowKind::Normal) kind = player.special_kind;

    const Vec2 muzzle =
        player.position + vec_from_angle(player.aim).scaled(shape_bounding_radius(rules.body()) + config.arrow_radius);
    Arrow* arrow = launch_arrow(state, config, seat, muzzle, player.aim, rules.arrow_speed, rules.arrow_damage, kind);
    if (arrow == nullptr) return;

    if (kind != ArrowKind::Normal && --player.special_ammo == 0) player.special_kind = ArrowKind::Normal;
    --player.ammo;
    player.bow_timer = rules.bow_cooldown;
    ++state.events.arrows_fired[seat];
}

// A body in the separation pass: where it is, its hitbox, and whether it can
// be pushed at all. A monster that never moves holds its ground and the
// other body takes the whole push.
struct Pushable {
    Vec2* position;
    Shape shape;
    bool moves;
};

void separate_pair(Pushable first, Pushable second, const World& world) {
    if (!first.moves && !second.moves) return;
    // Across the seam these two can be touching while their raw coordinates
    // sit an arena apart.
    const Vec2 delta = shortest_delta(*first.position, *second.position, world);
    // Most pairs are well apart along one axis or the other, which needs no
    // closer look. The margin is far above any rounding in shape_contact.
    constexpr fx kMargin = kFxOne / 256;
    if (fx_abs(delta.x) > shape_extent(first.shape, 0) + shape_extent(second.shape, 0) + kMargin ||
        fx_abs(delta.y) > shape_extent(first.shape, 1) + shape_extent(second.shape, 1) + kMargin) {
        return;
    }
    const ShapeContact contact = shape_contact(first.shape, delta, second.shape);
    if (!contact.touching) return;

    // Perfectly stacked bodies get a contact normal along +x, so the outcome
    // stays a pure function of the inputs.
    if (first.moves && second.moves) {
        const Vec2 push = contact.normal.scaled(contact.depth / 2);
        *first.position = wrap_position(*first.position - push, world);
        *second.position = wrap_position(*second.position + push, world);
    } else if (first.moves) {
        *first.position = wrap_position(*first.position - contact.normal.scaled(contact.depth), world);
    } else {
        *second.position = wrap_position(*second.position + contact.normal.scaled(contact.depth), world);
    }
}

}  // namespace

bool landing_on_head(const GameState& state, const GameConfig& config, int seat, int id) {
    if (!state.world.platforming() || config.player(seat).stomp_bounce <= 0) return false;
    const PlayerState& player = state.players[seat];
    HeadContact contact;
    return player.alive != 0 && player.grounded == 0 && can_hurt(config, seat, id) &&
           coming_down_on(state, config, seat, id, 1, contact);
}

void advance_player_timers(GameState& state, const GameConfig& config, int seat) {
    PlayerState& player = state.players[seat];
    const PlayerRules& rules = config.player(seat);
    countdown(player.wall_lock);
    countdown(player.shield_timer);
    countdown(player.bow_timer);
    countdown(player.sword_lockout);
    countdown(player.dash_lockout);
    countdown(player.drop_timer);
    if (player.dash_jump_grace > 0) --player.dash_jump_grace;
    if (player.dash_timer > 0 && --player.dash_timer == 0) {
        // Leaving a dash keeps some of its speed, so a dash flows into
        // running or a jump instead of stopping dead.
        player.velocity = player.velocity.scaled(rules.dash_end_scale);
    }

    if (rules.bow_regen > 0 && arrows_held(state, config, seat) < rules.bow_max_ammo) {
        ++player.ammo_timer;
        if (player.ammo_timer >= rules.bow_regen) {
            player.ammo_timer = 0;
            ++player.ammo;
        }
    } else {
        player.ammo_timer = 0;
    }

    if (player.sword_phase != SwordPhase::Idle) {
        --player.sword_timer;
        sword_settle(player, rules);
    }
}

void move_player(GameState& state, const GameConfig& config, int seat, const PlayerInput& input,
                 std::uint8_t pressed) {
    PlayerState& player = state.players[seat];
    const PlayerRules& rules = config.player(seat);
    const World& world = state.world;
    const bool gravity = world.platforming();

    player.aim = input.aim;
    if (gravity) update_jump(state, config, player, input, pressed, rules, seat);

    if (player.dash_timer > 0) {
        // A dash overrides steering and gravity entirely; committing to a
        // direction is the cost of the speed.
        player.velocity = player.dash_direction.scaled(rules.dash_speed);
    } else {
        if (player.wall_lock == 0 || !gravity) steer(player, input, rules, world);
        // Gravity lands after steering so friction cannot eat it, and before
        // integration so a landing is resolved on the same frame. It pulls
        // harder on the way down, which keeps a jump from feeling floaty,
        // eases at the top of a held jump, and pulls harder still with down
        // held; pushing into a wall slides down it slowly.
        if (gravity) {
            const Vec2 down = world.down();
            const fx along = player.velocity.dot(down);
            const bool falling = along > 0;
            const Vec2 wish = wish_direction(input);
            const bool holding_down = player.grounded == 0 && wish.dot(down) > kFxHalf;
            fx pull = falling ? fx_mul(world.gravity_player, rules.fall_gravity_scale) : world.gravity_player;
            fx cap = 0;
            if (input.pressed(kButtonJump) && player.grounded == 0 && fx_abs(along) < rules.apex_speed) {
                pull = fx_mul(pull, rules.apex_gravity_scale);
            }
            if (falling && holding_down) {
                pull = fx_mul(world.gravity_player, rules.fast_fall_scale);
                cap = rules.fast_fall_speed;
            }
            apply_gravity(player.velocity, pull, world, cap);
            const Vec2 across(-down.y, down.x);
            const bool into_wall = player.wall_side != 0 && wish.dot(across.scaled(fx_from_int(player.wall_side))) > kFxHalf;
            if (player.grounded == 0 && into_wall && !holding_down) {
                const fx dropping = player.velocity.dot(down);
                if (dropping > rules.wall_slide_speed) player.velocity -= down.scaled(dropping - rules.wall_slide_speed);
            }
        }
    }

    const Vec2 previous = player.position;
    player.position += per_tick(player.velocity);
    const bool was_grounded = player.grounded != 0;
    const Contact contact = resolve_body(player.position, player.velocity, previous, rules.body(), true,
                                         player.drop_timer == 0, true, world);
    player.grounded = contact.grounded ? 1 : 0;
    player.on_platform = contact.on_platform ? 1 : 0;
    player.wall_side = static_cast<std::int8_t>(contact.side);
    if (contact.grounded && !was_grounded) {
        emit_fx(state, FxKind::Land, seat, player.position, angle_from_vec(world.down()));
    }
}

void start_player_actions(GameState& state, const GameConfig& config, int seat, const PlayerInput& input,
                          std::uint8_t pressed) {
    PlayerState& player = state.players[seat];
    const PlayerRules& rules = config.player(seat);

    if (rules.has_sword != 0 && input.pressed(kButtonSwing) && player.sword_phase == SwordPhase::Idle &&
        player.sword_lockout == 0) {
        // Facing latches here, so the arc cannot be steered mid-swing.
        player.sword_aim = player.aim;
        player.sword_hits = 0;
        player.sword_hit_count = 0;
        player.sword_phase = SwordPhase::Startup;
        player.sword_timer = rules.sword_startup;
        sword_settle(player, rules);
        ++state.events.swings_started[seat];
        emit_fx(state, FxKind::SwordSwing, seat, player.position, player.sword_aim);
    }

    // A press looses an arrow there and then, unless a swing (even one begun
    // this frame) has the hands, or the last shot's cooldown is still on.
    const bool swinging = player.sword_phase != SwordPhase::Idle;
    if (rules.has_bow != 0 && !swinging && (pressed & kButtonShoot) != 0 && player.bow_timer == 0 &&
        player.ammo > 0) {
        release_arrow(state, config, seat);
    }

    if (rules.has_dash == 0) {
        player.dash_buffer = 0;
        return;
    }
    if ((pressed & kButtonDash) != 0) player.dash_buffer = std::max(rules.input_buffer, 1);
    if (player.dash_buffer <= 0) return;

    // Under gravity a dash in the air spends one of a limited number, which
    // landing refills. Top-down there is no air to be in.
    const bool airborne = state.world.platforming() && player.grounded == 0;
    const bool ready = player.dash_lockout == 0 && player.dash_timer == 0 && (!airborne || player.air_dashes_left > 0);
    if (!ready) {
        --player.dash_buffer;
        return;
    }

    if (airborne) --player.air_dashes_left;
    const bool steering = input.move_x != 0 || input.move_y != 0;
    player.dash_direction = steering ? wish_direction(input) : vec_from_angle(player.aim);
    player.dash_timer = rules.dash_duration;
    player.dash_buffer = 0;
    // Measured from the start of the dash, so the usable gap between dashes
    // is dash_cooldown minus dash_duration.
    player.dash_lockout = rules.dash_duration + rules.dash_cooldown;
    emit_fx(state, FxKind::Dash, seat, player.position, angle_from_vec(player.dash_direction));

    // Straight up or down a dash is a lift or a dive, not a dash-jump.
    const Vec2 down = state.world.down();
    const Vec2 across(-down.y, down.x);
    if (player.dash_jump_grace > 0 && fx_abs(player.dash_direction.dot(across)) > kFxHalf) {
        late_dash_jump(state, player, rules, seat, airborne);
        return;
    }
    player.jumping = 0;
}

void resolve_stomps(GameState& state, const GameConfig& config) {
    const World& world = state.world;
    if (!world.platforming()) return;
    const Vec2 down = world.down();
    const Vec2 up = -down;
    const Vec2 across(-down.y, down.x);

    for (int seat = 0; seat < config.active_players(); ++seat) {
        PlayerState& stomper = state.players[seat];
        const PlayerRules& rules = config.player(seat);
        if (!stomper.alive || stomper.grounded != 0 || rules.stomp_bounce <= 0) continue;
        for (int id = 0; id < kMaxCombatants; ++id) {
            HeadContact contact;
            if (id == seat || !coming_down_on(state, config, seat, id, 0, contact)) continue;
            const Landing landing = landing_on(state, config, seat, id);
            if (landing == Landing::Stand) continue;
            if (landing == Landing::Kill) {
                const std::int32_t health =
                    is_monster_id(id) ? state.monsters[id - kMonsterIdBase].hp : state.players[id].hp;
                ++state.events.stomps[seat];
                emit_fx(state, FxKind::Stomp, seat, contact.position, angle_from_vec(down), 0, id);
                apply_damage(state, config, seat, id, health);
            } else if (landing == Landing::Clash) {
                emit_fx(state, FxKind::HeadClash, seat, contact.position + up.scaled(contact.stacked / 2),
                        angle_from_vec(down), 0, id);
                knock_off_head(state, config, id);
            }

            // Off it, as high as holding jump lets it. A stomp ends a dash,
            // keeping what a dash keeps, so the bounce carries.
            fx lateral = stomper.velocity.dot(across);
            if (stomper.dash_timer > 0) {
                stomper.dash_timer = 0;
                lateral = fx_mul(lateral, rules.dash_end_scale);
            }
            stomper.velocity = across.scaled(lateral) + up.scaled(rules.stomp_bounce);
            stomper.position = wrap_position(
                contact.position + across.scaled(contact.offset.dot(across)) + up.scaled(contact.stacked), world);
            stomper.jumping = 1;
            if (rules.stomp_dash != 0) {
                stomper.air_dashes_left = rules.air_dashes;
                stomper.dash_lockout = 0;
            }
            if (rules.stomp_jump_speed > 0) {
                // A press that waited for this head goes off it now; without
                // one, a press in the next few frames still does.
                if (stomper.jump_buffer > 0) {
                    launch_jump(state, stomper, rules, seat, JumpKind::Head);
                } else {
                    stomper.stomp_timer = rules.stomp_jump_window;
                }
            }
            break;
        }
    }
}

void separate_bodies(GameState& state, const GameConfig& config) {
    const int players = config.active_players();
    const World& world = state.world;

    const auto player_body = [&](int seat) {
        return Pushable{&state.players[seat].position, config.player(seat).body(), true};
    };
    const auto monster_body = [&](Monster& monster) {
        const MonsterRules& kind = config.monster_kinds[monster.kind];
        return Pushable{&monster.position, kind.body(), kind.locomotion != kLocomotionStill};
    };

    for (int a = 0; a < players; ++a) {
        for (int b = a + 1; b < players; ++b) {
            if (!state.players[a].alive || !state.players[b].alive) continue;
            separate_pair(player_body(a), player_body(b), world);
        }
    }

    for (int m = 0; m < kMaxMonsters; ++m) {
        Monster& monster = state.monsters[m];
        if (monster.active == 0 || monster.emerging > 0) continue;
        for (int seat = 0; seat < players; ++seat) {
            if (!state.players[seat].alive) continue;
            separate_pair(player_body(seat), monster_body(monster), world);
        }
        for (int n = m + 1; n < kMaxMonsters; ++n) {
            Monster& other = state.monsters[n];
            if (other.active == 0 || other.emerging > 0) continue;
            separate_pair(monster_body(monster), monster_body(other), world);
        }
    }

    // Separation can push a body into a wall or off the floor, so everything
    // is resolved again: everyone in the fight, that is. A fallen player's body
    // is the client's to draw, and a seat not yet in the round (a rival still
    // to come) has no body at all, so neither is pushed out of walls.
    for (int seat = 0; seat < players; ++seat) {
        PlayerState& player = state.players[seat];
        if (player.present == 0 || player.alive == 0) continue;
        const Contact contact = resolve_body(player.position, player.velocity, player.position,
                                             config.player(seat).body(), true, player.drop_timer == 0, true, world);
        player.grounded = contact.grounded ? 1 : 0;
        player.on_platform = contact.on_platform ? 1 : 0;
        player.wall_side = static_cast<std::int8_t>(contact.side);
    }
    for (Monster& monster : state.monsters) {
        if (monster.active == 0) continue;
        const MonsterRules& kind = config.monster_kinds[monster.kind];
        const Contact contact = resolve_body(monster.position, monster.velocity, monster.position, kind.body(),
                                             !kind.flies(), monster.drop_timer == 0, false, world);
        monster.grounded = contact.grounded ? 1 : 0;
    }
}

}  // namespace keyumi::detail
