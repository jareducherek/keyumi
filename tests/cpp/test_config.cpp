#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "keyumi/config_io.hpp"
#include "keyumi/game_state.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

void print_errors(const ConfigParseResult& result) {
    for (const std::string& error : result.errors) std::printf("      %s\n", error.c_str());
}

std::string scratch_dir() {
    const auto path = std::filesystem::temp_directory_path() / "keyumi_config_test";
    std::filesystem::create_directories(path / "modes");
    return path.generic_string();
}

void write_text(const std::string& path, const std::string& text) { std::ofstream(path) << text; }

bool reported(const ConfigParseResult& result, const std::string& words) {
    for (const std::string& error : result.errors) {
        if (error.find(words) != std::string::npos) return true;
    }
    return false;
}

}  // namespace

KEYUMI_TEST(defaults_are_sane) {
    const GameConfig config;
    CHECK(config.arena_half_width > 0);
    CHECK(config.arena_half_height > 0);
    CHECK(config.player(0).player_radius > 0);
    CHECK(config.player(0).max_hp > 0);
    CHECK(config.player(0).move_speed > 0);
    CHECK(config.player(0).sword_total() == config.player(0).sword_startup + config.player(0).sword_active + config.player(0).sword_recovery);
    // Two sword hits or three arrows should end a round; if that stops being
    // true the defaults have drifted into something unplayable.
    CHECK(config.player(0).sword_damage * 2 >= config.player(0).max_hp);
    CHECK(config.player(0).arrow_damage * 3 >= config.player(0).max_hp);
    // The arena must be wide enough to actually hold both spawns.
    CHECK(config.spawn_separation < config.arena_half_width * 2);
}

KEYUMI_TEST(every_field_is_in_a_table_once) {
    // The X-macros guarantee this by construction; the test pins the counts
    // so that a field added to a struct by hand would be noticed.
    CHECK(config_fields().size() >= 15);
    CHECK(level_fields().size() == 9);

    std::vector<ConfigField> fields = config_fields();
    fields.insert(fields.end(), level_fields().begin(), level_fields().end());
    for (const ConfigField& field : fields) {
        CHECK(field.name != nullptr);
        CHECK(std::string(field.doc).size() > 5);
        CHECK(field.offset < sizeof(GameConfig));
    }
    // Names must be unique or a later entry would shadow an earlier one.
    for (std::size_t i = 0; i < fields.size(); ++i) {
        for (std::size_t j = i + 1; j < fields.size(); ++j) {
            CHECK(std::string(fields[i].name) != std::string(fields[j].name));
        }
    }
}

KEYUMI_TEST(parses_each_unit_kind) {
    GameConfig config;
    const auto result = config_apply_text(
        "# a comment\n"
        "[match]\n"
        "mode = \"pvm\"\n"
        "friendly_fire = true\n"
        "[players]\n"
        "move_speed = 12.5\n"
        "max_hp = 250\n"
        "sword_startup = 9\n"
        "sword_arc = 90\n"
        "has_bow = false\n"
        "player_radius = 0.25   # trailing comment\n",
        config);
    print_errors(result);
    CHECK(result.ok);
    CHECK_EQ(config.mode, kModePvm);
    CHECK_EQ(config.friendly_fire, 1);
    for (const PlayerRules& rules : config.players) {
        CHECK_EQ(rules.move_speed, fx_from_double(12.5));
        CHECK_EQ(rules.max_hp, 250);
        CHECK_EQ(rules.sword_startup, 9);
        CHECK_EQ(rules.sword_arc, deg(90.0));
        CHECK_EQ(rules.has_bow, 0);
        CHECK_EQ(rules.player_radius, fx_from_double(0.25));
    }
}

KEYUMI_TEST(unspecified_keys_keep_defaults) {
    const GameConfig defaults;
    GameConfig config;
    const auto result = config_apply_text("[players]\nmax_hp = 7\n", config);
    CHECK(result.ok);
    CHECK_EQ(config.player(0).max_hp, 7);
    CHECK_EQ(config.player(0).move_speed, defaults.players[0].move_speed);
    CHECK_EQ(config.wall_count, defaults.wall_count);
}

KEYUMI_TEST(bad_values_report_instead_of_throwing) {
    GameConfig config;
    const GameConfig defaults;
    const auto result = config_apply_text(
        "[players]\n"
        "nonsense_key = 1\n"        // 2
        "max_hp = \"lots\"\n"       // 3: a string for a count
        "sword_startup = 4.5\n"     // 4: not whole
        "has_bow = 1\n"             // 5: a flag wants true or false
        "move_speed = 3.0\n"
        "[match]\n"
        "mode = \"coop\"\n"         // 8: not a choice
        "gravity_player = 30\n"     // 9: part of the level
        "[nonsense]\n",             // 10
        config);
    print_errors(result);
    CHECK(!result.ok);
    CHECK_EQ(result.errors.size(), 7u);
    CHECK(reported(result, "line 2: unknown key 'nonsense_key' in [players]"));
    CHECK(reported(result, "line 3: max_hp should be a whole number"));
    CHECK(reported(result, "line 4: sword_startup should be a whole number"));
    CHECK(reported(result, "line 5: has_bow should be true or false"));
    CHECK(reported(result, "line 8: mode should be one of pvp, pvm"));
    CHECK(reported(result, "line 9: 'gravity_player' is part of the level, so it belongs in the map"));
    CHECK(reported(result, "line 10: unknown key 'nonsense'"));
    // The one valid value still applied, and the bad ones left values alone.
    CHECK_EQ(config.player(0).move_speed, fx_from_double(3.0));
    CHECK_EQ(config.player(0).max_hp, defaults.players[0].max_hp);
    CHECK_EQ(config.gravity_player, defaults.gravity_player);
}

KEYUMI_TEST(broken_toml_is_reported_with_its_line_and_applies_nothing) {
    GameConfig config;
    const auto result = config_apply_text("[players]\nmax_hp = 80\nmove_speed = = 3\n", config);
    CHECK(!result.ok);
    CHECK_EQ(result.errors.size(), 1u);
    CHECK(reported(result, "line 3:"));
    CHECK_EQ(config.player(0).max_hp, GameConfig{}.players[0].max_hp);
}

KEYUMI_TEST(serialization_round_trips) {
    GameConfig original;
    original.players[0].move_speed = fx_from_double(9.25);
    original.players[0].max_hp = 133;
    original.players[0].sword_arc = deg(72.0);
    original.players[0].arrow_speed = fx_from_double(21.5);
    original.players[0].dash_duration = 11;

    GameConfig restored;
    const auto result = config_apply_text(config_to_text(original), restored);
    print_errors(result);
    CHECK(result.ok);
    CHECK_EQ(restored.players[0].max_hp, original.players[0].max_hp);
    CHECK_EQ(restored.players[0].dash_duration, original.players[0].dash_duration);
    CHECK_EQ(restored.players[0].move_speed, original.players[0].move_speed);
    CHECK_EQ(restored.players[0].arrow_speed, original.players[0].arrow_speed);
    CHECK_EQ(restored.players[0].sword_arc, original.players[0].sword_arc);
}

KEYUMI_TEST(hash_tracks_every_field) {
    const GameConfig baseline;
    CHECK_EQ(GameConfig{}.hash(), baseline.hash());

    // Changing any single field must move the digest, which is what makes it
    // usable for spotting an edited ruleset behind a desync.
    std::vector<ConfigField> fields = config_fields();
    fields.insert(fields.end(), level_fields().begin(), level_fields().end());
    for (const ConfigField& field : fields) {
        GameConfig mutated;
        auto* base = reinterpret_cast<std::byte*>(&mutated) + field.offset;
        base[0] = std::byte{static_cast<std::uint8_t>(std::to_integer<std::uint8_t>(base[0]) ^ 0x5Au)};
        if (mutated.hash() == baseline.hash()) {
            std::printf("      field '%s' does not affect the hash\n", field.name);
            CHECK(false);
        }
    }
}

KEYUMI_TEST(degree_helper_matches_parser) {
    CHECK_EQ(deg(0.0), 0);
    CHECK_EQ(deg(90.0), kAngleQuarter);
    CHECK_EQ(deg(180.0), kAngleHalf);
    CHECK_EQ(deg(360.0), 0);

    GameConfig config;
    CHECK(config_apply_text("[players]\nsword_arc = 180\n", config).ok);
    CHECK_EQ(config.player(0).sword_arc, kAngleHalf);
}

KEYUMI_TEST(shipped_ruleset_file_is_the_defaults_written_out) {
    // config/ruleset.toml is generated by keyumi_dump_config. If someone adds
    // a field without regenerating it, or hand-edits it into something the
    // reader rejects, this catches it before the client quietly drifts.
    const std::string path = std::string(KEYUMI_SOURCE_DIR) + "/config/ruleset.toml";
    GameConfig loaded;
    ConfigParseResult result;
    CHECK(config_load_file(path, loaded, result));
    print_errors(result);
    CHECK(result.ok);
    CHECK_EQ(result.name, std::string("Standard"));
    // Every value reads back to exactly what it was written from.
    CHECK_EQ(loaded.hash(), GameConfig{}.hash());
}

// ---------------------------------------------------------------------------
// Layers: per-seat rules, monsters, stages, includes, the level
// ---------------------------------------------------------------------------

KEYUMI_TEST(a_player_table_overrides_one_seat_whatever_the_order) {
    // The override comes first and the template after it; the override
    // still wins, because seat tables are applied last.
    GameConfig config;
    const auto result = config_apply_text(
        "[player.2]\n"
        "max_hp = 150\n"
        "has_sword = false\n"
        "[players]\n"
        "max_hp = 90\n"
        "has_sword = true\n",
        config);
    print_errors(result);
    CHECK(result.ok);
    CHECK_EQ(config.players[0].max_hp, 90);
    CHECK_EQ(config.players[1].max_hp, 150);
    CHECK_EQ(config.players[1].has_sword, 0);
    CHECK_EQ(config.players[0].has_sword, 1);
    CHECK_EQ(config.players[2].max_hp, 90);
}

KEYUMI_TEST(bad_seats_and_seat_keys_are_reported) {
    GameConfig config;
    const auto result = config_apply_text(
        "[player.9]\nmax_hp = 1\n"
        "[player.x]\nmax_hp = 1\n"
        "[player.1]\nround_time = 3\n",
        config);
    print_errors(result);
    CHECK(!result.ok);
    CHECK_EQ(result.errors.size(), 3u);
    CHECK(reported(result, "unknown key 'round_time' in [player.1]"));
    CHECK_EQ(config.players[0].max_hp, GameConfig{}.players[0].max_hp);
}

KEYUMI_TEST(monster_ability_and_stage_tables_build_a_pvm_ruleset) {
    // The stage names kinds that are only defined further down, and the
    // archer names abilities defined after it.
    GameConfig config;
    const auto result = config_apply_text(
        "[match]\nmode = \"pvm\"\n"
        "[[stages]]\n"
        "[[stages]]\n"
        "[[stages.waves]]\n"
        "spawns = [{ monster = \"archer\", count = 3, delay = 60, interval = 20 }, { monster = \"grunt\", count = 1 }]\n"
        "[monster.grunt]\nhp = 45\n"
        "[monster.archer]\nbrain = \"sniper\"\nlocomotion = \"hover\"\nhitbox = \"capsule\"\nhalf_height = 0.3\n"
        "abilities = [\"shot\", \"bite\"]\n"
        "[ability.shot]\ntype = \"projectile\"\ncount = 3\ntrack = true\n"
        "[ability.bite]\nrange_max = 0.5\n"
        "[ability.call]\ntype = \"summon\"\nsummon = \"grunt\"\n",
        config);
    print_errors(result);
    CHECK(result.ok);
    CHECK_EQ(config.monster_kind_count, 2);
    CHECK_EQ(config.find_monster_kind("grunt"), 0);
    CHECK_EQ(config.monster_kinds[0].hp, 45);
    const MonsterRules& archer = config.monster_kinds[1];
    CHECK_EQ(archer.brain, kBrainSniper);
    CHECK(archer.flies());
    CHECK_EQ(archer.body().kind, kShapeCapsule);
    CHECK_EQ(archer.body().half.y, fx_from_double(0.3));
    CHECK_EQ(archer.ability_count, 2);
    CHECK_EQ(config.ability_of(archer, 0).type, kAbilityProjectile);
    CHECK_EQ(config.ability_of(archer, 0).count, 3);
    CHECK_EQ(config.ability_of(archer, 0).track, 1);
    CHECK_EQ(config.ability_of(archer, 1).range_max, fx_from_double(0.5));
    CHECK_EQ(config.abilities[config.find_ability("call")].summon_kind, 0);

    // The first stage is empty but still has the wave that starts with it.
    CHECK_EQ(config.stage_count, 2);
    CHECK_EQ(config.stages[0].wave_count, 1);
    CHECK_EQ(config.stages[0].entry_count, 0);
    const StageRules& stage = config.stages[1];
    CHECK_EQ(stage.entry_count, 2);
    CHECK_EQ(stage.entries[0].kind, 1);
    CHECK_EQ(stage.entries[0].count, 3);
    CHECK_EQ(stage.entries[0].delay, 60);
    CHECK_EQ(stage.entries[0].interval, 20);
    CHECK_EQ(stage.entries[1].kind, 0);
    CHECK_EQ(stage.entries[1].delay, 0);
    CHECK_EQ(stage.entries[1].interval, 30);
}

KEYUMI_TEST(stage_waves_spawn_groups_and_options_parse) {
    GameConfig config;
    const auto result = config_apply_text(
        "[level]\n"
        "monster_spawns = [{ at = [1, 2], group = \"west\" }, { at = [3, 4] }, { at = [5, 6], group = \"west\" },"
        " { at = [7, 8], group = \"east\" }]\n"
        "[monster.grunt]\n"
        "[[stages]]\n"
        "max_alive = 6\n"
        "[[stages.waves]]\n"
        "spawns = [{ monster = \"grunt\", count = 2, delay = 10, interval = 5 }]\n"
        "[[stages.waves]]\n"
        "trigger = \"after\"\nticks = 120\n"
        "spawns = [{ monster = \"grunt\", count = 3, delay = 0, interval = 0, at = \"east\", per_player = 2 }]\n"
        "[[stages.waves]]\n"
        "trigger = \"remaining\"\nalive = 4\n"
        "[[stages.waves]]\n"
        "trigger = \"cleared\"\n"
        "spawns = [{ monster = \"grunt\", count = 1, at = \"west\" }]\n",
        config);
    print_errors(result);
    CHECK(result.ok);
    CHECK_EQ(config.spawn_group_count, 2);
    CHECK_EQ(config.find_spawn_group("west"), 0);
    CHECK_EQ(config.monster_spawn_groups[0], 0);
    CHECK_EQ(config.monster_spawn_groups[1], -1);
    CHECK_EQ(config.monster_spawn_groups[2], 0);
    CHECK_EQ(config.monster_spawn_groups[3], 1);

    const StageRules& stage = config.stages[0];
    CHECK_EQ(stage.max_alive, 6);
    CHECK_EQ(stage.wave_count, 4);
    CHECK_EQ(stage.waves[1].trigger, kWaveAfter);
    CHECK_EQ(stage.waves[1].value, 120);
    CHECK_EQ(stage.waves[2].trigger, kWaveRemaining);
    CHECK_EQ(stage.waves[2].value, 4);
    CHECK_EQ(stage.waves[3].trigger, kWaveCleared);
    CHECK_EQ(stage.entry_count, 3);
    CHECK_EQ(stage.entries[0].wave, 0);
    CHECK_EQ(stage.entries[1].wave, 1);
    CHECK_EQ(stage.entries[1].group, 1);
    CHECK_EQ(stage.entries[1].per_player, 2);
    CHECK_EQ(stage.entry_total(stage.entries[1], 3), 7);
    CHECK_EQ(stage.entries[2].wave, 3);
    CHECK_EQ(stage.entries[2].group, 0);
}

KEYUMI_TEST(broken_references_and_waves_are_reported) {
    GameConfig config;
    const auto result = config_apply_text(
        "[ability.call]\ntype = \"summon\"\nsummon = \"ghost\"\n"
        "[monster.grunt]\nabilities = [\"claw\"]\n"
        "[[stages]]\n"
        "[[stages.waves]]\ntrigger = \"cleared\"\n"
        "spawns = [{ monster = \"grunt\", count = 1, at = \"nowhere\" }, { monster = \"ghost\", count = 2 }]\n"
        "[[stages.waves]]\ntrigger = \"sometimes\"\n"
        "spawns = [{ monster = \"grunt\", count = 1, bogus = 3 }, { monster = \"grunt\" }]\n"
        "[[stages.waves]]\ntrigger = \"after\"\n",
        config);
    print_errors(result);
    CHECK(!result.ok);
    CHECK(reported(result, "no monster kind named 'ghost' to summon"));
    CHECK(reported(result, "no ability named 'claw'"));
    CHECK(reported(result, "no monster spawn group named 'nowhere'"));
    CHECK(reported(result, "no monster kind named 'ghost'"));
    CHECK(reported(result, "the first wave starts with its stage"));
    CHECK(reported(result, "trigger should be one of start, after, cleared, remaining"));
    CHECK(reported(result, "unknown key 'bogus' in a spawn"));
    CHECK(reported(result, "a spawn needs a monster and a count"));
    CHECK(reported(result, "this trigger needs 'ticks'"));
    CHECK_EQ(result.errors.size(), 9u);
}

KEYUMI_TEST(includes_resolve_relative_to_the_including_file) {
    const std::string root = scratch_dir();
    write_text(root + "/base.toml", "[match]\nround_time = 999\n[players]\nmax_hp = 70\n");
    write_text(root + "/modes/mode.toml", "include = \"../base.toml\"\n[player.2]\nmax_hp = 140\n");
    write_text(root + "/modes/outer.toml",
               "# The seat override is read before the template that follows.\n"
               "[player.1]\nhas_dash = false\n[players]\nmove_speed = 9\n");
    write_text(root + "/modes/both.toml",
               "include = [\"mode.toml\", \"outer.toml\"]\n"
               "[ruleset]\nname = \"Both\"\ndescription = \"Two includes.\"\n"
               "[match]\nplayer_count = 3\n");

    GameConfig config;
    ConfigParseResult result;
    CHECK(config_load_file(root + "/modes/both.toml", config, result));
    print_errors(result);
    CHECK(result.ok);
    CHECK_EQ(config.round_time, 999);
    CHECK_EQ(config.player_count, 3);
    CHECK_EQ(config.players[0].max_hp, 70);
    CHECK_EQ(config.players[1].max_hp, 140);
    CHECK_EQ(config.players[0].has_dash, 0);
    CHECK_EQ(config.players[1].has_dash, 1);
    CHECK_EQ(config.players[2].move_speed, fx_from_double(9.0));
    // A ruleset is called what the loaded file calls it, not an include.
    CHECK_EQ(result.name, std::string("Both"));
    CHECK_EQ(result.description, std::string("Two includes."));

    // A missing include is an error naming the line, and a loop stops.
    write_text(root + "/missing.toml", "include = \"nowhere.toml\"\n");
    GameConfig missing;
    config_load_file(root + "/missing.toml", missing, result);
    CHECK(!result.ok);
    CHECK(reported(result, "missing.toml:1: cannot open"));
    write_text(root + "/loop.toml", "include = \"loop.toml\"\n");
    GameConfig looped;
    config_load_file(root + "/loop.toml", looped, result);
    CHECK(!result.ok);
    CHECK(reported(result, "nested too deeply"));
}

KEYUMI_TEST(a_files_stages_replace_the_stages_it_included) {
    const std::string root = scratch_dir();
    write_text(root + "/staged.toml",
               "[monster.grunt]\n[[stages]]\n[[stages.waves]]\nspawns = [{ monster = \"grunt\", count = 5 }]\n"
               "[[stages]]\n");
    write_text(root + "/restaged.toml",
               "include = \"staged.toml\"\n[[stages]]\n[[stages.waves]]\nspawns = [{ monster = \"grunt\", count = 1 }]\n");
    GameConfig config;
    ConfigParseResult result;
    CHECK(config_load_file(root + "/restaged.toml", config, result));
    print_errors(result);
    CHECK(result.ok);
    CHECK_EQ(config.stage_count, 1);
    CHECK_EQ(config.stages[0].entry_count, 1);
    CHECK_EQ(config.stages[0].entries[0].count, 1);
}

KEYUMI_TEST(the_level_comes_from_a_map_or_a_level_table_not_both) {
    GameConfig config;
    const auto both = config_apply_text("map = \"pillars\"\n[level]\n", config,
                                        std::string(KEYUMI_SOURCE_DIR) + "/config");
    CHECK(!both.ok);
    CHECK(reported(both, "names a map or writes out a [level], not both"));

    GameConfig mapped;
    const auto map = config_apply_text("map = \"ledges\"\n", mapped, std::string(KEYUMI_SOURCE_DIR) + "/config/modes");
    print_errors(map);
    CHECK(map.ok);
    CHECK_EQ(mapped.platform_count, 7);

    // [level] uses a map's schema and replaces the level before it.
    GameConfig inline_level;
    const auto level = config_apply_text(
        "[level.arena]\nhalf_width = 10\n[[level.walls]]\ncenter = [1, 1]\nhalf = [1, 1]\n[level.map]\nname = \"x\"\n",
        inline_level);
    CHECK(!level.ok);
    CHECK(reported(level, "[level] holds a level only"));
    CHECK_EQ(inline_level.arena_half_width, fx_from_int(10));
    CHECK_EQ(inline_level.wall_count, 1);
}

KEYUMI_TEST(a_mode_can_keep_itself_off_the_menu) {
    GameConfig config;
    ConfigParseResult result = config_apply_text("[ruleset]\nname = \"Hidden\"\nlisted = false\n", config);
    CHECK(result.ok);
    CHECK(!result.listed);
    result = config_apply_text("[ruleset]\nname = \"Shown\"\n", config);
    CHECK(result.listed);
    result = config_apply_text("[ruleset]\nlisted = 3\n", config);
    CHECK(!result.ok);
}

KEYUMI_TEST(every_life_can_start_with_special_arrows) {
    GameConfig config;
    const ConfigParseResult result = config_apply_text("[players]\nstart_arrows = \"explosive\"\n", config);
    print_errors(result);
    CHECK(result.ok);
    GameState state;
    game_state_reset(state, config, 1);
    CHECK(state.players[0].special_kind == ArrowKind::Explosive);
    CHECK_EQ(state.players[0].special_ammo, config.player(0).bow_max_ammo);
    CHECK_EQ(state.players[0].ammo, config.player(0).bow_max_ammo);
}

KEYUMI_TEST(a_layered_ruleset_round_trips_through_text) {
    GameConfig original;
    const auto result = config_apply_text(
        "[match]\nmode = \"pvm\"\nplayer_count = 4\nfriendly_fire = true\n"
        "[level.arena]\nhalf_width = 20\nwrap = { x = false, y = true }\n"
        "[level.gravity]\nangle = 90\nplayer = 30\n"
        "[[level.walls]]\ncenter = [0, 0]\nhalf = [1, 1]\n"
        "[[level.platforms]]\ncenter = [2, -4]\nhalf_length = 3.5\n"
        "[[level.platforms]]\ncenter = [-2, 4]\nhalf_length = 1.25\nvertical = true\n"
        "[[level.spawns]]\nat = [-3, 1]\n"
        "[[level.monster_spawns]]\nat = [9, 2]\n"
        "[[level.monster_spawns]]\nat = [-9, 2]\ngroup = \"west\"\n"
        "[[level.events]]\nat = 100\nevery = 50\nwarn = 20\nturn_gravity = 180\n"
        "[[level.events]]\nat = 120\nwrap_x = \"toggle\"\n"
        "[[level.events]]\nat = 130\nwall = 1\nto = [3, 3]\nhalf = [2, 0.5]\n"
        "[[level.events]]\nat = 140\nplatform = 2\nto = [0, 0]\nhalf_length = 4\n"
        "[player.3]\nteam = 1\nhas_bow = false\nsword_arc = 120\nhitbox = \"box\"\nhitbox_half_width = 0.3\n"
        "[ability.call]\ntype = \"summon\"\nsummon = \"bat\"\ncount = 2\n"
        "[ability.bite]\nrange_max = 0.5\n"
        "[monster.bat]\nlocomotion = \"hover\"\nmove_speed = 6.5\nabilities = [\"bite\"]\n"
        "[monster.caller]\nbrain = \"support\"\nabilities = [\"call\", \"bite\"]\n"
        "[[stages]]\nmax_alive = 5\n"
        "[[stages.waves]]\nspawns = [{ monster = \"bat\", count = 4, delay = 10, interval = 15 }]\n"
        "[[stages.waves]]\ntrigger = \"remaining\"\nalive = 2\n"
        "spawns = [{ monster = \"caller\", count = 1, at = \"west\", per_player = 1 }]\n"
        "[[stages.waves]]\ntrigger = \"after\"\nticks = 300\n"
        "[[stages.waves]]\ntrigger = \"cleared\"\nspawns = [{ monster = \"bat\", count = 2 }]\n",
        original);
    print_errors(result);
    CHECK(result.ok);

    const std::string text = config_to_text(original);
    GameConfig restored;
    const auto again = config_apply_text(text, restored);
    print_errors(again);
    CHECK(again.ok);
    CHECK_EQ(restored.hash(), original.hash());
    // And writing it out again changes nothing.
    CHECK(config_to_text(restored) == text);
}

KEYUMI_TEST(hash_tracks_every_seat_and_every_monster_field) {
    GameConfig baseline;
    baseline.monster_kind_count = 1;
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        for (const ConfigField& field : player_fields()) {
            GameConfig mutated = baseline;
            auto* base = reinterpret_cast<std::byte*>(&mutated.players[seat]) + field.offset;
            base[0] = std::byte{static_cast<std::uint8_t>(std::to_integer<std::uint8_t>(base[0]) ^ 0x5Au)};
            if (mutated.hash() == baseline.hash()) {
                std::printf("      seat %d field '%s' does not affect the hash\n", seat, field.name);
                CHECK(false);
            }
        }
    }
    for (const ConfigField& field : monster_fields()) {
        GameConfig mutated = baseline;
        auto* base = reinterpret_cast<std::byte*>(&mutated.monster_kinds[0]) + field.offset;
        base[0] = std::byte{static_cast<std::uint8_t>(std::to_integer<std::uint8_t>(base[0]) ^ 0x5Au)};
        CHECK(mutated.hash() != baseline.hash());
    }
    baseline.ability_count = 1;
    for (const ConfigField& field : ability_fields()) {
        GameConfig mutated = baseline;
        auto* base = reinterpret_cast<std::byte*>(&mutated.abilities[0]) + field.offset;
        base[0] = std::byte{static_cast<std::uint8_t>(std::to_integer<std::uint8_t>(base[0]) ^ 0x5Au)};
        if (mutated.hash() == baseline.hash()) {
            std::printf("      ability field '%s' does not affect the hash\n", field.name);
            CHECK(false);
        }
    }
}

KEYUMI_TEST(every_shipped_mode_parses_cleanly_and_names_itself) {
    int modes = 0;
    for (const auto& entry : std::filesystem::directory_iterator(std::string(KEYUMI_SOURCE_DIR) + "/config/modes")) {
        if (entry.path().extension() != ".toml") continue;
        ++modes;
        GameConfig config;
        ConfigParseResult result;
        if (!config_load_file(entry.path().string(), config, result) || !result.ok) {
            std::printf("      %s:\n", entry.path().filename().c_str());
            print_errors(result);
            CHECK(false);
        }
        CHECK(!result.name.empty());
        CHECK(!result.description.empty());
    }
    CHECK(modes >= 12);
}

KEYUMI_TEST(values_past_what_the_simulation_is_built_for_are_refused) {
    GameConfig config;
    const GameConfig defaults;
    const auto result = config_apply_text(
        "[match]\n"
        "player_count = 50\n"                // 2: more seats than there are
        "explosion_radius = 0\n"             // 3: a burst's falloff is divided by it
        "[players]\n"
        "bow_max_ammo = 1000000000\n"        // 5: a death spills them one by one
        "arrow_speed = 1e300\n"              // 6: past Q16.16
        "sword_arc = 1e300\n"                // 7: past any count of steps
        "move_speed = -3\n"                  // 8
        "[ability.volley]\n"
        "count = 100000\n"                   // 10: a volley is one arrow at a time
        "[monster.pack]\n"
        "abilities = [\"volley\"]\n"
        "[[stages]]\n"
        "max_alive = 1000000000\n"           // 14
        "[[stages.waves]]\n"
        "spawns = [{ monster = \"pack\", count = 2000000000, interval = 2000000000, per_player = 2000000000 }]\n",
        config);
    print_errors(result);
    CHECK(!result.ok);
    CHECK_EQ(result.errors.size(), 11u);
    CHECK(reported(result, "line 2: player_count should be from 1 to 8"));
    CHECK(reported(result, "line 3: explosion_radius should be more than 0 and at most 128"));
    CHECK(reported(result, "line 5: bow_max_ammo should be from 0 to 128"));
    CHECK(reported(result, "line 6: arrow_speed should be from 0 to 1000"));
    CHECK(reported(result, "line 7: sword_arc should be from -360 to 360"));
    CHECK(reported(result, "line 8: move_speed should be from 0 to 1000"));
    CHECK(reported(result, "line 10: count should be from 0 to 128"));
    CHECK(reported(result, "line 14: max_alive should be a whole number from 0 to 10000"));
    CHECK(reported(result, "line 16: count should be a whole number from 0 to 10000"));
    CHECK(reported(result, "line 16: interval should be a whole number from 0 to 1000000"));
    // Bad values apply nothing, as any other bad value does.
    CHECK_EQ(config.player_count, defaults.player_count);
    CHECK_EQ(config.explosion_radius, defaults.explosion_radius);
    CHECK_EQ(config.players[0].bow_max_ammo, defaults.players[0].bow_max_ammo);
    CHECK_EQ(config.players[0].arrow_speed, defaults.players[0].arrow_speed);
    CHECK_EQ(config.players[0].sword_arc, defaults.players[0].sword_arc);
    CHECK_EQ(config.abilities[0].count, AbilityRules{}.count);
    CHECK_EQ(config.stages[0].max_alive, 0);
    CHECK_EQ(config.stages[0].entry_count, 0);
}

KEYUMI_TEST(a_config_edited_by_hand_is_checked_too) {
    std::vector<std::string> problems;
    CHECK(validate_config(GameConfig{}, problems));
    CHECK(problems.empty());

    GameConfig config;
    config.players[2].bow_max_ammo = 1'000'000'000;
    config.arena_half_width = fx_from_double(0.01);
    config.walls[0].half = Vec2(0, kFxOne);
    config.monster_kind_count = 1;
    config.stage_count = 1;
    config.stages[0].entry_count = 1;
    config.stages[0].entries[0] = StageEntry{0, 2'000'000'000, 0, 2'000'000'000, 0, -1, 2'000'000'000};
    CHECK(!validate_config(config, problems));
    for (const std::string& problem : problems) std::printf("      %s\n", problem.c_str());
    const auto says = [&](const std::string& words) {
        return std::any_of(problems.begin(), problems.end(),
                           [&](const std::string& problem) { return problem.find(words) != std::string::npos; });
    };
    CHECK(says("seat 3: bow_max_ammo is 1000000000, and should be from 0 to 128"));
    CHECK(says("arena_half_width is 0.01, and should be from 1 to 64"));
    CHECK(says("wall 1's half width is 0"));
    CHECK(says("stage 1 spawn 1's count is 2000000000"));
    CHECK(says("stage 1 spawn 1's interval is 2000000000"));
    // How many a spawn brings, worked out without overflowing.
    CHECK_EQ(config.stages[0].entry_total(config.stages[0].entries[0], kMaxPlayers), INT32_MAX);

    // A reader reports it too, whatever it reads into such a config.
    const auto result = config_apply_text("[players]\nmax_hp = 3\n", config);
    CHECK(!result.ok);
    CHECK(reported(result, "seat 3: bow_max_ammo"));
}

KEYUMI_TEST(rules_from_elsewhere_name_no_files) {
    const std::string root = scratch_dir();
    const std::string elsewhere = root + "/elsewhere.toml";
    write_text(elsewhere, "[players]\nmax_hp = 70\n");
    const GameConfig defaults;

    // Rules from this machine's files can include another file...
    GameConfig local;
    CHECK(config_apply_text("include = \"" + elsewhere + "\"\n", local).ok);
    CHECK_EQ(local.players[0].max_hp, 70);

    // ...but rules from another machine or a replay cannot, and the file is
    // never read.
    GameConfig included;
    const auto include = config_apply_text("include = \"" + elsewhere + "\"\n", included, ConfigSource::Untrusted);
    CHECK(!include.ok);
    CHECK(reported(include, "line 1: a ruleset from another machine or a replay cannot include files"));
    CHECK_EQ(included.players[0].max_hp, defaults.players[0].max_hp);

    // Nor name a map, wherever it would resolve...
    const std::string config_dir = std::string(KEYUMI_SOURCE_DIR) + "/config";
    GameConfig mapped;
    const auto map = config_apply_text("map = \"ledges\"\n", mapped, config_dir + "/modes", ConfigSource::Untrusted);
    CHECK(!map.ok);
    CHECK(reported(map, "line 1: a ruleset from another machine or a replay writes its level out as [level]"));
    CHECK_EQ(mapped.hash(), defaults.hash());

    // ...nor build its level on a base map.
    GameConfig based;
    const auto base = config_apply_text("[level.map]\nbase = \"" + config_dir + "/maps/ledges.toml\"\n"
                                        "[[level.walls]]\ncenter = [0, 0]\nhalf = [1, 1]\n",
                                        based, ConfigSource::Untrusted);
    CHECK(!base.ok);
    CHECK(reported(base, "line 2: a level from another machine or a replay is written out whole"));
    CHECK_EQ(based.wall_count, 1);
    CHECK_EQ(based.platform_count, 0);
}

KEYUMI_TEST(every_shipped_ruleset_reads_back_from_elsewhere_to_the_same_hash) {
    // A lobby sends config_to_text's output and a replay carries it, and both
    // read it as rules from elsewhere. That has to give back the identical
    // ruleset for every mode, every mission, and every map.
    const std::string config_dir = std::string(KEYUMI_SOURCE_DIR) + "/config";
    const auto trip = [](const std::string& name, const GameConfig& config) {
        GameConfig again;
        const ConfigParseResult result = config_apply_text(config_to_text(config), again, ConfigSource::Untrusted);
        if (result.ok && again.hash() == config.hash()) return true;
        std::printf("      %s:\n", name.c_str());
        print_errors(result);
        return false;
    };
    int files = 0;
    for (const char* folder : {"/modes", "/campaign"}) {
        for (const auto& entry : std::filesystem::directory_iterator(config_dir + folder)) {
            if (entry.path().extension() != ".toml") continue;
            ++files;
            GameConfig config;
            ConfigParseResult result;
            CHECK(config_load_file(entry.path().string(), config, result));
            CHECK(result.ok);
            CHECK(trip(entry.path().filename().string(), config));
        }
    }
    CHECK(files >= 35);
    for (const auto& entry : std::filesystem::directory_iterator(config_dir + "/maps")) {
        if (entry.path().extension() != ".toml") continue;
        GameConfig config;
        const ConfigParseResult result = config_apply_text(
            "include = \"ruleset.toml\"\nmap = \"" + entry.path().stem().string() + "\"\n", config, config_dir);
        CHECK(result.ok);
        CHECK(trip(entry.path().filename().string(), config));
    }
}

KEYUMI_TEST_MAIN("config")
