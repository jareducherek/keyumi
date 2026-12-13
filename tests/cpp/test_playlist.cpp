// Playlists: the moments a training tool picked out, in the order it wrote
// them, with each replay found beside the playlist when its path is relative.

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "playlist.hpp"
#include "test_harness.hpp"

using namespace keyumi::client;

namespace {

std::string write_file(const std::string& name, const std::string& text) {
    const auto path = std::filesystem::temp_directory_path() / name;
    std::ofstream(path) << text;
    return path.string();
}

}  // namespace

KEYUMI_TEST(a_playlist_reads_its_clips_in_order) {
    const std::string path = write_file(
        "keyumi_playlist.toml",
        "[[clip]]\nreplay = \"runs/a.kreplay\"\nround = 2\ntick = 300\nlabel = \"death  seat 1 by archer\"\n"
        "[[clip]]\nreplay = \"/abs/b.kreplay\"\ntick = 12\n");
    std::vector<Clip> clips;
    std::string error;
    CHECK(read_playlist(path, clips, error));
    CHECK_EQ(clips.size(), 2u);
    if (clips.size() != 2) return;
    const std::string folder = std::filesystem::path(path).parent_path().string();
    CHECK_EQ(clips[0].replay, (std::filesystem::path(folder) / "runs/a.kreplay").string());
    CHECK_EQ(clips[0].round, 1);
    CHECK_EQ(clips[0].tick, 300);
    CHECK_EQ(clips[0].label, std::string("death  seat 1 by archer"));
    CHECK_EQ(clips[1].replay, std::string("/abs/b.kreplay"));
    CHECK_EQ(clips[1].round, 0);
    CHECK_EQ(clips[1].tick, 12);
    std::filesystem::remove(path);
}

KEYUMI_TEST(an_empty_or_broken_playlist_says_so) {
    std::vector<Clip> clips;
    std::string error;
    const std::string empty = write_file("keyumi_playlist_empty.toml", "# nothing\n");
    CHECK(!read_playlist(empty, clips, error));
    CHECK(error.find("no clips") != std::string::npos);
    const std::string broken = write_file("keyumi_playlist_broken.toml", "[[clip]\nreplay = \n");
    CHECK(!read_playlist(broken, clips, error));
    CHECK(!error.empty());
    std::filesystem::remove(empty);
    std::filesystem::remove(broken);
}

KEYUMI_TEST_MAIN("playlist")
