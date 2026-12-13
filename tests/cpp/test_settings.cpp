// The player's settings file: what the game writes reads back the same, a
// file an older build wrote still loads, and a bad file is reported and left
// alone rather than taken half-read.

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "replay_store.hpp"
#include "settings.hpp"
#include "test_harness.hpp"

using namespace keyumi;
using namespace keyumi::client;

namespace {

// A file of its own for each case and each run, so runs side by side never share one.
std::string temp_file(const char* name) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path() / ("keyumi_test_settings_" + std::to_string(stamp));
    std::filesystem::create_directories(folder);
    return (folder / name).string();
}

std::string write(const char* name, const std::string& text) {
    const std::string path = temp_file(name);
    std::ofstream(path, std::ios::binary) << text;
    return path;
}

void remove_folder(const std::string& path) {
    std::error_code ignored;
    std::filesystem::remove_all(std::filesystem::path(path).parent_path(), ignored);
}

bool same_keys(const KeyLayout& a, const KeyLayout& b) {
    return a.up == b.up && a.down == b.down && a.left == b.left && a.right == b.right && a.jump == b.jump &&
           a.dash == b.dash && a.swing == b.swing && a.shoot == b.shoot;
}

}  // namespace

KEYUMI_TEST(what_the_game_saves_it_reads_back) {
    Settings saved;
    saved.volume = 0.25f;
    saved.music_volume = 0.5f;
    saved.effects_volume = 0.75f;
    saved.width = 1600;
    saved.height = 900;
    saved.fullscreen = true;
    saved.ui_scale = 1.25f;
    saved.damage_numbers = false;
    saved.parry_marks = false;
    saved.screen_shake = false;
    saved.hit_pauses = false;
    saved.hit_flashes = false;
    saved.safe_colors = true;
    saved.seat_marks = true;
    saved.ghost = false;
    saved.name = "Robin \"the\" C:\\Archer";
    saved.looks[0] = PlayerLook{4, 11};
    saved.looks[2] = PlayerLook{0, 3};
    saved.recent_hosts = {"192.168.1.20", "keyumi.local:47821"};
    saved.last_mode = "coop_stages";
    saved.replay_budget_mb = 2048;
    saved.modes["duel"] = ModeMemory{"thornwood", 2, 5, "Swords only", "ladder:Champion", ""};
    saved.modes["campaign"] = ModeMemory{"", 0, 0, "", "", "05_crypt_of_imps"};
    std::swap(saved.mouse_keys.jump, saved.mouse_keys.dash);
    saved.arrow_keys.shoot = saved.mouse_keys.up;

    const std::string path = temp_file("settings.toml");
    std::string error;
    CHECK(save_settings(path, saved, error));
    CHECK(error.empty());

    Settings loaded;
    std::vector<std::string> problems;
    CHECK(load_settings(path, loaded, problems));
    CHECK(problems.empty());
    CHECK(loaded.volume == saved.volume);
    CHECK(loaded.music_volume == saved.music_volume);
    CHECK(loaded.effects_volume == saved.effects_volume);
    CHECK_EQ(loaded.width, 1600);
    CHECK_EQ(loaded.height, 900);
    CHECK(loaded.fullscreen);
    CHECK(loaded.ui_scale == saved.ui_scale);
    CHECK(!loaded.damage_numbers && !loaded.parry_marks && !loaded.screen_shake && !loaded.hit_pauses &&
          !loaded.hit_flashes && !loaded.ghost);
    CHECK(loaded.safe_colors && loaded.seat_marks);
    CHECK_EQ(loaded.name, saved.name);
    CHECK(loaded.looks == saved.looks);
    CHECK(loaded.recent_hosts == saved.recent_hosts);
    CHECK_EQ(loaded.last_mode, saved.last_mode);
    CHECK_EQ(loaded.replay_budget_mb, 2048);
    CHECK_EQ(loaded.modes.size(), std::size_t{2});
    CHECK_EQ(loaded.modes["duel"].arena, std::string("thornwood"));
    CHECK_EQ(loaded.modes["duel"].players, 2);
    CHECK_EQ(loaded.modes["duel"].goal, 5);
    CHECK_EQ(loaded.modes["duel"].variant, std::string("Swords only"));
    CHECK_EQ(loaded.modes["duel"].bots, std::string("ladder:Champion"));
    CHECK_EQ(loaded.modes["campaign"].mission, std::string("05_crypt_of_imps"));
    CHECK(same_keys(loaded.mouse_keys, saved.mouse_keys));
    CHECK(same_keys(loaded.arrow_keys, saved.arrow_keys));
    // Written again, it is the same file.
    CHECK_EQ(settings_text(loaded), settings_text(saved));
    remove_folder(path);
}

KEYUMI_TEST(a_file_an_older_build_wrote_still_loads) {
    // From before music and effects volumes, looks, the ghost, replay
    // budgets, per-mode memory, and key bindings: what it has is read, and
    // the rest stays at the defaults.
    const std::string path = write("old.toml",
                                   "volume = 0.40\n"
                                   "width = 1920\n"
                                   "height = 1080\n"
                                   "fullscreen = false\n"
                                   "damage_numbers = false\n"
                                   "name = \"Old Hand\"\n"
                                   "recent_hosts = [\"10.0.0.2\"]\n");
    Settings loaded;
    std::vector<std::string> problems;
    CHECK(load_settings(path, loaded, problems));
    CHECK(problems.empty());
    const Settings defaults;
    CHECK(loaded.volume == 0.40f);
    CHECK_EQ(loaded.width, 1920);
    CHECK(!loaded.damage_numbers);
    CHECK_EQ(loaded.name, std::string("Old Hand"));
    CHECK_EQ(loaded.recent_hosts.size(), std::size_t{1});
    CHECK(loaded.music_volume == defaults.music_volume);
    CHECK(loaded.ghost == defaults.ghost);
    CHECK_EQ(loaded.replay_budget_mb, defaults.replay_budget_mb);
    CHECK(loaded.modes.empty());
    CHECK(same_keys(loaded.mouse_keys, defaults.mouse_keys));
    CHECK(same_keys(loaded.arrow_keys, defaults.arrow_keys));
    remove_folder(path);
}

KEYUMI_TEST(no_file_is_the_defaults) {
    const std::string path = temp_file("missing.toml");
    Settings loaded;
    std::vector<std::string> problems;
    CHECK(load_settings(path, loaded, problems));
    CHECK(problems.empty());
    CHECK_EQ(loaded.width, Settings{}.width);
    remove_folder(path);
}

KEYUMI_TEST(values_out_of_range_are_clamped_and_strangers_reported) {
    const std::string path = write("odd.toml",
                                   "volume = 3.0\n"
                                   "width = 100\n"
                                   "ui_scale = 9\n"
                                   "replay_budget_mb = 2000\n"
                                   "sparkles = true\n"
                                   "looks = { \"1\" = [6, 1], \"2\" = [1, 2] }\n"
                                   "[keys.mouse]\n"
                                   "jump = \"NOT_A_KEY\"\n"
                                   "teleport = \"T\"\n"
                                   "dash = \"Q\"\n");
    Settings loaded;
    std::vector<std::string> problems;
    CHECK(load_settings(path, loaded, problems));
    CHECK(loaded.volume == 1.0f);
    CHECK_EQ(loaded.width, 640);
    CHECK(loaded.ui_scale == 2.0f);
    // Budgets snap to the ones the menu offers.
    CHECK_EQ(loaded.replay_budget_mb, snap_replay_budget(2000));
    // An outfit past the last is refused; the good seat is kept.
    CHECK(!loaded.looks[0].has_value());
    CHECK(loaded.looks[1] == (PlayerLook{0, 1}));
    // One problem each: the unknown setting, the bad look, the bad key, the unknown control.
    CHECK_EQ(problems.size(), std::size_t{4});
    CHECK_EQ(loaded.mouse_keys.jump, Settings{}.mouse_keys.jump);
    int q = 0;
    CHECK(parse_key("Q", q));
    CHECK_EQ(loaded.mouse_keys.dash, q);
    remove_folder(path);
}

KEYUMI_TEST(a_file_that_is_not_toml_is_left_alone) {
    const std::string path = write("broken.toml", "volume = = 0.5\n[keys\n");
    Settings loaded;
    std::vector<std::string> problems;
    CHECK(!load_settings(path, loaded, problems));
    CHECK(!problems.empty());
    remove_folder(path);
}

KEYUMI_TEST_MAIN("settings")
