// Going online: opening a lobby, following it into matches and back, and its scene.

#include <bit>

#include "app.hpp"
#include "renderer.hpp"
#include "scenes.hpp"
#include "ui.hpp"

namespace keyumi::client {

namespace {

// The lobby, from searching for hosts and knocking at one through to the
// lobby itself; its matches are scenes pushed over it.
class LobbyScene final : public Scene {
public:
    explicit LobbyScene(App& app) : app_(app), services_(app.services) {}

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Lobby; }
    void update() override;
    void draw() override;
    // The search's field to join by address takes the keys while it is chosen.
    [[nodiscard]] bool takes_keys() const override {
        return app_.online && app_.online->screen() == OnlineScreen::Searching &&
               (choice_ < 0 || app_.online->hosts_found().empty());
    }

private:
    // Each returns true to leave the lobby.
    bool search();
    bool lobby(double now_ms);
    void change_row(const LobbyRowRef& row, int left_right, double now_ms);
    void follow_backdrop();

    App& app_;
    Services& services_;
    int choice_ = 0;         // the row chosen; while searching, -1 is the address field
    int remove_armed = -1;   // the guest the host pressed Delete on once
    LobbyView shown_;
};

void LobbyScene::update() {
    const double now_ms = GetTime() * 1000.0;
    Online& online = *app_.online;
    shown_ = LobbyView{};
    shown_.look = services_.settings.looks.front();
    shown_.sprites = &services_.sprites;
    bool leave = false;
    switch (online.screen()) {
        case OnlineScreen::Searching:
            leave = search();
            // Joining an address made a new lobby, or failed back to the menu.
            if (scenes().top() != this) return;
            break;
        case OnlineScreen::Resolving:
        case OnlineScreen::Connecting: leave = services_.nav.back; break;
        case OnlineScreen::Lobby:
        case OnlineScreen::Playing: leave = lobby(now_ms); break;
        // follow_online takes a failure back to the menu.
        case OnlineScreen::Failed: break;
    }
    if (leave) {
        app_.leave_online();
        return;
    }
    follow_backdrop();
    services_.vfx.update(services_.frame_seconds);
}

// The hosts found, then a field to join by address. The field keeps the keys
// once something is typed in it, however the list changes; choice_ is -1 for
// the field, so it stays the field however many hosts come and go.
bool LobbyScene::search() {
    Online& online = *app_.online;
    const int found = static_cast<int>(online.hosts_found().size());
    if (choice_ >= found) choice_ = found > 0 ? found - 1 : 0;
    bool typing = choice_ < 0 || found == 0;
    if (typing && !app_.typed_address.empty()) choice_ = -1;
    const MenuInput keys = typing ? typing_input() : services_.nav;
    const std::vector<Rectangle> boxes = search_rows(online);
    ListView list(ListView::Follow::Edges, false);
    list.resize(found + 1, found + 1);
    list.select(typing ? found : choice_);
    ListInput input = list_input(keys, list, [&](int place) { return boxes[static_cast<std::size_t>(place)]; });
    input.confirm = false;
    const int clicked = list.update(input);
    choice_ = list.selected() == found ? -1 : list.selected();
    typing = choice_ < 0 || found == 0;
    if (typing) type_into(app_.typed_address, 64, address_character);
    // A click on a host joins it; one on the field only gives it the keys.
    if (clicked >= 0 && clicked < found) {
        online.choose(clicked);
        choice_ = 0;
    } else if (keys.confirm && typing && app_.typed_address.empty()) {
        services_.status.say("type the host's address, like 192.168.1.20", 3.0);
    } else if (keys.confirm && typing) {
        // Searching gives way to knocking at that address, in a lobby of
        // its own; one that cannot open fails back to the Online page.
        app_.menu.page = MenuPage::Online;
        app_.menu.list.select(0);
        if (app_.open_online(false, app_.typed_address, kDefaultPort)) app_.enter_lobby();
        return false;
    } else if (keys.confirm) {
        online.choose(choice_);
        choice_ = 0;
    }
    shown_.chosen = typing ? found : choice_;
    shown_.address = app_.typed_address;
    return keys.back;
}

// The lobby's own rows: up and down choose a row, or the pointer does; a
// click steps the row's value on, as Right does, and a right click back.
// Enter is the lobby's own: the host starts, a guest is ready or not.
bool LobbyScene::lobby(double now_ms) {
    Online& online = *app_.online;
    Menu& menu = app_.menu;
    const MenuInput& nav = services_.nav;
    const std::vector<LobbyRowRef> rows = lobby_rows(online, menu);
    const std::vector<LobbyMember>& members = online.members();
    const LobbyLayout layout = lay_out_lobby(online, menu);
    ListView list(ListView::Follow::Edges, false);
    list.resize(static_cast<int>(rows.size()), static_cast<int>(rows.size()));
    list.select(choice_);
    ListInput input = list_input(nav, list, [&](int place) { return layout.rows[static_cast<std::size_t>(place)]; });
    input.confirm = false;
    const bool clicked = list.update(input) >= 0;
    const bool right_clicked = input.pointed >= 0 && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT);
    if (right_clicked) list.select(input.pointed);
    choice_ = list.selected();
    const LobbyRowRef row = rows[static_cast<std::size_t>(choice_)];
    // A click on a choice row's left arrow steps it back; any other click
    // on it steps it on, as before.
    int arrow_step = 0;
    if (clicked && input.pointed >= 0 && input.pointed < static_cast<int>(rows.size())) {
        const LobbyRowRef& pointed = rows[static_cast<std::size_t>(input.pointed)];
        const bool choice_row = pointed.kind == LobbyRow::Seat || pointed.kind == LobbyRow::Outfit ||
                                pointed.kind == LobbyRow::Colour ||
                                (pointed.kind == LobbyRow::Setup &&
                                 menu.entries[static_cast<std::size_t>(pointed.index)].adjustable());
        if (choice_row) {
            const Rectangle& box = layout.rows[static_cast<std::size_t>(input.pointed)];
            if (CheckCollisionPointRec(ui_mouse(), arrow_boxes(box.x + 16.0f, box.y, box.height, "", Type::Label)[0])) {
                arrow_step = -1;
            }
        }
    }
    const int left_right = arrow_step != 0 ? arrow_step : clicked ? 1 : right_clicked ? -1 : (nav.right ? 1 : 0) - (nav.left ? 1 : 0);
    const bool counting = online.countdown(now_ms) > 0;
    change_row(row, left_right, now_ms);
    const bool on_armed = row.kind == LobbyRow::Member && row.index < static_cast<int>(members.size()) &&
                          members[static_cast<std::size_t>(row.index)].index == remove_armed;
    if (!on_armed) remove_armed = -1;
    if (online.hosting()) {
        if (nav.confirm && counting) {
            online.cancel_start();
        } else if (nav.confirm) {
            online.start(now_ms);
        }
        // The address to give friends, ready to paste.
        if (IsKeyPressed(KEY_C)) {
            const std::string where = host_address(online);
            if (!where.empty()) {
                SetClipboardText(where.c_str());
                services_.status.say("copied " + where + ": paste it to your friends", 3.0);
            }
        }
    } else if (nav.confirm) {
        online.set_ready(!online.says_ready());
    }
    shown_.chosen = choice_;
    shown_.remove_armed = remove_armed;
    shown_.look = services_.settings.looks.front();
    // Back calls off a count to a match before it leaves anything.
    if (nav.back && online.hosting() && counting) {
        online.cancel_start();
        return false;
    }
    return nav.back;
}

// Left and right, or a click, on a row: the setup, ready, the seat asked
// for, the look, or, for the host, Delete twice on a guest to remove them.
void LobbyScene::change_row(const LobbyRowRef& row, int left_right, double now_ms) {
    Online& online = *app_.online;
    const std::vector<LobbyMember>& members = online.members();
    const GameConfig* next = online.next_config();
    const int seats = next != nullptr ? next->party_size() : kMaxPlayers;
    const bool counting = online.countdown(now_ms) > 0;
    std::optional<PlayerLook>& look = services_.settings.looks.front();
    switch (row.kind) {
        case LobbyRow::Setup:
            if (left_right != 0 && !counting &&
                app_.adjust_entry(app_.menu.entries[static_cast<std::size_t>(row.index)], left_right)) {
                online.set_mode(app_.config, app_.lobby_title(), app_.lobby_summary(), now_ms);
            }
            break;
        case LobbyRow::Ready:
            if (left_right != 0) online.set_ready(!online.says_ready());
            break;
        case LobbyRow::Seat:
            // A seat request goes round: any seat, then each seat in turn.
            if (left_right != 0) {
                const int choices = seats + 1;
                online.want_seat((online.wanted_seat() + 1 + left_right + choices) % choices - 1);
            }
            break;
        case LobbyRow::Outfit:
        case LobbyRow::Colour:
            if (left_right != 0) {
                // From what this member's seat wears until it picks.
                int seat = 0;
                for (const LobbyMember& member : members) {
                    if (member.index == online.index() && member.seats != 0) seat = std::countr_zero(member.seats);
                }
                PlayerLook picked = look.value_or(default_look(seat));
                if (row.kind == LobbyRow::Outfit) picked.kit = (picked.kit + left_right + kKitCount) % kKitCount;
                if (row.kind == LobbyRow::Colour) picked.hue = (picked.hue + left_right + kHueCount) % kHueCount;
                look = picked;
                online.set_look(picked.kit, picked.hue);
            }
            break;
        case LobbyRow::Member: {
            // Delete twice removes a guest; anything else keeps them.
            const bool remove_key =
                IsKeyPressed(KEY_DELETE) || IsKeyPressed(KEY_BACKSPACE) || pad_pressed(GAMEPAD_BUTTON_RIGHT_FACE_UP);
            const int index = members[static_cast<std::size_t>(row.index)].index;
            if (remove_key && remove_armed == index) {
                online.remove(index);
                remove_armed = -1;
            } else if (remove_key) {
                remove_armed = index;
            }
            break;
        }
    }
}

// Behind the lobby, the arena the next match plays in; a guest plays the
// host's rules, so they are its own too.
void LobbyScene::follow_backdrop() {
    const Online& online = *app_.online;
    const GameConfig* next = online.next_config();
    if (next == nullptr || app_.next_rules_hash.of(*next) == app_.backdrop_hash) return;
    app_.backdrop_hash = app_.next_rules_hash.of(*next);
    if (!online.hosting()) app_.config = *next;
    game_state_reset(app_.match.backdrop, *next, app_.options.seed);
}

void LobbyScene::draw() {
    const double now_ms = GetTime() * 1000.0;
    const RenderContext context{&services_.sprites, &services_.vfx, {}, app_.theme_now()};
    draw_scene(app_.match.backdrop, app_.config, app_.view, context, false);
    const std::string status = services_.status.shown();
    shown_.status = status.empty() ? app_.online->status() : status;
    begin_ui();
    draw_lobby(*app_.online, app_.menu, shown_, app_.match.backdrop, now_ms);
    end_ui();
}

}  // namespace

std::unique_ptr<Scene> make_lobby_scene(App& app) { return std::make_unique<LobbyScene>(app); }

std::string App::mode_title() {
    if (campaign_mission >= 0) return campaign.missions[static_cast<std::size_t>(campaign_mission)].title;
    return menu.modes.empty() ? std::string("match") : menu.modes[static_cast<std::size_t>(menu.mode)].title;
}

// What a lobby calls the match: the mode, and the arena when the menu
// chose one other than the mode's own.
std::string App::lobby_title() {
    std::string title = mode_title();
    const int arena = menu.setup.arena;
    if (campaign_mission < 0 && setup_applies(config) && arena >= 0 && arena < static_cast<int>(menu.arenas.size()) &&
        menu.arenas[static_cast<std::size_t>(arena)].stem != named_map_of(mode_path())) {
        title += " on " + menu.arenas[static_cast<std::size_t>(arena)].title;
    }
    if (campaign_mission < 0 && setup_applies(config) && menu.setup.variant != Variant::Standard) {
        title += std::string(", ") + variant_title(menu.setup.variant);
    }
    return title;
}

// The host's setup as its rows say it, for guests to read: "Arena: Pillars".
std::vector<std::string> App::lobby_summary() {
    std::vector<std::string> lines;
    for (const MenuEntry& entry : menu.entries) {
        if (entry.adjustable()) lines.push_back(entry.title);
    }
    return lines;
}

// Opens a lobby, hosting this mode or joining one; false, with the reason in
// a panel over the menu, when it cannot.
bool App::open_online(bool hosting, const std::string& address, std::uint16_t port) {
    online = std::make_unique<Online>();
    retry_hosting = hosting;
    retry_address = address;
    retry_port = port;
    // Online this player wears the first seat's look, or its seat's own if it
    // never picked one, and a guest left to itself with --autostart is ready
    // at once.
    const std::optional<PlayerLook>& look = services.settings.looks.front();
    online->set_look(look ? look->kit : -1, look ? look->hue : -1);
    online->set_ready(options.autostart > 0);
    if (hosting) online->autostart(options.autostart);
    std::string error;
    const bool opened = hosting ? online->host(port, config, match.rules, options.seed, player_name, lobby_title(), error)
                                : online->join(address, player_name, error);
    if (!opened) {
        online.reset();
        show_online_failure(hosting ? "CAN'T HOST" : "CAN'T CONNECT", error);
        return false;
    }
    start_network();
    if (!hosting && !address.empty() && address != "lan") {
        // Remembered for next time, latest first.
        auto& hosts = services.settings.recent_hosts;
        hosts.erase(std::remove(hosts.begin(), hosts.end(), address), hosts.end());
        hosts.insert(hosts.begin(), address);
        if (hosts.size() > 5) hosts.resize(5);
    }
    return opened;
}

void App::go_online(bool hosting, const std::string& address, std::uint16_t port) {
    if (open_online(hosting, address, port)) enter_lobby();
}

// Back to playing alone, saying goodbye so the others know at once: a guest
// played the host's rules, so this mode's own are loaded again, on the
// menu's Online page, whatever was open.
void App::leave_online() {
    if (online) online->leave();
    match.online = nullptr;
    match.session.reset();
    match.netsim.reset();
    online.reset();
    online_match = 0;
    backdrop_hash = 0;
    results_at = -1.0;
    reset_to_menu();
    menu.page = MenuPage::Online;
    menu.list.select(0);
    refresh_after(Change::Online);
}

// Into the lobby just opened, whose page is the match's setup. Every way in,
// hosting, joining an address, or picking a host found, comes through here;
// a lobby already open, as searching was, gives way to it.
void App::enter_lobby() {
    // Online, each machine is one player; the lobby seats the rest.
    menu.humans = 1;
    menu.page = MenuPage::Lobby;
    menu.list.select(0);
    rebuild_menu();
    // The guests read the setup in words from the start.
    if (online && online->hosting()) online->set_mode(config, lobby_title(), lobby_summary(), GetTime() * 1000.0);
    if (Scene* open = scenes.find(SceneKind::Lobby)) {
        scenes.pop_to(open);
        scenes.replace(make_lobby_scene(*this));
    } else {
        scenes.push(make_lobby_scene(*this));
    }
}

// What went wrong online, in a panel over the menu with Try again and Back.
void App::show_online_failure(const std::string& title, const std::string& problem) {
    if (scenes.top() == nullptr || scenes.top()->kind() != SceneKind::Menu) reset_to_menu();
    scenes.push(make_failure_panel(*this, title, problem));
}

// Online: follow the lobby into each match and back out, and out of the
// lobby altogether when it fails.
void App::follow_online() {
    const SceneKind shown = showing();
    if (!online || (shown != SceneKind::Lobby && shown != SceneKind::Match)) return;
    online->update(GetTime() * 1000.0);
    const OnlineScreen screen = online->screen();
    if (screen == OnlineScreen::Failed) {
        const std::string problem = online->problem();
        // Try again goes where this was: the host found, if it was found.
        if (!online->hosting() && !online->target().empty()) retry_address = online->target();
        // A guest the host never let in, or never answered, could not connect.
        const std::string title = online->hosting()          ? "CONNECTION PROBLEM"
                                  : online->members().empty() ? "CAN'T CONNECT"
                                                              : "DISCONNECTED";
        std::string saved;
        if (shown == SceneKind::Match) saved = save_recording(match);
        leave_online();
        show_online_failure(title, problem);
        if (!saved.empty()) services.status.say(saved, 6.0);
    } else if (screen == OnlineScreen::Playing && online->match_number() != online_match) {
        // A new match, or a rematch straight from the results.
        if (shown == SceneKind::Match) save_recording(match);
        online_match = online->match_number();
        config = online->setup().config;
        // A guest plays the host's rules, whatever its own menu had chosen.
        if (!online->hosting()) {
            campaign_mission = -1;
            match.rival.clear();
        }
        match.online = online.get();
        match.mode_name = "online";
        // The player's own seat is a person, unless --p1 names a bot to
        // play it, for trying matches out unattended.
        const std::string own = options.cli_specs[0].empty() ? std::string("human") : options.cli_specs[0];
        start_match(match, SeatSpecs{own, chosen_bot_spec(menu)}, services.ladder, config, services.vfx);
        paused = false;
        accumulator = 0.0;
        results_at = -1.0;
        if (shown != SceneKind::Match) scenes.push(make_match_scene(*this));
    } else if (screen != OnlineScreen::Playing && shown == SceneKind::Match) {
        // The host sent everyone back to the lobby.
        const std::string saved = save_recording(match);
        if (!saved.empty()) services.status.say(saved, 4.0);
        if (Scene* lobby = scenes.find(SceneKind::Lobby)) scenes.pop_to(lobby);
        results_at = -1.0;
        services.vfx.clear();
    }
}

}  // namespace keyumi::client
