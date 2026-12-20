// The menu's scenes, the menu and the local join screen, and the rows that set a match up.

#include <cstdlib>

#include "app.hpp"
#include "join.hpp"
#include "palette.hpp"
#include "paths.hpp"
#include "scenes.hpp"
#include "ui.hpp"

namespace keyumi::client {

namespace {

// The name lobbies see when none was set: whoever is logged in.
std::string login_name() {
    if (const char* user = std::getenv("USER"); user != nullptr && *user != '\0') return user;
    if (const char* user = std::getenv("USERNAME"); user != nullptr && *user != '\0') return user;
    return "player";
}

// The menu, on whichever of its pages it is on. Its rows and their choice
// are the session's (Menu), since the lobby sets its match up with the same
// rows; this scene reads the keys over them and opens what they pick.
class MenuScene final : public Scene {
public:
    explicit MenuScene(App& app) : app_(app), services_(app.services) {}

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Menu; }
    void update() override;
    void update_under() override {
        lay_out_menu(app_.menu, ui_height());
        app_.update_showcase();
        services_.vfx.update(services_.frame_seconds);
    }
    void draw() override {
        // How to play takes the whole screen over the backdrop.
        const Scene* over = scenes().above(this);
        app_.draw_menu_screen(over == nullptr || !over->covers_rows());
    }
    void resumed() override { app_.rebuild_menu(); }
    [[nodiscard]] bool takes_keys() const override { return naming(); }

private:
    // The name row takes letters and Space as they are typed.
    [[nodiscard]] bool naming() const {
        return !app_.menu.entries.empty() && app_.menu.chosen().action == MenuAction::NameField;
    }
    void follow_name_field();
    void activate(const MenuEntry& entry);
    void go_back();

    App& app_;
    Services& services_;
};

void MenuScene::update() {
    Menu& menu = app_.menu;
    lay_out_menu(menu, ui_height());
    // The Local page's bottom-right button, outside its list of rows.
    if (menu.page == MenuPage::Local && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) &&
        CheckCollisionPointRec(ui_mouse(), back_to_players_box(ui_width(), ui_height()))) {
        go_back();
        return;
    }
    app_.update_showcase();
    // While the name row is chosen only the arrows, Enter, and Esc move
    // through the page.
    const MenuInput keys = naming() ? typing_input() : services_.nav;
    const bool pinned = menu_pinned(menu);
    const ListInput input = list_input(keys, menu.list, [&](int place) { return menu_row(place, ui_width(), pinned); });
    // A click on a setup row's arrow steps it that way, not on.
    int arrow_step = 0;
    if (input.clicked && input.pointed >= 0 && input.pointed < static_cast<int>(menu.entries.size())) {
        const MenuEntry& pointed = menu.entries[static_cast<std::size_t>(input.pointed)];
        const int position = menu.list.position(input.pointed);
        if (pointed.adjustable() && position >= 0) {
            const Rectangle row = menu_row(position, ui_width(), pinned);
            arrow_step = arrow_pointed(row.x + 18.0f, row.y, row.height, pointed.title, Type::Label);
        }
    }
    bool activated = menu.list.update(input, [&](int row) { return menu.row_enabled(row); }) >= 0;
    follow_name_field();

    // Left and right change a setup row; Enter on one steps it on.
    const MenuInput& nav = services_.nav;
    const int left_right = (nav.right ? 1 : 0) - (nav.left ? 1 : 0);
    const MenuEntry current = menu.chosen();
    if (current.adjustable()) {
        if (arrow_step != 0) {
            app_.adjust_entry(current, arrow_step);
        } else {
            if (left_right != 0) app_.adjust_entry(current, left_right);
            if (activated) app_.adjust_entry(current, 1);
        }
        activated = false;
    }
    // Back goes the way you came: from setting a match up to the join
    // screen, from the rest to the top. Only the key quits from the top,
    // since a pad's B is too easy to press by habit and the menu has a Quit
    // entry.
    const MenuEntry entry = menu.chosen();
    if (menu.page != MenuPage::Top && keys.back) {
        go_back();
        return;
    }
    if (menu.page == MenuPage::Top && IsKeyPressed(KEY_ESCAPE)) {
        app_.quit = true;
    } else if (activated && entry.enabled) {
        activate(entry);
    }
    services_.vfx.update(services_.frame_seconds);
}

// The name row's title is the name itself, as it is typed.
void MenuScene::follow_name_field() {
    Settings& settings = services_.settings;
    if (naming() && type_into(settings.name, kMaxNameLength, name_character)) {
        app_.player_name = settings.name.empty() ? login_name() : settings.name;
    }
    for (MenuEntry& row : app_.menu.entries) {
        if (row.action != MenuAction::NameField) continue;
        const bool caret = naming() && std::fmod(GetTime(), 1.0) < 0.5;
        const std::string shown =
            settings.name.empty() && !naming() ? app_.player_name + " (from this computer)" : settings.name;
        row.title = "Your name: " + shown + (caret ? "_" : "");
    }
}

void MenuScene::activate(const MenuEntry& entry) {
    Menu& menu = app_.menu;
    switch (entry.action) {
        case MenuAction::Quit: app_.quit = true; break;
        case MenuAction::OpenPage:
            if (menu.page == MenuPage::Top) menu.opened_from = menu.selected();
            menu.page = entry.opens;
            menu.list.select(0);
            app_.rebuild_menu();
            break;
        case MenuAction::Back: go_back(); break;
        case MenuAction::Viewer: scenes().push(make_viewer_scene(app_, "")); break;
        case MenuAction::Maps:
            scenes().push(make_maps_scene(app_, menu.modes.empty() ? "" : named_map_of(app_.mode_path())));
            break;
        case MenuAction::Help: scenes().push(make_help_panel(app_)); break;
        case MenuAction::Settings: scenes().push(make_settings_panel(app_)); break;
        case MenuAction::JoinScreen:
            menu.opened_from = menu.selected();
            scenes().push(make_join_scene(app_, false));
            break;
        case MenuAction::Hiscores: {
            const std::optional<BoardId> board = app_.board_now();
            scenes().push(make_hiscores_scene(app_, board ? board->key : "", false));
            break;
        }
        case MenuAction::HiscoresBoard: {
            // The board the setup names, on its own page, where the bots'
            // times and their replays are a tab away; the index when the
            // mode has no board.
            const std::optional<BoardId> board = app_.board_now();
            scenes().push(make_hiscores_scene(app_, board ? board->key : "", board.has_value()));
            break;
        }
        case MenuAction::Replays: scenes().push(make_replays_scene(app_)); break;
        case MenuAction::JoinAddress: scenes().push(make_address_panel(app_)); break;
        case MenuAction::HostLan:
        case MenuAction::JoinLan: app_.go_online(entry.action == MenuAction::HostLan, "lan", kDefaultPort); break;
        case MenuAction::StartLocal: app_.start_local_match(entry); break;
        default: break;
    }
}

void MenuScene::go_back() {
    Menu& menu = app_.menu;
    if (menu.page == MenuPage::Local) {
        scenes().push(make_join_scene(app_, true));
        return;
    }
    menu.page = MenuPage::Top;
    menu.list.select(menu.opened_from);
    app_.rebuild_menu();
}

// The local join screen, over the menu: back to the title page, or on to the
// Local page set up for however many joined.
class JoinScene final : public Scene {
public:
    // Open with everyone who had joined when `keep`, else with whoever opened it.
    JoinScene(App& app, bool keep) : app_(app), services_(app.services) {
        app_.join->set_looks(services_.settings.looks);
        app_.join->open(keep);
    }

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Join; }
    void update() override;
    void draw() override {
        app_.draw_menu_screen(false);
        begin_ui();
        app_.join->draw(services_.status.shown(), &services_.sprites);
        end_ui();
    }

private:
    App& app_;
    Services& services_;
};

void JoinScene::update() {
    Menu& menu = app_.menu;
    JoinScreen& join = *app_.join;
    // Each seat's look is the settings', remembered as it changes.
    join.set_looks(services_.settings.looks);
    const JoinScreen::Result result = join.update(services_.nav);
    services_.settings.looks = join.looks();
    if (result == JoinScreen::Result::Back) {
        menu.page = MenuPage::Top;
        menu.list.select(menu.opened_from);
        app_.rebuild_menu();
        scenes().pop();
        return;
    }
    if (result == JoinScreen::Result::Start) {
        // Everyone's in: now the mode, set up for this many.
        menu.humans = join.count();
        menu.page = MenuPage::Local;
        menu.list.select(0);
        app_.refresh_after(Change::Players);
        scenes().pop();
        return;
    }
    services_.vfx.update(services_.frame_seconds);
}

}  // namespace

std::unique_ptr<Scene> make_menu_scene(App& app) { return std::make_unique<MenuScene>(app); }
std::unique_ptr<Scene> make_join_scene(App& app, bool keep) { return std::make_unique<JoinScene>(app, keep); }

// The players who joined here, then the chosen bots. One person at the
// keyboard plays as "human", with the first gamepad too.
SeatSpecs App::local_specs() {
    SeatSpecs specs = join->specs(campaign_mission >= 0 && menu.bots.empty() ? campaign_ally() : chosen_bot_spec(menu));
    if (join->count() == 0 || (join->count() == 1 && specs[0] == "mouse")) specs[0] = "human";
    return specs;
}

void App::switch_mode(int direction) {
    const int count = static_cast<int>(menu.modes.size());
    if (count == 0) return;
    // Round the listed modes, skipping those kept for --mode.
    menu.mode = next_fitting(count, menu.mode, direction,
                             [&](int mode) { return menu.modes[static_cast<std::size_t>(mode)].listed; });
    refresh_after(Change::Mode);
}

// Left and right on the arena, players, or variant row.
void App::adjust_setup(SetupRow row, int direction) {
    MatchSetup& setup = menu.setup;
    if (row == SetupRow::Arena && !menu.arenas.empty()) {
        const int count = static_cast<int>(menu.arenas.size());
        const int needed = players_adjustable(config) ? 2 : menu.mode_seats;
        // From the mode's own arena, the first in either direction.
        const int from = setup.arena < 0 ? (direction > 0 ? count - 1 : 0) : setup.arena;
        setup.arena = next_fitting(count, from, direction, [&](int index) {
            const ArenaChoice& choice = menu.arenas[static_cast<std::size_t>(index)];
            return arena_fits(config, choice) && choice.max_players >= needed;
        });
    } else if (row == SetupRow::Players) {
        // Never fewer seats than the players here.
        const bool party = menu.party_seats > 0;
        const int low = std::min(std::max(party ? 1 : 2, menu.humans), party ? menu.party_seats : 8);
        const int high = party ? menu.party_seats : setup_max_players(config, setup, menu.arenas);
        const int now = party ? config.party_size() : config.player_count;
        const int span = std::max(high - low + 1, 1);
        setup.players = low + ((std::clamp(now, low, high) - low + direction) % span + span) % span;
    } else if (row == SetupRow::Goal) {
        const int low = goal_min(config);
        const int span = goal_max(config) - low + 1;
        setup.goal = low + (goal_of(config) - low + direction + span) % span;
    } else if (row == SetupRow::Variant) {
        const int count = static_cast<int>(Variant::Count);
        setup.variant = static_cast<Variant>((static_cast<int>(setup.variant) + direction + count) % count);
    }
    refresh_after(Change::Setup);
}

// Left and right on the mission row: the next mission open to play.
void App::adjust_mission(int direction) {
    menu.mission = next_fitting(static_cast<int>(campaign.missions.size()), menu.mission, direction,
                                [&](int mission) { return mission_open(mission); });
    refresh_after(Change::Mission);
}

// Left and right on the bots row: the next tier that will load.
void App::adjust_bots(int direction) {
    menu.bot = next_fitting(static_cast<int>(menu.bots.size()), menu.bot, direction,
                            [&](int bot) { return menu.bots[static_cast<std::size_t>(bot)].enabled; });
    refresh_after(Change::Bots);
}

// Left and right on a row that sets the match up; false for any other row.
bool App::adjust_entry(const MenuEntry& row, int direction) {
    switch (row.action) {
        case MenuAction::Mode: switch_mode(direction); return true;
        case MenuAction::Mission: adjust_mission(direction); return true;
        case MenuAction::Arena: adjust_setup(SetupRow::Arena, direction); return true;
        case MenuAction::Players: adjust_setup(SetupRow::Players, direction); return true;
        case MenuAction::Goal: adjust_setup(SetupRow::Goal, direction); return true;
        case MenuAction::Variant: adjust_setup(SetupRow::Variant, direction); return true;
        case MenuAction::Bots: adjust_bots(direction); return true;
        default: return false;
    }
}

void App::apply_display_settings() {
    const Settings& settings = services.settings;
    services.vfx.set_callouts(settings.damage_numbers, settings.parry_marks);
    services.vfx.set_comfort(settings.screen_shake, settings.hit_pauses, settings.hit_flashes);
    Presentation shown = session_presentation();
    shown.safe_colors = settings.safe_colors;
    shown.seat_marks = settings.seat_marks;
    set_session_presentation(shown);
}

}  // namespace keyumi::client
