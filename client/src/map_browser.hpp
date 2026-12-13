// The map browser: every map in config/maps, one at a time, played live by
// scripted bots, with what the map says about itself and which modes use it.
//
// It reloads the map on screen when its file changes, so a map can be edited
// in one window and watched in this one.

#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "controls.hpp"
#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/map.hpp"
#include "keyumi/policy.hpp"
#include "renderer.hpp"

namespace keyumi::client {

class MapBrowser {
public:
    // Loads every map in `maps` over the ruleset at `ruleset`, and finds which
    // mode in `modes` names each. Starts on `pick` when it names one.
    void open(const std::string& maps, const std::string& modes, const std::string& ruleset, const std::string& pick);
    // False when the player backs out.
    bool update(float seconds, const MenuInput& nav);
    void draw(const RenderContext& context) const;
    // The theme the map on show names, or empty.
    [[nodiscard]] std::string theme() const { return entries_.empty() ? std::string() : entries_[static_cast<std::size_t>(index_)].info.theme; }

private:
    struct Entry {
        std::string stem;
        std::string path;
        std::filesystem::file_time_type written;
        GameConfig config;
        MapInfo info;
        std::vector<std::string> problems;
        std::vector<std::string> modes;  // stems of the modes that play it
    };

    void load(Entry& entry);
    void show(int index);

    GameConfig ruleset_;
    std::vector<Entry> entries_;
    int index_ = 0;
    GameState preview_;
    std::vector<ScriptedPolicy> bots_;
    double clock_ = 0.0;
    double ended_ = 0.0;  // seconds since the preview's round finished
    double poll_ = 0.0;
    std::uint64_t seed_ = 1;
    std::string status_;
    double status_timer_ = 0.0;
};

}  // namespace keyumi::client
