#include "controls.hpp"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>

#include "keyumi/simulation.hpp"

namespace keyumi::client {
namespace {

constexpr float kStickDeadzone = 0.25f;

std::int8_t axis_to_digital(float value) {
    if (value > kStickDeadzone) return 1;
    if (value < -kStickDeadzone) return -1;
    return 0;
}

// Direction from `seat` to the nearest living enemy, player or monster, used
// when a seat is on the keyboard and has no way to aim independently. Takes
// the seam when that is the shorter way around.
angle_t aim_at_nearest_enemy(const GameState& state, const GameConfig& config, int seat) {
    const Vec2 from = state.players[seat].position;
    std::int64_t best = -1;
    Vec2 toward;
    const auto consider = [&](const Vec2& position) {
        const Vec2 delta = shortest_delta(from, position, state.world);
        const std::int64_t distance = delta.length_sq();
        if (best < 0 || distance < best) {
            best = distance;
            toward = delta;
        }
    };
    for (int index = 0; index < config.active_players(); ++index) {
        if (index == seat || !state.players[index].alive) continue;
        if (config.team_of_player(index) == config.team_of_player(seat)) continue;
        consider(state.players[index].position);
    }
    for (const Monster& monster : state.monsters) {
        if (monster.active != 0) consider(monster.position);
    }
    return best < 0 ? state.players[seat].aim : angle_from_vec(toward);
}

KeyLayout layouts[2] = {default_layout(Binding::MouseKeyboard), default_layout(Binding::Keyboard)};

int mouse_code(int button) { return -1 - button; }

struct KeyName {
    const char* name;
    int code;
};

// Every key a binding can name; letters, digits, and F-keys are added below.
constexpr KeyName kNamedKeys[] = {
    {"SPACE", KEY_SPACE},
    {"ENTER", KEY_ENTER},
    {"TAB", KEY_TAB},
    {"BACKSPACE", KEY_BACKSPACE},
    {"LEFT_SHIFT", KEY_LEFT_SHIFT},
    {"RIGHT_SHIFT", KEY_RIGHT_SHIFT},
    {"LEFT_CONTROL", KEY_LEFT_CONTROL},
    {"RIGHT_CONTROL", KEY_RIGHT_CONTROL},
    {"LEFT_ALT", KEY_LEFT_ALT},
    {"RIGHT_ALT", KEY_RIGHT_ALT},
    {"UP", KEY_UP},
    {"DOWN", KEY_DOWN},
    {"LEFT", KEY_LEFT},
    {"RIGHT", KEY_RIGHT},
    {"PERIOD", KEY_PERIOD},
    {"COMMA", KEY_COMMA},
    {"SLASH", KEY_SLASH},
    {"SEMICOLON", KEY_SEMICOLON},
    {"APOSTROPHE", KEY_APOSTROPHE},
    {"LEFT_BRACKET", KEY_LEFT_BRACKET},
    {"RIGHT_BRACKET", KEY_RIGHT_BRACKET},
    {"BACKSLASH", KEY_BACKSLASH},
    {"MINUS", KEY_MINUS},
    {"EQUAL", KEY_EQUAL},
    {"GRAVE", KEY_GRAVE},
    {"INSERT", KEY_INSERT},
    {"DELETE", KEY_DELETE},
    {"HOME", KEY_HOME},
    {"END", KEY_END},
    {"PAGE_UP", KEY_PAGE_UP},
    {"PAGE_DOWN", KEY_PAGE_DOWN},
    {"KP_0", KEY_KP_0},
    {"KP_1", KEY_KP_1},
    {"KP_2", KEY_KP_2},
    {"KP_3", KEY_KP_3},
    {"KP_4", KEY_KP_4},
    {"KP_5", KEY_KP_5},
    {"KP_6", KEY_KP_6},
    {"KP_7", KEY_KP_7},
    {"KP_8", KEY_KP_8},
    {"KP_9", KEY_KP_9},
    {"KP_ENTER", KEY_KP_ENTER},
    {"MOUSE_LEFT", -1 - MOUSE_BUTTON_LEFT},
    {"MOUSE_RIGHT", -1 - MOUSE_BUTTON_RIGHT},
    {"MOUSE_MIDDLE", -1 - MOUSE_BUTTON_MIDDLE},
    {"MOUSE_SIDE", -1 - MOUSE_BUTTON_SIDE},
    {"MOUSE_EXTRA", -1 - MOUSE_BUTTON_EXTRA},
};


}  // namespace

KeyLayout default_layout(Binding binding) {
    if (binding == Binding::Keyboard) {
        return KeyLayout{KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_RIGHT_CONTROL, KEY_RIGHT_SHIFT, KEY_PERIOD, KEY_SLASH};
    }
    return KeyLayout{KEY_W, KEY_S, KEY_A, KEY_D, KEY_SPACE, KEY_LEFT_SHIFT, mouse_code(MOUSE_BUTTON_LEFT),
                     mouse_code(MOUSE_BUTTON_RIGHT)};
}

void set_key_layouts(const KeyLayout& mouse_keyboard, const KeyLayout& keyboard) {
    layouts[0] = mouse_keyboard;
    layouts[1] = keyboard;
}

const KeyLayout& key_layout(Binding binding) { return layouts[binding == Binding::Keyboard ? 1 : 0]; }

std::string key_name(int code) {
    if (code >= KEY_A && code <= KEY_Z) return std::string(1, static_cast<char>('A' + (code - KEY_A)));
    if (code >= KEY_ZERO && code <= KEY_NINE) return std::string(1, static_cast<char>('0' + (code - KEY_ZERO)));
    if (code >= KEY_F1 && code <= KEY_F12) return "F" + std::to_string(code - KEY_F1 + 1);
    for (const KeyName& key : kNamedKeys) {
        if (key.code == code) return key.name;
    }
    return "?";
}

std::string key_label(int code) {
    switch (code) {
        case -1 - MOUSE_BUTTON_LEFT: return "LMB";
        case -1 - MOUSE_BUTTON_RIGHT: return "RMB";
        case -1 - MOUSE_BUTTON_MIDDLE: return "MMB";
        case KEY_SPACE: return "Space";
        case KEY_LEFT_SHIFT: return "Shift";
        case KEY_RIGHT_SHIFT: return "RShift";
        case KEY_LEFT_CONTROL: return "Ctrl";
        case KEY_RIGHT_CONTROL: return "RCtrl";
        case KEY_PERIOD: return ".";
        case KEY_SLASH: return "/";
        case KEY_COMMA: return ",";
        default: break;
    }
    return key_name(code);
}

bool parse_key(const std::string& name, int& code) {
    std::string upper;
    for (const char c : name) upper += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (upper.size() == 1 && upper[0] >= 'A' && upper[0] <= 'Z') {
        code = KEY_A + (upper[0] - 'A');
        return true;
    }
    if (upper.size() == 1 && upper[0] >= '0' && upper[0] <= '9') {
        code = KEY_ZERO + (upper[0] - '0');
        return true;
    }
    if (upper.size() >= 2 && upper[0] == 'F' && std::isdigit(static_cast<unsigned char>(upper[1]))) {
        const int number = std::atoi(upper.c_str() + 1);
        if (number >= 1 && number <= 12) {
            code = KEY_F1 + number - 1;
            return true;
        }
    }
    for (const KeyName& key : kNamedKeys) {
        if (upper == key.name) {
            code = key.code;
            return true;
        }
    }
    return false;
}

bool code_down(int code) { return code < 0 ? IsMouseButtonDown(-1 - code) : IsKeyDown(code); }
bool code_pressed(int code) { return code < 0 ? IsMouseButtonPressed(-1 - code) : IsKeyPressed(code); }

bool gamepad_connected(int gamepad_index) { return IsGamepadAvailable(gamepad_index); }

bool gamepad_active(int gamepad_index) {
    if (!IsGamepadAvailable(gamepad_index)) return false;
    for (int button = GAMEPAD_BUTTON_LEFT_FACE_UP; button <= GAMEPAD_BUTTON_RIGHT_THUMB; ++button) {
        if (IsGamepadButtonDown(gamepad_index, button)) return true;
    }
    // The triggers' axes rest at -1 on some pads, so only the sticks count.
    for (const int axis : {GAMEPAD_AXIS_LEFT_X, GAMEPAD_AXIS_LEFT_Y, GAMEPAD_AXIS_RIGHT_X, GAMEPAD_AXIS_RIGHT_Y}) {
        if (std::fabs(GetGamepadAxisMovement(gamepad_index, axis)) > kStickDeadzone) return true;
    }
    return false;
}

bool mouse_keyboard_active() {
    const Vector2 moved = GetMouseDelta();
    if (moved.x != 0.0f || moved.y != 0.0f) return true;
    if (IsMouseButtonDown(MOUSE_BUTTON_LEFT) || IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) return true;
    const KeyLayout& keys = layouts[0];
    for (const int code : {keys.up, keys.down, keys.left, keys.right, keys.jump, keys.dash, keys.swing, keys.shoot}) {
        if (code_down(code)) return true;
    }
    return false;
}

bool pad_pressed(int button) {
    for (int pad = 0; pad < kMaxPads; ++pad) {
        if (IsGamepadAvailable(pad) && IsGamepadButtonPressed(pad, button)) return true;
    }
    return false;
}

MenuInput read_menu_input(double now_seconds) {
    MenuInput input;
    input.up = IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_W);
    input.down = IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_S);
    input.left = IsKeyPressed(KEY_LEFT) || IsKeyPressed(KEY_A);
    input.right = IsKeyPressed(KEY_RIGHT) || IsKeyPressed(KEY_D);
    input.confirm = IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || IsKeyPressed(KEY_SPACE);
    input.back = IsKeyPressed(KEY_ESCAPE);

    // A held stick moves once, then again after a pause, then steadily.
    struct Repeat {
        int x = 0;
        int y = 0;
        double next = 0.0;
    };
    static Repeat repeats[kMaxPads];
    for (int pad = 0; pad < kMaxPads; ++pad) {
        if (!IsGamepadAvailable(pad)) continue;
        input.up = input.up || IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_UP);
        input.down = input.down || IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_DOWN);
        input.left = input.left || IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_LEFT);
        input.right = input.right || IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_RIGHT);
        const bool start = IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_MIDDLE_RIGHT);
        const bool select = IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_MIDDLE_LEFT);
        input.confirm = input.confirm || start || IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN);
        input.back = input.back || select || IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT);
        input.pad_start = input.pad_start || start;
        input.pad_select = input.pad_select || select;

        Repeat& repeat = repeats[pad];
        const int x = axis_to_digital(GetGamepadAxisMovement(pad, GAMEPAD_AXIS_LEFT_X));
        const int y = axis_to_digital(GetGamepadAxisMovement(pad, GAMEPAD_AXIS_LEFT_Y));
        bool fire = false;
        if (x != repeat.x || y != repeat.y) {
            repeat = Repeat{x, y, now_seconds + 0.35};
            fire = x != 0 || y != 0;
        } else if ((x != 0 || y != 0) && now_seconds >= repeat.next) {
            repeat.next = now_seconds + 0.12;
            fire = true;
        }
        if (!fire) continue;
        // Stick down is positive on its y axis.
        input.up = input.up || y < 0;
        input.down = input.down || y > 0;
        input.left = input.left || x < 0;
        input.right = input.right || x > 0;
    }
    return input;
}

std::string binding_help(Binding binding, bool jumps) {
    switch (binding) {
        case Binding::MouseKeyboard:
        case Binding::Keyboard: {
            const KeyLayout& keys = key_layout(binding);
            const bool arrows = keys.up == KEY_UP && keys.down == KEY_DOWN && keys.left == KEY_LEFT && keys.right == KEY_RIGHT;
            const bool wasd = keys.up == KEY_W && keys.down == KEY_S && keys.left == KEY_A && keys.right == KEY_D;
            const std::string move = arrows ? "Arrows" : wasd ? "WASD" :
                key_label(keys.up) + key_label(keys.left) + key_label(keys.down) + key_label(keys.right);
            const std::string aim = binding == Binding::MouseKeyboard ? "mouse aim" : "auto-aim";
            const std::string start = move + " move | " + aim + " | " + key_label(keys.swing) + " swing | " +
                                      key_label(keys.shoot) + " shoot";
            if (jumps) return start + " | " + key_label(keys.jump) + " jump | " + key_label(keys.dash) + " dash";
            // Without a jump, its key dashes too.
            if (binding == Binding::MouseKeyboard) {
                return start + " | " + key_label(keys.jump) + " or " + key_label(keys.dash) + " dash";
            }
            return start + " | " + key_label(keys.dash) + " dash";
        }
        case Binding::Gamepad:
            return jumps ? "Sticks move/aim | RB swing | LB shoot | A jump | B dash"
                         : "Sticks move/aim | RB swing | LB shoot | A or B dash";
    }
    return "";
}

PlayerInput read_human_input(Binding binding, int gamepad_index, int seat, const GameState& state,
                             const GameConfig& config, const View& view) {
    PlayerInput input;
    input.aim = state.players[seat].aim;
    // With no gravity on players there is no jump, so its button dashes.
    const Button jump_button = state.world.platforming() ? kButtonJump : kButtonDash;

    const auto read_keys = [&](const KeyLayout& keys) {
        if (code_down(keys.right)) input.move_x = 1;
        if (code_down(keys.left)) input.move_x = static_cast<std::int8_t>(input.move_x - 1);
        if (code_down(keys.up)) input.move_y = 1;
        if (code_down(keys.down)) input.move_y = static_cast<std::int8_t>(input.move_y - 1);
        if (code_down(keys.swing)) input.buttons |= kButtonSwing;
        if (code_down(keys.shoot)) input.buttons |= kButtonShoot;
        if (code_down(keys.jump)) input.buttons |= jump_button;
        if (code_down(keys.dash)) input.buttons |= kButtonDash;
    };

    switch (binding) {
        case Binding::MouseKeyboard: {
            read_keys(layouts[0]);
            // Mouse aim keeps the full 16-bit angular resolution; only policy
            // aim is quantized.
            const Vec2 cursor = view.to_world(GetMousePosition());
            const Vec2 offset = cursor - state.players[seat].position;
            if (offset.x != 0 || offset.y != 0) input.aim = angle_from_vec(offset);
            break;
        }

        case Binding::Keyboard:
            read_keys(layouts[1]);
            input.aim = aim_at_nearest_enemy(state, config, seat);
            break;

        case Binding::Gamepad: {
            input.move_x = axis_to_digital(GetGamepadAxisMovement(gamepad_index, GAMEPAD_AXIS_LEFT_X));
            // Stick up is negative on the y axis; world up is positive.
            input.move_y =
                static_cast<std::int8_t>(-axis_to_digital(GetGamepadAxisMovement(gamepad_index, GAMEPAD_AXIS_LEFT_Y)));

            const float aim_x = GetGamepadAxisMovement(gamepad_index, GAMEPAD_AXIS_RIGHT_X);
            const float aim_y = -GetGamepadAxisMovement(gamepad_index, GAMEPAD_AXIS_RIGHT_Y);
            if (std::sqrt(aim_x * aim_x + aim_y * aim_y) > kStickDeadzone) {
                input.aim = angle_from_vec(fx_from_double(static_cast<double>(aim_x)),
                                           fx_from_double(static_cast<double>(aim_y)));
            }

            if (IsGamepadButtonDown(gamepad_index, GAMEPAD_BUTTON_RIGHT_TRIGGER_1)) input.buttons |= kButtonSwing;
            if (IsGamepadButtonDown(gamepad_index, GAMEPAD_BUTTON_LEFT_TRIGGER_1)) input.buttons |= kButtonShoot;
            if (IsGamepadButtonDown(gamepad_index, GAMEPAD_BUTTON_RIGHT_FACE_DOWN)) input.buttons |= jump_button;
            if (IsGamepadButtonDown(gamepad_index, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT)) input.buttons |= kButtonDash;
            break;
        }
    }

    return input;
}

}  // namespace keyumi::client
