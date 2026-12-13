#include "keyumi/config_io.hpp"
#include "keyumi/replay.hpp"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

#include "keyumi/file_io.hpp"
#include "keyumi/netplay.hpp"
#include "keyumi/simulation.hpp"
#include "keyumi/version.hpp"

namespace keyumi {
namespace {

constexpr char kMagic[4] = {'K', 'R', 'P', 'L'};
// Version 2 carries the ruleset as TOML. Version 1 carried the old line
// format, which this build no longer reads.
// 4 adds the stage each round starts on; 5 shares the ruleset and stores
// inputs as runs. 2 to 4 still load.
constexpr std::uint32_t kVersion = 5;

// The longest a replay may run, so a damaged or hostile file cannot ask for
// gigabytes of inputs or hours of simulation to check it: two hours in one
// round, four over the whole match, and rounds enough for any match a person
// sits through.
constexpr std::uint64_t kMaxRoundTicks = 2ull * 60 * 60 * kTickRate;
constexpr std::uint64_t kMaxReplayTicks = 4ull * 60 * 60 * kTickRate;
constexpr std::uint32_t kMaxRounds = 4096;

// Integers are written a byte at a time, least significant first, so the
// file means the same thing whatever the host's byte order.
class Writer {
public:
    void u8(std::uint8_t value) { bytes_.push_back(static_cast<char>(value)); }
    void u16(std::uint16_t value) { unsigned_bytes(value, 2); }
    void u32(std::uint32_t value) { unsigned_bytes(value, 4); }
    void u64(std::uint64_t value) { unsigned_bytes(value, 8); }
    void varint(std::uint64_t value) {
        do {
            const auto low = static_cast<std::uint8_t>(value & 0x7Fu);
            value >>= 7;
            u8(static_cast<std::uint8_t>(low | (value != 0 ? 0x80u : 0u)));
        } while (value != 0);
    }
    void raw(const char* data, std::size_t size) { bytes_.insert(bytes_.end(), data, data + size); }
    [[nodiscard]] const std::vector<char>& bytes() const { return bytes_; }

private:
    void unsigned_bytes(std::uint64_t value, int count) {
        for (int i = 0; i < count; ++i) u8(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
    }
    std::vector<char> bytes_;
};

class Reader {
public:
    explicit Reader(std::vector<char> bytes) : bytes_(std::move(bytes)) {}

    bool u8(std::uint8_t& value) {
        if (cursor_ >= bytes_.size()) return false;
        value = static_cast<std::uint8_t>(bytes_[cursor_++]);
        return true;
    }
    bool u16(std::uint16_t& value) { return unsigned_bytes(value, 2); }
    bool u32(std::uint32_t& value) { return unsigned_bytes(value, 4); }
    bool u64(std::uint64_t& value) { return unsigned_bytes(value, 8); }
    bool varint(std::uint64_t& value) {
        value = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            std::uint8_t byte = 0;
            if (!u8(byte)) return false;
            value |= static_cast<std::uint64_t>(byte & 0x7Fu) << shift;
            if ((byte & 0x80u) == 0) return true;
        }
        return false;
    }
    bool raw(char* data, std::size_t size) {
        if (bytes_.size() - cursor_ < size) return false;
        std::memcpy(data, bytes_.data() + cursor_, size);
        cursor_ += size;
        return true;
    }
    [[nodiscard]] std::size_t remaining() const { return bytes_.size() - cursor_; }

private:
    template <typename T>
    bool unsigned_bytes(T& value, int count) {
        std::uint64_t result = 0;
        for (int i = 0; i < count; ++i) {
            std::uint8_t byte = 0;
            if (!u8(byte)) return false;
            result |= static_cast<std::uint64_t>(byte) << (8 * i);
        }
        value = static_cast<T>(result);
        return true;
    }
    std::vector<char> bytes_;
    std::size_t cursor_ = 0;
};

bool same_input(const PlayerInput& a, const PlayerInput& b) {
    return a.move_x == b.move_x && a.move_y == b.move_y && a.buttons == b.buttons && a.aim == b.aim;
}

void write_input(Writer& out, const PlayerInput& input) {
    out.u8(static_cast<std::uint8_t>(input.move_x));
    out.u8(static_cast<std::uint8_t>(input.move_y));
    out.u8(input.buttons);
    out.u16(input.aim);
}

bool read_input(Reader& in, PlayerInput& input) {
    std::uint8_t move_x = 0;
    std::uint8_t move_y = 0;
    if (!in.u8(move_x) || !in.u8(move_y) || !in.u8(input.buttons) || !in.u16(input.aim)) return false;
    input.move_x = static_cast<std::int8_t>(move_x);
    input.move_y = static_cast<std::int8_t>(move_y);
    return true;
}

bool read_file(const std::string& path, std::string& text) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}

void begin_round(const GameConfig& config, const ReplayRound& round, GameState& state) {
    game_state_reset(state, config, round.seed);
    if (round.stage > 0 && round.stage < config.stage_count) state.stage.index = round.stage;
}

}  // namespace

// ---------------------------------------------------------------------------
// Recording
// ---------------------------------------------------------------------------

void ReplayRecorder::begin(const GameConfig& config) { begin(config, config_to_text(config), config.hash()); }

void ReplayRecorder::begin(const GameConfig& config, std::string ruleset, std::uint64_t ruleset_hash) {
    replay_ = Replay{};
    replay_.game_version = kGameVersion;
    replay_.ruleset = std::move(ruleset);
    replay_.ruleset_hash = ruleset_hash;
    replay_.players = config.active_players();
    round_open_ = false;
    ticks_ = 0;
}

Replay ReplayRecorder::take() {
    Replay taken = std::move(replay_);
    replay_ = Replay{};
    round_open_ = false;
    ticks_ = 0;
    return taken;
}

// A replay holds no more than load_replay will read back, so a file is never
// written that cannot be watched: rounds past the limit, and a round that
// runs longer than one may (hours in the sandbox), are left out of it.
void ReplayRecorder::start_round(std::uint64_t seed, std::int32_t stage) {
    if (replay_.rounds.size() >= kMaxRounds) return;
    replay_.rounds.push_back(ReplayRound{});
    replay_.rounds.back().seed = seed;
    replay_.rounds.back().stage = stage;
    round_open_ = true;
}

void ReplayRecorder::record(const PlayerInput* inputs) {
    if (!round_open_) return;
    std::vector<PlayerInput>& tape = replay_.rounds.back().inputs;
    const std::uint64_t round_ticks =
        replay_.players > 0 ? tape.size() / static_cast<std::size_t>(replay_.players) : 0;
    if (round_ticks >= kMaxRoundTicks || ticks_ >= kMaxReplayTicks) {
        ticks_ -= round_ticks;
        replay_.rounds.pop_back();
        round_open_ = false;
        return;
    }
    tape.insert(tape.end(), inputs, inputs + replay_.players);
    ++ticks_;
}

void ReplayRecorder::finish_round(const GameState& state) {
    if (!round_open_) return;
    replay_.rounds.back().final_hash = state.hash();
    replay_.rounds.back().winner = state.finished() ? state.winner : -1;
    round_open_ = false;
}

bool replay_inputs_are_plain(const Replay& replay, std::string& error) {
    for (std::size_t round = 0; round < replay.rounds.size(); ++round) {
        for (const PlayerInput& input : replay.rounds[round].inputs) {
            PlayerInput plain = input;
            sanitize_input(plain);
            if (!same_input(plain, input)) {
                error = "round " + std::to_string(round + 1) + " has inputs no controller gives";
                return false;
            }
        }
    }
    return true;
}

bool ReplayRecorder::empty() const {
    return std::all_of(replay_.rounds.begin(), replay_.rounds.end(),
                       [](const ReplayRound& round) { return round.inputs.empty(); });
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------

std::string replay_rules_path(const std::string& path, std::uint64_t hash) {
    char name[32];
    std::snprintf(name, sizeof(name), "%016" PRIx64 ".toml", hash);
    return (std::filesystem::path(path).parent_path() / "rules" / name).string();
}

bool save_replay(const std::string& path, const Replay& replay, std::string& error, ReplayRules rules) {
    Writer out;
    out.raw(kMagic, sizeof(kMagic));
    out.u32(kVersion);
    out.u32(static_cast<std::uint32_t>(replay.game_version.size()));
    out.raw(replay.game_version.data(), replay.game_version.size());
    out.u64(replay.ruleset_hash);
    out.u32(static_cast<std::uint32_t>(replay.players));
    if (rules == ReplayRules::Shared) {
        // The text once, by its hash: a ruleset that hashes the same is the
        // same. One already there is checked first, since a copy cut short or
        // damaged would otherwise break every replay that shares it.
        const std::string shared = replay_rules_path(path, replay.ruleset_hash);
        std::string there;
        if (!read_whole_file(shared, there) || there != replay.ruleset) {
            if (!write_file_atomically(shared, replay.ruleset, error)) return false;
        }
        out.u8(1);
    } else {
        out.u8(0);
        out.u32(static_cast<std::uint32_t>(replay.ruleset.size()));
        out.raw(replay.ruleset.data(), replay.ruleset.size());
    }
    out.u32(static_cast<std::uint32_t>(replay.rounds.size()));
    const auto players = static_cast<std::size_t>(std::max(replay.players, 1));
    for (const ReplayRound& round : replay.rounds) {
        const std::size_t ticks = round.inputs.size() / players;
        out.u64(round.seed);
        out.u32(static_cast<std::uint32_t>(round.stage));
        out.u32(static_cast<std::uint32_t>(ticks));
        out.u64(round.final_hash);
        out.u32(static_cast<std::uint32_t>(round.winner));
        // Each player's inputs on their own, as runs of the same input.
        for (std::size_t player = 0; player < players; ++player) {
            for (std::size_t tick = 0; tick < ticks;) {
                const PlayerInput& input = round.inputs[tick * players + player];
                std::size_t run = 1;
                while (tick + run < ticks && same_input(round.inputs[(tick + run) * players + player], input)) ++run;
                out.varint(run);
                write_input(out, input);
                tick += run;
            }
        }
    }

    // Written beside and renamed into place, so a crash never leaves half a replay.
    return write_file_atomically(path, std::string_view(out.bytes().data(), out.bytes().size()), error);
}

bool load_replay(const std::string& path, Replay& replay, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "cannot open " + path;
        return false;
    }
    Reader in{std::vector<char>{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()}};

    char magic[4] = {};
    std::uint32_t version = 0;
    if (!in.raw(magic, sizeof(magic)) || std::memcmp(magic, kMagic, sizeof(magic)) != 0) {
        error = path + " is not a replay";
        return false;
    }
    if (in.u32(version) && version == 1) {
        error = "recorded by an older build, before rulesets became TOML; this build cannot play it";
        return false;
    }
    if (version < 2 || version > kVersion) {
        error = "unsupported replay version " + std::to_string(version);
        return false;
    }

    replay = Replay{};
    if (version >= 3) {
        std::uint32_t size = 0;
        if (!in.u32(size) || size > 256 || size > in.remaining()) {
            error = "truncated replay header";
            return false;
        }
        replay.game_version.resize(size);
        if (!in.raw(replay.game_version.data(), size)) {
            error = "truncated replay header";
            return false;
        }
    }
    std::uint32_t players = 0;
    std::uint32_t ruleset_size = 0;
    std::uint32_t round_count = 0;
    if (!in.u64(replay.ruleset_hash) || !in.u32(players)) {
        error = "truncated replay header";
        return false;
    }
    if (players < 1 || players > static_cast<std::uint32_t>(kMaxPlayers)) {
        error = "replay has " + std::to_string(players) + " players";
        return false;
    }
    replay.players = static_cast<std::int32_t>(players);
    std::uint8_t rules = 0;
    if (version >= 5 && !in.u8(rules)) {
        error = "truncated replay header";
        return false;
    }
    if (rules == 1) {
        const std::string shared = replay_rules_path(path, replay.ruleset_hash);
        if (!read_file(shared, replay.ruleset)) {
            error = "its ruleset is kept beside it, in " + shared + ", which is missing";
            return false;
        }
    } else if (rules == 0) {
        if (!in.u32(ruleset_size) || ruleset_size > in.remaining()) {
            error = "truncated replay header";
            return false;
        }
        replay.ruleset.resize(ruleset_size);
        if (!in.raw(replay.ruleset.data(), ruleset_size)) {
            error = "truncated replay ruleset";
            return false;
        }
    } else {
        error = "unknown ruleset storage " + std::to_string(rules);
        return false;
    }
    if (!in.u32(round_count)) {
        error = "truncated replay ruleset";
        return false;
    }
    if (round_count > kMaxRounds) {
        error = "replay has " + std::to_string(round_count) + " rounds, more than any match";
        return false;
    }

    std::uint64_t all_ticks = 0;
    for (std::uint32_t r = 0; r < round_count; ++r) {
        ReplayRound round;
        std::uint32_t ticks = 0;
        std::uint32_t winner = 0;
        std::uint32_t stage = 0;
        if (!in.u64(round.seed) || (version >= 4 && !in.u32(stage)) || !in.u32(ticks) || !in.u64(round.final_hash) ||
            !in.u32(winner)) {
            error = "truncated round " + std::to_string(r + 1);
            return false;
        }
        round.stage = static_cast<std::int32_t>(stage);
        round.winner = static_cast<std::int32_t>(winner);
        all_ticks += ticks;
        if (ticks > kMaxRoundTicks || all_ticks > kMaxReplayTicks) {
            error = "round " + std::to_string(r + 1) + " runs longer than a replay may";
            return false;
        }
        const std::size_t count = static_cast<std::size_t>(ticks) * players;
        if (version < 5) {
            if (in.remaining() < count * 5) {
                error = "truncated inputs in round " + std::to_string(r + 1);
                return false;
            }
            round.inputs.resize(count);
            for (PlayerInput& input : round.inputs) read_input(in, input);
        } else {
            // Each run is at least six bytes, which bounds a damaged count.
            if (count > in.remaining() * 1024 + 1024) {
                error = "truncated inputs in round " + std::to_string(r + 1);
                return false;
            }
            round.inputs.resize(count);
            for (std::size_t player = 0; player < players; ++player) {
                for (std::size_t tick = 0; tick < ticks;) {
                    std::uint64_t run = 0;
                    PlayerInput input;
                    if (!in.varint(run) || run == 0 || run > ticks - tick || !read_input(in, input)) {
                        error = std::string(in.remaining() == 0 ? "truncated" : "damaged") + " inputs in round " +
                                std::to_string(r + 1);
                        return false;
                    }
                    for (std::uint64_t k = 0; k < run; ++k) round.inputs[(tick + k) * players + player] = input;
                    tick += run;
                }
            }
        }
        replay.rounds.push_back(std::move(round));
    }
    if (in.remaining() != 0) {
        error = "damaged replay: " + std::to_string(in.remaining()) + " bytes past its last round";
        return false;
    }
    return true;
}

bool replay_config(const Replay& replay, GameConfig& config, std::string& error) {
    // A replay may have come from anyone, so its ruleset names no files.
    GameConfig parsed;
    const ConfigParseResult result = config_apply_text(replay.ruleset, parsed, ConfigSource::Untrusted);
    if (!result.ok) {
        error = "replay ruleset no longer parses: " + result.errors.front();
        return false;
    }
    if (parsed.hash() != replay.ruleset_hash) {
        error = "replay ruleset reads back differently in this build";
        return false;
    }
    if (parsed.active_players() != replay.players) {
        error = "replay has inputs for " + std::to_string(replay.players) + " players, but its ruleset seats " +
                std::to_string(parsed.active_players());
        return false;
    }
    config = parsed;
    return true;
}

// ---------------------------------------------------------------------------
// Playback
// ---------------------------------------------------------------------------

void replay_step(const Replay& replay, const GameConfig& config, int round, int tick, GameState& state) {
    PlayerInput inputs[kMaxPlayers];
    const PlayerInput* recorded = replay.inputs(round, tick);
    std::copy(recorded, recorded + replay.players, inputs);
    simulate_tick(state, config, inputs);
}

void replay_seek(const Replay& replay, const GameConfig& config, int round, int tick, GameState& state) {
    begin_round(config, replay.rounds[static_cast<std::size_t>(round)], state);
    const int end = std::min(tick, replay.ticks(round));
    for (int t = 0; t < end; ++t) replay_step(replay, config, round, t, state);
}

namespace {

// Plays every round through under `config` and checks where each ends
// against the hash it was recorded with. `state` is left where the last
// round played ended, which is the match's outcome.
bool verify_rounds(const Replay& replay, const GameConfig& config, GameState& state, std::string& error,
                   int* failed_round) {
    for (int round = 0; round < static_cast<int>(replay.rounds.size()); ++round) {
        replay_seek(replay, config, round, replay.ticks(round), state);
        if (state.hash() != replay.rounds[static_cast<std::size_t>(round)].final_hash) {
            error = "round " + std::to_string(round + 1) + " ends in a different state than it was recorded in";
            if (failed_round != nullptr) *failed_round = round;
            return false;
        }
    }
    return true;
}

}  // namespace

bool replay_outcome(const Replay& replay, ReplayOutcome& outcome, std::string& error) {
    outcome = ReplayOutcome{};
    if (replay.rounds.empty()) {
        error = "the replay has no rounds";
        return false;
    }
    // Verified and read off in one pass: the last round's check ends on the
    // state the outcome is.
    GameConfig config;
    if (!replay_config(replay, config, error)) return false;
    GameState state;
    if (!verify_rounds(replay, config, state, error, nullptr)) return false;
    outcome.rules = replay.ruleset_hash;
    for (int round = 0; round < static_cast<int>(replay.rounds.size()); ++round) outcome.all_ticks += replay.ticks(round);
    outcome.ticks = replay.ticks(static_cast<int>(replay.rounds.size()) - 1);
    outcome.cleared = state.finished() && state.winner == config.team_of_player(0);
    return true;
}

bool verify_replay(const Replay& replay, std::string& error, int* failed_round) {
    GameConfig config;
    if (!replay_config(replay, config, error)) {
        if (failed_round != nullptr) *failed_round = -1;
        return false;
    }
    GameState state;
    return verify_rounds(replay, config, state, error, failed_round);
}

}  // namespace keyumi
