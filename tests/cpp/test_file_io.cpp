// Writing the player's files: a write replaces the file whole and leaves no
// temporary file behind, whether it works or not; a backup keeps the copy
// before; a link is written through; an append adds exactly what it was
// given; and a name can be claimed only once.

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "keyumi/file_io.hpp"
#include "test_harness.hpp"

using namespace keyumi;
namespace fs = std::filesystem;

namespace {

fs::path fresh_folder(const char* name) {
    const fs::path folder = fs::temp_directory_path() / name;
    fs::remove_all(folder);
    fs::create_directories(folder);
    return folder;
}

std::string contents_of(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

int files_in(const fs::path& folder) {
    return static_cast<int>(std::distance(fs::directory_iterator(folder), fs::directory_iterator{}));
}

}  // namespace

KEYUMI_TEST(a_write_replaces_the_file_whole_and_leaves_nothing_beside_it) {
    const fs::path folder = fresh_folder("keyumi_file_io_replace");
    const std::string path = (folder / "settings.toml").string();
    std::string error;
    CHECK(write_file_atomically(path, "volume = 0.7\nwidth = 1280\n", error));
    CHECK_EQ(contents_of(path), std::string("volume = 0.7\nwidth = 1280\n"));
    // Shorter than before, so a write in place would leave the old end.
    CHECK(write_file_atomically(path, "volume = 1\n", error));
    CHECK_EQ(contents_of(path), std::string("volume = 1\n"));
    CHECK_EQ(files_in(folder), 1);

    // Its directory is made for it.
    const std::string deeper = (folder / "a" / "b" / "kept.txt").string();
    CHECK(write_file_atomically(deeper, std::string("x\0y", 3), error));
    CHECK_EQ(contents_of(deeper), std::string("x\0y", 3));
    fs::remove_all(folder);
}

KEYUMI_TEST(a_write_that_fails_says_why_and_leaves_no_temporary_file) {
    const fs::path folder = fresh_folder("keyumi_file_io_fail");
    // A directory where the file should be: the rename cannot replace it.
    fs::create_directories(folder / "progress.toml");
    std::string error;
    CHECK(!write_file_atomically((folder / "progress.toml").string(), "cleared = true\n", error));
    CHECK(error.find("progress.toml") != std::string::npos);
    CHECK(fs::is_directory(folder / "progress.toml"));
    CHECK_EQ(files_in(folder), 1);

    // A file where its directory should be: nothing can be made at all.
    std::ofstream(folder / "blocked") << "a file";
    error.clear();
    CHECK(!write_file_atomically((folder / "blocked" / "settings.toml").string(), "x", error));
    CHECK(!error.empty());
    CHECK_EQ(files_in(folder), 2);
    fs::remove_all(folder);
}

KEYUMI_TEST(a_backup_keeps_the_copy_before_the_last_change) {
    const fs::path folder = fresh_folder("keyumi_file_io_backup");
    const std::string path = (folder / "campaign.toml").string();
    std::string error;
    CHECK(write_file_atomically(path, "first\n", error, KeepBackup::Yes));
    CHECK(!fs::exists(path + ".bak"));
    CHECK(write_file_atomically(path, "second\n", error, KeepBackup::Yes));
    CHECK_EQ(contents_of(path), std::string("second\n"));
    CHECK_EQ(contents_of(path + ".bak"), std::string("first\n"));
    // The same again changes nothing, so the backup is still the copy that differed.
    CHECK(write_file_atomically(path, "second\n", error, KeepBackup::Yes));
    CHECK_EQ(contents_of(path + ".bak"), std::string("first\n"));
    CHECK_EQ(files_in(folder), 2);
    fs::remove_all(folder);
}

KEYUMI_TEST(a_link_is_written_through_and_stays_a_link) {
    const fs::path folder = fresh_folder("keyumi_file_io_link");
    std::ofstream(folder / "kept.toml", std::ios::binary) << "old\n";
    std::error_code unsupported;
    fs::create_symlink(folder / "kept.toml", folder / "settings.toml", unsupported);
    if (unsupported) return;  // a file system without links
    std::string error;
    CHECK(write_file_atomically((folder / "settings.toml").string(), "new\n", error, KeepBackup::Yes));
    CHECK(fs::is_symlink(folder / "settings.toml"));
    CHECK_EQ(contents_of(folder / "kept.toml"), std::string("new\n"));
    CHECK_EQ(contents_of(folder / "kept.toml.bak"), std::string("old\n"));
    fs::remove_all(folder);
}

KEYUMI_TEST(an_append_adds_exactly_what_it_was_given) {
    const fs::path folder = fresh_folder("keyumi_file_io_append");
    const std::string path = (folder / "logs" / "runs.toml").string();
    std::string error;
    CHECK(append_to_file(path, "# header\n\n[[runs]]\nticks = 1\n", error));
    CHECK(append_to_file(path, "\n[[runs]]\nticks = 2\n", error));
    CHECK_EQ(contents_of(path), std::string("# header\n\n[[runs]]\nticks = 1\n\n[[runs]]\nticks = 2\n"));
    CHECK(!append_to_file((folder / "logs").string(), "x", error));
    CHECK(!error.empty());
    fs::remove_all(folder);
}

KEYUMI_TEST(a_name_is_claimed_once) {
    const fs::path folder = fresh_folder("keyumi_file_io_claim");
    const std::string path = (folder / "replays" / "a.kreplay").string();
    CHECK(create_file_exclusively(path));
    CHECK(!create_file_exclusively(path));
    CHECK_EQ(fs::file_size(path), std::uintmax_t{0});
    std::string read;
    CHECK(read_whole_file(path, read));
    CHECK(read.empty());
    CHECK(!read_whole_file((folder / "missing").string(), read));
    fs::remove_all(folder);
}

KEYUMI_TEST_MAIN("file_io")
