// Many independent matches advanced in one call.
//
// This is the shape the RL side wants: Python hands over one contiguous action
// array, gets back one contiguous observation array, and never pays per-match
// interpreter overhead.
//
// Matches are fully independent, so a step splits them across a worker pool.
// The result does not depend on the thread count: each match's tick and
// observation touch only that match, and the one order-dependent piece, the
// seed stream finished matches reset from, is drawn afterwards in match order.
//
// Finished matches reset themselves at the end of step(), with the pre-reset
// observation preserved separately. That matches the vectorized-environment
// convention Python expects, and means no match is ever left idle.
//
// Every buffer is laid out per match and then per seat, with as many seats
// as the config's player_count.

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/observation.hpp"
#include "keyumi/replay.hpp"
#include "keyumi/worker_pool.hpp"

namespace keyumi {

class BatchSim {
public:
    // `threads` counts the calling thread; one steps every match inline.
    // With `record`, every match keeps a replay of itself as it plays.
    BatchSim(int count, const GameConfig& config, std::uint64_t seed, int threads = 1, bool record = false);

    [[nodiscard]] int count() const { return static_cast<int>(states_.size()); }
    // Seats per match, the config's player_count.
    [[nodiscard]] int seats() const { return seats_; }
    [[nodiscard]] int threads() const { return pool_->threads(); }
    void set_threads(int threads);

    // Runs `fn` over ranges of match indices on the batch's threads, for
    // per-match work outside step() such as filling a seat's actions. A
    // nonzero `grain` sets the most matches one range may hold.
    void parallel_for_matches(const WorkerPool::Range& fn, std::size_t grain = 0);
    [[nodiscard]] const GameConfig& config() const { return config_; }
    [[nodiscard]] const GameState& state(int index) const { return states_[static_cast<std::size_t>(index)]; }
    [[nodiscard]] GameState& state(int index) { return states_[static_cast<std::size_t>(index)]; }

    // Restarts every match. Seeds are derived from `seed` so a run is
    // reproducible from a single number.
    void reset(std::uint64_t seed);

    // Fills [count][seats][kObservationSize].
    void observe(float* observations) const;

    // Advances every match by one tick.
    //
    //   actions              [count][seats][kActionComponents]  int32
    //   observations         [count][seats][kObservationSize]   float
    //   events               [count][seats][kEventChannelCount] int32
    //   dones                [count]                            uint8
    //   winners              [count]                            int8: the winning team, -1 for a draw
    //   terminal_observations[count][seats][kObservationSize]   float
    //
    // `observations` holds the state to act on next, already reset where a
    // match ended. `terminal_observations` holds the final frame of matches
    // that ended this tick and is left untouched elsewhere. Any output pointer
    // except `actions` may be null to skip producing it.
    void step(const std::int32_t* actions, float* observations, std::int32_t* events, std::uint8_t* dones,
              std::int8_t* winners, float* terminal_observations);

    // step() in two halves, for stepping several batches through one pool:
    // step_matches() over disjoint ranges covering every match, from any
    // threads, and then finish_step() once on one thread, which resets the
    // matches that ended in match order. Together they are exactly step().
    struct StepBuffers {
        const std::int32_t* actions = nullptr;
        float* observations = nullptr;
        std::int32_t* events = nullptr;
        std::uint8_t* dones = nullptr;
        std::int8_t* winners = nullptr;
        float* terminal_observations = nullptr;
    };
    void step_matches(std::size_t begin, std::size_t end, const StepBuffers& buffers);
    void finish_step(float* observations);

    // The PvM stage match `index` begins at from its next reset on, from 0,
    // to practise the later stages of a mission without playing the earlier
    // ones each time. Not part of the ruleset, so a batch that records
    // replays refuses it: a replay starts from the first stage.
    void set_start_stage(int index, int stage);
    [[nodiscard]] int start_stage(int index) const { return start_stages_[static_cast<std::size_t>(index)]; }

    // Total matches completed since construction, for logging.
    [[nodiscard]] std::uint64_t episodes_completed() const { return episodes_; }

    // The first match slot `index` finished since the last reset(), as a
    // replay; null when not recording or before it has finished one.
    [[nodiscard]] const Replay* finished_replay(int index) const;

private:
    void reset_one(std::size_t index);
    void observe_one(std::size_t index, float* base) const;

    GameConfig config_;
    int seats_ = 0;
    std::vector<GameState> states_;
    std::vector<std::uint8_t> finished_;
    std::vector<std::int32_t> start_stages_;
    std::uint64_t next_seed_ = 1;
    std::uint64_t episodes_ = 0;
    std::unique_ptr<WorkerPool> pool_;
    bool record_ = false;
    // The ruleset every replay carries, made once rather than per match.
    std::string ruleset_;
    std::uint64_t ruleset_hash_ = 0;
    std::vector<ReplayRecorder> recorders_;
    std::vector<Replay> replays_;
    std::vector<std::uint8_t> replayed_;
};

}  // namespace keyumi
