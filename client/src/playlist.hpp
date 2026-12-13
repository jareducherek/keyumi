// A playlist: moments in replays to watch one after another, as
// keyumi.training.moments and keyumi.training.evolution write them.
//
//   [[clip]]
//   replay = "runs/duel/evolution/5000000/trial_pillars-1.kreplay"
//   round = 1            # from 1, as the replay player counts them
//   tick = 1234          # the round's tick the moment happens on
//   label = "stomp  seat 1 on a wolf  (5M steps)"
//
// A replay path that is not absolute is taken from the playlist's folder.

#pragma once

#include <string>
#include <vector>

namespace keyumi::client {

struct Clip {
    std::string replay;
    int round = 0;  // from 0
    int tick = 0;
    std::string label;
};

// False, with why in `error`, when the file does not parse or lists no clips.
bool read_playlist(const std::string& path, std::vector<Clip>& clips, std::string& error);

}  // namespace keyumi::client
