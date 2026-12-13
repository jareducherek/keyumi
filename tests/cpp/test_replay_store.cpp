// The replays folder: kept within its budget by removing the oldest replays
// first, never a kept or starred one, with what it uses counted, the shared
// rulesets included.

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>

#include "keyumi/replay.hpp"
#include "replay_store.hpp"
#include "test_harness.hpp"

using namespace keyumi::client;
namespace fs = std::filesystem;

namespace {

fs::path fresh_folder(const char* name) {
    const fs::path folder = fs::temp_directory_path() / name;
    fs::remove_all(folder);
    fs::create_directories(folder / "rules");
    return folder;
}

// A replay of `bytes` written `age` seconds ago.
void write_replay(const fs::path& folder, const std::string& name, std::size_t bytes, int age) {
    std::ofstream(folder / name, std::ios::binary) << std::string(bytes, 'x');
    fs::last_write_time(folder / name, fs::file_time_type::clock::now() - std::chrono::seconds(age));
}

}  // namespace

KEYUMI_TEST(the_oldest_replays_go_first_and_kept_ones_stay) {
    const fs::path folder = fresh_folder("keyumi_replay_budget");
    write_replay(folder, "a.kreplay", 1000, 400);
    write_replay(folder, "b.kreplay", 1000, 300);
    write_replay(folder, "c.kreplay", 1000, 200);
    write_replay(folder, "d.kreplay", 1000, 100);
    std::ofstream(folder / "rules" / "0001.toml") << std::string(500, 'r');
    std::ofstream(folder / "notes.txt") << "not a replay";

    const ReplayUsage before = replay_usage(folder.string());
    CHECK_EQ(before.replays, 4);
    CHECK_EQ(before.bytes, std::uintmax_t{4500});

    // Within 2600 bytes, the oldest go but the kept one stays: a is kept,
    // so b and c go, d is newest.
    CHECK_EQ(enforce_replay_budget(folder.string(), 2600, {"a.kreplay"}), 2);
    CHECK(fs::exists(folder / "a.kreplay"));
    CHECK(!fs::exists(folder / "b.kreplay"));
    CHECK(!fs::exists(folder / "c.kreplay"));
    CHECK(fs::exists(folder / "d.kreplay"));
    CHECK(fs::exists(folder / "notes.txt"));
    // Within the budget already: nothing more goes.
    CHECK_EQ(enforce_replay_budget(folder.string(), 2600, {"a.kreplay"}), 0);
    fs::remove_all(folder);
}

KEYUMI_TEST(a_starred_replay_is_kept_by_name) {
    const fs::path folder = fresh_folder("keyumi_replay_stars");
    std::string error;
    CHECK(star_replay(folder.string(), "run.kreplay", true, error));
    CHECK(star_replay(folder.string(), "other.kreplay", true, error));
    CHECK(star_replay(folder.string(), "other.kreplay", false, error));
    const auto starred = starred_replays(folder.string());
    CHECK_EQ(starred.size(), std::size_t{1});
    CHECK(starred.count("run.kreplay") == 1);
    fs::remove_all(folder);
}

KEYUMI_TEST(budgets_snap_to_those_offered_and_sizes_read_plainly) {
    CHECK_EQ(snap_replay_budget(100), 250);
    CHECK_EQ(snap_replay_budget(9000), 3072);
    CHECK_EQ(snap_replay_budget(1000), 1024);
    CHECK_EQ(format_bytes(1536), std::string("2 KB"));
    CHECK_EQ(format_bytes(12u * 1024 * 1024), std::string("12 MB"));
    CHECK_EQ(format_bytes(1536u * 1024 * 1024), std::string("1.5 GB"));
}

KEYUMI_TEST(two_saves_in_one_second_get_names_of_their_own) {
    const fs::path folder = fresh_folder("keyumi_replay_names");
    const std::string stem = "20261119-101500-trial_pillars";
    const std::string first = claim_replay_path(folder.string(), stem);
    const std::string second = claim_replay_path(folder.string(), stem);
    const std::string third = claim_replay_path(folder.string(), stem);
    CHECK_EQ(fs::path(first).filename().string(), stem + ".kreplay");
    CHECK_EQ(fs::path(second).filename().string(), stem + "-2.kreplay");
    CHECK_EQ(fs::path(third).filename().string(), stem + "-3.kreplay");

    // A replay saved to a claimed name takes its place.
    std::string error;
    CHECK(keyumi::save_replay(second, keyumi::Replay{}, error));
    CHECK(fs::file_size(second) > 0);
    CHECK_EQ(fs::file_size(first), std::uintmax_t{0});

    // The browser reads the mode and the copy back off the name.
    int copy = 0;
    CHECK_EQ(replay_copy_of(stem + "-3", copy), stem);
    CHECK_EQ(copy, 3);
    CHECK_EQ(replay_copy_of(stem, copy), stem);
    CHECK_EQ(copy, 1);
    CHECK_EQ(replay_copy_of("20261119-101500-brawl8", copy), std::string("20261119-101500-brawl8"));
    CHECK_EQ(replay_copy_of("x-1", copy), std::string("x-1"));
    CHECK_EQ(replay_copy_of("x-02", copy), std::string("x-02"));
    CHECK_EQ(replay_copy_of("x-", copy), std::string("x-"));

    // A folder that cannot be written gives no name at all.
    std::ofstream(folder / "blocked") << "a file, not a folder";
    CHECK(claim_replay_path((folder / "blocked").string(), stem).empty());
    fs::remove_all(folder);
}

KEYUMI_TEST(starring_rewrites_kept_txt_whole) {
    const fs::path folder = fresh_folder("keyumi_replay_stars");
    std::string error;
    CHECK(star_replay(folder.string(), "a.kreplay", true, error));
    CHECK(star_replay(folder.string(), "b.kreplay", true, error));
    CHECK(star_replay(folder.string(), "a.kreplay", false, error));
    const std::set<std::string> starred = starred_replays(folder.string());
    CHECK_EQ(starred.size(), std::size_t{1});
    CHECK(starred.count("b.kreplay") == 1);
    // The folder holds kept.txt and rules/, and nothing written on the way.
    CHECK_EQ(std::distance(fs::directory_iterator(folder), fs::directory_iterator{}), 2);
    fs::remove_all(folder);
}

KEYUMI_TEST_MAIN("replay_store")
