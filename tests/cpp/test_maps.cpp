// Map files: every shipped map is sound and as symmetric as it claims, a bad
// map reports where it went wrong, and a map replaces the level of the
// ruleset that names it.

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "keyumi/config_io.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/map.hpp"
#include "keyumi/map_check.hpp"
#include "keyumi/simulation.hpp"
#include "keyumi/world.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

const std::string kConfigDir = std::string(KEYUMI_SOURCE_DIR) + "/config";

std::vector<std::string> shipped_maps() {
    std::vector<std::string> paths;
    for (const auto& entry : std::filesystem::directory_iterator(kConfigDir + "/maps")) {
        if (entry.path().extension() == ".toml") paths.push_back(entry.path().string());
    }
    std::sort(paths.begin(), paths.end());
    return paths;
}

std::string write_temp(const std::string& name, const std::string& text) {
    const auto path = std::filesystem::temp_directory_path() / name;
    std::ofstream(path) << text;
    return path.generic_string();
}

struct Transform {
    const char* name;
    Vec2 (*point)(const Vec2&);
    bool quarter;  // swaps the axes, so box sizes swap and ledges turn
};

const Transform kTransforms[] = {
    {"mirror_x", [](const Vec2& p) { return Vec2(-p.x, p.y); }, false},
    {"mirror_y", [](const Vec2& p) { return Vec2(p.x, -p.y); }, false},
    {"rotate_180", [](const Vec2& p) { return Vec2(-p.x, -p.y); }, false},
    {"rotate_90", [](const Vec2& p) { return Vec2(-p.y, p.x); }, true},
};

// True if the map's walls, platforms, and monster entrances all land on a
// counterpart under the transform. Player spawns are left out: a duel's two
// spawns on one floor are not symmetric top to bottom, and should not be.
// Entrances are compared by place, not group: mirroring the west gate gives
// the east gate, which is the point of having both.
bool holds(const GameConfig& config, const Transform& transform) {
    const World world = world_from_config(config);
    for (const WallBox& wall : arena_walls(world)) {
        const Vec2 center = transform.point(wall.center);
        const Vec2 half = transform.quarter ? Vec2(wall.half.y, wall.half.x) : wall.half;
        const auto walls = arena_walls(world);
        if (std::none_of(walls.begin(), walls.end(),
                         [&](const WallBox& other) { return other.center == center && other.half == half; })) {
            return false;
        }
    }
    for (const Platform& platform : arena_platforms(world)) {
        const Vec2 center = transform.point(platform.center);
        const std::int32_t vertical = transform.quarter ? 1 - platform.vertical : platform.vertical;
        const auto platforms = arena_platforms(world);
        if (std::none_of(platforms.begin(), platforms.end(), [&](const Platform& other) {
                return other.center == center && other.half_width == platform.half_width &&
                       other.vertical == vertical;
            })) {
            return false;
        }
    }
    for (int i = 0; i < config.monster_spawn_count; ++i) {
        const Vec2 at = transform.point(config.monster_spawns[i]);
        bool found = false;
        for (int j = 0; j < config.monster_spawn_count && !found; ++j) {
            found = config.monster_spawns[j] == at;
        }
        if (!found) return false;
    }
    if (transform.quarter) {
        return config.arena_half_width == config.arena_half_height && config.wrap_x == config.wrap_y;
    }
    return true;
}

bool inside(const GameConfig& config, const Vec2& point, fx margin) {
    return fx_abs(point.x) <= config.arena_half_width - margin && fx_abs(point.y) <= config.arena_half_height - margin;
}

}  // namespace

KEYUMI_TEST(every_shipped_map_loads_and_is_sound) {
    const std::vector<std::string> maps = shipped_maps();
    CHECK(maps.size() >= 7u);
    for (const std::string& path : maps) {
        GameConfig config;
        MapInfo info;
        std::vector<std::string> errors;
        CHECK(map_load_file(path, config, &info, errors));
        for (const std::string& error : errors) std::printf("      %s\n", error.c_str());
        CHECK(errors.empty());
        CHECK(!info.name.empty());
        CHECK(!info.tags.empty());

        // One listed spawn per seat for as many players as the map says it
        // suits, and the level passes the checker for that many.
        if (config.spawn_count > 0 && config.spawn_count < info.max_players) {
            std::printf("      %s: %d spawns for up to %d players\n", path.c_str(), config.spawn_count,
                        info.max_players);
            CHECK(false);
        }
        for (int i = 0; i < config.spawn_count; ++i) CHECK(inside(config, config.spawns[i], 0));
        for (int i = 0; i < config.monster_spawn_count; ++i) CHECK(inside(config, config.monster_spawns[i], 0));
        for (const std::string& problem : check_level(config, info.max_players)) {
            std::printf("      %s: %s\n", path.c_str(), problem.c_str());
            CHECK(false);
        }

        const bool claimed[] = {info.mirror_x, info.mirror_y, info.rotate_180, info.rotate_90};
        for (int t = 0; t < 4; ++t) {
            if (!claimed[t] || holds(config, kTransforms[t])) continue;
            std::printf("      %s claims %s but is not\n", path.c_str(), kTransforms[t].name);
            CHECK(false);
        }

        // Every map plays: a few seconds of a match on it go by cleanly.
        GameState state;
        config.player_count = info.min_players;
        game_state_reset(state, config, 1);
        PlayerInput inputs[kMaxPlayers] = {};
        for (int tick = 0; tick < 300; ++tick) simulate_tick(state, config, inputs);
        CHECK(state.tick > 0u);
    }
}

KEYUMI_TEST(a_map_replaces_the_level_and_the_rest_of_the_ruleset_still_applies) {
    const std::string map = write_temp("keyumi_replace.toml",
                                       "[map]\nname = \"Test\"\ntags = [\"test\"]\n"
                                       "[arena]\nhalf_width = 10\nwrap = { y = true }\n"
                                       "[[walls]]\nid = \"block\"\ncenter = [1, 2]\nhalf = [0.5, 0.5]\n"
                                       "[[platforms]]\nid = \"ledge\"\ncenter = [0, -3]\nhalf_length = 2\n"
                                       "vertical = true\n"
                                       "[[monster_spawns]]\nat = [4, 0]\ngroup = \"east\"\n"
                                       "[[events]]\nat = 30\nwall = \"block\"\nto = [3, 3]\n"
                                       "[[events]]\nat = 60\nplatform = 1\nto = [0, 0]\nhalf_length = 4\n");
    GameConfig config;
    const ConfigParseResult result = config_apply_text(
        "map = \"" + map + "\"\n[players]\nmax_hp = 77\n", config);
    for (const std::string& error : result.errors) std::printf("      %s\n", error.c_str());
    CHECK(result.ok);
    CHECK_EQ(config.arena_half_width, fx_from_int(10));
    CHECK_EQ(config.wrap_y, 1);
    CHECK_EQ(config.wall_count, 1);
    CHECK_EQ(config.players[3].max_hp, 77);
    CHECK_EQ(config.walls[0].center, Vec2(fx_from_int(1), fx_from_int(2)));
    CHECK_EQ(config.spawn_count, 0);
    CHECK_EQ(config.platforms[0].vertical, 1);
    CHECK_EQ(config.find_spawn_group("east"), 0);
    CHECK_EQ(config.world_event_count, 2);
    CHECK_EQ(config.world_events[0].action, static_cast<std::int32_t>(kWorldMoveWall));
    CHECK_EQ(config.world_events[0].target, 0);
    CHECK_EQ(config.world_events[1].size.x, fx_from_int(4));

    // A replay carries the level expanded, so it reads back without the map.
    GameConfig reread;
    CHECK(config_apply_text(config_to_text(config), reread).ok);
    CHECK_EQ(reread.hash(), config.hash());

    // A map is the whole level, so a map with no walls is an open arena
    // whatever walls the ruleset had.
    GameConfig open;
    CHECK(open.wall_count > 0);
    std::vector<std::string> errors;
    map_load_file(write_temp("keyumi_open.toml", "[map]\nname = \"Open\"\n"), open, nullptr, errors);
    CHECK(errors.empty());
    CHECK(arena_walls(world_from_config(open)).empty());
}

KEYUMI_TEST(a_map_builds_on_its_base) {
    const std::string base = write_temp("keyumi_base.toml",
                                        "[map]\nname = \"Base\"\nsymmetry = [\"mirror_x\"]\n"
                                        "[arena]\nhalf_width = 12\nhalf_height = 8\n"
                                        "[gravity]\nplayer = 30\n"
                                        "[[walls]]\nid = \"block\"\ncenter = [0, 0]\nhalf = [1, 1]\n");
    const std::string child = write_temp("keyumi_child.toml",
                                         "[map]\nname = \"Child\"\nbase = \"keyumi_base\"\n"
                                         "[arena]\nhalf_height = 10\n"
                                         "[[walls]]\ncenter = [5, 0]\nhalf = [1, 1]\n"
                                         "[[spawns]]\nat = [-3, 0]\n"
                                         "[[events]]\nat = 10\nwall = \"block\"\nto = [0, 3]\n");
    (void)base;
    GameConfig config;
    MapInfo info;
    std::vector<std::string> errors;
    CHECK(map_load_file(child, config, &info, errors));
    for (const std::string& error : errors) std::printf("      %s\n", error.c_str());
    CHECK(errors.empty());
    // The base's values, with the child's on top, and both sets of walls.
    CHECK_EQ(config.arena_half_width, fx_from_int(12));
    CHECK_EQ(config.arena_half_height, fx_from_int(10));
    CHECK_EQ(config.gravity_player, fx_from_int(30));
    CHECK_EQ(config.wall_count, 2);
    CHECK_EQ(config.spawn_count, 1);
    // An event can name the base's walls by id.
    CHECK_EQ(config.world_events[0].target, 0);
    // What the child says about itself is its own.
    CHECK_EQ(info.name, std::string("Child"));
    CHECK(!info.mirror_x);

    // A problem in the base is reported against the base, and a missing base
    // against the line that names it.
    write_temp("keyumi_bad_base.toml", "[map]\nname = \"B\"\n[[walls]]\ncenter = [0, 0]\n");
    errors.clear();
    map_load_file(write_temp("keyumi_bad_child.toml", "[map]\nname = \"C\"\nbase = \"keyumi_bad_base\"\n"),
                  config, nullptr, errors);
    CHECK_EQ(errors.size(), std::size_t{1});
    CHECK(errors.front().find("keyumi_bad_base.toml:3:") != std::string::npos);
    errors.clear();
    map_load_file(write_temp("keyumi_orphan.toml", "[map]\nname = \"O\"\nbase = \"nowhere\"\n"), config,
                  nullptr, errors);
    CHECK_EQ(errors.size(), std::size_t{1});
    CHECK(errors.front().find("keyumi_orphan.toml:3:") != std::string::npos);
    CHECK(errors.front().find("cannot open map") != std::string::npos);

    // A map that is its own base stops rather than recursing forever.
    errors.clear();
    map_load_file(write_temp("keyumi_loop.toml", "[map]\nname = \"L\"\nbase = \"keyumi_loop\"\n"), config,
                  nullptr, errors);
    CHECK(!errors.empty());
}

KEYUMI_TEST(the_compiled_in_level_is_the_pillars_map) {
    // A ruleset that names no map, the compiled-in defaults included, plays
    // on the pillars arena, so pillars.toml must be exactly that level.
    const GameConfig defaults;
    GameConfig mapped;
    std::vector<std::string> errors;
    map_load_file(kConfigDir + "/maps/pillars.toml", mapped, nullptr, errors);
    CHECK(errors.empty());
    const World expected = world_from_config(defaults);
    const World actual = world_from_config(mapped);
    CHECK_EQ(actual.wall_count, expected.wall_count);
    for (int i = 0; i < std::min(actual.wall_count, expected.wall_count); ++i) {
        CHECK_EQ(actual.walls[i].center, expected.walls[i].center);
        CHECK_EQ(actual.walls[i].half, expected.walls[i].half);
    }
    CHECK_EQ(actual.platform_count, expected.platform_count);
    for (int i = 0; i < std::min(actual.platform_count, expected.platform_count); ++i) {
        CHECK_EQ(actual.platforms[i].center, expected.platforms[i].center);
        CHECK_EQ(actual.platforms[i].half_width, expected.platforms[i].half_width);
    }
    CHECK_EQ(mapped.spawn_count, defaults.spawn_count);
    CHECK_EQ(mapped.hash(), defaults.hash());
}

KEYUMI_TEST(every_mode_takes_its_level_from_a_map) {
    // Modes say how a match plays and maps say where, so a mode that writes
    // out a level of its own would split one level across two files. The
    // reader already refuses level values under [match].
    int modes = 0;
    for (const auto& entry : std::filesystem::directory_iterator(kConfigDir + "/modes")) {
        if (entry.path().extension() != ".toml") continue;
        ++modes;
        std::ifstream file(entry.path());
        std::string line;
        bool named = false;
        while (std::getline(file, line)) {
            if (line.rfind("map = ", 0) == 0) named = true;
            if (line.rfind("[level", 0) == 0 || line.rfind("[[level", 0) == 0) {
                std::printf("      %s writes out a level; it belongs in a map\n", entry.path().filename().c_str());
                CHECK(false);
            }
        }
        if (!named) std::printf("      %s names no map\n", entry.path().filename().c_str());
        CHECK(named);

        GameConfig config;
        ConfigParseResult result;
        CHECK(config_load_file(entry.path().string(), config, result));
        CHECK(result.ok);
        // Checked again with the mode's own movement, which can jump higher
        // or lower than the standard ruleset the map was checked with.
        for (const std::string& problem : check_level(config, config.active_players())) {
            std::printf("      %s: %s\n", entry.path().filename().c_str(), problem.c_str());
            CHECK(false);
        }
    }
    CHECK(modes >= 12);
}

namespace {

std::vector<std::string> check_text(const std::string& name, const std::string& text) {
    GameConfig config;
    std::vector<std::string> errors;
    // A 32 by 18 box with a floor and a roof, which these levels were drawn in.
    const std::string arena = "[arena]\nhalf_width = 16\nhalf_height = 9\nwrap = { x = true, y = false }\n";
    CHECK(map_load_file(write_temp(name, "[map]\nname = \"Test\"\ntags = [\"test\"]\n" + arena + text), config,
                        nullptr, errors));
    CHECK(errors.empty());
    return check_level(config, 2);
}

bool says(const std::vector<std::string>& problems, const std::string& words) {
    for (const std::string& problem : problems) std::printf("      found: %s\n", problem.c_str());
    return std::any_of(problems.begin(), problems.end(),
                       [&](const std::string& problem) { return problem.find(words) != std::string::npos; });
}

}  // namespace

KEYUMI_TEST(the_checker_finds_walls_inside_walls_and_buried_ledges) {
    const auto problems = check_text("keyumi_check_walls.toml",
                                     "[[walls]]\ncenter = [0, 0]\nhalf = [3, 3]\n"
                                     "[[walls]]\ncenter = [1, 1]\nhalf = [1, 1]\n"
                                     "[[platforms]]\ncenter = [0, -1]\nhalf_length = 1\n"
                                     "[[spawns]]\nat = [-10, 0]\n[[spawns]]\nat = [10, 0]\n");
    CHECK(says(problems, "wall 2 lies inside wall 1"));
    CHECK(says(problems, "ledge 1 is buried in wall 1"));
}

KEYUMI_TEST(the_checker_finds_a_spawn_walled_in_top_down) {
    const std::string top_down = "[gravity]\nplayer = 0\narrow = 6\n";
    const auto problems = check_text("keyumi_check_box.toml", top_down +
                                     "[[walls]]\ncenter = [8, 3]\nhalf = [3, 0.5]\n"
                                     "[[walls]]\ncenter = [8, -3]\nhalf = [3, 0.5]\n"
                                     "[[walls]]\ncenter = [5, 0]\nhalf = [0.5, 3]\n"
                                     "[[walls]]\ncenter = [11, 0]\nhalf = [0.5, 3]\n"
                                     "[[spawns]]\nat = [-8, 0]\n[[spawns]]\nat = [8, 0]\n");
    CHECK(says(problems, "spawn 2 cannot be reached from spawn 1"));

    // The same box with a door in it is fine.
    CHECK(check_text("keyumi_check_door.toml", top_down +
                     "[[walls]]\ncenter = [8, 3]\nhalf = [3, 0.5]\n"
                     "[[walls]]\ncenter = [8, -3]\nhalf = [3, 0.5]\n"
                     "[[walls]]\ncenter = [5, 2]\nhalf = [0.5, 1]\n"
                     "[[walls]]\ncenter = [11, 0]\nhalf = [0.5, 3]\n"
                     "[[spawns]]\nat = [-8, 0]\n[[spawns]]\nat = [8, 0]\n")
              .empty());
}

KEYUMI_TEST(the_checker_finds_a_ledge_out_of_jumping_reach) {
    const std::string floor_and_gravity = "[gravity]\nplayer = 32\narrow = 8\n";
    // A ledge far above the floor: a player can drop from it but never
    // climb up to it.
    const auto too_high = check_text("keyumi_check_high.toml", floor_and_gravity +
                                                                   "[[platforms]]\ncenter = [8, 7]\nhalf_length = 2\n"
                                                                   "[[spawns]]\nat = [-8, -8]\n"
                                                                   "[[spawns]]\nat = [8, 7.5]\n");
    CHECK(says(too_high, "spawn 2 cannot be reached from spawn 1"));

    // Standing on the high ledge, the floor is a drop away, but there is no
    // way back up: a one-way trip is caught too.
    const auto pit = check_text("keyumi_check_pit.toml", floor_and_gravity +
                                                              "[[platforms]]\ncenter = [8, 7]\nhalf_length = 2\n"
                                                              "[[spawns]]\nat = [8, 7.5]\n"
                                                              "[[spawns]]\nat = [-8, -8]\n");
    CHECK(says(pit, "spawn 1 cannot be reached from spawn 2"));

    // A stair of ledges up to it is fine.
    const auto stairs = check_text("keyumi_check_stairs.toml",
                                   floor_and_gravity +
                                       "[[platforms]]\ncenter = [0, -5]\nhalf_length = 2\n"
                                       "[[platforms]]\ncenter = [4, -1]\nhalf_length = 2\n"
                                       "[[platforms]]\ncenter = [8, 3]\nhalf_length = 2\n"
                                       "[[platforms]]\ncenter = [8, 7]\nhalf_length = 2\n"
                                       "[[spawns]]\nat = [-8, -8]\n"
                                       "[[spawns]]\nat = [8, 7.5]\n");
    for (const std::string& problem : stairs) std::printf("      %s\n", problem.c_str());
    CHECK(stairs.empty());
}

KEYUMI_TEST(the_checker_follows_a_way_round_through_the_floor_and_the_roof) {
    // Two rooms, one over the other, with a solid slab between them: the
    // only way from the lower to the upper is down through the gap in the
    // floor, in through the gap in the roof, and onto the slab.
    const std::string rooms = "[tiles]\nrows = \"\"\"\n"
                              "####..####\n"
                              "#........#\n"
                              "#..2.....#\n"
                              "##########\n"
                              "#........#\n"
                              "#..1.....#\n"
                              "####..####\n\"\"\"\n";
    GameConfig config;
    std::vector<std::string> errors;
    CHECK(map_load_file(write_temp("keyumi_check_rooms.toml", "[map]\nname = \"Rooms\"\n[arena]\nwrap = { x = true, y = true }\n" + rooms),
                        config, nullptr, errors));
    CHECK(errors.empty());
    const auto through = check_level(config, 2);
    for (const std::string& problem : through) std::printf("      %s\n", problem.c_str());
    CHECK(through.empty());

    // Closed top and bottom, the upper room cannot be reached.
    config.wrap_y = 0;
    CHECK(says(check_level(config, 2), "spawn 2 cannot be reached from spawn 1"));
}

KEYUMI_TEST(a_bad_map_says_where_it_went_wrong) {
    const std::string path = write_temp("keyumi_bad.toml",
                                        "[map]\n"                                       // 1
                                        "tags = \"duel\"\n"                             // 2: not a list
                                        "[arena]\n"                                     // 3
                                        "half_widht = 10\n"                             // 4: typo
                                        "[[walls]]\n"                                   // 5
                                        "id = \"a\"\ncenter = [0, 0]\nhalf = [1, 1]\n"  // 6-8
                                        "[[walls]]\n"                                   // 9
                                        "id = \"a\"\ncenter = [3]\nhalf = [1, 1]\n"     // 10-12: one number
                                        "[[events]]\n"                                  // 13
                                        "at = 10\nturn_gravity = 90\nwrap_y = true\n"   // 14-16: two actions
                                        "[[events]]\n"                                  // 17
                                        "at = 10\nwall = \"b\"\nto = [0, 0]\n");        // 18-20: no wall b
    GameConfig config;
    std::vector<std::string> errors;
    CHECK(map_load_file(path, config, nullptr, errors));
    for (const std::string& error : errors) std::printf("      %s\n", error.c_str());
    const auto reported = [&](const std::string& line, const std::string& words) {
        return std::any_of(errors.begin(), errors.end(), [&](const std::string& error) {
            return error.find(":" + line + ":") != std::string::npos && error.find(words) != std::string::npos;
        });
    };
    CHECK(reported("2", "list of strings"));
    CHECK(reported("4", "unknown key 'half_widht'"));
    CHECK(reported("11", "two numbers"));
    CHECK(reported("17", "does one thing") || reported("13", "does one thing"));
    CHECK(reported("19", "no wall has the id 'b'"));
    CHECK(std::any_of(errors.begin(), errors.end(),
                      [](const std::string& error) { return error.find("needs a name") != std::string::npos; }));
    CHECK_EQ(config.wall_count, 1);  // the valid wall still applies

    // Broken TOML is reported with its line, and nothing applies.
    errors.clear();
    CHECK(!map_load_file(write_temp("keyumi_broken.toml", "[map]\nname = \"x\"\n[[walls]\ncenter = 1\n"), config,
                         nullptr, errors));
    CHECK_EQ(errors.size(), std::size_t{1});
    CHECK(errors.front().find(":3:") != std::string::npos);

    // So is a ruleset naming a map that does not exist.
    GameConfig missing;
    const ConfigParseResult result = config_apply_text("map = \"no_such_map\"\n", missing, kConfigDir + "/modes");
    CHECK(!result.ok);
    CHECK(result.errors.front().find("cannot open map") != std::string::npos);
}

KEYUMI_TEST(a_map_name_is_found_beside_the_ruleset_or_beside_its_parent) {
    CHECK_EQ(map_resolve("ledges", kConfigDir + "/modes"), kConfigDir + "/maps/ledges.toml");
    CHECK_EQ(map_resolve("ledges", kConfigDir), kConfigDir + "/maps/ledges.toml");
    CHECK_EQ(map_resolve("../maps/ledges.toml", kConfigDir + "/modes"), kConfigDir + "/modes/../maps/ledges.toml");
}

KEYUMI_TEST(a_map_laid_over_a_mode_keeps_each_wave_at_its_named_entrance) {
    // The trials name t1 to t8; Spire's map makes its groups in another
    // order than Pillars', the trials' own map.
    GameConfig laid;
    ConfigParseResult loaded;
    CHECK(config_load_file(kConfigDir + "/modes/trials.toml", laid, loaded));
    std::vector<std::string> errors;
    CHECK(map_load_file(kConfigDir + "/maps/trial_spire.toml", laid, nullptr, errors));
    CHECK(errors.empty());
    const StageRules& stage = laid.stages[0];
    for (int entry = 0; entry < stage.entry_count; ++entry) {
        CHECK_EQ(std::string(laid.spawn_group_names[stage.entries[entry].group]), "t" + std::to_string(entry + 1));
    }
    // The same as the ruleset that names the map itself.
    GameConfig named;
    CHECK(config_apply_text("include = [\"trials.toml\"]\nmap = \"trial_spire\"\n", named, kConfigDir + "/modes").ok);
    CHECK_EQ(laid.hash(), named.hash());
}

KEYUMI_TEST(a_grid_too_big_for_any_arena_is_an_error_not_a_crash) {
    const auto read = [](const std::string& tiles) {
        GameConfig config;
        return config_apply_text("[level.tiles]\n" + tiles, config);
    };
    const auto says = [](const ConfigParseResult& result, const std::string& words) {
        for (const std::string& error : result.errors) std::printf("      %s\n", error.c_str());
        return std::any_of(result.errors.begin(), result.errors.end(),
                           [&](const std::string& error) { return error.find(words) != std::string::npos; });
    };
    // One row fifty thousand cells long, then fifty thousand rows of one:
    // rows times columns used to overflow, and the reader threw.
    std::string huge(50'000, '.');
    for (int row = 0; row < 50'000; ++row) huge += "\n#";
    const ConfigParseResult both = read("rows = \"\"\"\n" + huge + "\n\"\"\"\n");
    CHECK(!both.ok);
    CHECK(says(both, "line 2: 'rows' holds at most 256 rows of 256 cells"));

    // Too many rows, or too long a row, on its own.
    std::string tall;
    for (int row = 0; row < 257; ++row) tall += "#\n";
    CHECK(says(read("rows = \"\"\"\n" + tall + "\"\"\"\n"), "at most 256 rows"));
    CHECK(says(read("rows = \"" + std::string(257, '#') + "\"\n"), "at most 256 rows"));

    // A cell no arena could hold, and a grid that fits the cap but makes an
    // arena wider than any may be.
    CHECK(says(read("cell = 1e300\nrows = \"#\"\n"), "'cell' should be more than zero and at most 16"));
    CHECK(says(read("rows = \"" + std::string(200, '.') + "\\n" + std::string(200, '#') + "\"\n"),
               "the grid makes an arena 200 by 2, and each way should be from 2 to 128"));
}

KEYUMI_TEST(level_values_out_of_range_are_refused) {
    GameConfig config;
    const GameConfig defaults;
    const ConfigParseResult result = config_apply_text(
        "[level.arena]\n"
        "half_width = 0.001\n"                         // 2: the wrap folds used to step through it
        "half_height = 1e9\n"                          // 3
        "[level.gravity]\n"
        "player = 1e300\n"                             // 5
        "angle = 1e300\n"                              // 6
        "[[level.walls]]\n"
        "center = [1e10, 0]\nhalf = [1, 1]\n"          // 8
        "[[level.walls]]\n"
        "id = \"w\"\ncenter = [0, 0]\nhalf = [1, 1]\n"
        "[[level.platforms]]\n"
        "id = \"p\"\ncenter = [0, 3]\nhalf_length = 1e9\n"  // 17
        "[[level.platforms]]\n"
        "id = \"q\"\ncenter = [0, 4]\nhalf_length = 1\n"
        "[[level.events]]\n"
        "at = 10\nwall = \"w\"\nto = [0, 1]\nhalf = [-1, 1]\n"         // 26
        "[[level.events]]\n"
        "at = 20\nplatform = \"q\"\nto = [0, 1]\nhalf_length = -2\n"   // 31
        "[[level.events]]\n"
        "at = 30\nplayer_gravity = 1e300\n",                           // 34
        config);
    for (const std::string& error : result.errors) std::printf("      %s\n", error.c_str());
    const auto reported = [&](const std::string& words) {
        return std::any_of(result.errors.begin(), result.errors.end(),
                           [&](const std::string& error) { return error.find(words) != std::string::npos; });
    };
    CHECK(!result.ok);
    CHECK(reported("line 2: 'half_width' should be from 1 to 64"));
    CHECK(reported("line 3: 'half_height' should be from 1 to 64"));
    CHECK(reported("line 5: 'player' should be from 0 to 1000"));
    CHECK(reported("line 6: 'angle' should be from -360 to 360"));
    CHECK(reported("line 8: 'center' should be two numbers from -128 to 128"));
    CHECK(reported("line 17: 'half_length' should be more than zero and at most 128"));
    CHECK(reported("line 26: a wall's 'half' sizes should be more than zero"));
    CHECK(reported("line 31: 'half_length' should be more than zero and at most 128"));
    CHECK(reported("line 34: 'player_gravity' should be from 0 to 1000"));
    CHECK_EQ(result.errors.size(), std::size_t{9});
    CHECK_EQ(config.arena_half_width, defaults.arena_half_width);
    CHECK_EQ(config.arena_half_height, defaults.arena_half_height);
    CHECK_EQ(config.gravity_player, defaults.gravity_player);
    CHECK_EQ(config.wall_count, 1);
    CHECK_EQ(config.platform_count, 1);
    CHECK_EQ(config.world_event_count, 0);
}

KEYUMI_TEST(wrapping_folds_any_distance_where_stepping_an_arena_at_a_time_would) {
    // The folds used to step an arena at a time, hundreds of thousands of
    // steps in a tiny arena. They now take one, and must land on exactly the
    // values stepping did, a delta of exactly half an arena included.
    const auto stepped_wrap = [](fx value, fx half) {
        while (value < -half) value += half * 2;
        while (value >= half) value -= half * 2;
        return value;
    };
    const auto stepped_shortest = [](fx delta, fx half) {
        while (delta > half) delta -= half * 2;
        while (delta < -half) delta += half * 2;
        return delta;
    };
    for (const fx half : {1, 2, 3, 7, kFxOne, 9 * kFxOne + kFxHalf, 16 * kFxOne + 5, 64 * kFxOne}) {
        for (std::int64_t arenas = -6; arenas <= 6; ++arenas) {
            for (std::int64_t nudge = -2; nudge <= 2; ++nudge) {
                const auto value = static_cast<fx>(arenas * half + nudge);
                CHECK_EQ(wrap_axis(value, half, true), stepped_wrap(value, half));
                CHECK_EQ(shortest_axis(value, half, true), stepped_shortest(value, half));
                CHECK_EQ(wrap_axis(value, half, false), value);
                CHECK_EQ(shortest_axis(value, half, false), value);
            }
        }
    }
    // The farthest a coordinate can be, in the smallest arena there is.
    CHECK_EQ(wrap_axis(INT32_MAX, 1, true), -1);
    CHECK_EQ(wrap_axis(INT32_MIN, 1, true), 0);
    CHECK_EQ(shortest_axis(INT32_MAX, 1, true), 1);
    CHECK_EQ(shortest_axis(INT32_MIN, 1, true), 0);
    CHECK_EQ(shortest_axis(INT32_MIN + 1, 1, true), -1);
}

KEYUMI_TEST_MAIN("maps")
