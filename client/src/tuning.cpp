#include "tuning.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "keyumi/config_io.hpp"
#include "keyumi/file_io.hpp"
#include "paths.hpp"
#include "raylib.h"
#include "ui.hpp"

namespace keyumi::client {
namespace {

struct Knob {
    const char* group;
    const char* name;
    double low;
    double high;
    double step;
};

// What decides how the game moves and feels, in the order a player meets it.
constexpr Knob kKnobs[] = {
    {"RUNNING", "move_speed", 3.0, 15.0, 0.25},
    {"RUNNING", "move_accel", 20.0, 300.0, 5.0},
    {"RUNNING", "move_friction", 20.0, 300.0, 5.0},
    {"RUNNING", "air_control", 0.0, 1.5, 0.05},
    {"JUMPING", "jump_speed", 6.0, 25.0, 0.25},
    {"JUMPING", "jump_cut", 0.0, 1.0, 0.05},
    {"JUMPING", "apex_speed", 0.0, 8.0, 0.25},
    {"JUMPING", "apex_gravity_scale", 0.1, 1.5, 0.05},
    {"JUMPING", "fall_gravity_scale", 0.5, 3.0, 0.05},
    {"JUMPING", "fast_fall_scale", 1.0, 4.0, 0.1},
    {"JUMPING", "fast_fall_speed", 10.0, 60.0, 1.0},
    {"JUMPING", "coyote_time", 0.0, 15.0, 1.0},
    {"JUMPING", "input_buffer", 0.0, 15.0, 1.0},
    {"JUMPING", "air_jumps", 0.0, 3.0, 1.0},
    {"JUMPING", "stomp_bounce", 0.0, 25.0, 0.5},
    {"JUMPING", "stomp_jump_speed", 0.0, 30.0, 0.5},
    {"JUMPING", "stomp_jump_window", 0.0, 15.0, 1.0},
    {"GRAVITY (on restart)", "gravity_player", 10.0, 60.0, 1.0},
    {"GRAVITY (on restart)", "terminal_speed", 10.0, 50.0, 1.0},
    {"GRAVITY (on restart)", "gravity_arrow", 0.0, 20.0, 0.5},
    {"WALLS", "wall_slide_speed", 0.0, 15.0, 0.5},
    {"WALLS", "wall_jump_speed", 0.0, 25.0, 0.5},
    {"WALLS", "wall_jump_push", 0.0, 20.0, 0.5},
    {"WALLS", "wall_jump_lockout", 0.0, 20.0, 1.0},
    {"DASH", "dash_speed", 8.0, 40.0, 0.5},
    {"DASH", "dash_duration", 2.0, 20.0, 1.0},
    {"DASH", "dash_cooldown", 0.0, 60.0, 1.0},
    {"DASH", "dash_end_scale", 0.0, 1.0, 0.05},
    {"DASH", "air_dashes", 0.0, 3.0, 1.0},
    {"DASH", "dash_invulnerable", 0.0, 15.0, 1.0},
    {"DASH", "dash_catch", 0.0, 15.0, 1.0},
    {"DASH", "dash_jump_window", 0.0, 8.0, 1.0},
    {"DASH", "dash_jump_lift", 0.0, 12.0, 0.5},
    {"DASH", "dash_jump_carry", 0.0, 1.2, 0.05},
    {"SWORD", "sword_startup", 0.0, 15.0, 1.0},
    {"SWORD", "sword_active", 1.0, 15.0, 1.0},
    {"SWORD", "sword_recovery", 0.0, 30.0, 1.0},
    {"SWORD", "sword_cooldown", 0.0, 40.0, 1.0},
    {"SWORD", "sword_reach", 0.8, 3.5, 0.1},
    {"BOW", "bow_cooldown", 0.0, 40.0, 1.0},
    {"BOW", "arrow_speed", 10.0, 50.0, 0.5},
};
constexpr int kKnobCount = static_cast<int>(sizeof(kKnobs) / sizeof(kKnobs[0]));

// A knob's field, and whether it is the level's (one value) or a player's
// (every seat).
struct Field {
    const ConfigField* field = nullptr;
    bool level = false;
};

Field field_of(int knob) {
    static const std::vector<Field> fields = [] {
        std::vector<Field> found;
        for (const Knob& each : kKnobs) {
            Field field;
            for (const ConfigField& candidate : player_fields()) {
                if (std::string(candidate.name) == each.name) field.field = &candidate;
            }
            for (const ConfigField& candidate : level_fields()) {
                if (field.field == nullptr && std::string(candidate.name) == each.name) {
                    field = Field{&candidate, true};
                }
            }
            found.push_back(field);
        }
        return found;
    }();
    return fields[static_cast<std::size_t>(knob)];
}

double read(const GameConfig& config, int knob) {
    const Field field = field_of(knob);
    return config_read_field(field.level ? static_cast<const void*>(&config) : &config.players[0], *field.field);
}

void write(GameConfig& config, int knob, double value) {
    const Field field = field_of(knob);
    if (field.level) {
        config_write_field(&config, *field.field, value);
        return;
    }
    for (PlayerRules& seat : config.players) config_write_field(&seat, *field.field, value);
}

bool moved(const GameConfig& config, const GameConfig& baseline, int knob) {
    return std::abs(read(config, knob) - read(baseline, knob)) > 1e-4;
}

std::string number(double value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.3f", value);
    std::string out = text;
    out.erase(out.find_last_not_of('0') + 1);
    if (out.back() == '.') out.pop_back();
    return out;
}

std::string shown(int knob, double value) {
    const ConfigField& field = *field_of(knob).field;
    if (field.kind == FieldKind::Ticks) {
        const int ticks = static_cast<int>(std::lround(value));
        return std::to_string(ticks) + " f  " + std::to_string(ticks * 1000 / 60) + " ms";
    }
    return number(value);
}

constexpr float kWidth = 400.0f;
constexpr float kRowHeight = 22.0f;
constexpr float kTop = 74.0f;
constexpr float kFoot = 64.0f;

Rectangle panel_box() {
    return Rectangle{static_cast<float>(ui_width()) - kWidth - 16.0f, 16.0f, kWidth,
                     static_cast<float>(ui_height()) - 32.0f};
}

int visible_rows() { return std::max(4, static_cast<int>((panel_box().height - kTop - kFoot) / kRowHeight)); }

Rectangle row_box(int position) {
    const Rectangle box = panel_box();
    return Rectangle{box.x + 10.0f, box.y + kTop + kRowHeight * static_cast<float>(position), box.width - 20.0f,
                     kRowHeight - 2.0f};
}

Rectangle slider_box(const Rectangle& row) { return Rectangle{row.x + 176.0f, row.y + 8.0f, 110.0f, 5.0f}; }

}  // namespace

struct Tuner::Row {
    enum class Kind { Header, Knob, Opponent, Speed, Save, Reset } kind;
    std::string label;
    int knob = -1;
};

std::string tuning_path(const std::string& settings_path) {
    const std::filesystem::path settings(settings_path);
    return (settings.has_parent_path() ? settings.parent_path() / "tuning.toml" : std::filesystem::path("tuning.toml"))
        .string();
}

std::string tuning_source(const std::string& settings_path) {
    const std::string saved = tuning_path(settings_path);
    std::error_code missing;
    if (std::filesystem::exists(saved, missing)) return saved;
    // A checkout's own, as the sandbox kept it before it was saved here.
    const std::string checkout = data_path("config/tuning.toml");
    return !running_packaged() && std::filesystem::exists(checkout, missing) ? checkout : saved;
}

void Tuner::open(const GameConfig& config, const GameConfig& baseline, std::vector<std::string> opponents,
                 const std::string& current) {
    open_ = true;
    baseline_ = baseline;
    opponents_ = std::move(opponents);
    if (std::find(opponents_.begin(), opponents_.end(), current) == opponents_.end()) opponents_.push_back(current);
    opponent_ = static_cast<int>(std::find(opponents_.begin(), opponents_.end(), current) - opponents_.begin());
    opponent_when_opened_ = opponent_;
    dragging_ = -1;
    gravity_when_opened_.clear();
    for (int knob = 0; knob < kKnobCount; ++knob) {
        gravity_when_opened_.push_back(field_of(knob).level ? read(config, knob) : 0.0);
    }
}

std::vector<Tuner::Row> Tuner::rows() const {
    std::vector<Row> rows;
    rows.push_back({Row::Kind::Opponent, "Opponent"});
    rows.push_back({Row::Kind::Speed, "Game speed"});
    rows.push_back({Row::Kind::Save, "Save"});
    rows.push_back({Row::Kind::Reset, "Put everything back"});
    const char* group = "";
    for (int knob = 0; knob < kKnobCount; ++knob) {
        if (field_of(knob).field == nullptr) continue;
        if (std::string(kKnobs[knob].group) != group) {
            group = kKnobs[knob].group;
            rows.push_back({Row::Kind::Header, group});
        }
        rows.push_back({Row::Kind::Knob, kKnobs[knob].name, knob});
    }
    return rows;
}

Tuner::Result Tuner::update(const MenuInput& nav, GameConfig& config) {
    Result result;
    const std::vector<Row> list = rows();
    const int count = static_cast<int>(list.size());
    if (IsKeyPressed(KEY_TAB) || nav.back || nav.pad_start) {
        open_ = false;
        result.closed = true;
        result.restart = opponent_ != opponent_when_opened_;
        for (int knob = 0; knob < kKnobCount; ++knob) {
            if (field_of(knob).level && std::abs(read(config, knob) - gravity_when_opened_[static_cast<std::size_t>(knob)]) > 1e-4) {
                result.restart = true;
            }
        }
        return result;
    }

    const auto selectable = [&](int index) { return list[static_cast<std::size_t>(index)].kind != Row::Kind::Header; };
    const auto step_selection = [&](int direction) {
        for (int tries = 0; tries < count; ++tries) {
            selected_ = (selected_ + direction + count) % count;
            if (selectable(selected_)) return;
        }
    };
    selected_ = std::clamp(selected_, 0, count - 1);
    if (!selectable(selected_)) step_selection(1);
    if (nav.down) step_selection(1);
    if (nav.up) step_selection(-1);

    const int shown_rows = visible_rows();
    // The wheel steps the selection, like the lists; it does not scroll alone.
    const float wheel = GetMouseWheelMove();
    if (wheel != 0.0f) {
        const int notches = std::max(1, static_cast<int>(std::lround(std::abs(wheel))));
        for (int notch = 0; notch < notches; ++notch) step_selection(wheel > 0.0f ? -1 : 1);
    }
    if (nav.up || nav.down || wheel != 0.0f) {
        if (selected_ < scroll_ + 1) scroll_ = selected_ - 1;
        if (selected_ >= scroll_ + shown_rows) scroll_ = selected_ - shown_rows + 1;
    }
    scroll_ = std::clamp(scroll_, 0, std::max(0, count - shown_rows));

    // The mouse points at a row, and drags a slider while held.
    const Vector2 mouse = ui_mouse();
    if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) dragging_ = -1;
    bool clicked = false;
    for (int position = 0; position < shown_rows && scroll_ + position < count; ++position) {
        const int index = scroll_ + position;
        if (!selectable(index) || !CheckCollisionPointRec(mouse, row_box(position))) continue;
        if (GetMouseDelta().x != 0.0f || GetMouseDelta().y != 0.0f) selected_ = index;
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
            selected_ = index;
            clicked = true;
            const Rectangle bar = slider_box(row_box(position));
            if (list[static_cast<std::size_t>(index)].kind == Row::Kind::Knob && mouse.x >= bar.x - 6.0f) dragging_ = index;
        }
    }
    if (dragging_ >= 0 && dragging_ >= scroll_ && dragging_ < scroll_ + shown_rows) {
        const int knob = list[static_cast<std::size_t>(dragging_)].knob;
        const Knob& spec = kKnobs[knob];
        const Rectangle bar = slider_box(row_box(dragging_ - scroll_));
        const double fraction = std::clamp((mouse.x - bar.x) / bar.width, 0.0f, 1.0f);
        const double value = spec.low + std::round(fraction * (spec.high - spec.low) / spec.step) * spec.step;
        write(config, knob, value);
    }

    const Row& row = list[static_cast<std::size_t>(selected_)];
    const bool big = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    const int change = (nav.right ? 1 : 0) - (nav.left ? 1 : 0);
    const bool undo = IsKeyPressed(KEY_DELETE) || IsKeyPressed(KEY_BACKSPACE);
    const bool picked = nav.confirm || (clicked && row.kind != Row::Kind::Knob);
    const int opponents = static_cast<int>(opponents_.size());
    switch (row.kind) {
        case Row::Kind::Knob: {
            const Knob& spec = kKnobs[row.knob];
            if (undo) write(config, row.knob, read(baseline_, row.knob));
            if (change != 0) {
                const double value = read(config, row.knob) + change * spec.step * (big ? 5.0 : 1.0);
                write(config, row.knob, std::clamp(std::round(value / spec.step) * spec.step, spec.low, spec.high));
            }
            break;
        }
        case Row::Kind::Opponent:
            if (change != 0 || picked) opponent_ = ((opponent_ + (change != 0 ? change : 1)) % opponents + opponents) % opponents;
            break;
        case Row::Kind::Speed:
            if (undo) game_speed_ = 1.0;
            if (change != 0) game_speed_ = std::clamp(game_speed_ + change * (big ? 0.25 : 0.05), 0.25, 2.0);
            break;
        case Row::Kind::Save:
            if (picked) {
                std::string error;
                const bool saved = write_file_atomically(save_path_, overlay(config), error);
                int changed = 0;
                for (int knob = 0; knob < kKnobCount; ++knob) changed += moved(config, baseline_, knob) ? 1 : 0;
                result.status = saved ? "saved " + std::to_string(changed) + " changes to " + save_path_ : error;
            }
            break;
        case Row::Kind::Reset:
            if (picked) {
                for (int knob = 0; knob < kKnobCount; ++knob) write(config, knob, read(baseline_, knob));
                game_speed_ = 1.0;
            }
            break;
        case Row::Kind::Header: break;
    }
    return result;
}

void Tuner::draw(const GameConfig& config) const {
    const std::vector<Row> list = rows();
    const Rectangle box = panel_box();
    style::frame(box);
    int changed = 0;
    for (int knob = 0; knob < kKnobCount; ++knob) changed += moved(config, baseline_, knob) ? 1 : 0;
    draw_text("TUNING", static_cast<int>(box.x) + 14, static_cast<int>(box.y) + 12, Type::Heading, style::kBright);
    const std::string summary = changed == 0 ? "as the rules are" : std::to_string(changed) + " changed";
    draw_text(summary, static_cast<int>(box.x + box.width) - 14 - text_width(summary, Type::Body),
             static_cast<int>(box.y) + 20, Type::Body, changed == 0 ? style::kDim : style::kAccent);
    draw_text("Left/right change, Shift x5, Delete undoes, Tab plays", static_cast<int>(box.x) + 14,
             static_cast<int>(box.y) + 48, Type::Caption, style::kDim);

    const int shown_rows = visible_rows();
    for (int position = 0; position < shown_rows && scroll_ + position < static_cast<int>(list.size()); ++position) {
        const int index = scroll_ + position;
        const Row& row = list[static_cast<std::size_t>(index)];
        const Rectangle line = row_box(position);
        const int text_y = static_cast<int>(line.y) + 3;
        if (row.kind == Row::Kind::Header) {
            draw_text(row.label, static_cast<int>(line.x) + 4, text_y + 2, Type::Caption, style::kAccent);
            continue;
        }
        const bool chosen = index == selected_;
        style::row(line, chosen);
        std::string value;
        Color color = style::kText;
        if (row.kind == Row::Kind::Knob) {
            const Knob& spec = kKnobs[row.knob];
            const double now = read(config, row.knob);
            const double start = read(baseline_, row.knob);
            value = shown(row.knob, now);
            if (moved(config, baseline_, row.knob)) color = style::kAccent;
            const Rectangle bar = slider_box(line);
            const auto at = [&](double v) {
                return bar.x + bar.width * static_cast<float>(std::clamp((v - spec.low) / (spec.high - spec.low), 0.0, 1.0));
            };
            DrawRectangleRec(bar, style::kTrack);
            DrawRectangleRec(Rectangle{bar.x, bar.y, at(now) - bar.x, bar.height}, color);
            DrawRectangleRec(Rectangle{at(start) - 1.0f, bar.y - 3.0f, 2.0f, bar.height + 6.0f}, style::kDim);
        } else if (row.kind == Row::Kind::Opponent) {
            value = opponents_[static_cast<std::size_t>(opponent_)];
        } else if (row.kind == Row::Kind::Speed) {
            value = number(game_speed_) + "x";
            if (std::abs(game_speed_ - 1.0) > 1e-6) color = style::kAccent;
        }
        draw_text(fit_text(row.label, Type::Body, 160), static_cast<int>(line.x) + 10, text_y, Type::Body, style::kText);
        draw_text(value, static_cast<int>(line.x + line.width) - 8 - text_width(value, Type::Body), text_y, Type::Body,
                 color);
    }

    // What the chosen knob does, from the ruleset's own description.
    const Row& row = list[static_cast<std::size_t>(std::clamp(selected_, 0, static_cast<int>(list.size()) - 1))];
    std::string about;
    if (row.kind == Row::Kind::Knob) about = field_of(row.knob).field->doc;
    if (row.kind == Row::Kind::Opponent) about = "Who plays the other seats; a change restarts the round";
    if (row.kind == Row::Kind::Speed) about = "The whole game faster or slower, to feel whether it wants a quicker pace; not saved";
    if (row.kind == Row::Kind::Save) about = "Writes what moved to tuning.toml beside the settings file, which the sandbox loads every time; copy it into the ruleset to keep it";
    if (row.kind == Row::Kind::Reset) about = "Every slider back to where it started, and the game speed to 1x";
    int y = static_cast<int>(box.y + box.height - kFoot) + 10;
    for (const std::string& part : wrap_text(about, Type::Caption, static_cast<int>(box.width) - 28)) {
        draw_text(part, static_cast<int>(box.x) + 14, y, Type::Caption, style::kDim);
        y += 18;
    }
}

std::string Tuner::overlay(const GameConfig& config) const {
    std::ostringstream out;
    out << "# The sandbox's tuning, saved from its panel: what moved from the rules.\n"
           "# The sandbox lays this over its own rules each time it loads. To keep it\n"
           "# everywhere, copy the [players] lines into config/ruleset.toml.\n\n[players]\n";
    std::ostringstream gravity;
    for (int knob = 0; knob < kKnobCount; ++knob) {
        if (field_of(knob).field == nullptr || !moved(config, baseline_, knob)) continue;
        const std::string line = std::string(kKnobs[knob].name) + " = " + number(read(config, knob));
        if (field_of(knob).level) {
            gravity << "#   " << line << "   (was " << number(read(baseline_, knob)) << ")\n";
        } else {
            out << line << "\n";
        }
    }
    if (!gravity.str().empty()) {
        out << "\n# Gravity is the level's, set in each map's [gravity] table\n"
               "# (player, arrow, terminal_speed), so it cannot be laid over a mode:\n"
            << gravity.str();
    }
    return out.str();
}

std::string Tuner::apply_file(const std::string& path, GameConfig& config) {
    std::ifstream in(path);
    if (!in) return {};
    std::stringstream text;
    text << in.rdbuf();
    const ConfigParseResult result =
        config_apply_text(text.str(), config, std::filesystem::path(path).parent_path().string());
    return result.ok || result.errors.empty() ? std::string() : path + ": " + result.errors.front();
}

}  // namespace keyumi::client
