#include "map_browser.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>

#include "keyumi/config_io.hpp"
#include "keyumi/map_check.hpp"
#include "keyumi/simulation.hpp"
#include "raylib.h"
#include "ui.hpp"
#include "view.hpp"

namespace keyumi::client {
namespace {

constexpr double kTickSeconds = 1.0 / static_cast<double>(kTickRate);
// Seconds a finished round stays on screen before the next.
constexpr double kRoundPause = 1.5;

// The map a mode file names on a `map = "NAME"` line, or empty.
std::string named_map(const std::filesystem::path& mode) {
    std::ifstream in(mode);
    std::string line;
    while (std::getline(in, line)) {
        const auto start = line.find_first_not_of(" \t");
        if (start == std::string::npos || line.compare(start, 3, "map") != 0) continue;
        const auto open = line.find('"', start);
        const auto close = open == std::string::npos ? open : line.find('"', open + 1);
        if (close != std::string::npos && line.find('=', start) < open) return line.substr(open + 1, close - open - 1);
    }
    return {};
}

std::string describe_gravity(const GameConfig& config) {
    char text[96];
    const double player = static_cast<double>(fx_to_float(config.gravity_player));
    const double arrow = static_cast<double>(fx_to_float(config.gravity_arrow));
    if (player > 0.0) {
        std::snprintf(text, sizeof(text), "platforming, gravity %.0f at %.0f degrees", player,
                      static_cast<double>(config.gravity_angle) * 360.0 / 65536.0);
    } else if (arrow > 0.0) {
        std::snprintf(text, sizeof(text), "no pull on bodies; arrows drop at %.0f", arrow);
    } else {
        std::snprintf(text, sizeof(text), "no gravity");
    }
    return text;
}

// The panel down the right, in the interface's units.
int panel_width() { return std::clamp(ui_width() * 30 / 100, 280, 440); }

// The counter at the top of the panel, "<  map 3 of 10  >", whose arrows the
// mouse clicks for the map before or after.
std::string counter_text(int index, std::size_t count) {
    char counter[48];
    std::snprintf(counter, sizeof(counter), "<  map %d of %zu  >", index + 1, count);
    return counter;
}
Rectangle counter_box(int index, std::size_t count) {
    const int width = text_width(counter_text(index, count), Type::Caption);
    return Rectangle{static_cast<float>(ui_width() - panel_width() + 20), 24.0f, static_cast<float>(width), 22.0f};
}

std::string describe_edges(const GameConfig& config) {
    if (config.wrap_x != 0 && config.wrap_y != 0) return "every edge wraps";
    if (config.wrap_x != 0) return "left and right wrap";
    if (config.wrap_y != 0) return "top and bottom wrap";
    return "walled in";
}

}  // namespace

void MapBrowser::open(const std::string& maps, const std::string& modes, const std::string& ruleset,
                      const std::string& pick) {
    ruleset_ = GameConfig{};
    ConfigParseResult result;
    config_load_file(ruleset, ruleset_, result);

    entries_.clear();
    std::error_code ignored;
    for (const auto& file : std::filesystem::directory_iterator(maps, ignored)) {
        if (file.path().extension() != ".toml") continue;
        Entry entry;
        entry.stem = file.path().stem().string();
        entry.path = file.path().string();
        entries_.push_back(std::move(entry));
    }
    std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) { return a.stem < b.stem; });
    // Campaign missions are modes too, kept beside config/modes.
    const std::filesystem::path campaign = std::filesystem::path(modes).parent_path() / "campaign";
    for (const auto& directory : {std::filesystem::path(modes), campaign}) {
        for (const auto& file : std::filesystem::directory_iterator(directory, ignored)) {
            if (file.path().extension() != ".toml") continue;
            const std::string map = named_map(file.path());
            for (Entry& entry : entries_) {
                if (entry.stem == map) entry.modes.push_back(file.path().stem().string());
            }
        }
    }
    for (Entry& entry : entries_) {
        std::sort(entry.modes.begin(), entry.modes.end());
        load(entry);
    }
    index_ = 0;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].stem == pick) index_ = static_cast<int>(i);
    }
    show(index_);
}

void MapBrowser::load(Entry& entry) {
    entry.config = ruleset_;
    entry.info = MapInfo{};
    entry.problems.clear();
    std::error_code ignored;
    entry.written = std::filesystem::last_write_time(entry.path, ignored);
    map_load_file(entry.path, entry.config, &entry.info, entry.problems);
    for (std::string& problem : check_level(entry.config, entry.info.max_players)) {
        entry.problems.push_back(std::move(problem));
    }
    // Enough bots to show the map off: what it suits, at least two, no more
    // than it has spawn points for.
    const int spawns = entry.config.spawn_count > 0 ? entry.config.spawn_count : kMaxPlayers;
    entry.config.player_count = std::clamp(std::max(entry.info.min_players, 2), 1, std::min(spawns, kMaxPlayers));
}

void MapBrowser::show(int index) {
    if (entries_.empty()) return;
    index_ = (index + static_cast<int>(entries_.size())) % static_cast<int>(entries_.size());
    const GameConfig& config = entries_[static_cast<std::size_t>(index_)].config;
    ++seed_;
    game_state_reset(preview_, config, seed_);
    bots_.assign(static_cast<std::size_t>(config.player_count), ScriptedPolicy(0.8));
    for (std::size_t seat = 0; seat < bots_.size(); ++seat) bots_[seat].reset(seed_ * 31 + seat);
    clock_ = 0.0;
    ended_ = 0.0;
}

bool MapBrowser::update(float seconds, const MenuInput& nav) {
    if (nav.back) return false;
    if (entries_.empty()) return true;
    // The wheel steps through the maps too, and the counter's arrows click.
    const float wheel = GetMouseWheelMove();
    int step = (nav.right || nav.down || wheel < 0.0f ? 1 : 0) - (nav.left || nav.up || wheel > 0.0f ? 1 : 0);
    const Rectangle counter = counter_box(index_, entries_.size());
    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(ui_mouse(), counter)) {
        step = ui_mouse().x < counter.x + counter.width / 2.0f ? -1 : 1;
    }
    if (step != 0) show(index_ + step);
    if (status_timer_ > 0.0) status_timer_ -= static_cast<double>(seconds);

    // Edited on disk: read it again and start it over.
    Entry& entry = entries_[static_cast<std::size_t>(index_)];
    poll_ -= static_cast<double>(seconds);
    if (poll_ <= 0.0 || IsKeyPressed(KEY_F5)) {
        poll_ = 0.5;
        std::error_code ignored;
        if (std::filesystem::last_write_time(entry.path, ignored) != entry.written || IsKeyPressed(KEY_F5)) {
            load(entry);
            show(index_);
            status_ = entry.problems.empty() ? "reloaded " + entry.stem : entry.problems.front();
            status_timer_ = 3.0;
        }
    }

    const GameConfig& config = entry.config;
    clock_ += static_cast<double>(seconds);
    int ticks = 0;
    while (clock_ >= kTickSeconds && ticks < 4) {
        clock_ -= kTickSeconds;
        ++ticks;
        if (preview_.finished()) {
            // Linger on the end of a round, then play another.
            ended_ += kTickSeconds;
            if (ended_ > kRoundPause) show(index_);
            continue;
        }
        PlayerInput inputs[kMaxPlayers] = {};
        for (int seat = 0; seat < config.player_count; ++seat) {
            inputs[seat] = bots_[static_cast<std::size_t>(seat)].act(preview_, config, seat);
        }
        simulate_tick(preview_, config, inputs);
    }
    if (clock_ >= kTickSeconds) clock_ = 0.0;
    return true;
}

void MapBrowser::draw(const RenderContext& context) const {
    // The arena fills what the panel, drawn at the UI's scale, leaves.
    const float scale = ui_scale();
    const int width = ui_width();
    const int height = ui_height();
    const int panel = panel_width();
    const Color dim = style::kDim;
    if (entries_.empty()) {
        draw_text("no maps in config/maps", 40, 40, Type::Label, style::kBright);
        return;
    }
    const Entry& entry = entries_[static_cast<std::size_t>(index_)];
    const View view = View::fit(entry.config, GetScreenWidth() - static_cast<int>(static_cast<float>(panel) * scale),
                                GetScreenHeight(), 30.0f * scale);
    draw_scene(preview_, entry.config, view, context, false);
    begin_ui();

    const int left = width - panel;
    DrawRectangle(left, 0, panel, height, style::kSidebar);
    int y = 28;
    const auto line = [&](const std::string& text, Type type, Color color) {
        for (const std::string& part : wrap_text(text, type, panel - 40)) {
            draw_text(part, left + 20, y, type, color);
            y += text_height(type) + 6;
        }
        y += 4;
    };
    line(counter_text(index_, entries_.size()), Type::Caption, dim);
    {
        // The counter's arrows, lit while pointed at; a click on either
        // half already steps that way.
        const Rectangle counter = counter_box(index_, entries_.size());
        const Vector2 mouse = ui_mouse();
        if (CheckCollisionPointRec(mouse, counter)) {
            const bool left_half = mouse.x < counter.x + counter.width / 2.0f;
            const char* glyph = left_half ? "<" : ">";
            const float glyph_x = left_half ? counter.x : counter.x + counter.width - static_cast<float>(text_width(glyph, Type::Caption));
            draw_text(glyph, static_cast<int>(glyph_x), 28, Type::Caption, style::kAccent);
        }
    }
    line(entry.info.name.empty() ? entry.stem : entry.info.name, Type::Heading, style::kBright);
    line("config/maps/" + entry.stem + ".toml", Type::Caption, dim);
    if (!entry.info.description.empty()) line(entry.info.description, Type::Body, style::kSoft);
    y += 8;

    char size[64];
    std::snprintf(size, sizeof(size), "%.0f by %.0f units, %s", static_cast<double>(fx_to_float(entry.config.arena_half_width)) * 2.0,
                  static_cast<double>(fx_to_float(entry.config.arena_half_height)) * 2.0, describe_edges(entry.config).c_str());
    line(size, Type::Body, style::kBright);
    line(describe_gravity(entry.config), Type::Body, style::kBright);
    char counts[128];
    std::snprintf(counts, sizeof(counts), "%d walls, %d platforms, %d spawns, %d world events", entry.config.wall_count,
                  entry.config.platform_count, entry.config.spawn_count, entry.config.world_event_count);
    line(counts, Type::Body, style::kBright);
    char players[96];
    std::snprintf(players, sizeof(players), "suits %d to %d players%s%s", entry.info.min_players, entry.info.max_players,
                  entry.info.theme.empty() ? "" : ", theme ", entry.info.theme.c_str());
    line(players, Type::Body, style::kBright);
    if (!entry.info.tags.empty()) {
        std::string tags;
        for (const std::string& tag : entry.info.tags) tags += (tags.empty() ? "" : ", ") + tag;
        line("tags: " + tags, Type::Body, style::kBright);
    }
    std::string modes;
    for (const std::string& mode : entry.modes) modes += (modes.empty() ? "" : ", ") + mode;
    line(modes.empty() ? "no mode plays it yet" : "played by: " + modes, Type::Body, style::kPlace);
    for (const std::string& problem : entry.problems) line(problem, Type::Caption, style::kWarn);

    // The status line in the panel's column, over its hints.
    const Rectangle column{static_cast<float>(left + 20), 0.0f, static_cast<float>(panel - 40), 0.0f};
    if (status_timer_ > 0.0) style::status(status_, 1, &column);
    const char* hints = "Left and right for another map   F5 reloads (it also follows the file)   Esc or B to go back";
    draw_text(hints, 20, height - 34, Type::Caption, style::kFaint);
    end_ui();
}

}  // namespace keyumi::client
