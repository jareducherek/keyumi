// The player's settings: kept between runs in a TOML file outside the repo.
//
// The file lives where the platform keeps such things (Application Support
// on macOS, %APPDATA% on Windows, $XDG_CONFIG_HOME or ~/.config elsewhere),
// or wherever --settings points. The client writes it soon after a change
// and on exit, so a change made in the game is remembered even through a
// crash; one made by hand is read on the next run. It is written whole and
// renamed into place, keeping the copy before as settings.toml.bak. A
// missing file is the defaults. A file that will not parse is left alone,
// with its problems reported, and the defaults are used until it is fixed.

#pragma once

#include <array>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "controls.hpp"
#include "looks.hpp"

namespace keyumi::client {

// What the menu last had chosen for one mode, by name so it survives maps,
// variants, and bot tiers being added or removed. Empty or zero is the
// mode's own.
struct ModeMemory {
    std::string arena;    // a map's file stem
    int players = 0;
    int goal = 0;
    std::string variant;  // its title
    std::string bots;     // a player spec, such as ladder:Champion
    std::string mission;  // the campaign's: a mission's file stem
};

// The look picked for each seat, or none for the seat's own (default_look),
// so that seats nobody dressed still differ from each other.
using SeatLooks = std::array<std::optional<PlayerLook>, kMaxPlayers>;

struct Settings {
    float volume = 0.7f;
    float music_volume = 0.8f;    // the music's share of the volume
    float effects_volume = 1.0f;  // and the sound effects'
    int width = 1280;
    int height = 720;
    bool fullscreen = false;
    float ui_scale = 1.0f;  // on top of the window's own; see ui.hpp
    bool damage_numbers = true;  // float the damage dealt off each hit
    bool parry_marks = true;     // "PARRY" where a parry lands
    // Comfort.
    bool screen_shake = true;
    bool hit_pauses = true;      // a hit holds the match still for a moment
    bool hit_flashes = true;     // a player who is hit flashes white
    bool safe_colors = false;    // seat colours chosen for colour-blind players
    bool seat_marks = false;     // a shape for each seat beside its colour
    bool ghost = true;           // a trial plays your best run alongside, faint
    std::string name;  // shown in online lobbies; empty uses the login name
    // The look each local seat last picked; the first seat's is also the one
    // worn online.
    SeatLooks looks{};
    std::vector<std::string> recent_hosts;  // joined by address, latest first
    std::string last_mode;                   // the menu's mode, by file stem
    int replay_budget_mb = 1024;             // the replays folder's most, 250 MB to 3 GB
    std::map<std::string, ModeMemory> modes;  // by mode file stem
    KeyLayout mouse_keys = default_layout(Binding::MouseKeyboard);
    KeyLayout arrow_keys = default_layout(Binding::Keyboard);
};

std::string default_settings_path();

// Reads `path` over `settings`. Problems are appended to `problems`; returns
// false when the file exists but is not TOML, in which case it should not be
// written over.
bool load_settings(const std::string& path, Settings& settings, std::vector<std::string>& problems);
// The file save_settings writes.
std::string settings_text(const Settings& settings);
bool save_settings(const std::string& path, const Settings& settings, std::string& error);

}  // namespace keyumi::client
