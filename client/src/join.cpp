#include "join.hpp"

#include <algorithm>
#include <cstdio>

#include "palette.hpp"
#include "raylib.h"
#include "renderer.hpp"
#include "ui.hpp"

namespace keyumi::client {

void JoinScreen::open(bool keep) {
    problem_.clear();
    if (keep && !joined_.empty()) return;
    joined_.clear();
    // Whoever opened the screen: a gamepad holding A, else the keyboard.
    for (int pad = 0; pad < kMaxPads; ++pad) {
        if (IsGamepadAvailable(pad) && IsGamepadButtonDown(pad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN)) {
            joined_.push_back(Joined{Device::Pad, pad});
            return;
        }
    }
    joined_.push_back(Joined{Device::MouseKeyboard, 0});
}

void JoinScreen::toggle(Joined device, bool join) {
    const auto same = [&](const Joined& other) {
        return other.device == device.device && (device.device != Device::Pad || other.pad == device.pad);
    };
    const auto found = std::find_if(joined_.begin(), joined_.end(), same);
    if (join && found == joined_.end() && static_cast<int>(joined_.size()) < kMaxPlayers) joined_.push_back(device);
    if (!join && found != joined_.end()) joined_.erase(found);
    problem_.clear();
}

int JoinScreen::look_steps(const Joined& joined, int& colour) {
    int outfit = 0;
    colour = 0;
    if (joined.device == Device::Pad) {
        const int pad = joined.pad;
        outfit = (IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_DOWN) ? 1 : 0) -
                 (IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_UP) ? 1 : 0);
        colour = (IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_RIGHT) ? 1 : 0) -
                 (IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_LEFT_FACE_LEFT) ? 1 : 0);
        return outfit;
    }
    const KeyLayout& keys = key_layout(joined.device == Device::MouseKeyboard ? Binding::MouseKeyboard : Binding::Keyboard);
    outfit = (code_pressed(keys.down) ? 1 : 0) - (code_pressed(keys.up) ? 1 : 0);
    colour = (code_pressed(keys.right) ? 1 : 0) - (code_pressed(keys.left) ? 1 : 0);
    return outfit;
}

int JoinScreen::rows() const { return std::min(static_cast<int>(joined_.size()) + 1, kMaxPlayers); }

Rectangle JoinScreen::row_box(int seat) const {
    const float row_width = std::min(560.0f, static_cast<float>(ui_width()) - 80.0f);
    const float left = (static_cast<float>(ui_width()) - row_width) / 2.0f;
    const float row_height =
        std::clamp((static_cast<float>(ui_height()) - 260.0f) / static_cast<float>(rows()), 26.0f, 48.0f);
    return Rectangle{left, 140.0f + static_cast<float>(seat) * row_height, row_width, row_height - 6.0f};
}

void JoinScreen::follow_mouse() {
    ListView list;
    list.resize(rows(), rows());
    const ListInput input = list_input(MenuInput{}, list, [&](int place) { return row_box(place); });
    if (input.pointed < 0) return;
    const auto mouse_seat = std::find_if(joined_.begin(), joined_.end(),
                                         [](const Joined& joined) { return joined.device == Device::MouseKeyboard; });
    if (input.pointed == static_cast<int>(joined_.size())) {
        if (input.clicked && mouse_seat == joined_.end()) toggle(Joined{Device::MouseKeyboard, 0}, true);
        return;
    }
    if (mouse_seat == joined_.end() || input.pointed != static_cast<int>(mouse_seat - joined_.begin())) return;
    const auto seat = static_cast<std::size_t>(input.pointed);
    if (!input.clicked && input.wheel == 0) return;
    PlayerLook look = looks_[seat].value_or(default_look(input.pointed));
    if (input.clicked) look.kit = (look.kit + 1) % kKitCount;
    look.hue = (look.hue - input.wheel + kHueCount) % kHueCount;
    looks_[seat] = look;
}

JoinScreen::Result JoinScreen::update(const MenuInput& nav) {
    // A gamepad that is gone gives its seat up, rather than leave a player
    // who can never move.
    for (std::size_t i = joined_.size(); i-- > 0;) {
        if (joined_[i].device != Device::Pad || IsGamepadAvailable(joined_[i].pad)) continue;
        problem_ = "gamepad " + std::to_string(joined_[i].pad + 1) + " was disconnected; press A on it to join again";
        joined_.erase(joined_.begin() + static_cast<std::ptrdiff_t>(i));
    }

    // Each player steps through outfits and colours on their own keys.
    for (std::size_t seat = 0; seat < joined_.size(); ++seat) {
        int colour = 0;
        const int outfit = look_steps(joined_[seat], colour);
        if (outfit == 0 && colour == 0) continue;
        PlayerLook look = looks_[seat].value_or(default_look(static_cast<int>(seat)));
        look.kit = (look.kit + outfit + kKitCount) % kKitCount;
        look.hue = (look.hue + colour + kHueCount) % kHueCount;
        looks_[seat] = look;
    }

    follow_mouse();

    // Each keyboard seat joins with its jump key and leaves with its dash.
    const KeyLayout& mouse = key_layout(Binding::MouseKeyboard);
    const KeyLayout& arrows = key_layout(Binding::Keyboard);
    if (code_pressed(mouse.jump)) toggle(Joined{Device::MouseKeyboard, 0}, true);
    if (code_pressed(mouse.dash) || IsKeyPressed(KEY_BACKSPACE)) toggle(Joined{Device::MouseKeyboard, 0}, false);
    if (code_pressed(arrows.jump)) toggle(Joined{Device::ArrowKeys, 0}, true);
    if (code_pressed(arrows.dash)) toggle(Joined{Device::ArrowKeys, 0}, false);

    bool pad_backed_out = false;
    for (int pad = 0; pad < kMaxPads; ++pad) {
        if (!IsGamepadAvailable(pad)) continue;
        if (IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN)) toggle(Joined{Device::Pad, pad}, true);
        if (IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT)) {
            const bool was_in = std::any_of(joined_.begin(), joined_.end(), [&](const Joined& joined) {
                return joined.device == Device::Pad && joined.pad == pad;
            });
            // B leaves a seat, or, from a pad that has none, the screen.
            if (was_in) {
                toggle(Joined{Device::Pad, pad}, false);
            } else {
                pad_backed_out = true;
            }
        }
    }
    if (IsKeyPressed(KEY_ESCAPE) || pad_backed_out) return Result::Back;

    if (IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER) || nav.pad_start) {
        if (joined_.empty()) {
            problem_ = "nobody has joined yet";
        } else {
            return Result::Start;
        }
    }
    return Result::Stay;
}

std::string JoinScreen::describe(const Joined& joined) {
    switch (joined.device) {
        case Device::MouseKeyboard: return "mouse and keyboard";
        case Device::ArrowKeys: return "arrow keys";
        case Device::Pad: return "gamepad " + std::to_string(joined.pad + 1);
    }
    return {};
}

SeatSpecs JoinScreen::specs(const std::string& bot) const {
    SeatSpecs out;
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        if (seat >= static_cast<int>(joined_.size())) {
            out[static_cast<std::size_t>(seat)] = bot;
            continue;
        }
        const Joined& joined = joined_[static_cast<std::size_t>(seat)];
        switch (joined.device) {
            case Device::MouseKeyboard: out[static_cast<std::size_t>(seat)] = "mouse"; break;
            case Device::ArrowKeys: out[static_cast<std::size_t>(seat)] = "keys"; break;
            case Device::Pad: out[static_cast<std::size_t>(seat)] = "pad:" + std::to_string(joined.pad); break;
        }
    }
    return out;
}

void JoinScreen::draw(const std::string& status, const SpriteSet* sprites) const {
    const int height = ui_height();
    style::veil(200);
    const Color dim = style::kDim;
    style::centered("LOCAL PLAY", 40, Type::Title, style::kBright);
    int pads = 0;
    for (int pad = 0; pad < kMaxPads; ++pad) pads += IsGamepadAvailable(pad) ? 1 : 0;
    style::centered("who's playing: " + std::to_string(joined_.size()) + " here   " + std::to_string(pads) + " gamepad" +
                 (pads == 1 ? "" : "s") + " connected",
             104, Type::Body, dim);

    // Everyone who has joined, and a row for the next to.
    for (int seat = 0; seat < rows(); ++seat) {
        const Rectangle box = row_box(seat);
        const float row_width = box.width;
        const float left = box.x;
        const float row_height = box.height + 6.0f;
        const float y = box.y;
        const bool taken = seat < static_cast<int>(joined_.size());
        DrawRectangleRec(box, taken ? style::kRowTaken : style::kRowOpen);
        DrawRectangle(static_cast<int>(left), static_cast<int>(y), 6, static_cast<int>(row_height - 6.0f),
                      taken ? seat_color(seat) : style::kMarkEmpty);
        const std::string label = "P" + std::to_string(seat + 1);
        const std::string who = taken ? describe(joined_[static_cast<std::size_t>(seat)]) : "press to join";
        const int text_y = static_cast<int>(y + (row_height - 6.0f) / 2.0f) - 10;
        draw_text(label, static_cast<int>(left) + 20, text_y, Type::Label, taken ? style::kBright : dim);
        draw_text(who, static_cast<int>(left) + 110, text_y, Type::Label, taken ? style::kBright : dim);
        if (taken) {
            // The look in words, and as it is: a swatch of the colour and
            // the archer in the outfit.
            const PlayerLook look = looks_[static_cast<std::size_t>(seat)].value_or(default_look(seat));
            const std::string dress = kit_name(look.kit) + ", " + hue_name(look.hue);
            const int dress_x = static_cast<int>(left + row_width) - 16 - text_width(dress, Type::Body);
            draw_text(dress, dress_x, text_y + 3, Type::Body, dim);
            const float middle = y + (row_height - 6.0f) / 2.0f;
            draw_look_swatch(look, Rectangle{static_cast<float>(dress_x) - 24.0f, middle - 7.0f, 14.0f, 14.0f});
            if (sprites != nullptr) {
                draw_look_preview(*sprites, look, seat, Vector2{static_cast<float>(dress_x) - 52.0f, middle - 3.0f},
                                  kArtPixels * 2.0f);
            }
        }
    }

    style::status(!problem_.empty() ? problem_ : status, 3);
    const KeyLayout& mouse = key_layout(Binding::MouseKeyboard);
    const KeyLayout& arrows = key_layout(Binding::Keyboard);
    style::centered("Your look: your own up and down for the outfit, left and right for the colour (" +
                        key_label(mouse.up) + key_label(mouse.left) + key_label(mouse.down) + key_label(mouse.right) +
                        ", the arrows, or the d-pad)",
                    height - 92, Type::Body, dim);
    style::centered("Join: " + key_name(mouse.jump) + " (mouse and keyboard), " + key_name(arrows.jump) +
                 " (arrow keys), or A on a gamepad",
             height - 66, Type::Body, dim);
    style::centered("Leave: " + key_name(mouse.dash) + ", " + key_name(arrows.dash) +
                 ", or B   Enter or Start to choose the mode   Esc to go back",
             height - 40, Type::Body, style::kFaint);
}

}  // namespace keyumi::client
