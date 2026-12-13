// Turning human input into PlayerInput.
//
// One mouse cannot serve two players, so seats are bound differently: seat 0
// gets mouse aim, other human seats get a gamepad's right stick when one is
// plugged in and fall back to auto-aim at the nearest enemy when it is not.
//
// Jump and dash have their own buttons. In a ruleset without player gravity
// there is nothing to jump off, so the jump button dashes too, which keeps
// one button for the one movement tool such a ruleset has.

#pragma once

#include <string>

#include "keyumi/game_state.hpp"
#include "view.hpp"

namespace keyumi::client {

enum class Binding {
    MouseKeyboard,  // WASD, mouse aim, LMB swing, RMB shoot, Space jump, LShift dash
    Keyboard,       // arrows, auto-aim, . swing, / shoot, RCtrl jump, RShift dash
    Gamepad,        // sticks, RB swing, LB shoot, A jump, B dash
};

// The keys a keyboard seat plays with. A code is a raylib key, or a mouse
// button as -1 - MOUSE_BUTTON_*, so swing and shoot can be either.
struct KeyLayout {
    int up = 0;
    int down = 0;
    int left = 0;
    int right = 0;
    int jump = 0;
    int dash = 0;
    int swing = 0;
    int shoot = 0;
};
KeyLayout default_layout(Binding binding);
// The layouts the keyboard bindings use from now on; defaults until set.
void set_key_layouts(const KeyLayout& mouse_keyboard, const KeyLayout& keyboard);
const KeyLayout& key_layout(Binding binding);
// Key names as the settings file writes them: "W", "SPACE", "MOUSE_LEFT".
std::string key_name(int code);
// Key names as a player would say them, for the screen: "LMB", "Space", "RCtrl".
std::string key_label(int code);
// False for a name that is not a key.
bool parse_key(const std::string& name, int& code);
bool code_down(int code);
bool code_pressed(int code);

// `seat` is the player being driven; `state` supplies the enemy positions
// that the keyboard fallback aims at and the world whose topology decides
// which way around is shorter.
PlayerInput read_human_input(Binding binding, int gamepad_index, int seat, const GameState& state,
                             const GameConfig& config, const View& view);

// Gamepads the game listens to: the menus, the join screen, and the seats.
inline constexpr int kMaxPads = 4;

// True when a usable gamepad is connected.
bool gamepad_connected(int gamepad_index);
// True when the gamepad is being used this frame: a button down or a stick
// pushed. And the same for the mouse and the left-hand keys, so a seat that
// can use either follows whichever was touched last.
bool gamepad_active(int gamepad_index);
bool mouse_keyboard_active();

// Moving through menus, from the keyboard and every connected gamepad: the
// d-pad and left stick (which repeats when held), A or Start to confirm, B
// or Back to go back. Read once a frame. In a match A and B are the jump and
// the dash, so a match listens only to Start and Back of the pad's buttons.
struct MenuInput {
    bool up = false;
    bool down = false;
    bool left = false;
    bool right = false;
    bool confirm = false;
    bool back = false;
    bool pad_start = false;
    bool pad_select = false;
};
MenuInput read_menu_input(double now_seconds);
// A button pressed this frame on any connected gamepad.
bool pad_pressed(int button);

// Human-readable description of a binding, for the controls overlay. Player
// gravity decides whether there is a jump to mention.
std::string binding_help(Binding binding, bool jumps);

}  // namespace keyumi::client
