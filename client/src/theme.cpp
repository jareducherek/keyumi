#include "theme.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "keyumi/config.hpp"
#include "keyumi/map.hpp"
#include "toml_file.hpp"

namespace keyumi::client {
namespace {

bool parse_color(const std::string& text, Color& color) {
    unsigned int r = 0;
    unsigned int g = 0;
    unsigned int b = 0;
    if (text.size() != 7 || text[0] != '#' || std::sscanf(text.c_str() + 1, "%02x%02x%02x", &r, &g, &b) != 3) {
        return false;
    }
    color = Color{static_cast<unsigned char>(r), static_cast<unsigned char>(g), static_cast<unsigned char>(b), 255};
    return true;
}

std::filesystem::file_time_type modified(const std::string& path) {
    std::error_code ignored;
    return std::filesystem::last_write_time(path, ignored);
}

// The map a ruleset file names on its `map = "NAME"` line, or empty.
std::string named_map(const std::string& rules) {
    std::ifstream in(rules);
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("map", 0) != 0) continue;
        const auto open = line.find('"');
        const auto close = open == std::string::npos ? open : line.find('"', open + 1);
        if (close != std::string::npos && line.find('=') < open) return line.substr(open + 1, close - open - 1);
    }
    return {};
}

}  // namespace

void Themes::load(Assets& assets) {
    themes_.clear();
    warnings_.clear();
    standard_ = Theme{};
    standard_.name = "standard";
    path_ = assets.path("themes.toml");
    loaded_ = modified(path_);
    if (path_.empty() || !std::filesystem::exists(path_)) return;

    toml::table table;
    if (!read_toml(path_, table, warnings_)) return;
    for (auto&& [key, node] : table) {
        const toml::table* entry = node.as_table();
        if (entry == nullptr) {
            warnings_.push_back("themes.toml: '" + std::string(key.str()) + "' should be a table");
            continue;
        }
        Theme theme;
        theme.name = std::string(key.str());
        bool back_sized = false;
        for (auto&& [field, value] : *entry) {
            const std::string name(field.str());
            Color* color = name == "backdrop" ? &theme.backdrop
                           : name == "floor"  ? &theme.floor
                           : name == "grid"   ? &theme.grid
                           : name == "wall"   ? &theme.wall
                           : name == "edge"   ? &theme.edge
                           : name == "ledge"  ? &theme.ledge
                                              : nullptr;
            float* size = name == "floor_tile"   ? &theme.floor_size
                          : name == "wall_tile"  ? &theme.wall_size
                          : name == "ledge_tile" ? &theme.ledge_size
                          : name == "back_tile"  ? &theme.back_size
                          : name == "top_tile"   ? &theme.top_size
                                                 : nullptr;
            if (color != nullptr) {
                if (!parse_color(value.value_or(std::string()), *color)) {
                    warnings_.push_back("themes.toml: " + theme.name + "." + name + " should be a colour like \"#1c202a\"");
                }
            } else if (size != nullptr) {
                const double units = value.value_or(0.0);
                if (units > 0.0) {
                    *size = static_cast<float>(units);
                    back_sized = back_sized || size == &theme.back_size;
                } else {
                    warnings_.push_back("themes.toml: " + theme.name + "." + name + " should be more than zero");
                }
            } else {
                warnings_.push_back("themes.toml: " + theme.name + "." + name + " is not part of a theme");
            }
        }
        const std::string tiles = "sprites/themes/" + theme.name + "/";
        theme.floor_tile = assets.texture(tiles + "floor.png");
        theme.wall_tile = assets.texture(tiles + "wall.png");
        theme.ledge_tile = assets.texture(tiles + "ledge.png");
        theme.back_tile = assets.texture(tiles + "back.png");
        theme.top_tile = assets.texture(tiles + "top.png");
        theme.side_tile = assets.texture(tiles + "side.png");
        theme.bottom_tile = assets.texture(tiles + "bottom.png");
        theme.corner_tile = assets.texture(tiles + "corner.png");
        for (const Texture2D* tile : {theme.floor_tile, theme.wall_tile, theme.ledge_tile, theme.back_tile, theme.top_tile,
                                      theme.side_tile, theme.bottom_tile, theme.corner_tile}) {
            if (tile == nullptr) continue;
            // Through the assets, so a tile saved while the game runs comes back tiled.
            assets.set_wrap(tile, TEXTURE_WRAP_REPEAT);
            assets.set_filter(tile, TEXTURE_FILTER_POINT);
        }
        if (theme.wall_tile != nullptr && theme.wall_tile->height > 0 && theme.wall_tile->width % theme.wall_tile->height == 0) {
            theme.wall_variants = std::max(1, theme.wall_tile->width / theme.wall_tile->height);
        }
        // A back layer covers its own width at the art's scale unless the
        // theme says otherwise, so a wider one never shows a repeat.
        if (!back_sized && theme.back_tile != nullptr) theme.back_size = static_cast<float>(theme.back_tile->width) / 14.0f;
        if (theme.name == "standard") {
            standard_ = theme;
        } else {
            themes_[theme.name] = theme;
        }
    }
    for (const std::string& warning : warnings_) std::fprintf(stderr, "%s\n", warning.c_str());
}

bool Themes::refresh(Assets& assets) {
    if (path_.empty() || modified(path_) == loaded_) return false;
    load(assets);
    return true;
}

const Theme* Themes::find(const std::string& name) const {
    const auto found = themes_.find(name);
    return found == themes_.end() ? &standard_ : &found->second;
}

const Theme* Themes::for_rules(const std::string& rules_path) {
    auto cached = rules_theme_.find(rules_path);
    if (cached == rules_theme_.end()) {
        std::string theme;
        const std::string map = named_map(rules_path);
        if (!map.empty()) {
            const std::string directory = std::filesystem::path(rules_path).parent_path().string();
            GameConfig scratch;
            MapInfo info;
            std::vector<std::string> ignored;
            if (map_load_file(map_resolve(map, directory), scratch, &info, ignored)) theme = info.theme;
        }
        cached = rules_theme_.emplace(rules_path, theme).first;
    }
    return find(cached->second);
}

}  // namespace keyumi::client
