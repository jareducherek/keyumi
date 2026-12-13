// The panels over a scene: the pause menu, the settings and their controls
// page, how to play, joining by address, the sandbox's tuning, and an online
// failure. Each is a scene of its own over the one it was opened from, so
// closing it goes back there with that scene's choice where it was.

#include "app.hpp"
#include "help.hpp"
#include "panel.hpp"
#include "scenes.hpp"
#include "tuning.hpp"
#include "ui.hpp"

namespace keyumi::client {

namespace {

std::string on_off(bool on) {
    return std::string(on ? "on" : "off");
}

// ---- The pause menu ------------------------------------------------------------

// Its rows, in order.
enum class PauseRow : int { Resume, Restart, Help, Settings, Leave };

class PausePanel final : public Scene {
public:
    explicit PausePanel(App& app) : app_(app) {}

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Panel; }
    [[nodiscard]] bool overlay() const override { return true; }
    void update() override;
    void draw() override {
        begin_ui();
        draw_panel(app_.online ? "MENU" : "PAUSED", rows(), choice_,
                   app_.online ? "the match goes on while this is open" : "");
        end_ui();
    }

private:
    [[nodiscard]] std::vector<PanelRow> rows() const {
        // A guest can only leave the lobby: the lobby has no way to sit out a
        // match others go on playing, and ending it would end it for everyone.
        const std::string leave = !app_.online           ? "Quit to the menu"
                                  : app_.online->hosting() ? "End the match: all back to the lobby"
                                                           : "Leave the lobby";
        return std::vector<PanelRow>{{"Resume", "", true},
                                     {"Restart", "", !app_.online},
                                     {"How to play", "", true},
                                     {"Settings", "", true},
                                     {leave, "", true}};
    }

    App& app_;
    int choice_ = 0;
};

void PausePanel::update() {
    const PanelAction action = update_panel(app_.services.nav, rows(), choice_);
    if (action.closed) {
        scenes().pop();
        return;
    }
    switch (static_cast<PauseRow>(action.picked)) {
        case PauseRow::Resume: scenes().pop(); break;
        case PauseRow::Restart:
            scenes().pop();
            app_.restart_match();
            break;
        case PauseRow::Help: scenes().push(make_help_panel(app_)); break;
        case PauseRow::Settings: scenes().push(make_settings_panel(app_)); break;
        case PauseRow::Leave:
            if (app_.online && app_.online->hosting()) {
                // Everyone goes back to the lobby once the lobby says so.
                scenes().pop();
                app_.online->end_match("the host ended the match");
            } else {
                app_.leave_match();
            }
            break;
    }
}

// ---- The settings ----------------------------------------------------------------

// Its rows, in order.
enum class SettingRow : int {
    Volume, Music, Effects, Fullscreen, Interface, DamageNumbers, ParryMarks, ScreenShake, HitPauses, HitFlashes,
    SafeColors, SeatMarks, Ghost, ReplayBudget, Controls, Back
};

class SettingsPanel final : public Scene {
public:
    explicit SettingsPanel(App& app) : app_(app), services_(app.services) {}

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Settings; }
    [[nodiscard]] bool overlay() const override { return true; }
    void update() override;
    void draw() override {
        // The controls page is drawn in its place.
        if (covered()) return;
        begin_ui();
        draw_panel("SETTINGS", rows(), choice_, "Your online name is on the Online page");
        end_ui();
    }

private:
    [[nodiscard]] std::vector<PanelRow> rows() const;
    void change(SettingRow row, const PanelAction& action);

    App& app_;
    Services& services_;
    int choice_ = 0;
};

std::vector<PanelRow> SettingsPanel::rows() const {
    const Audio& audio = services_.audio;
    const Settings& settings = services_.settings;
    const auto level = [&](float share) {
        return audio.ready() ? std::to_string(static_cast<int>(share * 100.0f + 0.5f)) + "%" : std::string("muted");
    };
    return std::vector<PanelRow>{
        {"Volume", level(audio.volume()), audio.ready()},
        {"Music", level(settings.music_volume), audio.ready()},
        {"Effects", level(settings.effects_volume), audio.ready()},
        {"Fullscreen", on_off(IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE)), true},
        {"Interface size", std::to_string(static_cast<int>(ui_preference() * 100.0f + 0.5f)) + "%", true},
        {"Damage numbers", on_off(settings.damage_numbers), true},
        {"Parry marks", on_off(settings.parry_marks), true},
        {"Screen shake", on_off(settings.screen_shake), true},
        {"Hit pauses", on_off(settings.hit_pauses), true},
        {"Hit flashes", on_off(settings.hit_flashes), true},
        {"Colour-blind seat colours", on_off(settings.safe_colors), true},
        {"Seat shapes", on_off(settings.seat_marks), true},
        {"Ghost of your best", on_off(settings.ghost), true},
        {"Replays kept",
         format_bytes(static_cast<std::uintmax_t>(settings.replay_budget_mb) * 1024 * 1024) + " (" +
             format_bytes(app_.replays_used.bytes) + " used)",
         true},
        {"Controls", "", true},
        {"Back", "", true}};
}

void SettingsPanel::update() {
    const PanelAction action = update_panel(services_.nav, rows(), choice_);
    change(static_cast<SettingRow>(choice_), action);
    app_.apply_display_settings();
    if (action.picked == static_cast<int>(SettingRow::Controls)) {
        scenes().push(make_controls_panel(app_));
    } else if (action.closed || action.picked == static_cast<int>(SettingRow::Back)) {
        scenes().pop();
    }
}

// Left and right on the chosen row, or Enter, which flips what is on or off.
void SettingsPanel::change(SettingRow row, const PanelAction& action) {
    Settings& settings = services_.settings;
    Audio& audio = services_.audio;
    const bool flip = action.change != 0 || action.picked == choice_;
    const float step = static_cast<float>(action.change);
    const auto toggle = [flip](bool& value) {
        if (flip) value = !value;
    };
    switch (row) {
        case SettingRow::Volume:
            if (action.change != 0) audio.set_volume(audio.volume() + 0.1f * step);
            break;
        case SettingRow::Music:
        case SettingRow::Effects:
            if (action.change != 0) {
                float& share = row == SettingRow::Music ? settings.music_volume : settings.effects_volume;
                share = std::clamp(std::round(share * 10.0f + step) / 10.0f, 0.0f, 1.0f);
                audio.set_levels(settings.music_volume, settings.effects_volume);
            }
            break;
        case SettingRow::Fullscreen:
            if (flip) ToggleBorderlessWindowed();
            break;
        case SettingRow::Interface:
            if (action.change != 0) set_ui_preference(ui_preference() + 0.25f * step);
            break;
        case SettingRow::DamageNumbers: toggle(settings.damage_numbers); break;
        case SettingRow::ParryMarks: toggle(settings.parry_marks); break;
        case SettingRow::ScreenShake: toggle(settings.screen_shake); break;
        case SettingRow::HitPauses: toggle(settings.hit_pauses); break;
        case SettingRow::HitFlashes: toggle(settings.hit_flashes); break;
        case SettingRow::SafeColors: toggle(settings.safe_colors); break;
        case SettingRow::SeatMarks: toggle(settings.seat_marks); break;
        case SettingRow::Ghost: toggle(settings.ghost); break;
        case SettingRow::ReplayBudget:
            if (flip) {
                const auto& budgets = kReplayBudgetsMb;
                const int at = static_cast<int>(std::find(budgets.begin(), budgets.end(), settings.replay_budget_mb) -
                                                budgets.begin());
                const int by = action.change != 0 ? action.change : 1;
                const int count = static_cast<int>(budgets.size());
                settings.replay_budget_mb = budgets[static_cast<std::size_t>(((at + by) % count + count) % count)];
                app_.keep_replays_in_budget();
            }
            break;
        case SettingRow::Controls:
        case SettingRow::Back: break;
    }
}

// ---- The controls page ------------------------------------------------------------

constexpr const char* kActionNames[] = {"Up", "Down", "Left", "Right", "Jump", "Dash", "Swing", "Draw and shoot"};
constexpr int KeyLayout::* kActionFields[] = {&KeyLayout::up,   &KeyLayout::down, &KeyLayout::left,
                                              &KeyLayout::right, &KeyLayout::jump, &KeyLayout::dash,
                                              &KeyLayout::swing, &KeyLayout::shoot};
constexpr int kActions = 8;

// Each keyboard seat's keys, rebound by picking an action and pressing a key.
class ControlsPanel final : public Scene {
public:
    explicit ControlsPanel(App& app) : app_(app), settings_(app.services.settings) {}

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Settings; }
    [[nodiscard]] bool overlay() const override { return true; }
    [[nodiscard]] bool takes_keys() const override { return waiting_ >= 0; }
    void update() override;
    void draw() override;

private:
    [[nodiscard]] KeyLayout& layout() const { return device_ == 0 ? settings_.mouse_keys : settings_.arrow_keys; }
    [[nodiscard]] std::vector<PanelRow> rows() const;
    void listen();

    App& app_;
    Settings& settings_;
    int choice_ = 1;
    int device_ = 0;    // 0 the mouse and keyboard seat, 1 the arrow keys seat
    int waiting_ = -1;  // the action listening for a key, or -1
};

std::vector<PanelRow> ControlsPanel::rows() const {
    std::vector<PanelRow> rows;
    rows.push_back({"Seat", device_ == 0 ? "mouse and keyboard" : "arrow keys", true});
    for (int action = 0; action < kActions; ++action) {
        rows.push_back({kActionNames[action],
                        waiting_ == action ? "press a key" : key_label(layout().*kActionFields[action]), true, false,
                        true});
    }
    rows.push_back({"Reset to defaults", "", true});
    rows.push_back({"Back", "", true});
    return rows;
}

void ControlsPanel::update() {
    if (waiting_ >= 0) {
        listen();
        return;
    }
    const PanelAction action = update_panel(app_.services.nav, rows(), choice_);
    if (choice_ == 0 && (action.change != 0 || action.picked == 0)) device_ = 1 - device_;
    if (action.picked >= 1 && action.picked <= kActions) waiting_ = action.picked - 1;
    if (action.picked == kActions + 1) {
        layout() = default_layout(device_ == 0 ? Binding::MouseKeyboard : Binding::Keyboard);
        set_key_layouts(settings_.mouse_keys, settings_.arrow_keys);
    }
    if (action.closed || action.picked == kActions + 2) scenes().pop();
}

// The key or button pressed for the action waiting. A key another action had
// swaps over to it, so none is lost.
void ControlsPanel::listen() {
    if (IsKeyPressed(KEY_ESCAPE) || pad_pressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT)) {
        waiting_ = -1;
        return;
    }
    int code = 0;
    for (int key = GetKeyPressed(); key != 0 && code == 0; key = GetKeyPressed()) {
        if (key != KEY_ESCAPE && key_name(key) != "?") code = key;
    }
    for (int button = MOUSE_BUTTON_LEFT; button <= MOUSE_BUTTON_EXTRA && code == 0; ++button) {
        if (IsMouseButtonPressed(button)) code = -1 - button;
    }
    if (code == 0) return;
    KeyLayout& keys = layout();
    const int previous = keys.*kActionFields[waiting_];
    for (int other = 0; other < kActions; ++other) {
        if (other != waiting_ && keys.*kActionFields[other] == code) keys.*kActionFields[other] = previous;
    }
    keys.*kActionFields[waiting_] = code;
    set_key_layouts(settings_.mouse_keys, settings_.arrow_keys);
    waiting_ = -1;
}

void ControlsPanel::draw() {
    begin_ui();
    if (waiting_ >= 0) {
        draw_panel("CONTROLS", rows(), choice_,
                   std::string("Press a key or mouse button for ") + kActionNames[waiting_] + ", or Esc to keep it");
    } else {
        draw_panel("CONTROLS", rows(), choice_,
                   "Pads are fixed: sticks, A jump, B dash, RB swing, LB draw. A key in use elsewhere swaps.");
    }
    end_ui();
}

// ---- How to play ----------------------------------------------------------------

class HelpPanel final : public Scene {
public:
    explicit HelpPanel(App& app) : app_(app) {}

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Panel; }
    [[nodiscard]] bool overlay() const override { return true; }
    [[nodiscard]] bool covers_rows() const override { return true; }
    void update() override {
        // It closes on any of the keys that leave a panel.
        const MenuInput& nav = app_.services.nav;
        if (nav.back || nav.confirm || nav.pad_start) scenes().pop();
    }
    void draw() override {
        begin_ui();
        draw_help();
        end_ui();
    }

private:
    App& app_;
};

// ---- Joining by address ------------------------------------------------------------

class AddressPanel final : public Scene {
public:
    explicit AddressPanel(App& app) : app_(app) {
        choice_ = app.services.settings.recent_hosts.empty() ? 0 : 1;
        // Whatever was typed into the menu to get here is not an address.
        while (GetCharPressed() != 0) {
        }
    }

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Panel; }
    [[nodiscard]] bool overlay() const override { return true; }
    [[nodiscard]] bool takes_keys() const override { return true; }
    void update() override;
    void draw() override {
        begin_ui();
        draw_panel("JOIN BY ADDRESS", rows(), choice_,
                   "an address, or a name, with :PORT if the host is not on " + std::to_string(kDefaultPort));
        end_ui();
    }

private:
    [[nodiscard]] std::vector<PanelRow> rows() const {
        std::vector<PanelRow> rows{{"Address", app_.typed_address, true, true}};
        for (const std::string& host : app_.services.settings.recent_hosts) rows.push_back({host, "", true, false});
        rows.push_back({"Back", "", true, false});
        return rows;
    }

    App& app_;
    int choice_ = 0;
};

void AddressPanel::update() {
    // The field takes letters, so only the arrows, Enter, Esc, and the pads
    // move through the panel.
    MenuInput keys;
    keys.up = IsKeyPressed(KEY_UP) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_UP);
    keys.down = IsKeyPressed(KEY_DOWN) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN);
    keys.confirm = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) ||
                   pad_pressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN) || pad_pressed(GAMEPAD_BUTTON_MIDDLE_RIGHT);
    keys.back = IsKeyPressed(KEY_ESCAPE) || pad_pressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT);
    if (type_into(app_.typed_address, 64, address_character)) choice_ = 0;

    const std::vector<PanelRow> list = rows();
    const PanelAction action = update_panel(keys, list, choice_);
    const int last = static_cast<int>(list.size()) - 1;
    if (action.closed || action.picked == last) {
        scenes().pop();
        return;
    }
    if (action.picked < 0) return;
    const std::string address = action.picked == 0
                                    ? app_.typed_address
                                    : app_.services.settings.recent_hosts[static_cast<std::size_t>(action.picked - 1)];
    if (address.empty()) {
        app_.services.status.say("type the host's address, like 192.168.1.20", 3.0);
        return;
    }
    scenes().pop();
    app_.go_online(false, address, kDefaultPort);
}

// ---- The sandbox's tuning ------------------------------------------------------------

class TuningPanel final : public Scene {
public:
    explicit TuningPanel(App& app) : app_(app) {}

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Panel; }
    [[nodiscard]] bool overlay() const override { return true; }
    void update() override;
    void draw() override {
        begin_ui();
        app_.tuner->draw(app_.config);
        end_ui();
    }

private:
    App& app_;
};

void TuningPanel::update() {
    const Tuner::Result result = app_.tuner->update(app_.services.nav, app_.config);
    // The sliders change the numbers as they move, so the match is handed them
    // as they move too.
    app_.match.use_config(app_.config);
    if (!result.status.empty()) app_.services.status.say(result.status, 4.0);
    if (!result.closed) return;
    scenes().pop();
    if (!result.restart) return;
    // Gravity lives in the round's state, and a new opponent needs a seat.
    for (int seat = 1; seat < app_.match.seats; ++seat) {
        if (!app_.match.controllers[seat].human) app_.match.specs[static_cast<std::size_t>(seat)] = app_.tuner->opponent();
    }
    app_.restart_match();
}

// ---- An online failure ------------------------------------------------------------

// What went wrong, in full, over the menu's Online page, with a choice to try
// again or go back; never blank.
class OnlineFailurePanel final : public Scene {
public:
    OnlineFailurePanel(App& app, std::string title, const std::string& problem)
        : app_(app),
          title_(std::move(title)),
          problem_(problem.empty() ? std::string("The connection to the lobby failed.") : problem) {}

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Panel; }
    [[nodiscard]] bool overlay() const override { return true; }
    void update() override;
    void draw() override {
        begin_ui();
        draw_failure(layout_failure(problem_), title_, retry_label(), choice_);
        end_ui();
    }

private:
    [[nodiscard]] std::string retry_label() const {
        if (app_.retry_hosting) return "Try again: host the lobby";
        if (app_.retry_address.empty() || app_.retry_address == "lan") return "Try again: look on this network";
        return "Try again: join " + app_.retry_address;
    }

    App& app_;
    std::string title_;
    std::string problem_;
    int choice_ = 0;
};

void OnlineFailurePanel::update() {
    const FailurePanel panel = layout_failure(problem_);
    ListView choices;
    choices.resize(2, 2);
    choices.select(choice_);
    const ListInput input = list_input(app_.services.nav, choices, [&](int place) { return panel.choices[place]; });
    int picked = choices.update(input);
    choice_ = choices.selected();
    if (app_.services.nav.back) picked = 1;
    if (picked < 0) return;
    scenes().pop();
    if (picked == 0) app_.go_online(app_.retry_hosting, app_.retry_address, app_.retry_port);
}

}  // namespace

std::unique_ptr<Scene> make_pause_panel(App& app) { return std::make_unique<PausePanel>(app); }
std::unique_ptr<Scene> make_settings_panel(App& app) { return std::make_unique<SettingsPanel>(app); }
std::unique_ptr<Scene> make_controls_panel(App& app) { return std::make_unique<ControlsPanel>(app); }
std::unique_ptr<Scene> make_help_panel(App& app) { return std::make_unique<HelpPanel>(app); }
std::unique_ptr<Scene> make_address_panel(App& app) { return std::make_unique<AddressPanel>(app); }
std::unique_ptr<Scene> make_tuning_panel(App& app) { return std::make_unique<TuningPanel>(app); }
std::unique_ptr<Scene> make_failure_panel(App& app, const std::string& title, const std::string& problem) {
    return std::make_unique<OnlineFailurePanel>(app, title, problem);
}

}  // namespace keyumi::client
