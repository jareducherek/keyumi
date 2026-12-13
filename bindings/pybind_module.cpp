// Python bindings for the simulation core.
//
// The batched simulation owns its own input and output buffers and hands
// Python numpy views straight onto that memory. Nothing is allocated or
// copied per step: Python writes actions into `sim.actions`, calls step(),
// and reads `sim.observations`. That is what keeps the environment fast
// enough to be worth vectorizing in C++ in the first place.

#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "rollout_nets.hpp"

#include "keyumi/batch_sim.hpp"
#include "keyumi/config_io.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/mlp_policy.hpp"
#include "keyumi/observation.hpp"
#include "keyumi/policy.hpp"
#include "keyumi/replay.hpp"
#include "keyumi/replay_scan.hpp"
#include "keyumi/simulation.hpp"

namespace py = pybind11;
using namespace keyumi;

namespace {

// ---------------------------------------------------------------------------
// Config fields are stored in simulation units but presented to Python in the
// same authoring units the config file uses.
// ---------------------------------------------------------------------------

template <typename T>
double to_authoring(T stored, FieldKind kind) {
    switch (kind) {
        case FieldKind::Distance:
        case FieldKind::Speed:
        case FieldKind::Scale: return static_cast<double>(stored) / static_cast<double>(kFxOne);
        case FieldKind::Degrees: return static_cast<double>(stored) * (360.0 / 65536.0);
        case FieldKind::Ticks:
        case FieldKind::Count:
        case FieldKind::Choice:
        case FieldKind::Flag: break;
    }
    return static_cast<double>(stored);
}

// Exactly as the ruleset reader converts a value from a file, through the
// same function: a number past what the field holds saturates and NaN reads
// as zero, where a plain cast would be undefined, and differently so on x86
// and ARM. Python hands over whatever it is given.
template <typename T>
T from_authoring(double value, FieldKind kind) {
    const ConfigField field{"", kind, 0, "", nullptr};
    T stored{};
    config_write_field(&stored, field, value);
    return stored;
}

// That writes as many bytes as the kind says the field holds: two for an
// angle, four for anything else. Every field's type agrees.
#define KEYUMI_CHECK_WIDTH(type, name, default_value, kind, doc)                                       \
    static_assert((FieldKind::kind == FieldKind::Degrees ? sizeof(angle_t) : sizeof(std::int32_t)) == \
                      sizeof(type),                                                                    \
                  #name " is not as wide as its kind");
KEYUMI_CONFIG_FIELDS(KEYUMI_CHECK_WIDTH)
KEYUMI_LEVEL_FIELDS(KEYUMI_CHECK_WIDTH)
KEYUMI_PLAYER_FIELDS(KEYUMI_CHECK_WIDTH)
KEYUMI_MONSTER_FIELDS(KEYUMI_CHECK_WIDTH)
KEYUMI_ABILITY_FIELDS(KEYUMI_CHECK_WIDTH)
#undef KEYUMI_CHECK_WIDTH

// Held for the whole of a call that steps, resets, fills, or saves from a
// batch. Those let go of the GIL for their stretch of C++, which lets a
// second Python thread in on the same batch mid-call; the two would race on
// its matches and buffers, so the second gets an error instead.
class InUse {
public:
    explicit InUse(std::atomic<bool>& flag) : flag_(flag) {
        if (flag_.exchange(true)) throw std::runtime_error("this batch is busy with a call from another thread");
    }
    ~InUse() { flag_ = false; }
    InUse(const InUse&) = delete;
    InUse& operator=(const InUse&) = delete;

private:
    std::atomic<bool>& flag_;
};

// The same over several flags at once, all or none.
class AllInUse {
public:
    explicit AllInUse(const std::vector<std::atomic<bool>*>& flags) {
        for (std::atomic<bool>* flag : flags) {
            if (flag->exchange(true)) {
                release();
                throw std::runtime_error("a batch in this group is busy with a call from another thread");
            }
            taken_.push_back(flag);
        }
    }
    ~AllInUse() { release(); }
    AllInUse(const AllInUse&) = delete;
    AllInUse& operator=(const AllInUse&) = delete;

private:
    void release() {
        for (std::atomic<bool>* flag : taken_) *flag = false;
        taken_.clear();
    }
    std::vector<std::atomic<bool>*> taken_;
};

GameConfig parse_or_throw(const std::string& text, const std::string& base_directory) {
    GameConfig parsed;
    const ConfigParseResult result = config_apply_text(text, parsed, base_directory);
    if (!result.ok) throw std::invalid_argument("invalid ruleset: " + result.errors.front());
    return parsed;
}

int checked_seat(int seat) {
    if (seat < 0 || seat >= kMaxPlayers) throw std::out_of_range("seat out of range");
    return seat;
}

// ---------------------------------------------------------------------------
// Batched simulation with buffers attached
// ---------------------------------------------------------------------------

class PyBatchSim {
public:
    PyBatchSim(int count, const GameConfig& config, std::uint64_t seed, int threads, bool record)
        : sim_(count, config, seed, threads, record), count_(sim_.count()), seats_(sim_.seats()) {
        const auto envs = static_cast<std::size_t>(count_);
        const auto seats = static_cast<std::size_t>(seats_);

        actions_.assign(envs * seats * kActionComponents, 0);
        observations_.assign(envs * seats * kObservationSize, 0.0f);
        terminal_observations_.assign(envs * seats * kObservationSize, 0.0f);
        events_.assign(envs * seats * kEventChannelCount, 0);
        dones_.assign(envs, 0);
        winners_.assign(envs, -1);

        sim_.observe(observations_.data());
    }

    // Every bot a seat keeps starts over too, the scripted ones and the
    // sampling generators of an exported policy alike, seeded as when they
    // were made, so a reset batch plays as a new one would.
    void reset(std::uint64_t seed) {
        const InUse busy(busy_);
        py::gil_scoped_release unlocked;
        sim_.reset(seed);
        std::fill(dones_.begin(), dones_.end(), static_cast<std::uint8_t>(0));
        std::fill(winners_.begin(), winners_.end(), static_cast<std::int8_t>(-1));
        std::fill(events_.begin(), events_.end(), 0);
        for (auto& seat : scripted_) {
            for (std::size_t env = 0; env < seat.policies.size(); ++env) {
                seat.policies[env].reset(seat.seed + env);
            }
        }
        for (auto& seat : mlp_) {
            for (std::size_t env = 0; env < seat.rngs.size(); ++env) {
                seat.rngs[env] = MlpPolicy::seeded_rng(seat.seed + env);
            }
        }
        sim_.observe(observations_.data());
    }

    // Writes the first match slot `index` finished since the last reset, with
    // its ruleset kept once in rules/ beside it.
    void save_replay(int index, const std::string& path) {
        const InUse busy(busy_);
        (void)checked(index);
        const Replay* replay = sim_.finished_replay(index);
        if (replay == nullptr) throw std::invalid_argument("that match has not finished while recording");
        std::string error;
        bool saved = false;
        {
            py::gil_scoped_release unlocked;
            saved = keyumi::save_replay(path, *replay, error, ReplayRules::Shared);
        }
        if (!saved) throw std::runtime_error(error);
    }

    void step() {
        const InUse busy(busy_);
        // Released so other Python threads keep running during what is, for a
        // large batch, a long stretch of pure C++.
        py::gil_scoped_release unlocked;
        sim_.step(actions_.data(), observations_.data(), events_.data(), dones_.data(), winners_.data(),
                  terminal_observations_.data());
    }

    // The halves of step(), for SimGroup.
    void step_range(std::size_t begin, std::size_t end) {
        sim_.step_matches(begin, end,
                          {actions_.data(), observations_.data(), events_.data(), dones_.data(), winners_.data(),
                           terminal_observations_.data()});
    }
    void finish_step() { sim_.finish_step(observations_.data()); }

    // Overwrites `seat`'s slice of the action buffer with the scripted bot's
    // choice for each match, giving Python a fixed-strength opponent without
    // a round trip through torch.
    void fill_scripted_actions(int seat, double skill, std::uint64_t seed) {
        const InUse busy(busy_);
        prepare_scripted(seat, skill, seed);
        py::gil_scoped_release unlocked;
        sim_.parallel_for_matches([&](std::size_t begin, std::size_t end) { scripted_range(seat, begin, end); });
    }

    // The halves of fill_scripted_actions(), for SimGroup: the bots for
    // `seat` at `skill` and `seed`, then their choices over a range of matches.
    void prepare_scripted(int seat, double skill, std::uint64_t seed) {
        (void)checked_match_seat(seat);

        // Each seat keeps its own bots. They carry strafe timers and an RNG,
        // so sharing one set between seats would couple the two sides and
        // silently ignore the second seat's skill.
        ScriptedSeat& bots = scripted_[static_cast<std::size_t>(seat)];
        if (bots.policies.size() != static_cast<std::size_t>(count_) || bots.skill != skill ||
            bots.seed != seed) {
            bots.policies.clear();
            bots.policies.reserve(static_cast<std::size_t>(count_));
            for (int env = 0; env < count_; ++env) {
                bots.policies.emplace_back(skill);
                bots.policies.back().reset(seed + static_cast<std::uint64_t>(env));
            }
            bots.skill = skill;
            bots.seed = seed;
        }
    }
    void scripted_range(int seat, std::size_t begin, std::size_t end) {
        ScriptedSeat& bots = scripted_[static_cast<std::size_t>(seat)];
        for (std::size_t index = begin; index < end; ++index) {
            const int env = static_cast<int>(index);
            const PlayerInput input = bots.policies[index].act(sim_.state(env), sim_.config(), seat);
            encode_action(input, seat, sim_.config(), actions_.data() + action_offset(env, seat));
        }
    }

    // Overwrites `seat`'s actions with what an exported policy chooses, using
    // the same C++ forward pass and action selection the client runs. Rating
    // a policy this way rates the exact .kmlp a player will face.
    void fill_mlp_actions(int seat, const py::object& policy_object, std::uint64_t seed) {
        const InUse busy(busy_);
        (void)checked_match_seat(seat);
        if (!py::isinstance<MlpPolicy>(policy_object)) throw py::type_error("policy must be an MlpPolicy");
        const MlpPolicy& policy = policy_object.cast<const MlpPolicy&>();
        if (!policy.loaded()) throw std::invalid_argument("policy is not loaded");

        // Every match shares the policy's weights. Sampling carries an RNG, so
        // each match keeps its own generator, seeded as reset(seed + env)
        // would seed a copy of the policy, and advancing across calls. The
        // seat holds on to the policy while its generators are the policy's,
        // so `source` can never name one that is gone, or a new one that
        // happens to be where it was.
        MlpSeat& seat_state = mlp_[static_cast<std::size_t>(seat)];
        const float temperature = policy.temperature();
        if (seat_state.source != &policy || seat_state.seed != seed ||
            seat_state.rngs.size() != static_cast<std::size_t>(count_) || seat_state.temperature != temperature) {
            seat_state.rngs.clear();
            for (int env = 0; env < count_; ++env) {
                seat_state.rngs.push_back(MlpPolicy::seeded_rng(seed + static_cast<std::uint64_t>(env)));
            }
            seat_state.source = &policy;
            seat_state.owner = policy_object;
            seat_state.seed = seed;
            seat_state.temperature = temperature;
        }

        py::gil_scoped_release unlocked;
        const GameConfig& config = sim_.config();
        const std::size_t logits_per_row = policy.logit_count();
        sim_.parallel_for_matches(
            [&](std::size_t begin, std::size_t end) {
                thread_local MlpPolicy::BatchScratch scratch;
                thread_local std::vector<float> observations;
                thread_local std::vector<float> logits;
                const std::size_t rows = end - begin;
                observations.resize(rows * kObservationSize);
                logits.resize(rows * logits_per_row);

                for (std::size_t row = 0; row < rows; ++row) {
                    encode_observation(sim_.state(static_cast<int>(begin + row)), config, seat,
                                       observations.data() + row * kObservationSize);
                }
                policy.forward_batch(observations.data(), rows, logits.data(), scratch);

                for (std::size_t row = 0; row < rows; ++row) {
                    const int env = static_cast<int>(begin + row);
                    std::int32_t action[kActionComponents] = {};
                    MlpPolicy::choose(logits.data() + row * logits_per_row, temperature,
                                      seat_state.rngs[begin + row], action);
                    // The same round trip act() takes, so the buffer holds
                    // exactly what the client would play.
                    const PlayerInput input = decode_action(action, seat, config);
                    encode_action(input, seat, config, actions_.data() + action_offset(env, seat));
                }
            },
            MlpPolicy::kBatchTile);
    }

    [[nodiscard]] int count() const { return count_; }
    [[nodiscard]] int seats() const { return seats_; }
    [[nodiscard]] int threads() const { return sim_.threads(); }
    void set_threads(int threads) { sim_.set_threads(threads); }
    [[nodiscard]] std::uint64_t episodes_completed() const { return sim_.episodes_completed(); }
    [[nodiscard]] const GameConfig& config() const { return sim_.config(); }

    // Per-match inspection, for rendering a batched match or debugging.
    [[nodiscard]] std::uint64_t state_hash(int index) const { return checked(index).hash(); }
    [[nodiscard]] std::uint32_t tick(int index) const { return checked(index).tick; }
    [[nodiscard]] py::tuple player_position(int index, int seat) const {
        const PlayerState& player = checked(index).players[checked_match_seat(seat)];
        return py::make_tuple(fx_to_float(player.position.x), fx_to_float(player.position.y));
    }
    [[nodiscard]] int player_hp(int index, int seat) const {
        return checked(index).players[checked_match_seat(seat)].hp;
    }
    [[nodiscard]] bool player_alive(int index, int seat) const {
        return checked(index).players[checked_match_seat(seat)].alive != 0;
    }
    // One seat across every match at once: x, y, vx, vy, grounded, alive.
    [[nodiscard]] py::array_t<float> player_states(int seat) const {
        (void)checked_match_seat(seat);
        py::array_t<float> out({static_cast<py::ssize_t>(count_), py::ssize_t{6}});
        auto cells = out.mutable_unchecked<2>();
        for (int index = 0; index < count_; ++index) {
            const PlayerState& player = sim_.state(index).players[seat];
            cells(index, 0) = fx_to_float(player.position.x);
            cells(index, 1) = fx_to_float(player.position.y);
            cells(index, 2) = fx_to_float(player.velocity.x);
            cells(index, 3) = fx_to_float(player.velocity.y);
            cells(index, 4) = static_cast<float>(player.grounded);
            cells(index, 5) = static_cast<float>(player.alive);
        }
        return out;
    }
    [[nodiscard]] int monsters_alive_in(int index) const { return monsters_alive(checked(index)); }
    [[nodiscard]] int stage_index(int index) const { return checked(index).stage.index; }
    void set_start_stages(const std::vector<int>& stages) {
        if (static_cast<int>(stages.size()) != count()) {
            throw std::invalid_argument(std::to_string(stages.size()) + " start stages for " +
                                        std::to_string(count()) + " matches");
        }
        for (int index = 0; index < count(); ++index) sim_.set_start_stage(index, stages[static_cast<std::size_t>(index)]);
    }
    [[nodiscard]] std::vector<int> start_stages() const {
        std::vector<int> stages(static_cast<std::size_t>(count()));
        for (int index = 0; index < count(); ++index) stages[static_cast<std::size_t>(index)] = sim_.start_stage(index);
        return stages;
    }
    [[nodiscard]] py::array_t<std::int32_t> stage_indices() const {
        py::array_t<std::int32_t> out(count());
        auto cells = out.mutable_unchecked<1>();
        for (int index = 0; index < count(); ++index) cells(index) = sim_.state(index).stage.index;
        return out;
    }

    // Buffer accessors. `base` keeps this object alive for as long as the
    // returned view exists, and nothing is copied. Only the actions are
    // Python's to write; the rest are the simulation's output, read-only, so
    // a stray write fails where it happens rather than corrupting what the
    // next step reads back or a reward is computed from.
    template <typename T>
    static py::array_t<T> view(std::vector<T>& data, std::vector<py::ssize_t> shape, const py::object& base,
                               bool writable = false) {
        py::array_t<T> array(std::move(shape), data.data(), base);
        if (!writable) array.attr("setflags")(py::arg("write") = false);
        return array;
    }

    // For SimGroup, which takes every member's flag for its own calls.
    std::atomic<bool>& busy() { return busy_; }

    std::vector<std::int32_t> actions_;
    std::vector<float> observations_;
    std::vector<float> terminal_observations_;
    std::vector<std::int32_t> events_;
    std::vector<std::uint8_t> dones_;
    std::vector<std::int8_t> winners_;

private:
    [[nodiscard]] const GameState& checked(int index) const {
        if (index < 0 || index >= count_) throw std::out_of_range("match index out of range");
        return sim_.state(index);
    }
    [[nodiscard]] int checked_match_seat(int seat) const {
        if (seat < 0 || seat >= seats_) throw std::out_of_range("seat out of range");
        return seat;
    }
    [[nodiscard]] std::size_t action_offset(int env, int seat) const {
        return (static_cast<std::size_t>(env) * static_cast<std::size_t>(seats_) + static_cast<std::size_t>(seat)) *
               kActionComponents;
    }

    struct ScriptedSeat {
        std::vector<ScriptedPolicy> policies;
        double skill = -1.0;
        std::uint64_t seed = 0;
    };

    struct MlpSeat {
        std::vector<Rng> rngs;
        const MlpPolicy* source = nullptr;
        py::object owner;  // `source`'s Python object, kept alive while it is the source
        std::uint64_t seed = 0;
        float temperature = -1.0f;
    };

    std::atomic<bool> busy_{false};
    BatchSim sim_;
    int count_;
    int seats_;
    std::array<ScriptedSeat, kMaxPlayers> scripted_;
    std::array<MlpSeat, kMaxPlayers> mlp_;
};

// Several batches, usually one per ruleset, stepped as one: every match of
// every batch shares one pool, so a suite of many small batches keeps the
// threads as busy as one large batch would, and pays for one wake-up a step
// rather than one per batch. Each batch still resets its finished matches
// from its own seed stream in match order, so the result is exactly what
// stepping each batch on its own gives.
class PySimGroup {
public:
    PySimGroup(const std::vector<py::object>& sims, int threads) : pool_(threads) {
        offsets_.push_back(0);
        for (const py::object& each : sims) {
            sims_.push_back(&each.cast<PyBatchSim&>());
            owners_.push_back(each);
            offsets_.push_back(offsets_.back() + static_cast<std::size_t>(sims_.back()->count()));
        }
    }

    [[nodiscard]] int threads() const { return pool_.threads(); }

    void step() {
        const AllInUse busy(flags(all()));
        py::gil_scoped_release unlocked;
        for_each_range(all(), [](PyBatchSim& sim, std::size_t, std::size_t begin, std::size_t end) {
            sim.step_range(begin, end);
        });
        for (PyBatchSim* sim : sims_) sim->finish_step();
    }

    // `entries` holds (batch, skill, seed) for each batch whose `seat` the
    // scripted bot plays, as fill_scripted_actions(seat, skill, seed) on each
    // would, in one pass.
    void fill_scripted_actions(int seat, const std::vector<std::tuple<int, double, std::uint64_t>>& entries) {
        std::vector<std::size_t> chosen;
        for (const auto& [index, skill, seed] : entries) {
            if (index < 0 || static_cast<std::size_t>(index) >= sims_.size()) {
                throw std::out_of_range("batch index out of range");
            }
            chosen.push_back(static_cast<std::size_t>(index));
        }
        const AllInUse busy(flags(chosen));
        for (const auto& [index, skill, seed] : entries) {
            sims_[static_cast<std::size_t>(index)]->prepare_scripted(seat, skill, seed);
        }
        py::gil_scoped_release unlocked;
        for_each_range(chosen, [seat](PyBatchSim& sim, std::size_t, std::size_t begin, std::size_t end) {
            sim.scripted_range(seat, begin, end);
        });
    }

private:
    // Matches per hand-out, as BatchSim uses.
    static constexpr std::size_t kGrain = 8;

    // The group's own flag, for its pool, and those of the chosen batches.
    std::vector<std::atomic<bool>*> flags(const std::vector<std::size_t>& chosen) {
        std::vector<std::atomic<bool>*> out{&busy_};
        for (const std::size_t index : chosen) {
            std::atomic<bool>* flag = &sims_[index]->busy();
            if (std::find(out.begin(), out.end(), flag) == out.end()) out.push_back(flag);
        }
        return out;
    }

    [[nodiscard]] std::vector<std::size_t> all() const {
        std::vector<std::size_t> every(sims_.size());
        for (std::size_t i = 0; i < every.size(); ++i) every[i] = i;
        return every;
    }

    // Splits the chosen batches' matches, laid end to end, across the pool,
    // calling fn(batch, batch index, begin, end) on each batch's part of a range.
    template <typename Fn>
    void for_each_range(const std::vector<std::size_t>& chosen, Fn fn) {
        std::vector<std::size_t> starts{0};
        for (const std::size_t index : chosen) {
            starts.push_back(starts.back() + offsets_[index + 1] - offsets_[index]);
        }
        pool_.parallel_for(starts.back(), kGrain, [&](std::size_t begin, std::size_t end) {
            auto part = static_cast<std::size_t>(std::upper_bound(starts.begin(), starts.end(), begin) -
                                                 starts.begin()) - 1;
            while (begin < end) {
                const std::size_t stop = std::min(end, starts[part + 1]);
                fn(*sims_[chosen[part]], chosen[part], begin - starts[part], stop - starts[part]);
                begin = stop;
                ++part;
            }
        });
    }

    std::atomic<bool> busy_{false};
    WorkerPool pool_;
    std::vector<PyBatchSim*> sims_;
    std::vector<py::object> owners_;
    std::vector<std::size_t> offsets_;
};

}  // namespace

PYBIND11_MODULE(_core, module) {
    module.doc() = "Deterministic Keyumi simulation core";

    // ---- Constants --------------------------------------------------------
    module.attr("TICK_RATE") = kTickRate;
    module.attr("DEFAULT_THREADS") = WorkerPool::default_threads();
    module.attr("MAX_PLAYERS") = kMaxPlayers;
    module.attr("MAX_MONSTERS") = kMaxMonsters;
    module.attr("MAX_ARROWS") = kMaxArrows;
    module.attr("TEAM_MONSTERS") = kTeamMonsters;
    module.attr("OBSERVATION_SIZE") = kObservationSize;
    module.attr("OBSERVED_PLAYERS") = kObservedPlayers;
    module.attr("OBSERVED_MONSTERS") = kObservedMonsters;
    module.attr("OBSERVED_ARROWS") = kObservedArrows;
    module.attr("WALL_RAYS") = kWallRays;
    module.attr("WORLD_FEATURES") = kWorldFeatures;
    module.attr("ACTION_COMPONENTS") = kActionComponents;
    module.attr("AIM_BUCKETS") = kAimBuckets;
    module.attr("ACTION_SIZES") =
        std::vector<std::int32_t>(kActionSizes, kActionSizes + kActionComponents);
    module.attr("EVENT_CHANNELS") = std::vector<std::string>{
        "damage_dealt", "damage_taken",   "arrows_fired",  "arrows_parried", "sword_hits",
        "arrow_hits",   "swings_started", "pickups_taken", "kills",         "stages_cleared",
        "stomps",       "catches",        "dash_jumps",
    };
    static_assert(kEventChannelCount == 13, "keep EVENT_CHANNELS in step with EventChannel");
    module.attr("EVENT_CHANNEL_COUNT") = static_cast<int>(kEventChannelCount);

    // ---- PlayerRules ------------------------------------------------------
    py::class_<PlayerRules> player(module, "PlayerRules",
                                   "One seat's loadout, movement, sword, and bow, in config-file units.");
    player.def_property_readonly("sword_total", &PlayerRules::sword_total,
                                 "Total frames a swing occupies, start to finish.");
#define KEYUMI_BIND_PLAYER_FIELD(type, name, default_value, kind, doc)                             \
    player.def_property(                                                                           \
        #name, [](const PlayerRules& self) { return to_authoring(self.name, FieldKind::kind); },   \
        [](PlayerRules& self, double value) { self.name = from_authoring<type>(value, FieldKind::kind); }, doc);
    KEYUMI_PLAYER_FIELDS(KEYUMI_BIND_PLAYER_FIELD)
#undef KEYUMI_BIND_PLAYER_FIELD

    // ---- MonsterRules -----------------------------------------------------
    py::class_<MonsterRules> monster(module, "MonsterRules", "One monster archetype, in config-file units.");
    monster.def_property_readonly("name", [](const MonsterRules& self) { return std::string(self.name); });
    monster.def_property_readonly("ability_slots", [](const MonsterRules& self) {
        return std::vector<std::int32_t>(self.abilities, self.abilities + self.ability_count);
    });
#define KEYUMI_BIND_MONSTER_FIELD(type, name, default_value, kind, doc)                            \
    monster.def_property(                                                                          \
        #name, [](const MonsterRules& self) { return to_authoring(self.name, FieldKind::kind); },  \
        [](MonsterRules& self, double value) { self.name = from_authoring<type>(value, FieldKind::kind); }, doc);
    KEYUMI_MONSTER_FIELDS(KEYUMI_BIND_MONSTER_FIELD)
#undef KEYUMI_BIND_MONSTER_FIELD

    // ---- AbilityRules -----------------------------------------------------
    py::class_<AbilityRules> ability(module, "AbilityRules", "One monster ability, in config-file units.");
    ability.def_property_readonly("name", [](const AbilityRules& self) { return std::string(self.name); });
    ability.def_property_readonly("summon_kind", [](const AbilityRules& self) { return self.summon_kind; });
#define KEYUMI_BIND_ABILITY_FIELD(type, name, default_value, kind, doc)                            \
    ability.def_property(                                                                          \
        #name, [](const AbilityRules& self) { return to_authoring(self.name, FieldKind::kind); },  \
        [](AbilityRules& self, double value) { self.name = from_authoring<type>(value, FieldKind::kind); }, doc);
    KEYUMI_ABILITY_FIELDS(KEYUMI_BIND_ABILITY_FIELD)
#undef KEYUMI_BIND_ABILITY_FIELD

    // ---- GameConfig -------------------------------------------------------
    py::class_<GameConfig> config(module, "GameConfig",
                                  "Tunable ruleset. Values use config-file units: world units, units per "
                                  "second, ticks at 60 Hz, and degrees. Player fields read seat 0 and "
                                  "write every seat; use player(seat) for one seat.");
    config.def(py::init<>())
        .def("hash", &GameConfig::hash, "Digest of every field, for stamping into replays.")
        .def("to_text", [](const GameConfig& self) { return config_to_text(self); })
        .def(
            "player", [](GameConfig& self, int seat) -> PlayerRules& { return self.players[checked_seat(seat)]; },
            py::arg("seat"), py::return_value_policy::reference_internal, "One seat's rules, editable in place.")
        .def(
            "team_of", [](const GameConfig& self, int seat) { return self.team_of_player(checked_seat(seat)); },
            py::arg("seat"), "The team a seat plays on.")
        .def(
            "monster_kind",
            [](GameConfig& self, const std::string& name) -> MonsterRules& {
                const int index = self.find_monster_kind(name);
                if (index < 0) throw std::invalid_argument("no monster kind named " + name);
                return self.monster_kinds[index];
            },
            py::arg("name"), py::return_value_policy::reference_internal)
        .def(
            "ability",
            [](GameConfig& self, const std::string& name) -> AbilityRules& {
                const int index = self.find_ability(name);
                if (index < 0) throw std::invalid_argument("no ability named " + name);
                return self.abilities[index];
            },
            py::arg("name"), py::return_value_policy::reference_internal)
        .def_property_readonly("ability_count", [](const GameConfig& self) { return self.ability_count; })
        .def_property_readonly("pvm", &GameConfig::pvm)
        .def_property_readonly("active_players", &GameConfig::active_players)
        .def_property_readonly("wall_count", [](const GameConfig& self) { return self.wall_count; })
        .def_property_readonly("platform_count", [](const GameConfig& self) { return self.platform_count; })
        .def_property_readonly(
            "walls",
            [](const GameConfig& self) {
                std::vector<std::tuple<double, double, double, double>> walls;
                for (int index = 0; index < self.wall_count; ++index) {
                    const WallBox& wall = self.walls[index];
                    walls.emplace_back(to_authoring(wall.center.x, FieldKind::Distance),
                                       to_authoring(wall.center.y, FieldKind::Distance),
                                       to_authoring(wall.half.x, FieldKind::Distance),
                                       to_authoring(wall.half.y, FieldKind::Distance));
                }
                return walls;
            },
            "Each interior wall as the round starts: (x, y, half width, half height) in world units.")
        .def_property_readonly(
            "platforms",
            [](const GameConfig& self) {
                std::vector<std::tuple<double, double, double, bool>> platforms;
                for (int index = 0; index < self.platform_count; ++index) {
                    const Platform& platform = self.platforms[index];
                    platforms.emplace_back(to_authoring(platform.center.x, FieldKind::Distance),
                                           to_authoring(platform.center.y, FieldKind::Distance),
                                           to_authoring(platform.half_width, FieldKind::Distance),
                                           platform.vertical != 0);
                }
                return platforms;
            },
            "Each one-way ledge as the round starts: (x, y, half its length, vertical) in world units.")
        .def_property_readonly("monster_kind_count", [](const GameConfig& self) { return self.monster_kind_count; })
        .def_property_readonly("stage_count", [](const GameConfig& self) { return self.stage_count; })
        .def_property_readonly("sword_total", [](const GameConfig& self) { return self.players[0].sword_total(); })
        .def_static("from_text", &parse_or_throw, py::arg("text"), py::arg("base_directory") = ".")
        .def_static(
            "from_file",
            [](const std::string& path) {
                GameConfig parsed;
                ConfigParseResult result;
                if (!config_load_file(path, parsed, result)) {
                    throw std::runtime_error("cannot read ruleset at " + path);
                }
                if (!result.ok) {
                    throw std::invalid_argument("invalid ruleset: " + result.errors.front());
                }
                return parsed;
            },
            py::arg("path"))
        .def("__repr__", [](const GameConfig& self) {
            return "<GameConfig hash=" + std::to_string(self.hash()) + ">";
        });

#define KEYUMI_BIND_CONFIG_FIELD(type, name, default_value, kind, doc)                           \
    config.def_property(                                                                         \
        #name, [](const GameConfig& self) { return to_authoring(self.name, FieldKind::kind); },  \
        [](GameConfig& self, double value) { self.name = from_authoring<type>(value, FieldKind::kind); }, \
        doc);
    KEYUMI_CONFIG_FIELDS(KEYUMI_BIND_CONFIG_FIELD)
    KEYUMI_LEVEL_FIELDS(KEYUMI_BIND_CONFIG_FIELD)
#undef KEYUMI_BIND_CONFIG_FIELD

    // Player fields on the config itself read seat 0 and write every seat,
    // which is what most training code wants: one ruleset for everyone.
#define KEYUMI_BIND_ALL_PLAYERS_FIELD(type, name, default_value, kind, doc)                               \
    config.def_property(                                                                                  \
        #name, [](const GameConfig& self) { return to_authoring(self.players[0].name, FieldKind::kind); }, \
        [](GameConfig& self, double value) {                                                              \
            for (PlayerRules& rules : self.players) rules.name = from_authoring<type>(value, FieldKind::kind); \
        },                                                                                                \
        doc);
    KEYUMI_PLAYER_FIELDS(KEYUMI_BIND_ALL_PLAYERS_FIELD)
#undef KEYUMI_BIND_ALL_PLAYERS_FIELD

    // ---- MlpPolicy --------------------------------------------------------
    py::class_<MlpPolicy>(module, "MlpPolicy",
                          "An exported .kmlp policy, run by the same C++ forward pass the client uses.")
        .def(py::init([](const std::string& path, float temperature) {
                 auto policy = std::make_unique<MlpPolicy>();
                 std::string error;
                 if (!policy->load(path, error)) throw std::invalid_argument(error);
                 policy->set_temperature(temperature);
                 return policy;
             }),
             py::arg("path"), py::arg("temperature") = 0.0f)
        .def_property("temperature", &MlpPolicy::temperature, &MlpPolicy::set_temperature,
                      "Zero plays greedily; above zero samples each action component.")
        .def_property_readonly("name", [](const MlpPolicy& self) { return std::string(self.name()); })
        .def("forward",
             [](const MlpPolicy& self, py::array_t<float, py::array::c_style | py::array::forcecast> observation) {
                 if (observation.size() != kObservationSize) {
                     throw std::invalid_argument("observation must have OBSERVATION_SIZE floats");
                 }
                 const std::vector<float>& logits = self.forward(observation.data());
                 return py::array_t<float>(static_cast<py::ssize_t>(logits.size()), logits.data());
             },
             py::arg("observation"), "Concatenated logits for one observation.");

    module.def(
        "replay_outcome",
        [](const std::string& path) {
            Replay replay;
            ReplayOutcome outcome;
            std::string error;
            bool ok = false;
            {
                // Reading and playing a whole match through is all C++.
                py::gil_scoped_release unlocked;
                ok = load_replay(path, replay, error) && replay_outcome(replay, outcome, error);
            }
            if (!ok) throw std::invalid_argument(error);
            return py::dict(py::arg("rules") = outcome.rules, py::arg("ticks") = outcome.ticks,
                            py::arg("cleared") = outcome.cleared);
        },
        py::arg("path"), "What a replay comes to, re-simulated: its rules' hash, its last round's ticks, and "
                         "whether the first seat's side won. Raises when it does not verify.");

    module.def(
        "scan_replay",
        [](const std::string& path) {
            Replay replay;
            GameConfig config;
            std::string error;
            std::vector<Moment> moments;
            std::vector<KindStats> kinds;
            bool ok = false;
            {
                py::gil_scoped_release unlocked;
                ok = load_replay(path, replay, error) && replay_config(replay, config, error) &&
                     scan_replay(replay, moments, kinds, error);
            }
            if (!ok) throw std::invalid_argument(error);
            py::list found;
            for (const Moment& moment : moments) {
                py::object monster = py::none();
                if (moment.monster_kind >= 0 && moment.monster_kind < config.monster_kind_count) {
                    monster = py::str(config.monster_kinds[moment.monster_kind].name);
                }
                found.append(py::dict(py::arg("round") = moment.round, py::arg("tick") = moment.tick,
                                      py::arg("kind") = moment_kind_name(moment.kind), py::arg("seat") = moment.seat,
                                      py::arg("other") = moment.other, py::arg("monster") = monster,
                                      py::arg("x") = moment.x, py::arg("y") = moment.y));
            }
            py::dict by_kind;
            for (int index = 0; index < config.monster_kind_count; ++index) {
                const KindStats& stats = kinds[static_cast<std::size_t>(index)];
                if (stats.spawned == 0) continue;
                by_kind[py::str(config.monster_kinds[index].name)] = py::dict(
                    py::arg("spawned") = stats.spawned, py::arg("killed") = stats.killed,
                    py::arg("alive_ticks") = stats.alive_ticks, py::arg("kill_ticks") = stats.kill_ticks,
                    py::arg("stuck_ticks") = stats.stuck_ticks, py::arg("turns") = stats.turns,
                    py::arg("strikes") = stats.strikes, py::arg("strikes_landed") = stats.strikes_landed,
                    py::arg("shots") = stats.shots, py::arg("shots_landed") = stats.shots_landed,
                    py::arg("player_kills") = stats.player_kills, py::arg("damage") = stats.damage);
            }
            py::list ticks;
            for (int round = 0; round < static_cast<int>(replay.rounds.size()); ++round) ticks.append(replay.ticks(round));
            return py::dict(py::arg("players") = replay.players, py::arg("round_ticks") = ticks,
                            py::arg("moments") = found, py::arg("kinds") = by_kind);
        },
        py::arg("path"),
        "Everything worth finding again in a replay, re-simulated: `moments`, each a dict of round, tick, kind "
        "(death, hit, kill, stomp, catch, parry, dashjump, wave, stage, stuck, whiff, nearmiss), seat, other "
        "(a combatant id), monster (a kind's name or None), x, and y; `kinds`, how each monster kind fought; "
        "`round_ticks`; and `players`.");

    // ---- BatchSim ---------------------------------------------------------
    py::class_<PyBatchSim>(module, "BatchSim",
                           "Independent matches advanced together. Write into `actions`, call step(), "
                           "then read `observations`, `events`, `dones`, and `winners`. Buffers have one "
                           "row per seat, `seats` of them, which is the config's player_count. "
                           "`threads` splits the matches across that many threads, the caller included; "
                           "results do not depend on it.")
        .def(py::init<int, const GameConfig&, std::uint64_t, int, bool>(), py::arg("count"), py::arg("config"),
             py::arg("seed") = 1, py::arg("threads") = 1, py::arg("record") = false,
             "With `record`, each match keeps a replay of itself, for save_replay().")
        .def("save_replay", &PyBatchSim::save_replay, py::arg("index"), py::arg("path"),
             "Write the first match this slot finished since the last reset, as a replay the client plays.")
        .def_property_readonly("count", &PyBatchSim::count)
        .def_property_readonly("seats", &PyBatchSim::seats)
        .def_property("threads", &PyBatchSim::threads, &PyBatchSim::set_threads)
        .def_property_readonly("config", &PyBatchSim::config, py::return_value_policy::reference_internal)
        .def_property_readonly("episodes_completed", &PyBatchSim::episodes_completed)
        .def("reset", &PyBatchSim::reset, py::arg("seed") = 1)
        .def("step", &PyBatchSim::step, "Advance every match one tick using the current `actions`.")
        .def("fill_scripted_actions", &PyBatchSim::fill_scripted_actions, py::arg("seat"),
             py::arg("skill") = 0.75, py::arg("seed") = 1,
             "Write the scripted baseline's choices into one seat's actions.")
        .def("fill_mlp_actions", &PyBatchSim::fill_mlp_actions, py::arg("seat"), py::arg("policy"),
             py::arg("seed") = 1,
             "Write an exported MlpPolicy's choices into one seat's actions. The batch holds on to the policy "
             "until another takes its seat.")
        .def("state_hash", &PyBatchSim::state_hash, py::arg("index"))
        .def("tick", &PyBatchSim::tick, py::arg("index"))
        .def("player_position", &PyBatchSim::player_position, py::arg("index"), py::arg("seat"))
        .def("player_hp", &PyBatchSim::player_hp, py::arg("index"), py::arg("seat"))
        .def("player_alive", &PyBatchSim::player_alive, py::arg("index"), py::arg("seat"))
        .def("player_states", &PyBatchSim::player_states, py::arg("seat"),
             "One seat in every match, a row each: x, y, x velocity, y velocity, grounded (1 or 0), and alive "
             "(1 or 0), in world units.")
        .def("monsters_alive", &PyBatchSim::monsters_alive_in, py::arg("index"))
        .def("stage_index", &PyBatchSim::stage_index, py::arg("index"))
        .def_property("start_stages", &PyBatchSim::start_stages, &PyBatchSim::set_start_stages,
                      "The PvM stage each match begins at from its next reset, from 0: a way to practise a "
                      "mission's later stages. Refused by a batch that records replays.")
        .def("stage_indices", &PyBatchSim::stage_indices,
             "Every match's PvM stage, as stage_index gives one: the stages cleared so far.")

        .def_property_readonly("actions",
                               [](py::object self) {
                                   auto& sim = self.cast<PyBatchSim&>();
                                   return PyBatchSim::view(sim.actions_, {sim.count(), sim.seats(), kActionComponents},
                                                           self, true);
                               })
        .def_property_readonly("observations",
                               [](py::object self) {
                                   auto& sim = self.cast<PyBatchSim&>();
                                   return PyBatchSim::view(sim.observations_,
                                                           {sim.count(), sim.seats(), kObservationSize}, self);
                               })
        .def_property_readonly("terminal_observations",
                               [](py::object self) {
                                   auto& sim = self.cast<PyBatchSim&>();
                                   return PyBatchSim::view(sim.terminal_observations_,
                                                           {sim.count(), sim.seats(), kObservationSize}, self);
                               })
        .def_property_readonly("events",
                               [](py::object self) {
                                   auto& sim = self.cast<PyBatchSim&>();
                                   return PyBatchSim::view(
                                       sim.events_, {sim.count(), sim.seats(), static_cast<int>(kEventChannelCount)},
                                       self);
                               })
        .def_property_readonly("dones",
                               [](py::object self) {
                                   auto& sim = self.cast<PyBatchSim&>();
                                   return PyBatchSim::view(sim.dones_, {sim.count()}, self);
                               })
        .def_property_readonly("winners", [](py::object self) {
            auto& sim = self.cast<PyBatchSim&>();
            return PyBatchSim::view(sim.winners_, {sim.count()}, self);
        });

    // ---- SimGroup ---------------------------------------------------------
    py::class_<PySimGroup>(module, "SimGroup",
                           "Several BatchSims stepped as one on a shared pool of `threads`, with exactly the "
                           "results of stepping each on its own. Their own `threads` go unused here.")
        .def(py::init<const std::vector<py::object>&, int>(), py::arg("sims"),
             py::arg("threads") = WorkerPool::default_threads())
        .def_property_readonly("threads", &PySimGroup::threads)
        .def("step", &PySimGroup::step, "Advance every match of every batch one tick.")
        .def("fill_scripted_actions", &PySimGroup::fill_scripted_actions, py::arg("seat"), py::arg("entries"),
             "For each (batch, skill, seed) in `entries`, what that batch's fill_scripted_actions(seat, skill, "
             "seed) writes, in one pass.");

    // ---- RolloutNets ------------------------------------------------------
    using FloatArray = py::array_t<float, py::array::c_style | py::array::forcecast>;
    using IndexArray = py::array_t<std::int64_t, py::array::c_style | py::array::forcecast>;
    py::class_<RolloutNets>(module, "RolloutNets",
                            "Networks training plays during rollouts, kept in numbered slots and run on a pool "
                            "of `threads`. Tanh is an approximation within 4e-7, so this is for sampling "
                            "rollouts, not for the exported bots MlpPolicy plays.")
        .def(py::init<int>(), py::arg("threads") = WorkerPool::default_threads())
        .def_property_readonly("threads", &RolloutNets::threads)
        .def(
            "set",
            [](RolloutNets& self, std::size_t slot, const std::vector<py::tuple>& layers) {
                std::vector<FloatArray> arrays;
                arrays.reserve(layers.size() * 2);
                std::vector<RolloutNets::LayerSpec> specs;
                for (const py::tuple& layer : layers) {
                    if (layer.size() != 3) throw std::invalid_argument("a layer is (weight, bias, activation)");
                    const FloatArray& weight = arrays.emplace_back(layer[0].cast<FloatArray>());
                    const FloatArray& bias = arrays.emplace_back(layer[1].cast<FloatArray>());
                    if (weight.ndim() != 2 || bias.ndim() != 1 || bias.shape(0) != weight.shape(0)) {
                        throw std::invalid_argument("weight must be (outputs, inputs) and bias (outputs,)");
                    }
                    RolloutNets::LayerSpec spec;
                    spec.weight = weight.data();
                    spec.bias = bias.data();
                    spec.outputs = static_cast<std::size_t>(weight.shape(0));
                    spec.inputs = static_cast<std::size_t>(weight.shape(1));
                    const std::string name = layer[2].is_none() ? "" : layer[2].cast<std::string>();
                    if (name == "tanh") {
                        spec.activation = RolloutNets::Activation::Tanh;
                    } else if (name == "relu") {
                        spec.activation = RolloutNets::Activation::Relu;
                    } else if (!name.empty()) {
                        throw std::invalid_argument("no activation " + name);
                    }
                    specs.push_back(spec);
                }
                self.set(slot, specs);
            },
            py::arg("slot"), py::arg("layers"),
            "Store a chain of (weight, bias, activation) layers in `slot`: weight (outputs, inputs) as torch "
            "keeps it, activation 'tanh', 'relu', or None.")
        .def("clear", &RolloutNets::clear, py::arg("slot"))
        .def("has", &RolloutNets::has, py::arg("slot"))
        .def(
            "act",
            [](RolloutNets& self, const IndexArray& slots, const FloatArray& observations, const FloatArray& draws,
               std::int64_t value_slot) {
                if (observations.ndim() != 2 || observations.shape(1) != kObservationSize) {
                    throw std::invalid_argument("observations must be (rows, OBSERVATION_SIZE)");
                }
                const py::ssize_t rows = observations.shape(0);
                if (slots.ndim() != 1 || slots.shape(0) != rows) {
                    throw std::invalid_argument("slots must hold one network per row");
                }
                if (draws.ndim() != 2 || draws.shape(0) != rows || draws.shape(1) != kActionComponents) {
                    throw std::invalid_argument("draws must be (rows, ACTION_COMPONENTS)");
                }
                py::array_t<std::int64_t> actions({rows, static_cast<py::ssize_t>(kActionComponents)});
                py::array_t<float> log_probs(rows);
                py::array_t<float> values(rows);
                std::fill_n(values.mutable_data(), rows, 0.0f);
                {
                    py::gil_scoped_release unlocked;
                    self.act(slots.data(), static_cast<std::size_t>(rows), observations.data(), draws.data(),
                             value_slot, actions.mutable_data(), log_probs.mutable_data(), values.mutable_data());
                }
                return py::make_tuple(actions, log_probs, values);
            },
            py::arg("slots"), py::arg("observations"), py::arg("draws"), py::arg("value_slot") = -1,
            "For each row, sample every action component from network slots[row] against "
            "draws[row]; returns the actions, their summed log-probabilities, and, with `value_slot`, that "
            "network's first output per row (zeros otherwise).");
}
