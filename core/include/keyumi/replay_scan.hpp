// Moments: what happened in a match worth finding again, and how its monsters
// fought.
//
// A MomentScanner watches a match tick by tick, from the state after each
// tick, and keeps two things:
//
//   - moments, each a round, a tick, and what happened there: a player
//     falling or hurt, a kill, a stomp, a catch, a parry, a dash-jump, a wave
//     or a stage, and three the events do not say outright: a monster stuck
//     (no progress toward anyone for two seconds), a monster's strike that hit
//     nobody, and a player who came within half a unit of a strike or a
//     monster's arrow and was not hit
//   - per monster kind, how it fought: time on the field, time stuck, how
//     often it turned around, how many of its strikes and shots landed, how
//     long it lived when killed, and how many players it felled
//
// It reads only the state, so it works the same live (the balance runner) or
// over a replay (scan_replay, the playback timeline, and Python's
// keyumi.training.moments), and it never changes what it watches.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/replay.hpp"

namespace keyumi {

enum class MomentKind : std::uint8_t {
    Death = 0,     // seat fell; other is whoever felled it
    Hit,           // seat was hurt, or lost a shield, and lived; other dealt it
    Kill,          // a monster died; seat is the player credited, other the monster's id
    Stomp,         // seat came down on a head; other is the head's id
    Catch,         // seat caught an arrow out of the air with a dash
    Parry,         // seat's sword sent an arrow back
    DashJump,      // seat jumped out of a ground dash
    WaveStarted,   // a wave of the stage began; other is its index
    StageCleared,  // other is the stage's index
    Stuck,         // monster `other` went two seconds without getting anywhere
    Whiff,         // monster `other` finished a strike that hit nobody
    NearMiss,      // seat came within half a unit of monster `other`'s strike or arrow and was not hit
};
inline constexpr int kMomentKindCount = 12;

// "death", "hit", "kill", "stomp", "catch", "parry", "dashjump", "wave",
// "stage", "stuck", "whiff", "nearmiss".
const char* moment_kind_name(MomentKind kind);
bool moment_kind_from_name(std::string_view name, MomentKind& kind);

struct Moment {
    std::int32_t round = 0;
    std::int32_t tick = 0;  // the round's tick it happened on, from 0
    MomentKind kind = MomentKind::Death;
    std::int32_t seat = -1;          // the player it is about, or -1
    std::int32_t other = -1;         // the other combatant id, or -1
    std::int32_t monster_kind = -1;  // the monster involved, as a kind index, or -1
    float x = 0.0f;
    float y = 0.0f;
};

struct KindStats {
    std::int32_t spawned = 0;
    std::int32_t killed = 0;
    std::int64_t alive_ticks = 0;  // out of its portal and on the field
    std::int64_t kill_ticks = 0;   // spawn to death, summed over the killed
    std::int64_t stuck_ticks = 0;
    std::int64_t turns = 0;        // facing went from one side to the other while not attacking
    std::int64_t reversals = 0;    // ran one way across the arena, then the other, while not attacking
    std::int32_t strikes = 0;      // melee, slam, and lunge uses that played out
    std::int32_t strikes_landed = 0;
    std::int32_t shots = 0;        // arrows fired
    std::int32_t shots_landed = 0;
    std::int32_t player_kills = 0;
    std::int64_t damage = 0;       // dealt to players

    void add(const KindStats& other);
};

class MomentScanner {
public:
    explicit MomentScanner(const GameConfig& config);

    // Call with the state a round starts in, before its first tick.
    void start_round(const GameState& state, int round);
    // Call with the state after each tick.
    void observe(const GameState& state);
    // Ends the round, closing anything still open. observe after a round's
    // last tick does not need it; moments come sorted by round and tick.
    void finish_round();

    [[nodiscard]] const std::vector<Moment>& moments() const { return moments_; }
    // Indexed by monster kind.
    [[nodiscard]] const std::vector<KindStats>& kinds() const { return kinds_; }

private:
    struct Watch {
        std::uint8_t active = 0;
        std::int32_t born = 0;
        Vec2 anchor;
        fx anchor_distance = 0;
        std::int32_t anchor_tick = 0;
        std::uint8_t stuck = 0;
        std::int8_t side = 0;
        std::int8_t heading = 0;  // which way it last ran across the arena
        MonsterPhase phase = MonsterPhase::Idle;
        std::uint8_t ability = 0;
        std::uint8_t striking = 0;     // has been in its active frames this use
        std::uint8_t ability_type = 0;
        std::uint32_t hit_seats = 0;   // players this use has struck
        std::uint32_t near_seats = 0;  // players that came close to it
        // What the monster in this slot is, from when it came in: a slot freed
        // and filled again within one tick holds the newcomer by the time the
        // tick's events are read, and the events before its spawn are about
        // the one that left.
        std::int32_t kind = -1;
    };
    struct ArrowWatch {
        std::uint8_t flying = 0;
        std::uint8_t owner = 0;
        // The owner's kind when it was loosed: by the time it comes down the
        // owner may be gone and its slot taken.
        std::int32_t kind = 0;
        std::uint32_t near_seats = 0;
        Vec2 near_at[kMaxPlayers];
        std::int32_t near_tick[kMaxPlayers] = {};
    };

    KindStats& stats_of(int kind) { return kinds_[static_cast<std::size_t>(kind)]; }
    [[nodiscard]] int kind_in_slot(const GameState& state, int slot) const;
    void add(MomentKind kind, int seat, int other, int monster_kind, const Vec2& at, int tick);
    void end_strike(const GameState& state, int slot, int tick);
    void watch_strike(const GameState& state, int slot);
    void watch_progress(const GameState& state, int slot);
    void watch_arrows(const GameState& state, std::uint32_t arrow_met);

    const GameConfig& config_;
    std::vector<Moment> moments_;
    std::vector<KindStats> kinds_;
    std::size_t round_begin_ = 0;
    int round_ = 0;
    int tick_ = 0;
    Watch watches_[kMaxMonsters];
    ArrowWatch arrows_[kMaxArrows];
    std::int32_t stage_index_ = 0;
    std::uint8_t waves_seen_[kMaxStageWaves] = {};
};

// Scans one round of a replay into `scanner`, re-simulating it.
void scan_replay_round(const Replay& replay, const GameConfig& config, int round, MomentScanner& scanner);

// Scans every round. Fails, and says why, if the replay's rules do not load.
bool scan_replay(const Replay& replay, std::vector<Moment>& moments, std::vector<KindStats>& kinds,
                 std::string& error);

// A table of `kinds`, one row a kind that appeared: per minute on the field,
// seconds stuck and turns; the share of strikes and shots that landed; the
// seconds a kill took; and players felled per `games`.
std::string format_kind_stats(const GameConfig& config, const std::vector<KindStats>& kinds, int games);

}  // namespace keyumi
