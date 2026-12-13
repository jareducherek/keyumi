// Which file every sound plays, and at what pitch and gain: assets/sounds.toml,
// read over the same choices built in.
//
// The map is the client's alone and never reaches the simulation, so a sound
// can be changed, or given to one monster kind, without touching a ruleset,
// its hash, or any replay. It needs no window or audio device, so tests read
// it too.

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "keyumi/game_state.hpp"

namespace keyumi::client {

inline constexpr int kFxKindCount = static_cast<int>(FxKind::HeadClash) + 1;

// The music's loops and the stingers played over them.
enum class Track : std::uint8_t { Menu, Match, Boss };
inline constexpr int kTrackCount = 3;
enum class Stinger : std::uint8_t { Countdown, RoundWon, MatchWon, StageCleared, Defeat };
inline constexpr int kStingerCount = 5;
// The interface's cues, in Audio::Cue's order: move, confirm, back, unlock.
inline constexpr int kUiCueCount = 4;

// One sound: a file under the assets, empty for silence, and how to play it.
struct SoundPick {
    std::string file;
    float pitch = 1.0f;
    float gain = 1.0f;
};

using EventPicks = std::array<std::optional<SoundPick>, kFxKindCount>;

struct SoundMap {
    // By FxKind. An event a monster made looks in its kind's table, then in
    // `monster`, then in `events`.
    std::array<SoundPick, kFxKindCount> events;
    EventPicks monster;
    std::map<std::string, EventPicks, std::less<>> kinds;  // by monster kind name
    // Heard in the state rather than sent as events.
    SoundPick dry_fire;
    SoundPick wall_slide;
    std::array<SoundPick, kUiCueCount> ui;
    std::array<SoundPick, kTrackCount> music;
    // Monster kinds whose arrival in a stage brings in the boss theme.
    std::vector<std::string> bosses;
    std::array<SoundPick, kStingerCount> stingers;

    // What an event plays, for a monster of `kind` or for anyone else when
    // `kind` is null.
    [[nodiscard]] const SoundPick& pick(FxKind event, const char* kind) const;
    // Every file named anywhere in the map, once each.
    [[nodiscard]] std::vector<std::string> files() const;
};

// The choices built in, which are what assets/sounds.toml ships with, less
// the kinds' own.
SoundMap default_sound_map();

// Reads `path` over `map`. Problems are appended as "path: what"; false when
// the file does not parse, leaving `map` as it was.
bool load_sound_map(const std::string& path, SoundMap& map, std::vector<std::string>& problems);

// An event's name in the file: FxKind::ArrowFired is "arrow_fired".
const char* fx_kind_key(FxKind kind);

}  // namespace keyumi::client
