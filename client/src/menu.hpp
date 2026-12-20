// The menu: the modes it offers, its pages and rows, the bots for the empty
// seats, and drawing it and the online lobby.

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "controls.hpp"
#include "ladder.hpp"
#include "list_view.hpp"
#include "looks.hpp"
#include "match_setup.hpp"
#include "online.hpp"
#include "seat_spec.hpp"
#include "raylib.h"

namespace keyumi::client {

class SpriteSet;

struct Theme;

// A ruleset the menu can switch to, titled by its [ruleset] name.
struct ModeChoice {
    std::string title;
    std::string path;
    std::string stem;
    bool listed = true;  // in the menu's list, rather than only by --mode
    bool campaign = false;  // the campaign: its missions, played in order
};

ModeChoice describe_mode(const std::filesystem::path& path);

std::vector<ModeChoice> find_modes();

// The map a mode file names on its `map = "NAME"` line, or empty.
std::string named_map_of(const std::string& mode);

std::string load_ruleset(const std::string& path, GameConfig& config);

// The menu's pages. A session starts here or online: locally everyone joins
// on the join screen first, online in the lobby. Then the match is set up on
// one page, its mode first (the campaign is one) and only the rows that mode
// uses under it; locally that page is Local, online it is the lobby's.
enum class MenuPage : std::uint8_t { Top, Local, Online, Lobby, Tools };

// Who fills the seats nobody here takes: a ladder tier, or the scripted bot
// when there is no ladder.
struct BotChoice {
    std::string title;
    std::string spec;
    bool enabled = true;
    bool partner = false;  // trained beside monsters
};

std::vector<BotChoice> bot_choices(const Ladder& ladder, bool pvm, bool trial = false);

// A mode's bot before any is chosen: an even match against people, and the
// best partner there is against monsters.
int default_bot(const std::vector<BotChoice>& choices, const Ladder& ladder, bool pvm);

// What a menu row does when it is picked, or, for the rows that set a match
// up, what left and right step through.
enum class MenuAction : std::uint8_t {
    None,  // a row that only says something, like a missing ladder
    // The rows that change what the next match is played on and with, in
    // the order the page lists them.
    Mode,
    Mission,
    Arena,
    Players,
    Goal,
    Variant,
    Bots,
    // Starts the match with the players who joined here.
    StartLocal,
    JoinScreen,
    Hiscores,
    // Hiscores, opened on the page of the board the setup now names.
    HiscoresBoard,
    Replays,
    Settings,
    Help,
    Viewer,
    Maps,
    HostLan,
    JoinLan,
    JoinAddress,
    // The player's online name, typed into the row itself.
    NameField,
    // Opens another page, or goes back up one.
    OpenPage,
    Back,
    Quit,
};

struct MenuEntry {
    std::string title;
    std::string detail;
    MenuAction action = MenuAction::None;
    // The page an OpenPage row opens.
    MenuPage opens = MenuPage::Top;
    bool enabled = true;

    [[nodiscard]] bool adjustable() const { return action >= MenuAction::Mode && action <= MenuAction::Bots; }
    // The first of the rows that start what was set up above it, lit and
    // ruled off from the setup.
    [[nodiscard]] bool starts() const { return action == MenuAction::StartLocal; }
};

struct Menu {
    std::vector<MenuEntry> entries;
    // The entry chosen, and how far the page is scrolled, its pinned mode
    // row aside (see menu_pinned).
    ListView list;
    std::vector<ModeChoice> modes;
    int mode = 0;
    std::vector<ArenaChoice> arenas;
    MatchSetup setup;
    int mode_seats = 2;  // the mode's own count, before the setup changes it
    int party_seats = 0;  // against monsters, the most the party can be, or 0 if fixed
    std::vector<BotChoice> bots;
    int bot = 0;
    int mission = 0;  // the campaign's, when it is the mode
    std::string mission_title;   // its row, filled in by whoever owns the campaign
    int humans = 1;  // the players here: those who joined, or one
    MenuPage page = MenuPage::Top;
    // The title page's entry the open page came from, to land on coming back.
    int opened_from = 1;
    // A problem with the player's files, shown on the title page until it is
    // dismissed, with how to dismiss it.
    std::string notice;

    [[nodiscard]] int selected() const { return list.selected(); }
    [[nodiscard]] const MenuEntry& chosen() const { return entries[static_cast<std::size_t>(list.selected())]; }
    [[nodiscard]] bool row_enabled(int row) const { return entries[static_cast<std::size_t>(row)].enabled; }
};

// A page that sets up a match keeps its mode row at the top, unscrolled.
bool menu_pinned(const Menu& menu);

std::string chosen_bot_spec(const Menu& menu);

void build_menu(Menu& menu, const std::string& ladder_error, const GameConfig& config);

// Fits the page's rows to a screen this tall, scrolled to keep the chosen
// one in sight, before it is updated and drawn.
void lay_out_menu(Menu& menu, int screen_height);

// The box of the row at place `position` on screen, counting down from the top.
Rectangle menu_row(int position, int screen_width, bool pinned = true);
// The Local page's "Back to who's playing" button, at the bottom right,
// outside the menu's list of rows.
Rectangle back_to_players_box(int screen_width, int screen_height);

void draw_menu(const Menu& menu, const std::string& status, const GameState& preview, const GameConfig& config,
               const Texture2D* logo, const Theme* theme = nullptr);

// ---- Typing into a field ------------------------------------------------------

// A frame's menu keys while a text field has them: only the arrows, Enter,
// Esc, and the pads, since letters and Space are typed into the field.
MenuInput typing_input();
// Types what was pressed this frame into `text`: the characters `allowed`
// accepts, up to `most`, Cmd or Ctrl V pasting, and Backspace. True when the
// text changed.
bool type_into(std::string& text, std::size_t most, bool (*allowed)(int));
// What an address may hold, and a name.
bool address_character(int c);
bool name_character(int c);

// ---- The lobby ---------------------------------------------------------------

// The rows a lobby member moves through: for the host, the match's setup;
// for everyone, their own choices; for the host, each guest, to remove.
enum class LobbyRow : std::uint8_t { Setup, Ready, Seat, Outfit, Colour, Member };
struct LobbyRowRef {
    LobbyRow kind = LobbyRow::Setup;
    int index = 0;  // the menu entry of a setup row, or the member's place in members()
};
std::vector<LobbyRowRef> lobby_rows(const Online& online, const Menu& menu);

// What the lobby shows besides the lobby itself.
struct LobbyView {
    int chosen = 0;         // the row chosen, of lobby_rows, or of the hosts found and the address field
    int remove_armed = -1;  // the member index Delete was pressed on once
    std::string status;
    std::optional<PlayerLook> look;  // this member's own, or none for its seat's
    const SpriteSet* sprites = nullptr;  // for pictures of the looks
    std::string address;    // typed into the search's join-by-address row
};

// Where a lobby's rows are, laid out the same way for drawing them and for
// the mouse to find them.
struct LobbyLayout {
    float left = 0.0f;    // the left column: the match, then this member's own choices
    float right = 0.0f;   // the right: everyone in the lobby
    float column = 0.0f;  // each column's width
    float top = 0.0f;
    float bottom = 0.0f;  // the status line's top
    float you = 0.0f;     // the YOU heading's top
    float below = 0.0f;   // under the left column's last row
    std::vector<Rectangle> rows;  // a box for each of lobby_rows(), in its order
};
LobbyLayout lay_out_lobby(const Online& online, const Menu& menu);
// While searching: a box for each host found, then the join-by-address row.
std::vector<Rectangle> search_rows(const Online& online);

// The lobby between online matches: who is in it and what plays next, or,
// while searching, which hosts were found, or, while knocking, whom.
void draw_lobby(const Online& online, const Menu& menu, const LobbyView& view, const GameState& preview,
                double now_ms);
// Where friends join this host: its likeliest address, and the port when it
// is not the usual one; empty when this machine has no address to give.
std::string host_address(const Online& online);

// ---- An online failure ------------------------------------------------------

// A panel over the menu saying what went wrong, in full, with a choice to
// try again or go back. Laid out first, for the mouse to find its choices.
struct FailurePanel {
    Rectangle box{};
    Rectangle choices[2]{};
    std::vector<std::string> lines;
};
FailurePanel layout_failure(const std::string& problem);
void draw_failure(const FailurePanel& panel, const std::string& title, const std::string& retry, int chosen);

}  // namespace keyumi::client
