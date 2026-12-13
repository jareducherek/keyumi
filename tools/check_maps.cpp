// Checks maps and modes for level mistakes the reader cannot see (see
// keyumi/map_check.hpp): walls inside walls, buried ledges, spawns in walls,
// and spawns a player cannot get between.
//
//   build/keyumi_check_maps                    every shipped map and mode
//   build/keyumi_check_maps config/maps/x.toml config/modes/y.toml
//
// A map is checked with the standard ruleset's movement, a mode with its
// own. Exits 1 if anything has a problem.

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "keyumi/config_io.hpp"
#include "keyumi/map.hpp"
#include "keyumi/map_check.hpp"

namespace {

std::vector<std::string> toml_files(const std::string& directory) {
    std::vector<std::string> paths;
    if (!std::filesystem::is_directory(directory)) return paths;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        if (entry.path().extension() == ".toml") paths.push_back(entry.path().string());
    }
    std::sort(paths.begin(), paths.end());
    return paths;
}

// Files in a maps directory are maps; anything else is a ruleset.
bool is_map(const std::string& path) {
    return std::filesystem::path(path).parent_path().filename() == "maps";
}

int check(const std::string& path) {
    keyumi::GameConfig config;
    std::vector<std::string> problems;
    int seats = 2;
    if (is_map(path)) {
        keyumi::MapInfo info;
        if (!keyumi::map_load_file(path, config, &info, problems)) {
            std::printf("%s: could not be read\n", path.c_str());
            return 1;
        }
        seats = info.max_players;
    } else {
        keyumi::ConfigParseResult result;
        keyumi::config_load_file(path, config, result);
        problems = result.errors;
        if (!result.ok) {
            for (const std::string& problem : problems) std::printf("%s\n", problem.c_str());
            return 1;
        }
        seats = config.active_players();
    }
    for (const std::string& problem : keyumi::check_level(config, seats)) problems.push_back(path + ": " + problem);
    for (const std::string& problem : problems) std::printf("%s\n", problem.c_str());
    if (problems.empty()) std::printf("%s: ok\n", path.c_str());
    return problems.empty() ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> paths(argv + 1, argv + argc);
    if (paths.empty()) {
        const std::string config = std::string(KEYUMI_SOURCE_DIR) + "/config";
        for (const char* directory : {"/maps", "/modes", "/campaign"}) {
            for (const std::string& path : toml_files(config + directory)) paths.push_back(path);
        }
    }
    int failed = 0;
    for (const std::string& path : paths) failed += check(path);
    if (failed > 0) std::printf("%d of %zu with problems\n", failed, paths.size());
    return failed > 0 ? 1 : 0;
}
