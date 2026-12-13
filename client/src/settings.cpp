#include "settings.hpp"

#include "replay_store.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <sstream>

#include "keyumi/file_io.hpp"
#include "toml_file.hpp"

namespace keyumi::client {
namespace {

struct KeyField {
    const char* name;
    int KeyLayout::*code;
};

constexpr KeyField kKeyFields[] = {
    {"up", &KeyLayout::up},       {"down", &KeyLayout::down},   {"left", &KeyLayout::left},
    {"right", &KeyLayout::right}, {"jump", &KeyLayout::jump},   {"dash", &KeyLayout::dash},
    {"swing", &KeyLayout::swing}, {"shoot", &KeyLayout::shoot},
};

void read_keys(const toml::table* table, const std::string& where, KeyLayout& layout,
               std::vector<std::string>& problems) {
    if (table == nullptr) return;
    for (auto&& [key, node] : *table) {
        const auto field = std::find_if(std::begin(kKeyFields), std::end(kKeyFields),
                                        [&](const KeyField& known) { return key.str() == known.name; });
        if (field == std::end(kKeyFields)) {
            problems.push_back(where + "." + std::string(key.str()) + " is not a control");
            continue;
        }
        const std::optional<std::string> name = node.value<std::string>();
        int code = 0;
        if (!name || !parse_key(*name, code)) {
            problems.push_back(where + "." + std::string(key.str()) + ": '" + name.value_or("?") + "' is not a key");
            continue;
        }
        layout.*(field->code) = code;
    }
}

void write_keys(std::ostream& out, const char* heading, const char* note, const KeyLayout& layout) {
    out << "\n# " << note << "\n[keys." << heading << "]\n";
    for (const KeyField& field : kKeyFields) out << field.name << " = \"" << key_name(layout.*(field.code)) << "\"\n";
}

}  // namespace

std::string default_settings_path() {
    namespace fs = std::filesystem;
#if defined(_WIN32)
    const char* base = std::getenv("APPDATA");
    if (base != nullptr) return (fs::path(base) / "Keyumi" / "settings.toml").string();
#elif defined(__APPLE__)
    const char* home = std::getenv("HOME");
    if (home != nullptr) return (fs::path(home) / "Library" / "Application Support" / "Keyumi" / "settings.toml").string();
#else
    if (const char* config = std::getenv("XDG_CONFIG_HOME"); config != nullptr && *config != '\0') {
        return (fs::path(config) / "keyumi" / "settings.toml").string();
    }
    const char* home = std::getenv("HOME");
    if (home != nullptr) return (fs::path(home) / ".config" / "keyumi" / "settings.toml").string();
#endif
    return "keyumi_settings.toml";
}

bool load_settings(const std::string& path, Settings& settings, std::vector<std::string>& problems) {
    std::error_code missing;
    if (!std::filesystem::exists(path, missing)) return true;
    toml::table table;
    if (!read_toml(path, table, problems)) return false;
    for (auto&& [key, node] : table) {
        const std::string_view name = key.str();
        if (name == "volume") {
            if (const auto value = node.value<double>()) settings.volume = std::clamp(static_cast<float>(*value), 0.0f, 1.0f);
        } else if (name == "music_volume") {
            if (const auto value = node.value<double>()) settings.music_volume = std::clamp(static_cast<float>(*value), 0.0f, 1.0f);
        } else if (name == "effects_volume") {
            if (const auto value = node.value<double>()) settings.effects_volume = std::clamp(static_cast<float>(*value), 0.0f, 1.0f);
        } else if (name == "width") {
            if (const auto value = node.value<std::int64_t>()) settings.width = std::clamp(static_cast<int>(*value), 640, 7680);
        } else if (name == "height") {
            if (const auto value = node.value<std::int64_t>()) settings.height = std::clamp(static_cast<int>(*value), 360, 4320);
        } else if (name == "ui_scale") {
            if (const auto value = node.value<double>()) settings.ui_scale = std::clamp(static_cast<float>(*value), 0.5f, 2.0f);
        } else if (name == "fullscreen") {
            if (const auto value = node.value<bool>()) settings.fullscreen = *value;
        } else if (name == "damage_numbers") {
            if (const auto value = node.value<bool>()) settings.damage_numbers = *value;
        } else if (name == "parry_marks") {
            if (const auto value = node.value<bool>()) settings.parry_marks = *value;
        } else if (name == "screen_shake") {
            if (const auto value = node.value<bool>()) settings.screen_shake = *value;
        } else if (name == "hit_pauses") {
            if (const auto value = node.value<bool>()) settings.hit_pauses = *value;
        } else if (name == "hit_flashes") {
            if (const auto value = node.value<bool>()) settings.hit_flashes = *value;
        } else if (name == "safe_colors") {
            if (const auto value = node.value<bool>()) settings.safe_colors = *value;
        } else if (name == "seat_marks") {
            if (const auto value = node.value<bool>()) settings.seat_marks = *value;
        } else if (name == "ghost") {
            if (const auto value = node.value<bool>()) settings.ghost = *value;
        } else if (name == "name") {
            if (const auto value = node.value<std::string>()) settings.name = *value;
        } else if (name == "looks") {
            // A seat's number, from 1, and its [outfit, colour], each counted
            // from 1 as the pickers count them.
            const toml::table* looks = node.as_table();
            if (looks == nullptr) continue;
            for (auto&& [seat_key, look] : *looks) {
                const int seat = std::atoi(std::string(seat_key.str()).c_str()) - 1;
                const toml::array* pair = look.as_array();
                const auto kit = pair != nullptr && pair->size() == 2 ? (*pair)[0].value<std::int64_t>() : std::nullopt;
                const auto hue = pair != nullptr && pair->size() == 2 ? (*pair)[1].value<std::int64_t>() : std::nullopt;
                if (seat < 0 || seat >= kMaxPlayers || !kit || !hue || *kit < 1 || *kit > kKitCount || *hue < 1 ||
                    *hue > kHueCount) {
                    problems.push_back("looks." + std::string(seat_key.str()) + " is not a seat's outfit and colour");
                    continue;
                }
                settings.looks[static_cast<std::size_t>(seat)] =
                    PlayerLook{static_cast<int>(*kit) - 1, static_cast<int>(*hue) - 1};
            }
        } else if (name == "recent_hosts") {
            settings.recent_hosts.clear();
            if (const toml::array* hosts = node.as_array()) {
                for (const toml::node& host : *hosts) {
                    if (const auto value = host.value<std::string>()) settings.recent_hosts.push_back(*value);
                }
            }
        } else if (name == "replay_budget_mb") {
            if (const auto value = node.value<std::int64_t>()) settings.replay_budget_mb = snap_replay_budget(static_cast<int>(*value));
        } else if (name == "last_mode") {
            if (const auto value = node.value<std::string>()) settings.last_mode = *value;
        } else if (name == "modes") {
            const toml::table* modes = node.as_table();
            if (modes == nullptr) continue;
            for (auto&& [stem, entry] : *modes) {
                const toml::table* fields = entry.as_table();
                if (fields == nullptr) continue;
                ModeMemory memory;
                if (const auto value = (*fields)["arena"].value<std::string>()) memory.arena = *value;
                if (const auto value = (*fields)["players"].value<std::int64_t>()) memory.players = static_cast<int>(*value);
                if (const auto value = (*fields)["goal"].value<std::int64_t>()) memory.goal = static_cast<int>(*value);
                if (const auto value = (*fields)["variant"].value<std::string>()) memory.variant = *value;
                if (const auto value = (*fields)["bots"].value<std::string>()) memory.bots = *value;
                if (const auto value = (*fields)["mission"].value<std::string>()) memory.mission = *value;
                settings.modes[std::string(stem.str())] = memory;
            }
        } else if (name == "keys") {
            const toml::table* keys = node.as_table();
            if (keys == nullptr) continue;
            read_keys(keys->get_as<toml::table>("mouse"), "keys.mouse", settings.mouse_keys, problems);
            read_keys(keys->get_as<toml::table>("arrows"), "keys.arrows", settings.arrow_keys, problems);
        } else {
            problems.push_back(std::string(name) + " is not a setting");
        }
    }
    return true;
}

std::string settings_text(const Settings& settings) {
    std::ostringstream out;
    char volume[16];
    std::snprintf(volume, sizeof(volume), "%.2f", static_cast<double>(settings.volume));
    out << "# Keyumi's settings. The game writes this file as they change and when it\n"
           "# closes; edit it while the game is closed. Keys are names like \"W\", \"SPACE\",\n"
           "# \"LEFT_SHIFT\", \"RIGHT_CONTROL\", \"PERIOD\", \"F5\", \"KP_0\", or \"MOUSE_LEFT\".\n\n";
    out << "volume = " << volume << "\n";
    std::snprintf(volume, sizeof(volume), "%.2f", static_cast<double>(settings.music_volume));
    out << "music_volume = " << volume << "\n";
    std::snprintf(volume, sizeof(volume), "%.2f", static_cast<double>(settings.effects_volume));
    out << "effects_volume = " << volume << "\n";
    out << "width = " << settings.width << "\n";
    out << "height = " << settings.height << "\n";
    out << "fullscreen = " << (settings.fullscreen ? "true" : "false") << "\n";
    char scale[16];
    std::snprintf(scale, sizeof(scale), "%.2f", static_cast<double>(settings.ui_scale));
    out << "ui_scale = " << scale << "\n";
    out << "damage_numbers = " << (settings.damage_numbers ? "true" : "false") << "\n";
    out << "parry_marks = " << (settings.parry_marks ? "true" : "false") << "\n";
    out << "screen_shake = " << (settings.screen_shake ? "true" : "false") << "\n";
    out << "hit_pauses = " << (settings.hit_pauses ? "true" : "false") << "\n";
    out << "hit_flashes = " << (settings.hit_flashes ? "true" : "false") << "\n";
    out << "safe_colors = " << (settings.safe_colors ? "true" : "false") << "\n";
    out << "seat_marks = " << (settings.seat_marks ? "true" : "false") << "\n";
    out << "ghost = " << (settings.ghost ? "true" : "false") << "\n";
    out << "name = " << toml::value<std::string>(settings.name) << "\n";
    // Only the seats someone dressed: "seat" = [outfit, colour].
    out << "looks = {";
    bool first_look = true;
    for (std::size_t seat = 0; seat < settings.looks.size(); ++seat) {
        if (!settings.looks[seat]) continue;
        out << (first_look ? " " : ", ") << '"' << seat + 1 << "\" = [" << settings.looks[seat]->kit + 1 << ", "
            << settings.looks[seat]->hue + 1 << "]";
        first_look = false;
    }
    out << (first_look ? "}" : " }") << "\n";
    out << "recent_hosts = [";
    for (std::size_t index = 0; index < settings.recent_hosts.size(); ++index) {
        out << (index > 0 ? ", " : "") << toml::value<std::string>(settings.recent_hosts[index]);
    }
    out << "]\n";
    out << "last_mode = " << toml::value<std::string>(settings.last_mode) << "\n";
    out << "replay_budget_mb = " << settings.replay_budget_mb << "\n";
    write_keys(out, "mouse", "The mouse and keyboard seat: aim follows the mouse.", settings.mouse_keys);
    write_keys(out, "arrows", "The keyboard-only seat: aim turns to the nearest enemy.", settings.arrow_keys);
    if (!settings.modes.empty()) out << "\n# What the menu last had chosen for each mode.\n";
    for (const auto& [stem, memory] : settings.modes) {
        out << "[modes." << toml::value<std::string>(stem) << "]\n";
        out << "arena = " << toml::value<std::string>(memory.arena) << "\n";
        out << "players = " << memory.players << "\n";
        out << "goal = " << memory.goal << "\n";
        out << "variant = " << toml::value<std::string>(memory.variant) << "\n";
        out << "bots = " << toml::value<std::string>(memory.bots) << "\n";
        if (!memory.mission.empty()) out << "mission = " << toml::value<std::string>(memory.mission) << "\n";
    }
    return out.str();
}

bool save_settings(const std::string& path, const Settings& settings, std::string& error) {
    return write_file_atomically(path, settings_text(settings), error, KeepBackup::Yes);
}

}  // namespace keyumi::client
