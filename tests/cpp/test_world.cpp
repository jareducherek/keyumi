// The level as live state: world events, gravity turning mid-round, edges
// opening and closing, walls and ledges that move, ledges for every gravity,
// and ledges that sit across a wrapping edge.

#include <algorithm>
#include <cstdint>
#include <string>

#include "keyumi/config_io.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/simulation.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

struct Arena {
    GameConfig config;
    GameState state;
    PlayerInput inputs[kMaxPlayers];

    // A walled box with player gravity and nothing else in it, and one
    // player, so the round only ends if something goes wrong.
    explicit Arena(const std::string& text = "") {
        test::classic(config);
        config.player_count = 1;
        config.gravity_player = fx_from_int(30);
        config.wrap_x = 0;
        config.wrap_y = 0;
        config.wall_count = 0;
        config.pickup_interval = 0;
        config.round_time = 0;
        const ConfigParseResult result = config_apply_text(text, config);
        for (const std::string& error : result.errors) std::printf("      %s\n", error.c_str());
        CHECK(result.ok);
        reset();
    }

    void reset() { game_state_reset(state, config, 1); }

    PlayerState& player() { return state.players[0]; }

    void place(int seat, double x, double y) {
        state.players[seat].position = Vec2(fx_from_double(x), fx_from_double(y));
        state.players[seat].velocity = Vec2();
    }

    int changes_seen = 0;
    void step(int count = 1) {
        for (int i = 0; i < count; ++i) {
            simulate_tick(state, config, inputs);
            for (int e = 0; e < state.events.fx_count; ++e) {
                changes_seen += state.events.fx[e].kind == FxKind::WorldChanged ? 1 : 0;
            }
        }
    }

    // Lets the player fall until it comes to rest.
    void settle() { step(150); }
};

constexpr double kRest = 9.0 - 0.45;  // a default player's center against the floor or ceiling

}  // namespace

KEYUMI_TEST(world_events_parse_and_survive_the_trip_through_text) {
    GameConfig config;
    const ConfigParseResult result = config_apply_text(
        "[level]\n"
        "walls = [{ center = [0, 5], half = [1, 1] }, { id = \"low\", center = [0, -5], half = [1, 1] }]\n"
        "platforms = [{ center = [0, 0], half_length = 2, vertical = true }]\n"
        "[[level.events]]\nat = 600\nwarn = 60\ngravity = 90\n"
        "[[level.events]]\nat = 120\nevery = 240\nturn_gravity = 180\n"
        "[[level.events]]\nat = 30\nplayer_gravity = 0\n"
        "[[level.events]]\nat = 31\narrow_gravity = 12.5\n"
        "[[level.events]]\nat = 40\nevery = 10\nwrap_x = \"toggle\"\n"
        "[[level.events]]\nat = 41\nwrap_y = true\n"
        "[[level.events]]\nat = 50\nwall = \"low\"\nto = [3, -4]\n"
        "[[level.events]]\nat = 51\nwall = 1\nto = [3, -4]\nhalf = [1.5, 0.25]\n"
        "[[level.events]]\nat = 60\nevery = 90\nwarn = 30\nplatform = 1\nto = [-2, 5]\nhalf_length = 3\n",
        config);
    for (const std::string& error : result.errors) std::printf("      %s\n", error.c_str());
    CHECK(result.ok);
    CHECK_EQ(config.platforms[0].vertical, 1);
    CHECK_EQ(config.world_event_count, 9);

    const WorldEvent& turn = config.world_events[1];
    CHECK_EQ(turn.action, static_cast<std::int32_t>(kWorldTurnGravity));
    CHECK_EQ(turn.angle, kAngleHalf);
    CHECK_EQ(turn.every, 240);
    CHECK_EQ(config.world_events[4].value, 2);   // toggle
    CHECK_EQ(config.world_events[6].target, 1);  // by id
    CHECK_EQ(config.world_events[7].target, 0);  // by number, from one
    CHECK_EQ(config.world_events[7].size, Vec2(fx_from_double(1.5), fx_from_double(0.25)));
    CHECK_EQ(config.world_events[8].warn, 30);

    // Written back out, read again, and written again: same hash, same text.
    GameConfig reread;
    CHECK(config_apply_text(config_to_text(config), reread).ok);
    CHECK_EQ(reread.hash(), config.hash());
    CHECK_EQ(config_to_text(reread), config_to_text(config));

    // Which way a ledge runs is part of the ruleset.
    GameConfig flat = config;
    flat.platforms[0].vertical = 0;
    CHECK(flat.hash() != config.hash());
}

KEYUMI_TEST(a_bad_world_event_reports_itself_and_the_rest_still_load) {
    GameConfig config;
    const ConfigParseResult result = config_apply_text(
        "[level]\n"
        "walls = [{ center = [0, 5], half = [1, 1] }]\n"
        "[[level.events]]\nat = 10\nspin = 90\n"                    // 4
        "[[level.events]]\nat = 10\ngravity = \"up\"\n"           // 7
        "[[level.events]]\nat = 10\nwrap_y = \"maybe\"\n"         // 10
        "[[level.events]]\nat = 10\nwall = 2\nto = [1, 1]\n"       // 13
        "[[level.events]]\nat = -5\ngravity = 90\n"                 // 17
        "[[level.events]]\nat = 10\ngravity = 90\nwrap_x = true\n" // 20
        "[[level.events]]\nat = 10\nturn_gravity = 90\nto = [1, 1]\n"
        "[[level.events]]\nat = 10\nturn_gravity = 90\n",
        config);
    for (const std::string& error : result.errors) std::printf("      %s\n", error.c_str());
    CHECK(!result.ok);
    const auto reported = [&](const std::string& words) {
        return std::any_of(result.errors.begin(), result.errors.end(),
                           [&](const std::string& error) { return error.find(words) != std::string::npos; });
    };
    CHECK(reported("unknown key 'spin'"));
    CHECK(reported("'gravity' should be a number"));
    CHECK(reported("'wrap_y' should be true, false, or \"toggle\""));
    CHECK(reported("there is no wall number 2"));
    CHECK(reported("'at' should be a whole number of ticks"));
    CHECK(reported("an event does one thing"));
    CHECK(reported("'to' does not apply to turn_gravity"));
    // The last event is sound, so it applies.
    CHECK_EQ(config.world_events[config.world_event_count - 1].action, static_cast<std::int32_t>(kWorldTurnGravity));
}

KEYUMI_TEST(the_schedule_says_when_each_event_fires_next) {
    WorldEvent once;
    once.at = 100;
    CHECK_EQ(ticks_until(once, 40), 60);
    CHECK_EQ(ticks_until(once, 100), 0);
    CHECK_EQ(ticks_until(once, 101), -1);

    WorldEvent repeating;
    repeating.at = 100;
    repeating.every = 30;
    CHECK_EQ(ticks_until(repeating, 100), 0);
    CHECK_EQ(ticks_until(repeating, 101), 29);
    CHECK_EQ(ticks_until(repeating, 130), 0);
    CHECK_EQ(ticks_until(repeating, 1010), 20);

    GameConfig config;
    config.world_event_count = 2;
    config.world_events[0] = once;
    config.world_events[1] = repeating;
    int ticks = 0;
    CHECK_EQ(next_world_event(config, 0, ticks), 0);  // a tie goes to the one listed first
    CHECK_EQ(ticks, 100);
    CHECK_EQ(next_world_event(config, 101, ticks), 1);
    CHECK_EQ(ticks, 29);
    config.world_event_count = 1;
    CHECK_EQ(next_world_event(config, 101, ticks), -1);
}

KEYUMI_TEST(flipping_gravity_drops_a_player_onto_the_ceiling) {
    Arena arena("[[level.events]]\nat = 60\nturn_gravity = 180\n");
    arena.place(0, 0.0, -kRest);
    arena.step(60);  // ticks 0 to 59
    CHECK_EQ(arena.player().grounded, 1);
    CHECK_EQ(arena.state.world.revision, 0u);

    arena.step();  // tick 60 plays under the flipped world
    CHECK_EQ(arena.changes_seen, 1);
    CHECK_EQ(arena.state.world.revision, 1u);
    CHECK_EQ(arena.state.world.gravity_angle, deg(90.0));
    CHECK_EQ(arena.player().grounded, 0);

    arena.settle();
    CHECK_EQ(arena.player().grounded, 1);
    CHECK_EQ(arena.player().position.y, fx_from_double(kRest));

    // Under it, a jump goes down.
    arena.inputs[0].buttons = kButtonJump;
    arena.step(10);
    CHECK(arena.player().position.y < fx_from_double(kRest - 1.0));
}

KEYUMI_TEST(a_changed_world_is_part_of_the_state) {
    Arena arena("[[level.walls]]\ncenter = [-6, 0]\nhalf = [1, 1]\n[[level.events]]\nat = 5\nwall = 1\nto = [2, 2]\n");
    GameState replayed = arena.state;
    arena.step(6);
    CHECK_EQ(arena.state.world.revision, 1u);
    for (int i = 0; i < 6; ++i) simulate_tick(replayed, arena.config, arena.inputs);
    CHECK_EQ(replayed.hash(), arena.state.hash());

    // The same state with the wall somewhere else is a different state.
    GameState moved = arena.state;
    moved.world.walls[0].center.x += kFxOne;
    CHECK(moved.hash() != arena.state.hash());
}

KEYUMI_TEST(opening_the_floor_drops_a_player_through_to_the_top) {
    Arena arena(
        "[[level.events]]\nat = 30\nwarn = 20\nwrap_y = \"toggle\"\n[[level.events]]\nat = 75\nwrap_y = \"toggle\"\n");
    arena.place(0, 0.0, -kRest);
    arena.step(31);
    CHECK_EQ(arena.state.world.wrap_y, 1);

    bool came_out_on_top = false;
    for (int i = 0; i < 40; ++i) {
        arena.step();
        came_out_on_top |= arena.player().position.y > fx_from_double(5.0);
    }
    CHECK(came_out_on_top);

    // Closed again, and the floor holds.
    arena.settle();
    CHECK_EQ(arena.state.world.wrap_y, 0);
    CHECK_EQ(arena.player().grounded, 1);
    CHECK_EQ(arena.player().position.y, fx_from_double(-kRest));
}

KEYUMI_TEST(a_wall_moved_onto_a_player_pushes_them_out) {
    Arena arena(
        "[[level.walls]]\ncenter = [-10, 0]\nhalf = [1, 1]\n"
        "[[level.events]]\nat = 10\nwall = 1\nto = [0, -7.5]\nhalf = [2, 1]\n");
    arena.place(0, 0.0, -kRest);
    arena.step(20);
    CHECK_EQ(arena.state.world.walls[0].center, Vec2(0, fx_from_double(-7.5)));
    CHECK_EQ(arena.state.world.walls[0].half, Vec2(fx_from_int(2), fx_from_int(1)));
    CHECK(!overlaps_wall(arena.player().position, arena.config.player(0).body(), arena.state.world));

    // An event naming a wall the level does not have changes nothing.
    GameState before = arena.state;
    WorldEvent missing;
    missing.action = kWorldMoveWall;
    missing.target = 7;
    apply_world_event(arena.state, missing);
    CHECK_EQ(arena.state.world.revision, before.world.revision);
    CHECK_EQ(arena.state.hash(), before.hash());
}

KEYUMI_TEST(a_body_caught_where_a_wall_meets_a_solid_edge_comes_out_across_it) {
    // A roof the width of the arena, ending at both solid side edges. A body
    // in its last stretch would be pushed out past the end, into the edge,
    // and clamped straight back in: it has to come out underneath instead.
    Arena arena("[[level.walls]]\ncenter = [0, 8.5]\nhalf = [16, 0.5]\n");
    arena.place(0, 15.6, 8.4);
    arena.step(3);
    CHECK(!overlaps_wall(arena.player().position, arena.config.player(0).body(), arena.state.world));
    CHECK(arena.player().position.y < fx_from_double(8.0));

    // A floor the full width of the arena, on its solid bottom edge: a body
    // caught in the lower half of it would be pushed out of the bottom, and
    // sideways is out of the arena too, so it comes up through the top.
    Arena floor("[[level.walls]]\ncenter = [0, -8.5]\nhalf = [16, 0.5]\n");
    floor.place(0, 15.4, -8.6);
    floor.step(3);
    CHECK(!overlaps_wall(floor.player().position, floor.config.player(0).body(), floor.state.world));
    CHECK(floor.player().position.y > fx_from_double(-8.0));
}

KEYUMI_TEST(vertical_ledges_catch_sideways_gravity_and_horizontal_ones_let_go) {
    Arena arena(
        "[level]\n"
        "platforms = [{ center = [4, 0], half_length = 3, vertical = true }, { center = [0, -3], half_length = 3 }]\n"
        "[[level.events]]\nat = 90\ngravity = 0\n");
    // Under gravity down, the vertical ledge is passed through and the
    // horizontal one is stood on.
    arena.place(0, 4.0, 2.0);
    arena.step(60);
    CHECK(arena.player().position.y < fx_from_double(-3.0));
    arena.place(0, 0.0, 0.0);
    arena.step(29);
    CHECK_EQ(arena.player().on_platform, 1);

    // Gravity turns to pull right: the horizontal ledge lets go, and the
    // vertical one catches the fall on its left face.
    arena.step(61);
    CHECK_EQ(arena.state.world.gravity_angle, angle_t{0});
    arena.settle();
    CHECK_EQ(arena.player().on_platform, 1);
    CHECK_EQ(arena.player().position.x, fx_from_double(4.0 - 0.45));
}

KEYUMI_TEST(a_ledge_at_the_seam_holds_a_player_standing_across_it) {
    // The ledge sits so close under the top edge that anyone standing on it
    // has their center past the edge, wrapped to the bottom of the arena.
    Arena arena("[level.arena]\nwrap = { y = true }\n[[level.platforms]]\ncenter = [0, 8.8]\nhalf_length = 3\n");
    arena.place(0, 0.0, -6.0);  // falls out of the bottom and back in at the top
    arena.step(200);
    CHECK_EQ(arena.player().on_platform, 1);
    CHECK_EQ(arena.player().grounded, 1);
    const fx expected = wrap_axis(fx_from_double(8.8 + 0.45), arena.config.arena_half_height, true);
    CHECK_EQ(arena.player().position.y, expected);
    arena.step(120);
    CHECK_EQ(arena.player().position.y, expected);
}

KEYUMI_TEST_MAIN("world")
