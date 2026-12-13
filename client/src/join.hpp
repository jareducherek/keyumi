// The local join screen, where local play starts: everyone at this machine
// claims a seat by pressing a button on whatever they will play with, before
// the mode is chosen.
//
// Each keyboard seat joins with its jump key (Space and Right Ctrl unless the
// settings say otherwise) and each gamepad with A; each leaves again with its
// dash or B. Whoever opened the screen is in already. Seats go in the order
// people joined, and bots play the rest. A gamepad pulled out gives its seat
// up. Each player picks how their archer looks with their own movement keys
// or d-pad: up and down the outfit, left and right the colour. The mouse is
// the mouse and keyboard seat's: a click on the row for the next to join
// joins it, and on its own row a click changes the outfit and the wheel the
// colour.

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "controls.hpp"
#include "keyumi/game_state.hpp"
#include "raylib.h"
#include "looks.hpp"
#include "seat_spec.hpp"

namespace keyumi::client {

class SpriteSet;

class JoinScreen {
public:
    enum class Result : std::uint8_t { Stay, Start, Back };

    // Opens the screen, empty but for whoever pressed to open it, or with
    // everyone who had joined when `keep`.
    void open(bool keep);
    Result update(const MenuInput& nav);
    // `sprites`, when given, pictures each seat's look beside its name.
    void draw(const std::string& status, const SpriteSet* sprites = nullptr) const;
    [[nodiscard]] int count() const { return static_cast<int>(joined_.size()); }

    // Player specs for start_match: the joined devices, then `bot` in the rest.
    [[nodiscard]] SeatSpecs specs(const std::string& bot) const;

    // The look picked for each seat, or none for the seat's own, which a
    // player changes for the seat they are in, and the settings remember.
    void set_looks(const std::array<std::optional<PlayerLook>, kMaxPlayers>& looks) { looks_ = looks; }
    [[nodiscard]] const std::array<std::optional<PlayerLook>, kMaxPlayers>& looks() const { return looks_; }

private:
    enum class Device : std::uint8_t { MouseKeyboard, ArrowKeys, Pad };
    struct Joined {
        Device device = Device::MouseKeyboard;
        int pad = 0;
    };

    void toggle(Joined device, bool join);
    // The mouse, for the mouse and keyboard seat.
    void follow_mouse();
    // How many rows show, everyone who joined and one for the next, and each one's box.
    [[nodiscard]] int rows() const;
    [[nodiscard]] Rectangle row_box(int seat) const;
    // Up and down, left and right, from the device itself: -1, 0, or 1 each.
    [[nodiscard]] static int look_steps(const Joined& joined, int& colour);
    [[nodiscard]] static std::string describe(const Joined& joined);

    std::vector<Joined> joined_;
    std::array<std::optional<PlayerLook>, kMaxPlayers> looks_{};
    std::string problem_;
};

}  // namespace keyumi::client
