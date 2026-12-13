// Map themes: the palette and tiles a level is drawn with, from
// assets/themes.toml. A map names its theme under [map]; nothing about a
// theme changes how the level plays.

#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "assets.hpp"
#include "raylib.h"

namespace keyumi::client {

struct Theme {
    std::string name;
    Color backdrop{18, 20, 26, 255};
    Color floor{28, 32, 42, 255};
    Color grid{38, 43, 56, 255};
    Color wall{58, 64, 82, 255};
    Color edge{72, 82, 104, 255};
    Color ledge{150, 160, 185, 255};
    // Tiles, or null to draw the colours.
    const Texture2D* floor_tile = nullptr;
    const Texture2D* wall_tile = nullptr;
    const Texture2D* ledge_tile = nullptr;
    // Side-on: the layer behind the arena, and a block's lit top edge.
    const Texture2D* back_tile = nullptr;
    const Texture2D* top_tile = nullptr;
    // Side-on, where a block meets the air: its left and right faces side
    // by side, its underside, and its four corners (see tools/gen_sprites.py).
    const Texture2D* side_tile = nullptr;
    const Texture2D* bottom_tile = nullptr;
    const Texture2D* corner_tile = nullptr;
    // Square variants of the wall tile laid side by side, one picked for each
    // tile of a block by where it is.
    int wall_variants = 1;
    float floor_size = 2.0f;  // world units one tile covers
    float wall_size = 1.0f;
    float ledge_size = 1.0f;
    float back_size = 16.0f;  // the back layer's own width at 14 pixels a unit, unless set
    float top_size = 1.0f;
};

class Themes {
public:
    // Reads assets/themes.toml and looks up each theme's tiles.
    void load(Assets& assets);
    // Loads again when themes.toml changed; true when it did.
    bool refresh(Assets& assets);
    // The named theme, or the standard one.
    [[nodiscard]] const Theme* find(const std::string& name) const;
    // The theme of the map a mode or mission file names, cached by path.
    const Theme* for_rules(const std::string& rules_path);
    [[nodiscard]] const std::vector<std::string>& warnings() const { return warnings_; }

private:
    std::map<std::string, Theme> themes_;
    Theme standard_;
    std::map<std::string, std::string> rules_theme_;  // rules path to theme name
    std::vector<std::string> warnings_;
    std::filesystem::file_time_type loaded_{};
    std::string path_;
};

}  // namespace keyumi::client
