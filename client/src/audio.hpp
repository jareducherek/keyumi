// Sound effects, driven by the simulation's effect events, and music.
//
// Every sound is optional: a missing file is silence, and a machine without an
// audio device runs the game without sound rather than failing to start.
// Which file each sound plays, and how loud, is assets/sounds.toml (see
// sound_map.hpp), which is the client's alone.
//
// The mix keeps a crowd legible. One sound fired again within a few
// milliseconds plays once, louder only if the new one is; and the more is
// going on, the quieter the routine sounds (shots, swings, steps) get, while
// the ones that matter (hits, parries, deaths, explosions) keep their level.
// Every play strays a little in pitch and level, drawn from a generator of
// the client's own that the simulation never sees, so a volley is not one
// sound repeated; and the final blow, played slowly, sounds slow too.
//
// The music follows the scene: the menu theme on the menus, the match theme
// in play and in replays, and the boss theme once a rival or a boss comes in,
// crossfading between them. Stingers mark the count-in, a round or match won,
// a stage cleared, and a defeat, and the music ducks under them, under big
// moments, and a little as the field fills.

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "assets.hpp"
#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/match.hpp"
#include "raylib.h"
#include "sound_map.hpp"

namespace keyumi::client {

class Audio {
public:
    // Opens the audio device and looks up every sound. Safe to call when no
    // device exists; ready() then stays false and every call is a no-op.
    void init(Assets& assets);
    // Releases this object's voices. Run it before the assets unload their
    // sounds, and close() after, since unloading needs a live device.
    void shutdown();
    void close();

    [[nodiscard]] bool ready() const { return ready_; }

    // What the sound follows from one frame to the next.
    struct Frame {
        const GameConfig* config = nullptr;  // the rules of what is on screen; nullptr on the menus
        const GameState* game = nullptr;     // a match's state, or a replay's
        const Match* match = nullptr;        // a match being played, whose rounds the stingers mark
        std::uint32_t our_seats = 0;         // the seats this machine plays
        bool slowed = false;                 // the final blow, played slowly
    };
    // Keeps the music streaming and following the scene; call every frame,
    // whatever is on screen.
    void tick(const Frame& frame);

    // `state`, when given, tells which kind of monster made an event, for the
    // kinds that have sounds of their own.
    void on_event(const FxEvent& event, const GameConfig& config, const GameState* state = nullptr);

    // The interface's own sounds, not tied to anything in a match.
    enum class Cue : std::uint8_t { Move, Confirm, Back, Unlock };
    void cue(Cue cue);

    // The master volume, which - and = step, and the music's and the
    // effects' shares of it.
    void set_volume(float volume);
    [[nodiscard]] float volume() const { return volume_; }
    void set_levels(float music, float effects);
    [[nodiscard]] float music_level() const { return music_level_; }
    [[nodiscard]] float effects_level() const { return effects_level_; }

private:
    static constexpr int kVoices = 4;  // overlapping copies of one sound

    struct Effect {
        std::array<Sound, kVoices> voices{};
        std::array<float, kVoices> pitches{};  // each voice's, before slowed time
        int count = 0;
        int next = 0;
        double played_at = -1.0;
        float played_gain = 0.0f;
        float pitch = 1.0f;  // the map's, which every play is relative to
        float gain = 1.0f;
        bool slows = true;  // slowed time pitches it down
    };
    using EventEffects = std::array<int, kFxKindCount>;

    int add_effect(Assets& assets, const SoundPick& pick);
    int effect_for(const FxEvent& event, const GameConfig& config, const GameState* state) const;
    // `config`, when given, pans by `x`; `spread` scales the random stray.
    void play(int effect, float x, const GameConfig* config, float pitch, float gain, bool important,
              float spread = 1.0f);
    float jitter();
    void stinger(Stinger which);
    [[nodiscard]] float activity(double now) const;
    void follow_match(const Frame& frame);
    void follow_players(const Frame& frame, float seconds);
    void follow_music(const Frame& frame, float seconds, double now);

    bool ready_ = false;
    float volume_ = 0.7f;
    float music_level_ = 0.8f;
    float effects_level_ = 1.0f;
    SoundMap map_;
    std::vector<Effect> effects_;
    // Indices into effects_ by FxKind, -1 where nothing is chosen: every
    // event's, any monster's, and each kind's own.
    EventEffects event_effects_{};
    EventEffects monster_effects_{};
    std::map<std::string, EventEffects, std::less<>> kind_effects_;
    std::array<int, kUiCueCount> cue_effects_{};
    int dry_fire_effect_ = -1;
    // How busy the mix is: about how many sounds started in the last
    // third of a second.
    float activity_ = 0.0f;
    double activity_at_ = 0.0;
    std::uint32_t noise_ = 0x9e3779b9u;
    // Slowed time, as the pitch everything plays at: 1, or less through a
    // final blow.
    float slow_ = 1.0f;
    double ticked_at_ = 0.0;

    // ---- Music and stingers ----
    std::array<Music, kTrackCount> tracks_{};
    std::array<bool, kTrackCount> has_track_{};
    std::array<float, kTrackCount> track_level_{};  // through a crossfade, 0 to 1
    std::array<Sound, kStingerCount> stingers_{};
    std::array<bool, kStingerCount> has_stinger_{};
    int stinger_playing_ = -1;
    double stinger_until_ = 0.0;
    double big_until_ = 0.0;  // a big moment the music gives way to
    float duck_ = 1.0f;
    // The match the stingers follow, as last seen.
    bool match_seen_ = false;
    MatchStage seen_stage_ = MatchStage::Countdown;
    std::uint32_t seen_tick_ = 0;
    bool countdown_armed_ = false;

    // ---- What the players' state says without an event ----
    Music slide_{};
    bool has_slide_ = false;
    bool slide_playing_ = false;
    float slide_level_ = 0.0f;
    float slide_pan_ = 0.0f;
    bool players_seen_ = false;
    std::uint32_t players_tick_ = 0;
    std::array<std::uint8_t, kMaxPlayers> held_{};
    std::array<std::int32_t, kMaxPlayers> ammo_{};
};

}  // namespace keyumi::client
