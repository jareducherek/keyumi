// What the campaign shows around a mission: its brief as it starts, and what
// its end offers. The missions are chosen in the menu, the campaign being a
// mode like the rest.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "campaign.hpp"
#include "controls.hpp"
#include "keyumi/config.hpp"
#include "list_view.hpp"
#include "keyumi/game_state.hpp"

namespace keyumi::client {

// "1:23" from ticks.
std::string format_ticks(int ticks);

// The card over the countdown: which mission, and its brief.
void draw_mission_brief(const Mission& mission, int number, int stages, float shown);

// What a mission's end offers: the next mission after a win, another try,
// or back to the menu.
class MissionResult {
public:
    enum class Choice : std::uint8_t { None, Next, Retry, Campaign };

    // `unlocked` names the mission a first clear opened, or is empty.
    void open(bool won, bool has_next, int ticks, int deaths, const MissionRecord& record, const std::string& unlocked,
              double now);
    Choice update(const MenuInput& nav);
    void draw(const Mission& mission, int number, double now) const;
    [[nodiscard]] bool won() const { return won_; }

private:
    [[nodiscard]] std::vector<Choice> choices() const;

    bool won_ = false;
    bool has_next_ = false;
    int ticks_ = 0;
    int deaths_ = 0;
    MissionRecord record_;
    std::string unlocked_;
    double opened_at_ = 0.0;
    ListView list_;  // the choices, side by side
};

}  // namespace keyumi::client
