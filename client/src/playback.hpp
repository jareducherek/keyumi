// Watching a recorded match.
//
// A replay is a ruleset, each round's seed, and the players' inputs, so
// playback is the simulation run again: forward a tick at a time, and a jump
// by simulating up to where it lands from the nearest state known, a keyframe
// kept every few seconds or the one on screen (replay_seek.hpp). When a round
// reaches its end the state is checked against the hash recorded with it, and
// a mismatch says the build no longer plays the match the way it was played.
//
// Each round is scanned for its moments (replay_scan.hpp) as it comes up, and
// a timeline under the arena marks them: deaths and hits, kills, stomps,
// catches, parries, dash-jumps, near misses, monsters stuck or whiffing, and
// waves and stages. Clicking the timeline seeks; a playlist plays moments
// from many replays one after another.
//
//   Space or P   pause            ] and [   one frame forward or back
//   Left/Right   five seconds     Up/Down   faster or slower
//   N and B      next and previous round
//   . and ,      next and previous marker, from just before it
//   M            which markers show
//   Tab          next clip of a playlist (Shift+Tab the one before)

#pragma once

#include <string>
#include <vector>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/replay.hpp"
#include "keyumi/replay_scan.hpp"
#include "playlist.hpp"
#include "replay_seek.hpp"

namespace keyumi::client {

class Playback {
public:
    bool open(const std::string& path, std::string& error);
    // Opens a playlist and plays its first clip.
    bool open_playlist(const std::string& path, std::string& error);
    // Jumps to `tick` of `round` (both from zero) and pauses there.
    void pause_at(int round, int tick);
    // Jumps there and plays on.
    void play_from(int round, int tick);

    // Reads the playback keys and the mouse on the timeline, advances by
    // `seconds` of real time at the current speed, and appends the effects of
    // every tick it ran.
    void update(float seconds, std::vector<FxEvent>& fx);

    [[nodiscard]] const GameConfig& config() const { return config_; }
    [[nodiscard]] const GameState& state() const { return state_; }
    // The tick before, and how far into the next one real time has got, to
    // draw between them as a match does; the same as state() after a jump.
    [[nodiscard]] const GameState& previous() const { return previous_; }
    [[nodiscard]] float alpha() const;
    [[nodiscard]] int players() const { return replay_.players; }
    // The status line: round, time, speed, markers, the clip, and whether
    // playback is paused or has drifted from the recording.
    [[nodiscard]] std::string footer() const;
    [[nodiscard]] static const char* hints();
    // The timeline with this round's markers, in UI coordinates, and the
    // label of the marker under the mouse.
    void draw_timeline() const;
    // True for the frame after a jump, when particles from before it should go.
    [[nodiscard]] bool jumped() const { return jumped_; }
    // The last round has played to its end, or the last clip of a playlist
    // to just past its moment.
    [[nodiscard]] bool finished() const;
    // This round's moments, in tick order.
    [[nodiscard]] const std::vector<Moment>& moments() const { return moments_; }

private:
    bool load(const std::string& path, std::string& error);
    void seek(int round, int tick);
    void step(std::vector<FxEvent>& fx);
    void check_end();
    void scan_round();
    [[nodiscard]] bool shown(const Moment& moment) const;
    void jump_to_marker(int direction);
    bool open_clip(int index);
    [[nodiscard]] std::string label(const Moment& moment) const;

    Replay replay_;
    GameConfig config_;
    ReplaySeeker seeker_;
    GameState state_;
    GameState previous_;
    std::string path_;
    std::string name_;
    int round_ = 0;
    int tick_ = 0;
    bool paused_ = false;
    bool jumped_ = false;
    double speed_ = 1.0;
    double accumulator_ = 0.0;
    // Rounds whose end was checked against the recording, and how it went.
    std::vector<int> verdicts_;  // 0 unchecked, 1 matched, -1 drifted
    std::vector<Moment> moments_;
    int scanned_round_ = -1;
    int filter_ = 0;
    std::vector<Clip> clips_;
    int clip_ = -1;
};

}  // namespace keyumi::client
