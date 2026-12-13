#include "keyumi/batch_sim.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

#include "keyumi/config_io.hpp"
#include "keyumi/simulation.hpp"

namespace keyumi {
namespace {

// Matches per hand-out. A match-step is a couple of microseconds, so this
// keeps the shared counter out of the profile while leaving enough chunks
// for the cores to balance.
constexpr std::size_t kMatchGrain = 8;

}  // namespace

BatchSim::BatchSim(int count, const GameConfig& config, std::uint64_t seed, int threads, bool record)
    : config_(config),
      seats_(config.active_players()),
      states_(static_cast<std::size_t>(count < 1 ? 1 : count)),
      finished_(states_.size(), 0),
      start_stages_(states_.size(), 0),
      pool_(std::make_unique<WorkerPool>(threads)),
      record_(record) {
    if (record_) {
        ruleset_ = config_to_text(config_);
        ruleset_hash_ = config_.hash();
        recorders_.resize(states_.size());
        replays_.resize(states_.size());
        replayed_.assign(states_.size(), 0);
    }
    reset(seed);
}

const Replay* BatchSim::finished_replay(int index) const {
    const auto slot = static_cast<std::size_t>(index);
    return record_ && slot < replayed_.size() && replayed_[slot] != 0 ? &replays_[slot] : nullptr;
}

void BatchSim::set_start_stage(int index, int stage) {
    if (index < 0 || index >= count()) throw std::out_of_range("match index out of range");
    if (stage != 0 && record_) throw std::invalid_argument("a batch recording replays starts every match at stage 1");
    if (stage != 0 && !config_.pvm()) throw std::invalid_argument("only a PvM match has stages to start at");
    if (stage < 0 || stage >= std::max(std::min(config_.stage_count, kMaxStages), 1)) {
        throw std::out_of_range("no stage " + std::to_string(stage + 1) + " in this ruleset");
    }
    start_stages_[static_cast<std::size_t>(index)] = stage;
}

void BatchSim::set_threads(int threads) {
    if (threads < 1) threads = 1;
    if (threads != pool_->threads()) pool_ = std::make_unique<WorkerPool>(threads);
}

void BatchSim::parallel_for_matches(const WorkerPool::Range& fn, std::size_t grain) {
    pool_->parallel_for(states_.size(), grain == 0 ? kMatchGrain : grain, fn);
}

void BatchSim::reset_one(std::size_t index) {
    // Every match gets a distinct seed from one stream, so the whole batch is
    // reproducible from the seed handed to reset().
    game_state_reset(states_[index], config_, next_seed_);
    if (start_stages_[index] > 0) states_[index].stage.index = start_stages_[index];
    // A slot keeps only the first match it finishes, so once it has that
    // replay there is nothing more to record until the next reset().
    if (record_ && replayed_[index] == 0) {
        recorders_[index].begin(config_, ruleset_, ruleset_hash_);
        recorders_[index].start_round(next_seed_);
    }
    next_seed_ = next_seed_ * 6364136223846793005ULL + 1442695040888963407ULL;
}

void BatchSim::reset(std::uint64_t seed) {
    next_seed_ = seed == 0 ? 1 : seed;
    episodes_ = 0;
    std::fill(replayed_.begin(), replayed_.end(), static_cast<std::uint8_t>(0));
    for (std::size_t index = 0; index < states_.size(); ++index) {
        reset_one(index);
    }
}

void BatchSim::observe_one(std::size_t index, float* base) const {
    for (int seat = 0; seat < seats_; ++seat) {
        encode_observation(states_[index], config_, seat, base + static_cast<std::size_t>(seat) * kObservationSize);
    }
}

void BatchSim::observe(float* observations) const {
    if (observations == nullptr) return;
    const std::size_t stride = static_cast<std::size_t>(seats_) * kObservationSize;
    pool_->parallel_for(states_.size(), kMatchGrain, [&](std::size_t begin, std::size_t end) {
        for (std::size_t index = begin; index < end; ++index) observe_one(index, observations + index * stride);
    });
}

void BatchSim::step(const std::int32_t* actions, float* observations, std::int32_t* events, std::uint8_t* dones,
                    std::int8_t* winners, float* terminal_observations) {
    const StepBuffers buffers{actions, observations, events, dones, winners, terminal_observations};
    pool_->parallel_for(states_.size(), kMatchGrain,
                        [&](std::size_t begin, std::size_t end) { step_matches(begin, end, buffers); });
    finish_step(observations);
}

void BatchSim::step_matches(std::size_t begin, std::size_t end, const StepBuffers& buffers) {
    const auto seats = static_cast<std::size_t>(seats_);
    const std::size_t observation_stride = seats * kObservationSize;
    const std::size_t action_stride = seats * kActionComponents;
    const std::size_t event_stride = seats * kEventChannelCount;

    for (std::size_t index = begin; index < end; ++index) {
        GameState& state = states_[index];

        PlayerInput inputs[kMaxPlayers];
        const std::int32_t* action_base = buffers.actions + index * action_stride;
        for (int seat = 0; seat < seats_; ++seat) {
            inputs[seat] =
                decode_action(action_base + static_cast<std::size_t>(seat) * kActionComponents, seat, config_);
        }

        simulate_tick(state, config_, inputs);
        if (record_) recorders_[index].record(inputs);

        if (buffers.events != nullptr) {
            std::int32_t* event_base = buffers.events + index * event_stride;
            for (int seat = 0; seat < seats_; ++seat) {
                copy_events(state, seat, event_base + static_cast<std::size_t>(seat) * kEventChannelCount);
            }
        }

        const bool done = state.finished();
        finished_[index] = done ? 1 : 0;
        if (done && record_ && replayed_[index] == 0) {
            recorders_[index].finish_round(state);
            replays_[index] = recorders_[index].take();
            replayed_[index] = 1;
        }
        if (buffers.dones != nullptr) buffers.dones[index] = done ? 1 : 0;
        if (buffers.winners != nullptr) buffers.winners[index] = state.winner;

        if (done) {
            // Capture the final frame before the reset overwrites it; the
            // value estimate for the last step needs the terminal state.
            if (buffers.terminal_observations != nullptr) {
                observe_one(index, buffers.terminal_observations + index * observation_stride);
            }
        } else if (buffers.observations != nullptr) {
            observe_one(index, buffers.observations + index * observation_stride);
        }
    }
}

void BatchSim::finish_step(float* observations) {
    const std::size_t observation_stride = static_cast<std::size_t>(seats_) * kObservationSize;
    // Resets draw from one seed stream, so they happen here, in match order,
    // whatever order the threads finished in. They are rare enough that doing
    // them on one thread costs nothing measurable.
    for (std::size_t index = 0; index < states_.size(); ++index) {
        if (finished_[index] == 0) continue;
        ++episodes_;
        reset_one(index);
        if (observations != nullptr) observe_one(index, observations + index * observation_stride);
    }
}

}  // namespace keyumi
