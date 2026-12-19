#include "playlist.hpp"

#include <algorithm>
#include <filesystem>

#include "toml_file.hpp"

namespace keyumi::client {

bool read_playlist(const std::string& path, std::vector<Clip>& clips, std::string& error) {
    clips.clear();
    toml::table table;
    std::vector<std::string> problems;
    if (!read_toml(path, table, problems)) {
        error = problems.empty() ? "cannot read " + path : problems.front();
        return false;
    }
    const std::filesystem::path folder = std::filesystem::path(path).parent_path();
    if (const toml::array* entries = table.get_as<toml::array>("clip")) {
        for (const toml::node& node : *entries) {
            const toml::table* entry = node.as_table();
            if (entry == nullptr) continue;
            Clip clip;
            clip.replay = entry->get("replay") ? entry->get("replay")->value_or(std::string()) : std::string();
            if (clip.replay.empty()) continue;
            const std::filesystem::path replay(clip.replay);
            // A path that starts at a root, such as /abs/b.kreplay, is absolute
            // here even on Windows, where that form has no drive letter.
            if (replay.is_relative() && !replay.has_root_directory()) clip.replay = (folder / clip.replay).string();
            const auto number = [&](const char* key, std::int64_t fallback) {
                return entry->get(key) ? entry->get(key)->value_or(fallback) : fallback;
            };
            clip.round = static_cast<int>(std::max<std::int64_t>(number("round", 1), 1)) - 1;
            clip.tick = static_cast<int>(std::max<std::int64_t>(number("tick", 0), 0));
            clip.label = entry->get("label") ? entry->get("label")->value_or(std::string()) : std::string();
            clips.push_back(std::move(clip));
        }
    }
    if (clips.empty()) {
        error = path + " lists no clips";
        return false;
    }
    return true;
}

}  // namespace keyumi::client
