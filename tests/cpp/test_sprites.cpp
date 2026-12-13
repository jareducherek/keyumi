// Sprite layouts and the poses chosen from game state: client code, but free
// of raylib, so it is tested here like the core.

#include <cstdio>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include "animation.hpp"
#include "kv_file.hpp"
#include "test_harness.hpp"
#include "keyumi/config_io.hpp"

using namespace keyumi;
using namespace keyumi::client;

namespace {

SpriteManifest parse(const std::string& text, std::vector<std::string>* warnings_out = nullptr) {
    std::vector<KvSection> sections;
    parse_kv_text(text, sections);
    SpriteManifest manifest;
    std::vector<std::string> warnings;
    parse_sprite_manifest(sections, manifest, warnings);
    if (warnings_out != nullptr) *warnings_out = warnings;
    return manifest;
}

angle_t degrees(int value) { return static_cast<angle_t>(value * 65536 / 360); }

const char* kSheet =
    "[player]\n"
    "facings = 8\n"
    "anim = idle row=0 frames=4 fps=6\n"
    "anim = run row=8 frames=6 fps=12\n"
    "anim = swing row=16 frames=5 phases=2,1,2\n"
    "anim = draw row=24 frames=4\n"
    "anim = fall row=32 frames=2 fps=8\n"
    "\n"
    "[grunt]\n"
    "sheet = art/grunt_v2.png\n"
    "frame = 96 80\n"
    "size = 2.5\n"
    "anchor = 0.5 0.75\n"
    "facings = 8\n"
    "mirror = 1\n"
    "anim = idle row=0 frames=2 fps=4\n"
    "anim = move row=5 frames=4 fps=8\n"
    "anim = claw row=10 frames=5 phases=2,1,2\n"
    "anim = melee row=15 frames=3\n";

GameConfig bestiary() {
    GameConfig config;
    const ConfigParseResult result =
        config_apply_text("include = \"monsters.toml\"\n", config, std::string(KEYUMI_SOURCE_DIR) + "/config");
    if (!result.ok) std::printf("      bestiary: %s\n", result.errors.front().c_str());
    return config;
}

int kind_index(const GameConfig& config, const char* name) {
    for (int kind = 0; kind < config.monster_kind_count; ++kind) {
        if (std::string(config.monster_kinds[kind].name) == name) return kind;
    }
    return -1;
}

// A PNG's size from its header, without decoding it.
bool png_size(const std::string& path, int& width, int& height) {
    std::ifstream file(path, std::ios::binary);
    unsigned char header[24] = {};
    if (!file.read(reinterpret_cast<char*>(header), sizeof(header))) return false;
    const auto big = [&](int at) { return (header[at] << 24) | (header[at + 1] << 16) | (header[at + 2] << 8) | header[at + 3]; };
    width = big(16);
    height = big(20);
    return header[1] == 'P' && header[2] == 'N' && header[3] == 'G';
}

}  // namespace

KEYUMI_TEST(a_manifest_reads_sections_and_defaults) {
    std::vector<std::string> warnings;
    const SpriteManifest manifest = parse(kSheet, &warnings);
    CHECK(warnings.empty());
    CHECK_EQ(manifest.sprites.size(), std::size_t{2});

    const SpriteSpec* player = manifest.find("player");
    CHECK(player != nullptr);
    CHECK_EQ(player->sheet, std::string("sprites/player.png"));
    CHECK(player->tint);  // the shared player sheet is tinted per seat
    CHECK_EQ(player->find("swing")->phases[1], 1);
    CHECK(player->find("jump") == nullptr);
    CHECK_EQ(manifest.player(3), player);

    const SpriteSpec* grunt = manifest.find("grunt");
    CHECK_EQ(grunt->sheet, std::string("art/grunt_v2.png"));
    CHECK_EQ(grunt->frame_width, 96);
    CHECK_EQ(grunt->frame_height, 80);
    CHECK(!grunt->tint);
    CHECK(grunt->mirror);
    CHECK_EQ(grunt->rows_per_anim(), 5);
    CHECK_EQ(grunt->needed_width(), 5 * 96);
    CHECK_EQ(grunt->needed_height(), 20 * 80);
}

KEYUMI_TEST(a_sheet_can_have_an_untinted_detail_sheet) {
    const SpriteManifest manifest = parse(
        "[player]\nsheet = sprites/player.png\ndetail = sprites/player_detail.png\ntint = 1\n"
        "anim = idle row=0 frames=1\n[grunt]\nanim = idle row=0 frames=1\n");
    CHECK_EQ(manifest.find("player")->detail, std::string("sprites/player_detail.png"));
    CHECK(manifest.find("player")->tint);
    CHECK(manifest.find("grunt")->detail.empty());
}

KEYUMI_TEST(a_seat_can_have_its_own_sheet) {
    const SpriteManifest manifest = parse("[player]\nanim = idle row=0 frames=1\n[player 2]\nanim = idle row=0 frames=1\n");
    CHECK_EQ(manifest.player(0)->name, std::string("player"));
    CHECK_EQ(manifest.player(1)->name, std::string("player 2"));
    CHECK_EQ(manifest.player(1)->sheet, std::string("sprites/player_2.png"));
    CHECK(!manifest.player(1)->tint);
}

KEYUMI_TEST(a_seat_wears_its_outfit_and_a_rival_its_mask) {
    const SpriteManifest manifest = parse(
        "[player]\nanim = idle row=0 frames=1\n"
        "[player kit=2]\nanim = idle row=0 frames=1\n"
        "[rival]\nanim = idle row=0 frames=1\n"
        "[player_blade kit=2]\nanim = idle row=0 frames=1\n"
        "[player 3]\nanim = idle row=0 frames=1\n");
    CHECK_EQ(manifest.player(0, 2)->name, std::string("player kit=2"));
    CHECK_EQ(manifest.player(0, 4)->name, std::string("player"));  // an outfit with no sheet wears the first
    CHECK_EQ(manifest.player(0, 2, true)->name, std::string("rival"));  // a rival stays masked before its outfit
    CHECK_EQ(manifest.player(0, 2, false, true)->name, std::string("player_blade kit=2"));
    CHECK_EQ(manifest.player(0, 1, false, true)->name, std::string("player"));
    CHECK_EQ(manifest.player(2, 2, true)->name, std::string("player 3"));  // a seat's own sheet wins
    CHECK(manifest.find("player kit=2")->tint);  // every outfit's cloth is tinted
    CHECK(manifest.find("rival")->tint);
    CHECK(!manifest.find("player 3")->tint);
}

KEYUMI_TEST(an_animation_can_keep_fewer_facings_than_its_sheet) {
    std::vector<std::string> warnings;
    const SpriteManifest manifest = parse(
        "[bat]\nfacings = 8\nmirror = 1\nnocked = sprites/bat_arrow.png\n"
        "anim = idle row=0 frames=4 facings=2\n"
        "anim = bite row=1 frames=7\n"
        "anim = dead row=6 frames=6 loop=0 facings=2 stride=0.5\n"
        "anim = hurt row=7 frames=2 facings=3\n",
        &warnings);
    CHECK_EQ(warnings.size(), std::size_t{1});  // three facings is not a choice
    const SpriteSpec& bat = *manifest.find("bat");
    CHECK_EQ(bat.nocked, std::string("sprites/bat_arrow.png"));
    const AnimSpec& idle = *bat.find("idle");
    CHECK_EQ(bat.rows_for(idle), 1);
    CHECK_EQ(bat.rows_for(*bat.find("bite")), 5);
    CHECK_EQ(bat.needed_height(), 7 * 64);
    CHECK(bat.find("dead")->stride > 0.4f);
    // One row in all, flipped exactly when the sheet's own facings flip, so
    // it turns with the rest of the sheet.
    for (int f = 0; f < 8; ++f) {
        const FacingCell one = facing_cell(bat, idle, degrees(f * 45));
        CHECK_EQ(one.row, 0);
        CHECK_EQ(one.flip, facing_cell(bat, degrees(f * 45)).flip);
    }
    CHECK_EQ(facing_cell(bat, *bat.find("bite"), degrees(90)).row, 2);

    const SpriteManifest too_many = parse("[grunt]\nfacings = 2\nanim = idle row=0 frames=1 facings=8\n", &warnings);
    CHECK_EQ(too_many.find("grunt")->find("idle")->facings, 0);
}

KEYUMI_TEST(a_stride_steps_frames_by_the_ground_covered) {
    AnimSpec run;
    run.frames = 6;
    run.stride = 0.5f;
    CHECK_EQ(stride_frame(run, 0), 0);
    CHECK_EQ(stride_frame(run, fx_from_double(0.75)), 1);
    CHECK_EQ(stride_frame(run, fx_from_double(3.0)), 0);  // six strides is the whole loop
    CHECK_EQ(stride_frame(run, fx_from_double(-0.25)), 5);  // and it runs on backward past zero
    CHECK_EQ(stride_frame(run, fx_from_double(-3.25)), 5);
    run.stride = 0.0f;
    CHECK_EQ(stride_frame(run, fx_from_double(2.0)), 0);
}

KEYUMI_TEST(a_shot_slide_jump_and_fall_follow_the_body) {
    const SpriteManifest manifest = parse(
        "[player]\nfacings = 8\nmirror = 1\n"
        "anim = idle row=0 frames=4 fps=6\n"
        "anim = run row=5 frames=6 fps=12 stride=0.5\n"
        "anim = jump row=10 frames=2 fps=8\n"
        "anim = fall row=15 frames=3 fps=10\n"
        "anim = slide row=20 frames=2 fps=6 facings=2\n"
        "anim = shoot row=21 frames=4\n"
        "anim = shoot_air row=26 frames=4\n"
        "anim = dead row=31 frames=6 loop=0 facings=2\n");
    const SpriteSpec& sheet = *manifest.find("player");
    GameConfig config;
    config.gravity_player = fx_from_int(30);
    const World world = world_from_config(config);
    const PlayerRules& rules = config.player(0);

    PlayerState player;
    player.alive = 1;
    player.grounded = 1;
    player.aim = degrees(30);
    // The bow's cooldown carries the shot from its release to the next arrow.
    player.bow_timer = rules.bow_cooldown;
    Pose pose = player_pose(sheet, player, rules, world, 0);
    CHECK_EQ(pose.anim->name, std::string("shoot"));
    CHECK_EQ(pose.frame, 0);
    player.bow_timer = 1;
    CHECK_EQ(player_pose(sheet, player, rules, world, 0).frame, 3);
    player.grounded = 0;
    player.velocity = Vec2(0, fx_from_int(-3));
    CHECK_EQ(player_pose(sheet, player, rules, world, 0).anim->name, std::string("shoot_air"));
    player.bow_timer = 0;

    // Rising: from the take-off to the top as it slows.
    player.velocity = Vec2(0, rules.jump_speed);
    pose = player_pose(sheet, player, rules, world, 0);
    CHECK_EQ(pose.anim->name, std::string("jump"));
    CHECK_EQ(pose.frame, 0);
    player.velocity = Vec2(0, fx_from_int(1));
    CHECK_EQ(player_pose(sheet, player, rules, world, 0).frame, 1);
    // Falling: the top first, then the flutter.
    player.velocity = Vec2(0, fx_from_int(-1));
    CHECK_EQ(player_pose(sheet, player, rules, world, 0).frame, 0);
    player.velocity = Vec2(0, fx_from_int(-20));
    for (std::uint32_t tick = 0; tick < 60; tick += 7) CHECK(player_pose(sheet, player, rules, world, tick).frame >= 1);

    // Sliding down a wall on the left faces it, whatever the aim.
    player.velocity = Vec2(0, fx_from_int(-2));
    player.wall_side = -1;
    pose = player_pose(sheet, player, rules, world, 0);
    CHECK_EQ(pose.anim->name, std::string("slide"));
    CHECK(facing_cell(sheet, *pose.anim, pose.facing).flip);
    player.wall_side = 1;
    CHECK(!facing_cell(sheet, *pose.anim, player_pose(sheet, player, rules, world, 0).facing).flip);
    player.wall_side = 0;

    // Running steps by the ground covered, not the clock.
    player.grounded = 1;
    player.velocity = vec_from_angle(0, rules.move_speed);
    player.position = Vec2(fx_from_double(0.75), 0);
    CHECK_EQ(player_pose(sheet, player, rules, world, 0).frame, 1);
    CHECK_EQ(player_pose(sheet, player, rules, world, 37).frame, 1);

    // Down over the fall, then still; unseen, already still.
    player.alive = 0;
    CHECK_EQ(player_pose(sheet, player, rules, world, 0, 0).frame, 0);
    CHECK_EQ(player_pose(sheet, player, rules, world, 0, kPlayerFallTicks / 2).frame, 3);
    CHECK_EQ(player_pose(sheet, player, rules, world, 0, kPlayerFallTicks * 3).frame, 5);
    CHECK_EQ(player_pose(sheet, player, rules, world, 0).frame, 5);
}

KEYUMI_TEST(mistakes_are_reported_and_skipped) {
    std::vector<std::string> warnings;
    const SpriteManifest manifest = parse(
        "[grunt]\n"
        "facings = 3\n"
        "colour = red\n"
        "anim = claw row=0 frames=4 phases=2,1,2\n"
        "anim = idle row=0 frames=2 speed=3\n"
        "anim = move row=0 frames=2\n"
        "anim = move row=5 frames=2\n",
        &warnings);
    CHECK_EQ(warnings.size(), std::size_t{5});
    const SpriteSpec* grunt = manifest.find("grunt");
    CHECK_EQ(grunt->facings, 8);  // a rejected value leaves the default
    CHECK(grunt->find("claw") == nullptr);
    CHECK(grunt->find("idle") == nullptr);
    CHECK_EQ(grunt->find("move")->row, 0);
}

KEYUMI_TEST(a_manifest_without_sections_loads_nothing) {
    std::vector<std::string> warnings;
    const SpriteManifest manifest = parse("frame_width = 64\nframe_height = 64\nswing_frames = 3\nrun_fps = 10\n", &warnings);
    CHECK_EQ(warnings.size(), std::size_t{1});
    CHECK(manifest.find("player") == nullptr);
}

KEYUMI_TEST(facings_pick_the_nearest_stored_row) {
    SpriteSpec eight;
    eight.facings = 8;
    for (int f = 0; f < 8; ++f) {
        CHECK_EQ(facing_cell(eight, degrees(f * 45)).row, f);
        CHECK_EQ(facing_cell(eight, degrees(f * 45 + 20)).row, f);
        CHECK(!facing_cell(eight, degrees(f * 45)).flip);
    }
    CHECK_EQ(facing_cell(eight, degrees(350)).row, 0);

    // Mirrored, eight facings store E NE N S SE; the left half is flipped.
    SpriteSpec mirrored = eight;
    mirrored.mirror = true;
    const int rows[8] = {0, 1, 2, 1, 0, 4, 3, 4};
    const bool flips[8] = {false, false, false, true, true, true, false, false};
    for (int f = 0; f < 8; ++f) {
        const FacingCell cell = facing_cell(mirrored, degrees(f * 45));
        CHECK_EQ(cell.row, rows[f]);
        CHECK_EQ(cell.flip, flips[f]);
    }
    for (int row = 0; row < mirrored.rows_per_anim(); ++row) {
        CHECK_EQ(facing_cell(mirrored, facing_angle(mirrored, row)).row, row);
    }

    // Side view: one row, facing right, flipped to face left.
    SpriteSpec side;
    side.facings = 2;
    side.mirror = true;
    CHECK_EQ(side.rows_per_anim(), 1);
    CHECK(!facing_cell(side, degrees(30)).flip);
    CHECK(facing_cell(side, degrees(150)).flip);
    CHECK_EQ(facing_cell(side, degrees(150)).row, 0);

    SpriteSpec one;
    one.facings = 1;
    CHECK_EQ(facing_cell(one, degrees(200)).row, 0);
    CHECK(!facing_cell(one, degrees(200)).flip);
}

KEYUMI_TEST(a_swing_shows_its_blow_exactly_while_it_can_land) {
    AnimSpec swing;
    swing.frames = 5;
    swing.phases[0] = 2;
    swing.phases[1] = 1;
    swing.phases[2] = 2;
    // However the ruleset times the phases, every active tick shows the
    // strike frame and no other tick does.
    for (const int startup : {3, 5, 20}) {
        const std::int32_t lengths[3] = {startup, 6, 10};
        for (int t = 0; t < startup; ++t) {
            const int frame = phased_frame(swing, lengths, 0, t);
            CHECK(frame == 0 || frame == 1);
        }
        CHECK_EQ(phased_frame(swing, lengths, 0, 0), 0);
        CHECK_EQ(phased_frame(swing, lengths, 0, startup - 1), startup > 1 ? 1 : 0);
        for (int t = 0; t < 6; ++t) CHECK_EQ(phased_frame(swing, lengths, 1, t), 2);
        CHECK_EQ(phased_frame(swing, lengths, 2, 0), 3);
        CHECK_EQ(phased_frame(swing, lengths, 2, 9), 4);
    }

    // Without phases the frames spread over the whole duration.
    AnimSpec even;
    even.frames = 4;
    const std::int32_t lengths[3] = {4, 4, 8};
    CHECK_EQ(phased_frame(even, lengths, 0, 0), 0);
    CHECK_EQ(phased_frame(even, lengths, 1, 0), 1);
    CHECK_EQ(phased_frame(even, lengths, 2, 0), 2);
    CHECK_EQ(phased_frame(even, lengths, 2, 7), 3);

    // A phase given no frames holds the last frame before it.
    AnimSpec held = swing;
    held.frames = 3;
    held.phases[0] = 2;
    held.phases[1] = 1;
    held.phases[2] = 0;
    CHECK_EQ(phased_frame(held, lengths, 2, 5), 2);
}

KEYUMI_TEST(clock_animations_loop_or_hold) {
    AnimSpec run;
    run.frames = 6;
    run.fps = 12.0f;
    CHECK_EQ(clock_frame(run, 0), 0);
    CHECK_EQ(clock_frame(run, 5), 1);   // 12 fps is a frame every 5 ticks
    CHECK_EQ(clock_frame(run, 30), 0);  // and six of them is half a second
    run.loop = false;
    CHECK_EQ(clock_frame(run, 30), 5);
}

KEYUMI_TEST(a_player_shows_what_it_is_doing) {
    const SpriteManifest manifest = parse(kSheet);
    const SpriteSpec& sheet = *manifest.find("player");
    GameConfig config;
    const PlayerRules& rules = config.player(0);

    PlayerState player;
    player.alive = 1;
    player.grounded = 1;
    player.aim = degrees(90);
    Pose pose = player_pose(sheet, player, rules, world_from_config(config), 0);
    CHECK_EQ(pose.anim->name, std::string("idle"));
    CHECK_EQ(pose.facing, degrees(90));

    player.velocity = vec_from_angle(0, rules.move_speed);
    CHECK_EQ(player_pose(sheet, player, rules, world_from_config(config), 0).anim->name, std::string("run"));

    // A swing faces where it was committed, not the live aim, and its
    // strike frame lines up with the ticks the blade is live.
    player.sword_phase = SwordPhase::Active;
    player.sword_timer = rules.sword_active;
    player.sword_aim = degrees(180);
    pose = player_pose(sheet, player, rules, world_from_config(config), 0);
    CHECK_EQ(pose.anim->name, std::string("swing"));
    CHECK_EQ(pose.frame, 2);
    CHECK_EQ(pose.facing, degrees(180));
    player.sword_phase = SwordPhase::Idle;

    // Off the ground under gravity: a sheet with only `fall` uses it rising too.
    config.gravity_player = fx_from_int(30);
    player.grounded = 0;
    player.velocity = Vec2(0, fx_from_int(5));
    pose = player_pose(sheet, player, rules, world_from_config(config), 0);
    CHECK_EQ(pose.wanted, std::string_view("jump"));
    CHECK_EQ(pose.anim->name, std::string("fall"));
    // Without gravity nobody is ever in the air.
    config.gravity_player = 0;
    CHECK_EQ(player_pose(sheet, player, rules, world_from_config(config), 0).anim->name, std::string("run"));

    // No dash and no dead in this sheet: a dash runs, and death draws a shape.
    player.dash_timer = 3;
    CHECK_EQ(player_pose(sheet, player, rules, world_from_config(config), 0).anim->name, std::string("run"));
    player.dash_timer = 0;
    player.alive = 0;
    CHECK(player_pose(sheet, player, rules, world_from_config(config), 0).anim == nullptr);
}

KEYUMI_TEST(a_monster_shows_its_abilities_by_name_then_by_type) {
    const GameConfig config = bestiary();
    const SpriteManifest manifest = parse(kSheet);
    const SpriteSpec& sheet = *manifest.find("grunt");

    Monster grunt;
    grunt.active = 1;
    grunt.kind = static_cast<std::uint8_t>(kind_index(config, "grunt"));
    grunt.grounded = 1;
    CHECK_EQ(monster_pose(sheet, grunt, config, world_from_config(config), 0).anim->name, std::string("idle"));
    grunt.velocity = vec_from_angle(0, config.monster_kinds[grunt.kind].move_speed);
    CHECK_EQ(monster_pose(sheet, grunt, config, world_from_config(config), 0).anim->name, std::string("move"));

    const MonsterRules& kind = config.monster_kinds[grunt.kind];
    const AbilityRules& claw = config.ability_of(kind, 0);
    grunt.ability = 1;
    grunt.phase = MonsterPhase::Active;
    grunt.timer = claw.active;
    Pose pose = monster_pose(sheet, grunt, config, world_from_config(config), 0);
    CHECK_EQ(pose.anim->name, std::string("claw"));
    CHECK_EQ(pose.frame, 2);

    // A brute's cleave is melee too, so a sheet without `cleave` uses `melee`;
    // its ground slam has neither, and the body keeps doing what it was.
    Monster brute = grunt;
    brute.kind = static_cast<std::uint8_t>(kind_index(config, "brute"));
    const MonsterRules& brute_kind = config.monster_kinds[brute.kind];
    brute.ability = 1;
    brute.phase = MonsterPhase::Startup;
    brute.timer = config.ability_of(brute_kind, 0).startup;
    CHECK_EQ(monster_pose(sheet, brute, config, world_from_config(config), 0).anim->name, std::string("melee"));
    brute.ability = 2;
    brute.velocity = Vec2();
    CHECK_EQ(monster_pose(sheet, brute, config, world_from_config(config), 0).anim->name, std::string("idle"));
}

KEYUMI_TEST(a_staggered_monster_looks_hurt_and_a_fallen_one_falls) {
    const GameConfig config = bestiary();
    const SpriteManifest manifest = parse(kSheet);
    const SpriteSpec& sheet = *manifest.find("grunt");
    Monster grunt;
    grunt.active = 1;
    grunt.hp = 1;
    grunt.kind = static_cast<std::uint8_t>(kind_index(config, "grunt"));
    grunt.grounded = 1;
    grunt.ability = 1;
    grunt.phase = MonsterPhase::Startup;
    grunt.timer = 5;
    grunt.stun = 10;
    // Hurt before what it was doing; this sheet has no hurt, so idle.
    Pose pose = monster_pose(sheet, grunt, config, world_from_config(config), 0);
    CHECK_EQ(pose.wanted, std::string("hurt"));
    CHECK_EQ(pose.anim->name, std::string("idle"));

    const Pose fallen = monster_dead_pose(sheet, 0, 10);
    CHECK_EQ(fallen.wanted, std::string("dead"));
    CHECK(fallen.anim != nullptr);

    bool listed_hurt = false;
    bool listed_dead = false;
    for (const WantedAnim& wanted : monster_anims(config.monster_kinds[grunt.kind], config)) {
        listed_hurt = listed_hurt || wanted.name == "hurt";
        listed_dead = listed_dead || wanted.name == "dead";
    }
    CHECK(listed_hurt);
    CHECK(listed_dead);
}

KEYUMI_TEST(the_shipped_sprites_match_the_bestiary_and_their_sheets) {
    const std::string assets = std::string(KEYUMI_SOURCE_DIR) + "/assets";
    std::vector<KvSection> sections;
    CHECK(read_kv_file(assets + "/sprites.txt", sections));
    SpriteManifest manifest;
    std::vector<std::string> warnings;
    parse_sprite_manifest(sections, manifest, warnings);
    for (const std::string& warning : warnings) std::printf("      %s\n", warning.c_str());
    CHECK(warnings.empty());

    const GameConfig config = bestiary();
    // Every kind has a sheet, and every animation a sheet lists is one the
    // game can ask for, so a misspelled name cannot sit there unused.
    for (int kind = 0; kind < config.monster_kind_count; ++kind) {
        const SpriteSpec* sprite = manifest.find(config.monster_kinds[kind].name);
        if (sprite == nullptr) {
            std::printf("      no [%s] in sprites.txt\n", config.monster_kinds[kind].name);
            CHECK(false);
            continue;
        }
        std::set<std::string> asked;
        for (const WantedAnim& wanted : monster_anims(config.monster_kinds[kind], config)) {
            asked.insert(wanted.name);
            asked.insert(wanted.fallbacks.begin(), wanted.fallbacks.end());
        }
        for (const AnimSpec& anim : sprite->anims) {
            if (asked.count(anim.name) == 0) {
                std::printf("      [%s] anim %s is never asked for\n", sprite->name.c_str(), anim.name.c_str());
                CHECK(false);
            }
        }
    }
    // Every outfit, its rival, and its bow-less sheet has every animation a
    // player can ask for.
    for (int kit = 0; kit < 5; ++kit) {
        const std::string suffix = kit > 0 ? " kit=" + std::to_string(kit) : std::string();
        for (const std::string stem : {"player", "rival", "player_blade"}) {
            const SpriteSpec* outfit = manifest.find(stem + suffix);
            if (outfit == nullptr) {
                std::printf("      no [%s%s] in sprites.txt\n", stem.c_str(), suffix.c_str());
                CHECK(false);
                continue;
            }
            for (const WantedAnim& wanted : player_anims()) CHECK(outfit->find(wanted.name) != nullptr);
            CHECK(outfit->tint);
        }
    }

    for (const SpriteSpec& sprite : manifest.sprites) {
        for (const std::string& path : {sprite.sheet, sprite.detail, sprite.nocked}) {
            if (path.empty()) continue;
            int width = 0;
            int height = 0;
            if (!png_size(assets + "/" + path, width, height)) {
                std::printf("      %s is not a readable PNG\n", path.c_str());
                CHECK(false);
                continue;
            }
            CHECK(width >= sprite.needed_width());
            CHECK(height >= sprite.needed_height());
        }
    }
}

KEYUMI_TEST_MAIN("sprites")
