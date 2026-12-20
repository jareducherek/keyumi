#include "menu.hpp"

#include <bit>
#include <cctype>
#include <cmath>
#include <fstream>

#include "keyumi/config_io.hpp"
#include "keyumi/version.hpp"
#include "map_browser.hpp"
#include "paths.hpp"
#include "renderer.hpp"
#include "ui.hpp"
#include "wrap.hpp"

namespace keyumi::client {

ModeChoice describe_mode(const std::filesystem::path& path) {
    ModeChoice choice;
    choice.path = path.string();
    choice.stem = path.stem().string();
    GameConfig ignored;
    ConfigParseResult result;
    config_load_file(choice.path, ignored, result);
    choice.title = result.name.empty() ? choice.stem : result.name;
    choice.listed = result.listed;
    return choice;
}

std::vector<ModeChoice> find_modes() {
    std::vector<ModeChoice> modes;
    // The base ruleset is the duel's, so it is only played by asking for it.
    ModeChoice standard = describe_mode(data_path("config/ruleset.toml"));
    standard.stem = "ruleset";
    standard.listed = false;
    modes.push_back(standard);

    std::error_code error;
    const std::filesystem::path directory = data_path("config/modes");
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
        if (entry.is_regular_file() && entry.path().extension() == ".toml") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    // The plain duel first, since it is the default game.
    std::stable_partition(files.begin(), files.end(),
                          [](const std::filesystem::path& path) { return path.stem() == "duel"; });
    for (const auto& file : files) modes.push_back(describe_mode(file));
    return modes;
}

std::string named_map_of(const std::string& mode) {
    std::ifstream in(mode);
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("map", 0) != 0) continue;
        const auto open = line.find('"');
        const auto close = open == std::string::npos ? open : line.find('"', open + 1);
        if (close != std::string::npos) return line.substr(open + 1, close - open - 1);
    }
    return {};
}

std::string load_ruleset(const std::string& path, GameConfig& config) {
    GameConfig loaded;  // start from defaults so removed keys revert
    ConfigParseResult result;
    if (!config_load_file(path, loaded, result)) {
        return "ruleset not found at " + path + ", using defaults";
    }
    if (!result.ok) {
        std::string message = "ruleset has " + std::to_string(result.errors.size()) + " problem(s): ";
        message += result.errors.front();
        // The valid lines still applied, so take the partial result rather
        // than discarding a tuning pass over one typo.
        config = loaded;
        return message;
    }
    config = loaded;
    return "loaded " + path;
}

std::vector<BotChoice> bot_choices(const Ladder& ladder, bool pvm, bool trial) {
    std::vector<BotChoice> choices;
    // The trials have their own bot: one trained to clear them fast.
    if (trial && FileExists(data_path("bots/speedrunner.kmlp").c_str())) {
        BotChoice runner;
        runner.title = "Speedrunner";
        runner.spec = "mlp:bots/speedrunner.kmlp@t1.0";
        choices.push_back(std::move(runner));
        return choices;
    }
    for (const LadderTier& tier : ladder.tiers) {
        BotChoice choice;
        choice.title = tier.name;
        choice.spec = "ladder:" + tier.name;
        if (pvm) choice.partner = !tier.scripted && !tier.monsters_path.empty();
        choice.enabled = tier.playable;
        choices.push_back(std::move(choice));
    }
    if (choices.empty()) {
        for (const double skill : {0.3, 0.6, 0.75, 0.9, 1.0}) {
            BotChoice choice;
            char text[32];
            std::snprintf(text, sizeof(text), "Bot %.2f", skill);
            choice.title = text;
            std::snprintf(text, sizeof(text), "bot:%.2f", skill);
            choice.spec = text;
            choices.push_back(std::move(choice));
        }
    }
    return choices;
}

int default_bot(const std::vector<BotChoice>& choices, const Ladder& ladder, bool pvm) {
    int chosen = -1;
    for (int index = 0; index < static_cast<int>(choices.size()); ++index) {
        const BotChoice& choice = choices[static_cast<std::size_t>(index)];
        if (!choice.enabled) continue;
        if (pvm) {
            if (choice.partner || chosen < 0) chosen = index;
        } else if (chosen < 0 && (ladder.tiers.empty() || ladder.tiers[static_cast<std::size_t>(index)].elo >= 1500.0)) {
            chosen = index;
        }
    }
    if (chosen < 0 && ladder.tiers.empty()) chosen = 2;
    return std::clamp(chosen, 0, std::max(static_cast<int>(choices.size()) - 1, 0));
}

bool menu_pinned(const Menu& menu) { return !menu.entries.empty() && menu.entries.front().action == MenuAction::Mode; }

namespace {

const BotChoice* chosen_bot(const Menu& menu) {
    if (menu.bot < 0 || menu.bot >= static_cast<int>(menu.bots.size())) return nullptr;
    return &menu.bots[static_cast<std::size_t>(menu.bot)];
}


}  // namespace

std::string chosen_bot_spec(const Menu& menu) {
    const BotChoice* bot = chosen_bot(menu);
    return bot != nullptr ? bot->spec : std::string("bot");
}

namespace {

// The rows that set up a match: the mode, then whichever of the arena, seats,
// length, variant, and bots it uses.
void add_setup_rows(Menu& menu, const GameConfig& config) {
    const bool pvm = config.pvm();
    const int seats = config.active_players();

    MenuEntry selector;
    selector.action = MenuAction::Mode;
    if (!menu.modes.empty()) {
        const ModeChoice& mode = menu.modes[static_cast<std::size_t>(menu.mode)];
        selector.title = "Mode: " + mode.title;
    }
    menu.entries.push_back(std::move(selector));

    if (menu.modes.size() > static_cast<std::size_t>(menu.mode) && menu.modes[static_cast<std::size_t>(menu.mode)].campaign) {
        MenuEntry mission;
        mission.action = MenuAction::Mission;
        mission.title = menu.mission_title;
        menu.entries.push_back(std::move(mission));
    }
    if (setup_applies(config) || is_trial(config)) {
        MenuEntry arena;
        arena.action = MenuAction::Arena;
        const int index = menu.setup.arena;
        if (index >= 0 && index < static_cast<int>(menu.arenas.size())) {
            arena.title = "Arena: " + menu.arenas[static_cast<std::size_t>(index)].title;
        } else {
            arena.title = "Arena: the mode's own";
        }
        menu.entries.push_back(std::move(arena));
    }
    if (setup_applies(config) && players_adjustable(config)) {
        MenuEntry players;
        players.action = MenuAction::Players;
        players.title = "Players: " + std::to_string(seats);
        menu.entries.push_back(std::move(players));
    }
    if (pvm && menu.party_seats > 1) {
        MenuEntry players;
        players.action = MenuAction::Players;
        players.title = "Players: " + std::to_string(seats);
        menu.entries.push_back(std::move(players));
    }
    if (setup_applies(config)) {
        MenuEntry goal;
        goal.action = MenuAction::Goal;
        const int target = goal_of(config);
        if (config.kills_to_win > 0) {
            goal.title = "First to: " + std::to_string(target) + " kills";
        } else {
            goal.title = "First to: " + std::to_string(target) + (target == 1 ? " round" : " rounds");
        }
        menu.entries.push_back(std::move(goal));
        MenuEntry variant;
        variant.action = MenuAction::Variant;
        variant.title = std::string("Variant: ") + variant_title(menu.setup.variant);
        variant.detail = variant_detail(menu.setup.variant);
        menu.entries.push_back(std::move(variant));
    }
    if (config.party_size() > 1 || !pvm) {
        MenuEntry bots;
        bots.action = MenuAction::Bots;
        const BotChoice* bot = chosen_bot(menu);
        bots.title = std::string(pvm ? "Partner: " : "Bots: ") + (bot != nullptr ? bot->title : "none");
        bots.enabled = !menu.bots.empty();
        menu.entries.push_back(std::move(bots));
    }
}

int seats_for_people(const GameConfig& config) { return config.pvm() ? config.party_size() : config.active_players(); }

bool start_fits(const Menu& menu, const GameConfig& config) {
    return std::max(menu.humans, 1) <= seats_for_people(config);
}


}  // namespace

void build_menu(Menu& menu, const std::string& ladder_error, const GameConfig& config) {
    menu.entries.clear();

    const auto section = [&](const char* title, MenuPage page) {
        MenuEntry entry;
        entry.title = title;
        entry.action = MenuAction::OpenPage;
        entry.opens = page;
        menu.entries.push_back(std::move(entry));
    };
    const auto back = [&] {
        MenuEntry entry;
        entry.title = "Back";
        entry.action = MenuAction::Back;
        menu.entries.push_back(std::move(entry));
    };
    switch (menu.page) {
        case MenuPage::Top: {
            MenuEntry local;
            local.title = "Local play";
            local.action = MenuAction::JoinScreen;
            menu.entries.push_back(std::move(local));
            section("Online", MenuPage::Online);
            MenuEntry hiscores;
            hiscores.title = "Hiscores";
            hiscores.action = MenuAction::Hiscores;
            menu.entries.push_back(std::move(hiscores));
            MenuEntry replays;
            replays.title = "Replays";
            replays.action = MenuAction::Replays;
            menu.entries.push_back(std::move(replays));
            MenuEntry settings;
            settings.title = "Settings";
            settings.action = MenuAction::Settings;
            menu.entries.push_back(std::move(settings));
            MenuEntry help;
            help.title = "How to play";
            help.action = MenuAction::Help;
            menu.entries.push_back(std::move(help));
            section("Tools", MenuPage::Tools);
            MenuEntry quit;
            quit.title = "Quit";
            quit.action = MenuAction::Quit;
            menu.entries.push_back(std::move(quit));
            break;
        }

        case MenuPage::Local: {
            add_setup_rows(menu, config);
            MenuEntry play;
            play.title = "Start";
            play.action = MenuAction::StartLocal;
            play.enabled = start_fits(menu, config);
            if (!play.enabled) {
                play.detail = "this seats " + std::to_string(seats_for_people(config)) + "; " +
                              std::to_string(menu.humans) + " of you joined";
            }
            menu.entries.push_back(std::move(play));
            MenuEntry hiscores;
            hiscores.title = "Hiscores";
            hiscores.action = MenuAction::HiscoresBoard;
            menu.entries.push_back(std::move(hiscores));
            if (!ladder_error.empty()) {
                MenuEntry missing;
                missing.title = "No bot ladder";
                missing.detail = ladder_error + ": build one with python -m keyumi.training.build_ladder runs/<run>";
                missing.enabled = false;
                menu.entries.push_back(std::move(missing));
            }
            break;
        }

        case MenuPage::Lobby:
            // The lobby draws these beside its players; Enter there starts.
            add_setup_rows(menu, config);
            break;

        case MenuPage::Online: {
            MenuEntry host;
            host.title = "Host a lobby";
            host.action = MenuAction::HostLan;
            menu.entries.push_back(std::move(host));
            MenuEntry join;
            join.title = "Join a LAN lobby";
            join.action = MenuAction::JoinLan;
            menu.entries.push_back(std::move(join));
            MenuEntry address;
            address.title = "Join by address";
            address.action = MenuAction::JoinAddress;
            menu.entries.push_back(std::move(address));
            // Its title is the name itself, which the menu fills in as it is typed.
            MenuEntry name;
            name.title = "Your name";
            name.action = MenuAction::NameField;
            menu.entries.push_back(std::move(name));
            back();
            break;
        }

        case MenuPage::Tools: {
            MenuEntry maps;
            maps.title = "Map browser";
            maps.action = MenuAction::Maps;
            menu.entries.push_back(std::move(maps));
            MenuEntry viewer;
            viewer.title = "Sprite viewer";
            viewer.action = MenuAction::Viewer;
            menu.entries.push_back(std::move(viewer));
            back();
            break;
        }
    }

    // The same place on the rebuilt page, or the next row there that can be chosen.
    menu.list.resize(static_cast<int>(menu.entries.size()), menu.list.fits(), menu_pinned(menu) ? 1 : 0);
    menu.list.select(menu.list.selected(), [&](int row) { return menu.row_enabled(row); });
}

Rectangle back_to_players_box(int screen_width, int screen_height) {
    constexpr float kWidth = 260.0f;
    constexpr float kHeight = 36.0f;
    return Rectangle{static_cast<float>(screen_width) - kWidth - 20.0f, static_cast<float>(screen_height) - kHeight - 16.0f,
                     kWidth, kHeight};
}

namespace {

constexpr int kMenuTop = 170;

constexpr int kMenuRow = 50;

// Rows on screen, the mode selector included, above the key hints.
int menu_rows(int screen_height) { return std::max(3, (screen_height - kMenuTop - 90) / kMenuRow); }


}  // namespace

void lay_out_menu(Menu& menu, int screen_height) {
    menu.list.resize(static_cast<int>(menu.entries.size()), menu_rows(screen_height), menu_pinned(menu) ? 1 : 0);
}

Rectangle menu_row(int position, int screen_width, bool pinned) {
    const float width = std::min(820.0f, static_cast<float>(screen_width) - 80.0f);
    // A pinned mode row stands a little apart from the rows under it.
    const int gap = pinned && position > 0 ? 16 : 0;
    return Rectangle{(static_cast<float>(screen_width) - width) / 2.0f,
                     static_cast<float>(kMenuTop + position * kMenuRow + gap), width, static_cast<float>(kMenuRow - 8)};
}

namespace {

// A mode in a line: its seats and how it plays.
std::string mode_caption(const GameConfig& config) {
    const int seats = config.active_players();
    std::string caption = std::to_string(seats) + (seats == 1 ? " seat" : " seats");
    if (config.pvm()) {
        caption += ", against monsters";
    } else if (has_teams(config)) {
        caption += ", teams";
    }
    if (config.gravity_player <= 0) caption += ", no gravity";
    if (config.wrap_x != 0 && config.wrap_y != 0) caption += ", wraps all round";
    if (!config.pvm() && config.kills_to_win > 0) {
        caption += ", first to " + std::to_string(config.kills_to_win) + " kills";
    } else if (!config.pvm() && config.rounds_to_win > 0) {
        caption += ", first to " + std::to_string(config.rounds_to_win) + (config.rounds_to_win == 1 ? " round" : " rounds");
    }
    // A variant, as the first seat's rules show it.
    const PlayerRules& rules = config.player(0);
    if (rules.max_hp > 1) caption += ", with health";
    if (rules.start_shield > 0) caption += ", shields on";
    if (rules.start_arrows == static_cast<int>(ArrowKind::Explosive)) caption += ", bomb arrows";
    if (rules.start_arrows == static_cast<int>(ArrowKind::Ricochet)) caption += ", ricochet arrows";
    if (rules.start_wings != 0) caption += ", wings";
    if (config.pickup_interval <= 0) caption += ", no chests";
    return caption;
}

// The mode's level in a box, with its top right corner at `right`, captioned
// unless the screen says what the caption would.
void draw_mode_preview(const GameState& preview, const GameConfig& config, float right, float top,
                       const Theme* theme = nullptr, bool captioned = true) {
    const Rectangle box{right - 190.0f, top, 190.0f, 106.0f};
    draw_arena_thumbnail(preview, box, theme);
    DrawRectangleLinesEx(box, 1.0f, style::kEdge);
    if (!captioned) return;
    // Wrapped at its commas into lines no wider than a little past the box,
    // right-aligned under it, so a long caption keeps clear of the subtitle.
    // Each piece keeps its comma, so a line that ends mid-list says so.
    std::vector<std::string> pieces = split_text(mode_caption(config), ", ");
    for (std::size_t index = 0; index + 1 < pieces.size(); ++index) pieces[index] += ",";
    const std::vector<std::string> lines =
        pack_lines(pieces, " ", static_cast<int>(box.width) + 30,
                   [](const std::string& line) { return text_width(line, Type::Caption); });
    int y = static_cast<int>(box.y + box.height) + 4;
    for (const std::string& line : lines) {
        draw_text(line, static_cast<int>(box.x + box.width) - text_width(line, Type::Caption), y, Type::Caption,
                  style::kDim);
        y += 14;
    }
}


}  // namespace

void draw_menu(const Menu& menu, const std::string& status, const GameState& preview, const GameConfig& config,
               const Texture2D* logo, const Theme* theme) {
    const bool pvm = config.pvm();
    const int width = ui_width();
    const int height = ui_height();
    // Lighter on the title page, where the match behind it is the point.
    style::veil(menu.page == MenuPage::Top ? 140 : 190);

    int subtitle_y = 132;
    if (logo != nullptr) {
        const float scale = std::floor(std::min(4.0f, 520.0f / static_cast<float>(logo->width)));
        const float logo_width = static_cast<float>(logo->width) * scale;
        DrawTextureEx(*logo, Vector2{(static_cast<float>(width) - logo_width) / 2.0f, 22.0f}, 0.0f, scale, WHITE);
        subtitle_y = std::max(subtitle_y, 22 + static_cast<int>(static_cast<float>(logo->height) * scale) + 2);
    } else {
        const char* title = "KEYUMI";
        style::centered(title, 54, Type::Title, style::kBright);
    }
    const char* subtitle = "";
    switch (menu.page) {
        case MenuPage::Top: break;
        case MenuPage::Local: subtitle = pvm ? "LOCAL PLAY   against monsters" : "LOCAL PLAY"; break;
        case MenuPage::Online: subtitle = "ONLINE   on the local network"; break;
        case MenuPage::Lobby: break;
        case MenuPage::Tools: subtitle = "TOOLS"; break;
    }
    style::centered(subtitle, subtitle_y, Type::Label, style::kDim);
    // Beside the title, where there is room for it, on a page that sets a match up.
    const bool pinned = menu_pinned(menu);
    const Rectangle selector = menu_row(0, width, pinned);
    if (pinned && width >= 900) draw_mode_preview(preview, config, selector.x + selector.width, 30.0f, theme);

    const int count = static_cast<int>(menu.entries.size());
    for (int index = 0; index < count; ++index) {
        const int position = menu.list.position(index);
        if (position < 0) continue;
        const MenuEntry& entry = menu.entries[static_cast<std::size_t>(index)];
        const Rectangle row = menu_row(position, width, pinned);
        const bool selected = index == menu.selected();

        style::row(row, selected, entry.enabled, entry.action == MenuAction::Mode ? style::kRowStrong : style::kRow);

        // Setting up ends at a rule, and the start under it is lit.
        if (entry.starts() && position > 0) {
            DrawRectangle(static_cast<int>(row.x) + 12, static_cast<int>(row.y) - 5, static_cast<int>(row.width) - 24, 1,
                          style::alpha(style::kAccent, 70));
        }
        const Color title_color = !entry.enabled ? style::kDisabled : entry.starts() ? style::kAccent : style::kText;
        // A row without a line under its title has the title in the middle.
        const int title_y = entry.detail.empty() ? (static_cast<int>(row.height) - text_height(Type::Label)) / 2 : 5;
        if (entry.adjustable()) {
            // Its arrows are the row's own buttons: lit while pointed at,
            // and a click on one steps that way (MenuScene reads them).
            draw_arrow_text(row.x + 18.0f, static_cast<int>(row.y) + title_y, row.y, row.height, entry.title, Type::Label,
                            title_color);
        } else {
            draw_text(entry.title, static_cast<int>(row.x) + 18, static_cast<int>(row.y) + title_y, Type::Label, title_color);
        }

        if (!entry.detail.empty()) {
            const std::string detail = fit_text(entry.detail, Type::Caption, static_cast<int>(row.width) - 36);
            draw_text(detail, static_cast<int>(row.x) + 18, static_cast<int>(row.y) + 28, Type::Caption,
                     style::kDim);
        }
    }
    // Marks for entries scrolled out of sight.
    const int first_scrolled = pinned ? 1 : 0;
    const Rectangle first = menu_row(first_scrolled, width, pinned);
    const Color more = style::kFaint;
    if (menu.list.more_above()) {
        draw_text("more above", static_cast<int>(first.x + first.width) - 80, static_cast<int>(first.y) - 14, Type::Caption, more);
    }
    if (menu.list.more_below()) {
        const Rectangle last = menu_row(menu_rows(height) - 1, width, pinned);
        draw_text("more below", static_cast<int>(last.x + last.width) - 80, static_cast<int>(last.y + last.height) + 2, Type::Caption, more);
    }

    const char* hints = menu.page == MenuPage::Top
                            ? "Up and down to choose   Enter or A to pick   - = volume   Esc to quit"
                        : pinned ? "Up and down to choose   Left and right to change   Enter or A to start   Esc or B to go back"
                                 : "Up and down to choose   Enter or A to pick   Esc or B to go back";
    style::centered(hints, height - 40, Type::Body, style::kFaint);
    if (menu.page == MenuPage::Local) {
        // Back to who's playing: a button of its own at the bottom right,
        // outside the list, lit while the pointer is over it.
        const Rectangle box = back_to_players_box(width, height);
        const bool hovered = CheckCollisionPointRec(ui_mouse(), box);
        style::row(box, hovered);
        const std::string label = "Back to who's playing";
        draw_text(label, static_cast<int>(box.x + (box.width - static_cast<float>(text_width(label, Type::Label))) / 2.0f),
                  static_cast<int>(box.y) + 8, Type::Label, style::kText);
    }
    const std::string version = std::string("v") + kGameVersion;
    const int version_x = menu.page == MenuPage::Local ? 10 : width - text_width(version, Type::Caption) - 10;
    draw_text(version, version_x, height - 18, Type::Caption, style::kFaint);
    style::status(status);
    // Over the status line, where nothing else is, until it is dismissed.
    if (menu.page == MenuPage::Top && !menu.notice.empty()) {
        const std::vector<std::string> lines = wrap_text(menu.notice, Type::Body, std::min(width - 80, 1000));
        int y = height - 92 - 20 * (static_cast<int>(lines.size()) - 1);
        for (const std::string& line : lines) {
            style::centered(line, y, Type::Body, style::kWarn);
            y += 20;
        }
    }
}

// ---- Typing into a field ------------------------------------------------------

MenuInput typing_input() {
    MenuInput keys;
    keys.up = IsKeyPressed(KEY_UP) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_UP);
    keys.down = IsKeyPressed(KEY_DOWN) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN);
    keys.left = IsKeyPressed(KEY_LEFT) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_LEFT);
    keys.right = IsKeyPressed(KEY_RIGHT) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_RIGHT);
    keys.confirm = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) ||
                   pad_pressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN) || pad_pressed(GAMEPAD_BUTTON_MIDDLE_RIGHT);
    keys.back = IsKeyPressed(KEY_ESCAPE) || pad_pressed(GAMEPAD_BUTTON_RIGHT_FACE_RIGHT);
    keys.pad_start = pad_pressed(GAMEPAD_BUTTON_MIDDLE_RIGHT);
    return keys;
}

bool type_into(std::string& text, std::size_t most, bool (*allowed)(int)) {
    const bool command = IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER) || IsKeyDown(KEY_LEFT_CONTROL) ||
                         IsKeyDown(KEY_RIGHT_CONTROL);
    bool typed = false;
    for (int c = GetCharPressed(); c != 0; c = GetCharPressed()) {
        if (!command && c < 128 && allowed(c) && text.size() < most) {
            text += static_cast<char>(c);
            typed = true;
        }
    }
    if (command && IsKeyPressed(KEY_V)) {
        if (const char* pasted = GetClipboardText(); pasted != nullptr) {
            for (const char* c = pasted; *c != '\0' && text.size() < most; ++c) {
                if (allowed(static_cast<unsigned char>(*c))) text += *c;
            }
            typed = true;
        }
    }
    if ((IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE)) && !text.empty()) {
        text.pop_back();
        typed = true;
    }
    return typed;
}

bool address_character(int c) { return std::isalnum(c) != 0 || c == '.' || c == ':' || c == '-' || c == '_'; }

// Anything printable the interface's font can draw.
bool name_character(int c) { return c >= 32 && c < 127; }

// ---- The lobby ---------------------------------------------------------------

std::vector<LobbyRowRef> lobby_rows(const Online& online, const Menu& menu) {
    std::vector<LobbyRowRef> rows;
    if (online.hosting()) {
        for (int index = 0; index < static_cast<int>(menu.entries.size()); ++index) rows.push_back({LobbyRow::Setup, index});
    } else {
        rows.push_back({LobbyRow::Ready, 0});
    }
    rows.push_back({LobbyRow::Seat, 0});
    rows.push_back({LobbyRow::Outfit, 0});
    rows.push_back({LobbyRow::Colour, 0});
    if (online.hosting()) {
        const int members = static_cast<int>(online.members().size());
        for (int place = 1; place < members; ++place) rows.push_back({LobbyRow::Member, place});
    }
    return rows;
}

std::string host_address(const Online& online) {
    if (online.addresses().empty()) return {};
    std::string where = online.addresses().front();
    if (online.port() != kDefaultPort) where += ":" + std::to_string(online.port());
    return where;
}

namespace {


// A tick, 12 pixels across, with its top left corner at (x, y).
void draw_check(float x, float y, Color color) {
    DrawLineEx(Vector2{x, y + 6.0f}, Vector2{x + 4.0f, y + 10.0f}, 2.5f, color);
    DrawLineEx(Vector2{x + 4.0f, y + 10.0f}, Vector2{x + 12.0f, y + 1.0f}, 2.5f, color);
}

std::string seat_words(int seat, const GameConfig* next) {
    if (seat < 0) return "any";
    std::string words = std::to_string(seat + 1);
    if (next != nullptr && has_teams(*next) && !next->pvm()) {
        words += " (team " + std::to_string(next->team_of_player(seat) + 1) + ")";
    }
    return words;
}

// Dots that come and go, for something under way.
std::string dots(double now_ms) { return std::string(static_cast<std::size_t>(now_ms / 400.0) % 4, '.'); }

constexpr const char* kSearchHelp =
    "Nothing yet? The host has to be in its lobby, on the same network as you, with no firewall keeping "
    "Keyumi out. Or join by the address the host's lobby shows, below.";

float search_width() { return std::min(640.0f, static_cast<float>(ui_width()) - 80.0f); }

// What a guest reads of the host's setup: its rows in words, and the rules
// in a caption under them.
std::vector<std::string> guest_summary(const Online& online) {
    std::vector<std::string> lines = online.summary();
    if (lines.empty()) lines.push_back("Next: " + (online.title().empty() ? std::string("...") : online.title()));
    return lines;
}
std::vector<std::string> guest_caption(const Online& online, float column) {
    const GameConfig* next = online.next_config();
    const std::string caption = next != nullptr ? mode_caption(*next) : "fetching the host's rules...";
    return wrap_text(caption, Type::Caption, static_cast<int>(column) - 8);
}

void draw_search(const Online& online, const LobbyView& view, double now_ms) {
    const int height = ui_height();
    style::centered("LAN LOBBIES", 40, Type::Title, style::kBright);
    style::centered("lobbies hosted on this network, as they answer", 104, Type::Body, style::kDim);
    const std::vector<Rectangle> boxes = search_rows(online);
    const float row_width = search_width();
    const float left = boxes.back().x;
    const std::vector<LobbyBeacon>& found = online.hosts_found();
    for (std::size_t index = 0; index < found.size(); ++index) {
        const LobbyBeacon& host = found[index];
        const bool selected = static_cast<int>(index) == view.chosen;
        const Rectangle box = boxes[index];
        const float y = box.y;
        style::row(box, selected);
        if (!selected) DrawRectangle(static_cast<int>(left), static_cast<int>(y), 4, 42, style::kMarkHost);
        draw_text(fit_text(host.host_name + "   " + host.title, Type::Label, static_cast<int>(row_width) - 30),
                 static_cast<int>(left) + 18, static_cast<int>(y) + 5, Type::Label, style::kBright);
        std::string detail = host.address + "   " + std::to_string(host.members) + " in, ";
        detail += host.open_seats > 0 ? std::to_string(host.open_seats) + " open seat" + (host.open_seats == 1 ? "" : "s")
                                      : std::string("full");
        if (host.playing) detail += "   in a match: you would play the next";
        draw_text(fit_text(detail, Type::Caption, static_cast<int>(row_width) - 30), static_cast<int>(left) + 18,
                 static_cast<int>(y) + 27, Type::Caption, style::kDim);
    }
    if (found.empty()) {
        // Nothing yet: what to check, while it keeps looking.
        const float y = boxes.back().y - 40.0f - 16.0f -
                        20.0f * static_cast<float>(wrap_text(kSearchHelp, Type::Body, static_cast<int>(row_width)).size());
        style::centered("looking for lobbies on this network" + dots(now_ms), static_cast<int>(y) + 6, Type::Label, style::kText);
        float line_y = y + 40.0f;
        for (const std::string& line : wrap_text(kSearchHelp, Type::Body, static_cast<int>(row_width))) {
            style::centered(line, static_cast<int>(line_y), Type::Body, style::kDim);
            line_y += 20.0f;
        }
    }
    // Joining by address, right here.
    const bool typing = view.chosen == static_cast<int>(found.size());
    const Rectangle box = boxes.back();
    const float y = box.y;
    style::row(box, typing);
    if (!typing) DrawRectangle(static_cast<int>(left), static_cast<int>(y), 4, 42, style::kMarkAddress);
    draw_text("Join by address:", static_cast<int>(left) + 18, static_cast<int>(y) + 5, Type::Label, style::kText);
    const bool caret = typing && std::fmod(GetTime(), 1.0) < 0.5;
    const std::string typed = view.address.empty() && !typing ? std::string("type it here") : view.address;
    draw_text((fit_text(typed, Type::Label, static_cast<int>(row_width) - 230) + (caret ? "_" : "")),
             static_cast<int>(left) + 200, static_cast<int>(y) + 5, Type::Label, view.address.empty() ? style::kFaint : style::kBright);
    draw_text(("like 192.168.1.20, with :PORT if the host is not on " + std::to_string(kDefaultPort)),
             static_cast<int>(left) + 18, static_cast<int>(y) + 27, Type::Caption, style::kDim);

    style::status(view.status);
    style::centered(typing ? "Up and down to choose   type the address, then Enter   Esc or B to go back"
                           : "Up and down to choose   Enter or A to join   Esc or B to go back",
                    height - 40, Type::Body, style::kFaint);
}

void draw_connecting(const Online& online, double now_ms) {
    const int width = ui_width();
    const int height = ui_height();
    style::centered("JOINING", 40, Type::Title, style::kBright);
    const std::string target = online.target().empty() ? std::string("the host") : online.target();
    if (online.screen() == OnlineScreen::Resolving) {
        // A name is looked up before anything is sent, which the network may
        // take a while to answer, and longer to give up on.
        const double looked = online.resolving_ms(now_ms);
        style::centered("Resolving " + target + dots(now_ms), height / 2 - 60, Type::Heading, style::kText);
        style::centered(std::to_string(static_cast<int>(looked / 1000.0)) + " s   Esc to cancel", height / 2 + 8, Type::Body,
                        style::kDim);
        if (looked > 3000.0) {
            style::centered("still looking up the name: check it, or join by its numeric address", height / 2 + 44, Type::Body,
                            style::kFaint);
        }
        style::centered("Esc or B to cancel", height - 40, Type::Body, style::kFaint);
        return;
    }
    const double knocked = online.knocking_ms(now_ms);
    style::centered("Connecting to " + target + dots(now_ms), height / 2 - 60, Type::Heading, style::kText);
    // How long it has knocked, and how long it will.
    const float bar_width = std::min(420.0f, static_cast<float>(width) - 80.0f);
    const float bar_x = (static_cast<float>(width) - bar_width) / 2.0f;
    const float filled = static_cast<float>(std::clamp(knocked / Online::kKnockMs, 0.0, 1.0));
    DrawRectangle(static_cast<int>(bar_x), height / 2 - 12, static_cast<int>(bar_width), 6, style::kTrack);
    DrawRectangle(static_cast<int>(bar_x), height / 2 - 12, static_cast<int>(bar_width * filled), 6, style::kAccent);
    style::centered(std::to_string(static_cast<int>(knocked / 1000.0)) + " s   Esc to cancel", height / 2 + 8, Type::Body,
                    style::kDim);
    if (knocked > 3000.0) {
        style::centered("no answer yet: check the address, and that the host is in its lobby", height / 2 + 44, Type::Body,
                        style::kFaint);
    }
    style::centered("Esc or B to cancel", height - 40, Type::Body, style::kFaint);
}

}  // namespace

LobbyLayout lay_out_lobby(const Online& online, const Menu& menu) {
    LobbyLayout layout;
    const float gap = 40.0f;
    layout.column = std::min(520.0f, (static_cast<float>(ui_width()) - 60.0f - gap) / 2.0f);
    layout.left = (static_cast<float>(ui_width()) - 2.0f * layout.column - gap) / 2.0f;
    layout.right = layout.left + layout.column + gap;
    layout.top = 172.0f;
    layout.bottom = static_cast<float>(ui_height()) - 86.0f;
    float y = layout.top;
    const auto row = [&] {
        layout.rows.push_back(Rectangle{layout.left, y, layout.column, 34.0f});
        y += 38.0f;
    };
    // The host's setup rows, or what a guest reads of them, in lobby_rows' order.
    if (online.hosting()) {
        for (std::size_t index = 0; index < menu.entries.size(); ++index) row();
    } else {
        y += 28.0f * static_cast<float>(guest_summary(online).size());
        y += 16.0f * static_cast<float>(guest_caption(online, layout.column).size());
    }
    y += 14.0f;
    layout.you = y;
    y += 20.0f;
    if (!online.hosting()) row();  // ready
    for (int choice = 0; choice < 3; ++choice) row();  // seat, outfit, colour
    layout.below = y;
    // The guests the host can remove, down the right column, as it draws them.
    if (online.hosting()) {
        for (std::size_t place = 1; place < online.members().size(); ++place) {
            layout.rows.push_back(
                Rectangle{layout.right, layout.top + 50.0f * static_cast<float>(place), layout.column, 46.0f});
        }
    }
    return layout;
}

std::vector<Rectangle> search_rows(const Online& online) {
    const float row_width = search_width();
    const float left = (static_cast<float>(ui_width()) - row_width) / 2.0f;
    std::vector<Rectangle> rows;
    float y = 150.0f;
    for (std::size_t index = 0; index < online.hosts_found().size(); ++index) {
        rows.push_back(Rectangle{left, y, row_width, 42.0f});
        y += 48.0f;
    }
    // With nothing found, what to check comes first, then the address row.
    if (online.hosts_found().empty()) {
        y += 40.0f + 20.0f * static_cast<float>(wrap_text(kSearchHelp, Type::Body, static_cast<int>(row_width)).size()) + 16.0f;
    }
    rows.push_back(Rectangle{left, y, row_width, 42.0f});
    return rows;
}

void draw_lobby(const Online& online, const Menu& menu, const LobbyView& view, const GameState& preview,
                double now_ms) {
    const int width = ui_width();
    const int height = ui_height();
    style::veil(200);
    const Color dim = style::kDim;
    switch (online.screen()) {
        case OnlineScreen::Searching: draw_search(online, view, now_ms); return;
        case OnlineScreen::Resolving:
        case OnlineScreen::Connecting: draw_connecting(online, now_ms); return;
        case OnlineScreen::Lobby:
        case OnlineScreen::Playing:
        case OnlineScreen::Failed: break;
    }

    const bool hosting = online.hosting();
    const GameConfig* next = online.next_config();
    const LobbyLayout layout = lay_out_lobby(online, menu);
    style::centered(hosting ? "YOUR LOBBY" : "LOBBY", 40, Type::Title, style::kBright);
    // The arena, in the corner above the columns; the rows say the rest.
    if (next != nullptr && width >= 1100) {
        draw_mode_preview(preview, *next, static_cast<float>(width) - 20.0f, 20.0f, nullptr, false);
    }
    if (hosting) {
        const std::string where = host_address(online);
        style::centered(where.empty() ? std::string("Friends on this network join with Join a LAN lobby")
                                      : "Friends join at " + where + " (or with Join a LAN lobby)   C copies it",
                        104, Type::Body, dim);
    }

    // Two columns: the match and your own choices on the left, everyone in
    // the lobby on the right.
    const float column = layout.column;
    const float left = layout.left;
    const float right = layout.right;
    const float top = layout.top;
    const float bottom = layout.bottom;

    const std::vector<LobbyRowRef> rows = lobby_rows(online, menu);
    const bool any_chosen = view.chosen >= 0 && view.chosen < static_cast<int>(rows.size());
    const auto chosen = [&](LobbyRow kind, int index) {
        return any_chosen && rows[static_cast<std::size_t>(view.chosen)].kind == kind &&
               rows[static_cast<std::size_t>(view.chosen)].index == index;
    };
    const auto box_of = [&](LobbyRow kind, int index) {
        for (std::size_t row = 0; row < rows.size(); ++row) {
            if (rows[row].kind == kind && rows[row].index == index) return layout.rows[row];
        }
        return Rectangle{};
    };
    // A row to choose, whose value left and right change.
    const auto choice = [&](const Rectangle& box, const std::string& text, bool selected, bool adjustable, Color mark,
                            Color ink) {
        style::row(box, selected);
        if (!selected) DrawRectangle(static_cast<int>(box.x), static_cast<int>(box.y), 4, 34, mark);
        if (selected && adjustable) {
            const std::string shown = fit_text(text, Type::Label, static_cast<int>(column) - 90);
            draw_arrow_text(box.x + 16.0f, static_cast<int>(box.y) + 7, box.y, box.height, shown, Type::Label, ink);
        } else {
            draw_text(fit_text(text, Type::Label, static_cast<int>(column) - 30), static_cast<int>(box.x) + 16,
                     static_cast<int>(box.y) + 7, Type::Label, ink);
        }
    };

    // ---- The match: the host sets it up, everyone else reads it ------------
    draw_text("THE MATCH", static_cast<int>(left), static_cast<int>(top) - 20, Type::Caption, dim);
    std::string detail;  // the chosen row's, in full, under the column
    if (hosting) {
        for (int index = 0; index < static_cast<int>(menu.entries.size()); ++index) {
            const MenuEntry& entry = menu.entries[static_cast<std::size_t>(index)];
            const bool selected = chosen(LobbyRow::Setup, index);
            const Color ink = entry.enabled ? style::kText : style::kDisabled;
            choice(box_of(LobbyRow::Setup, index), entry.title, selected, entry.adjustable(), style::kMarkSetup, ink);
            if (selected) detail = entry.detail;
        }
    } else {
        float y = top;
        for (const std::string& line : guest_summary(online)) {
            DrawRectangle(static_cast<int>(left), static_cast<int>(y), static_cast<int>(column), 26, style::alpha(style::kRow, 200));
            DrawRectangle(static_cast<int>(left), static_cast<int>(y), 4, 26, style::kMarkSetup);
            draw_text(fit_text(line, Type::Body, static_cast<int>(column) - 30), static_cast<int>(left) + 16,
                     static_cast<int>(y) + 4, Type::Body, style::kText);
            y += 28.0f;
        }
        for (const std::string& line : guest_caption(online, column)) {
            draw_text(line, static_cast<int>(left) + 4, static_cast<int>(y) + 2, Type::Caption, dim);
            y += 16.0f;
        }
    }

    // ---- You: what this member picks for itself ----------------------------
    draw_text("YOU", static_cast<int>(left), static_cast<int>(layout.you), Type::Caption, dim);
    const Color you_mark = style::kMarkYou;
    if (!hosting) {
        const bool ready = online.says_ready();
        const Rectangle box = box_of(LobbyRow::Ready, 0);
        choice(box, ready ? "Ready" : "Not ready: Enter when you are", chosen(LobbyRow::Ready, 0), false,
               ready ? style::kGood : style::kWarn, ready ? style::kText : style::kWarn);
        if (ready) draw_check(left + column - 30.0f, box.y + 11.0f, style::kGood);
        if (chosen(LobbyRow::Ready, 0)) {
            detail = "the host starts once everyone is ready: Enter, Space, or A says you are, or that you are not";
        }
    }
    choice(box_of(LobbyRow::Seat, 0), "Seat: " + seat_words(online.wanted_seat(), next), chosen(LobbyRow::Seat, 0), true,
           you_mark, style::kText);
    if (chosen(LobbyRow::Seat, 0)) {
        detail = "the seat you would like; when two ask for one, whoever joined first has it";
    }
    const std::string own = "your seat's own";
    const float outfit_top = box_of(LobbyRow::Outfit, 0).y;
    choice(box_of(LobbyRow::Outfit, 0), "Outfit: " + (view.look ? kit_name(view.look->kit) : own),
           chosen(LobbyRow::Outfit, 0), true, you_mark, style::kText);
    const float colour_top = box_of(LobbyRow::Colour, 0).y;
    choice(box_of(LobbyRow::Colour, 0), "Colour: " + (view.look ? hue_name(view.look->hue) : own),
           chosen(LobbyRow::Colour, 0), true, you_mark, style::kText);
    float y = layout.below;
    // The look as it is, at the rows' right: the archer in the outfit, and a
    // swatch of the colour; the seat's own until one is chosen.
    {
        const int seat = std::max(online.wanted_seat(), 0);
        const PlayerLook look = view.look.value_or(default_look(seat));
        if (view.sprites != nullptr) {
            draw_look_preview(*view.sprites, look, seat, Vector2{left + column - 34.0f, outfit_top + 20.0f},
                              kArtPixels * 2.0f);
        }
        draw_look_swatch(look, Rectangle{left + column - 41.0f, colour_top + 10.0f, 14.0f, 14.0f});
    }
    if (chosen(LobbyRow::Outfit, 0) || chosen(LobbyRow::Colour, 0)) {
        detail = "how your archer looks to everyone; it changes nothing in the match";
    }

    // ---- Everyone in the lobby ---------------------------------------------
    draw_text("PLAYERS", static_cast<int>(right), static_cast<int>(top) - 20, Type::Caption, dim);
    const int seats = next != nullptr ? next->party_size() : kMaxPlayers;
    const std::vector<LobbyMember>& members = online.members();
    float py = top;
    for (std::size_t place = 0; place < members.size(); ++place) {
        const LobbyMember& member = members[place];
        const bool selected = hosting && chosen(LobbyRow::Member, static_cast<int>(place));
        const bool you = member.index == online.index();
        const Rectangle box{right, py, column, 46.0f};
        style::row(box, selected);
        const int first_seat = member.seats == 0 ? -1 : std::countr_zero(member.seats);
        if (!selected) {
            DrawRectangle(static_cast<int>(right), static_cast<int>(py), 4, 46,
                          first_seat < 0 ? style::kMarkEmpty : seat_color(first_seat));
        }
        // Where it stands, at the right: the host, fetching, ready or not.
        std::string state;
        Color state_ink = dim;
        bool check = false;
        if (member.index == 0) {
            state = "host";
        } else if (!member.ready) {
            state = "fetching the rules";
        } else if (member.holding) {
            state = "not ready";
            state_ink = style::kWarn;
        } else {
            state = "ready";
            state_ink = style::kGood;
            check = true;
        }
        const int state_width = text_width(state, Type::Body);
        const float state_x = right + column - 16.0f - static_cast<float>(state_width);
        draw_text(state, static_cast<int>(state_x), static_cast<int>(py) + 8, Type::Body, state_ink);
        if (check) draw_check(state_x - 20.0f, py + 9.0f, style::kGood);
        // Its look, as it is, before its name: its own, or its seat's.
        const bool chose = member.kit >= 0 && member.kit < kKitCount && member.hue >= 0 && member.hue < kHueCount;
        const bool dressed = chose || first_seat >= 0;
        const float name_x = right + (dressed ? 48.0f : 16.0f);
        if (dressed) {
            const PlayerLook look = chose ? PlayerLook{member.kit, member.hue} : default_look(first_seat);
            if (view.sprites == nullptr ||
                !draw_look_preview(*view.sprites, look, std::max(first_seat, 0), Vector2{right + 28.0f, py + 26.0f},
                                   kArtPixels * 2.0f)) {
                draw_look_swatch(look, Rectangle{right + 18.0f, py + 16.0f, 14.0f, 14.0f});
            }
        }
        const float name_room = state_x - name_x - (check ? 26.0f : 8.0f);
        const std::string name = fit_text(member.name, Type::Label, static_cast<int>(name_room) - (you ? 50 : 0));
        draw_text(name, static_cast<int>(name_x), static_cast<int>(py) + 5, Type::Label, style::kBright);
        if (you) {
            draw_text("(you)", static_cast<int>(name_x) + 8 + text_width(name, Type::Label), static_cast<int>(py) + 10, Type::Caption,
                     dim);
        }

        // Its link to the host, under where it stands.
        float ping_x = right + column - 16.0f;
        if (member.index != 0) {
            const std::string ms =
                member.round_trip_ms < 0 ? std::string("--") : std::to_string(member.round_trip_ms) + " ms";
            ping_x -= static_cast<float>(text_width(ms, Type::Caption));
            draw_text(ms, static_cast<int>(ping_x), static_cast<int>(py) + 28, Type::Caption, dim);
            ping_x -= 20.0f;
            draw_signal(Vector2{ping_x, py + 39.0f}, member.ready || member.round_trip_ms >= 0
                                                         ? signal_for_round_trip(member.round_trip_ms)
                                                         : Signal::Measuring);
        }
        std::string line = member.index == 0 ? std::string("hosting") : hosting ? member.address : std::string("guest");
        if (member.seats != 0) {
            std::string list;
            for (int seat = 0; seat < kMaxPlayers; ++seat) {
                if ((member.seats & (1u << seat)) != 0) list += (list.empty() ? "" : ", ") + seat_words(seat, next);
            }
            line += "   seat " + list;
        } else {
            line += "   sits out: " + std::to_string(seats) + " seat" + (seats == 1 ? "" : "s");
        }
        if (member.wanted_seat >= 0 && (member.seats & (1u << member.wanted_seat)) == 0) {
            line += "   asked for " + std::to_string(member.wanted_seat + 1);
        }
        if (member.kit >= 0 && member.kit < kKitCount && member.hue >= 0 && member.hue < kHueCount) {
            line += "   " + kit_name(member.kit) + ", " + hue_name(member.hue);
        }
        if (member.index == view.remove_armed) line = "Delete again to remove " + member.name + "; anything else keeps them";
        draw_text(fit_text(line, Type::Caption, static_cast<int>(ping_x - name_x) - 8), static_cast<int>(name_x),
                 static_cast<int>(py) + 28, Type::Caption, member.index == view.remove_armed ? style::kWarn : dim);
        py += 50.0f;
    }
    if (hosting && next != nullptr && static_cast<int>(members.size()) < seats) {
        const int open = seats - static_cast<int>(members.size());
        const BotChoice* bot = chosen_bot(menu);
        const Rectangle box{right, py, column, 40.0f};
        style::row(box, false);
        DrawRectangle(static_cast<int>(right), static_cast<int>(py), 4, 40, style::kMarkEmpty);
        draw_text((std::to_string(open) + " open seat" + (open == 1 ? "" : "s")), static_cast<int>(right) + 16,
                 static_cast<int>(py) + 4, Type::Body, dim);
        const std::string who = std::string(bot != nullptr ? bot->title : "bot") + (next->pvm() ? " partners" : " bots");
        draw_text(fit_text("joining takes one; until then " + who + " play them", Type::Caption, static_cast<int>(column) - 30),
                 static_cast<int>(right) + 16, static_cast<int>(py) + 24, Type::Caption, style::kFaint);
        py += 46.0f;
    }
    if (hosting) {
        for (const LobbyMember& member : members) {
            if (chosen(LobbyRow::Member, static_cast<int>(&member - members.data()))) {
                detail = "Delete or Backspace twice, or Y twice on a pad, removes " + member.name + " from the lobby";
            }
        }
    }
    // The last thing the host told everyone, under the players.
    if (const std::string notice = online.notice(); !notice.empty()) {
        for (const std::string& line : wrap_text("last: " + notice, Type::Caption, static_cast<int>(column))) {
            if (py + 10.0f > bottom) break;
            draw_text(line, static_cast<int>(right), static_cast<int>(py) + 6, Type::Caption, style::kSoft);
            py += 18.0f;
        }
    }

    // The chosen row's detail, in full, under the left column, as far as room allows.
    y += 4.0f;
    for (const std::string& line : wrap_text(detail, Type::Caption, static_cast<int>(column) - 8)) {
        if (y + 16.0f > bottom) break;
        draw_text(line, static_cast<int>(left) + 4, static_cast<int>(y), Type::Caption, style::kFaint);
        y += 16.0f;
    }

    // The count to a start, big, for everyone.
    if (const int count = online.countdown(now_ms); count > 0) {
        const std::string text = "STARTING IN " + std::to_string(count);
        DrawRectangle(0, height / 2 - 40, width, 80, style::kScrim);
        style::centered(text, height / 2 - 24, Type::Title, style::kAccent);
    }

    style::status(view.status);
    style::centered(hosting ? "Up and down to choose   Left and right to change   Enter starts   Delete twice removes   "
                              "Esc closes the lobby"
                            : "Up and down to choose   Left and right to change   Enter or A: ready   Esc or B to leave",
                    height - 40, Type::Body, style::kFaint);
}

// ---- An online failure ------------------------------------------------------

FailurePanel layout_failure(const std::string& problem) {
    FailurePanel panel;
    const float width = std::min(620.0f, static_cast<float>(ui_width()) - 60.0f);
    panel.lines = wrap_text(problem, Type::Body, static_cast<int>(width) - 60);
    const float text = 22.0f * static_cast<float>(panel.lines.size());
    const float height = 70.0f + text + 24.0f + 2.0f * 46.0f + 16.0f;
    panel.box = Rectangle{(static_cast<float>(ui_width()) - width) / 2.0f,
                          (static_cast<float>(ui_height()) - height) / 2.0f, width, height};
    for (int index = 0; index < 2; ++index) {
        const float top = panel.box.y + 70.0f + text + 24.0f + 46.0f * static_cast<float>(index);
        panel.choices[index] = Rectangle{panel.box.x + 16.0f, top, panel.box.width - 32.0f, 40.0f};
    }
    return panel;
}

void draw_failure(const FailurePanel& panel, const std::string& title, const std::string& retry, int chosen) {
    style::veil(150);
    style::frame(panel.box);
    draw_text(title, static_cast<int>(panel.box.x + panel.box.width / 2.0f) - text_width(title, Type::Heading) / 2,
             static_cast<int>(panel.box.y) + 20, Type::Heading, style::kWarn);
    float y = panel.box.y + 70.0f;
    for (const std::string& line : panel.lines) {
        draw_text(line, static_cast<int>(panel.box.x + panel.box.width / 2.0f) - text_width(line, Type::Body) / 2,
                 static_cast<int>(y), Type::Body, style::kText);
        y += 22.0f;
    }
    const std::string labels[2] = {retry, "Back"};
    for (int index = 0; index < 2; ++index) {
        const Rectangle& row = panel.choices[index];
        style::row(row, index == chosen);
        draw_text(fit_text(labels[index], Type::Label, static_cast<int>(row.width) - 32), static_cast<int>(row.x) + 16,
                 static_cast<int>(row.y) + 10, Type::Label, style::kText);
    }
}

}  // namespace keyumi::client
