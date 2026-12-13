#include "audio.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace keyumi::client {
namespace {

// An effect index for nothing chosen, so the next table down decides, and for
// silence that was chosen, or whose file is missing.
constexpr int kUnset = -1;
constexpr int kSilent = -2;

// A repeat closer than this is the same sound twice.
constexpr double kRepeatSeconds = 0.04;
constexpr double kActivitySeconds = 0.3;
// How far each play strays: a twentieth in pitch and a tenth in level.
constexpr float kPitchSpread = 0.05f;
constexpr float kGainSpread = 0.10f;
// The pitch effects play at through a final blow, and how quickly time
// slows into it and recovers. The music slows half as far.
constexpr float kSlowPitch = 0.7f;
constexpr float kSlowInSeconds = 0.12f;
constexpr float kSlowOutSeconds = 0.35f;
// The music's level under the effects, before the player's music level, and
// the stingers' over it.
constexpr float kMusicGain = 0.6f;
constexpr float kStingerGain = 0.8f;
constexpr float kFadeInSeconds = 0.7f;
constexpr float kFadeOutSeconds = 1.2f;
// How far the music ducks under a stinger, a big moment, and slowed time, and
// how quickly it ducks and comes back.
// The count-in is only a cue, so the music gives it less room.
constexpr float kStingerDuck = 0.3f;
constexpr float kCountdownDuck = 0.6f;
constexpr float kBigDuck = 0.6f;
constexpr double kBigSeconds = 0.6;
constexpr float kSlowDuck = 0.55f;
constexpr float kDuckSeconds = 0.08f;
constexpr float kRecoverSeconds = 0.6f;
constexpr float kHalfPi = 1.5707963f;

// raylib 6 pans from -1 (left) to 1 (right); earlier versions use a
// different convention, so panning is only applied where it is known.
float pan_of(float x, const GameConfig* config) {
    if (config == nullptr) return 0.0f;
    const float half = std::max(fx_to_float(config->arena_half_width), 1.0f);
    return std::clamp(x / half, -1.0f, 1.0f) * 0.6f;
}

void pan_sound(Sound sound, float pan) {
#if defined(RAYLIB_VERSION_MAJOR) && RAYLIB_VERSION_MAJOR >= 6
    SetSoundPan(sound, pan);
#else
    (void)sound;
    (void)pan;
#endif
}

void pan_music(Music music, float pan) {
#if defined(RAYLIB_VERSION_MAJOR) && RAYLIB_VERSION_MAJOR >= 6
    SetMusicPan(music, pan);
#else
    (void)music;
    (void)pan;
#endif
}

// What a player has to hear even in the thick of it.
bool matters(const FxEvent& event) {
    switch (event.kind) {
        case FxKind::ArrowHit:
        case FxKind::SwordHit:
        case FxKind::Parry:
        case FxKind::ArrowClash:
        case FxKind::ArrowCaught:
        case FxKind::Stomp:
        case FxKind::HeadClash:
        case FxKind::DashJump:
        case FxKind::ShieldBroke:
        case FxKind::Explosion:
        case FxKind::MonsterStrike:
        case FxKind::MonsterHurt:
        case FxKind::MonsterDazed:
        case FxKind::StageCleared:
        case FxKind::StageStarted:
        case FxKind::WorldChanged: return true;
        case FxKind::Death: return event.seat < kMaxPlayers;
        default: return false;
    }
}

// The name of the monster kind that made an event, empty for a monster of a
// kind not known, or nullptr when no monster made it.
const char* monster_kind(const FxEvent& event, const GameConfig& config, const GameState* state) {
    if (event.seat < kMonsterIdBase || event.seat >= kMonsterIdBase + kMaxMonsters) return nullptr;
    int kind = -1;
    if (event.kind == FxKind::MonsterSpawned) {
        kind = event.detail;
    } else if (state != nullptr) {
        kind = state->monsters[event.seat - kMonsterIdBase].kind;
    }
    return kind >= 0 && kind < config.monster_kind_count ? config.monster_kinds[kind].name : "";
}

bool is_boss(const SoundMap& map, const char* kind) {
    return kind != nullptr &&
           std::find(map.bosses.begin(), map.bosses.end(), std::string_view(kind)) != map.bosses.end();
}

// The boss theme is due from the stage a rival comes in on, or from the first
// stage that brings in a boss.
bool boss_due(const SoundMap& map, const GameConfig& config, const GameState& game) {
    if (!config.pvm()) return false;
    const int stage = game.stage.index;
    if (config.rivals() > 0 && stage >= config.rival_stage_index()) return true;
    for (int index = 0; index <= std::min(stage, config.stage_count - 1); ++index) {
        const StageRules& rules = config.stages[index];
        for (int entry = 0; entry < rules.entry_count; ++entry) {
            const int kind = rules.entries[entry].kind;
            if (kind >= 0 && kind < config.monster_kind_count && is_boss(map, config.monster_kinds[kind].name)) {
                return true;
            }
        }
    }
    return false;
}

// Moves `value` toward `target` at `per_second`, without passing it.
float approach(float value, float target, float per_second, float seconds) {
    const float step = per_second * seconds;
    return value < target ? std::min(target, value + step) : std::max(target, value - step);
}

}  // namespace

void Audio::init(Assets& assets) {
    InitAudioDevice();
    ready_ = IsAudioDeviceReady();
    if (!ready_) return;
    SetMasterVolume(volume_);

    map_ = default_sound_map();
    if (assets.exists("sounds.toml")) {
        std::vector<std::string> problems;
        load_sound_map(assets.path("sounds.toml"), map_, problems);
        for (const std::string& problem : problems) std::fprintf(stderr, "%s\n", problem.c_str());
    }

    effects_.clear();
    for (std::size_t index = 0; index < event_effects_.size(); ++index) {
        event_effects_[index] = add_effect(assets, map_.events[index]);
        monster_effects_[index] = map_.monster[index] ? add_effect(assets, *map_.monster[index]) : kUnset;
    }
    for (const auto& [kind, picks] : map_.kinds) {
        EventEffects& own = kind_effects_[kind];
        for (std::size_t index = 0; index < own.size(); ++index) {
            own[index] = picks[index] ? add_effect(assets, *picks[index]) : kUnset;
        }
    }
    for (std::size_t index = 0; index < cue_effects_.size(); ++index) {
        cue_effects_[index] = add_effect(assets, map_.ui[index]);
        // The interface keeps its own time, whatever the match is doing.
        if (cue_effects_[index] >= 0) effects_[static_cast<std::size_t>(cue_effects_[index])].slows = false;
    }
    dry_fire_effect_ = add_effect(assets, map_.dry_fire);

    const auto open_loop = [&](const SoundPick& pick, Music& music) {
        if (pick.file.empty() || !assets.exists(pick.file)) return false;
        music = LoadMusicStream(assets.path(pick.file).c_str());
        if (!IsMusicValid(music)) return false;
        music.looping = true;
        return true;
    };
    for (std::size_t index = 0; index < tracks_.size(); ++index) {
        has_track_[index] = open_loop(map_.music[index], tracks_[index]);
    }
    has_slide_ = open_loop(map_.wall_slide, slide_);
    for (std::size_t index = 0; index < stingers_.size(); ++index) {
        const SoundPick& pick = map_.stingers[index];
        if (const Sound* source = pick.file.empty() ? nullptr : assets.sound(pick.file); source != nullptr) {
            stingers_[index] = LoadSoundAlias(*source);
            has_stinger_[index] = true;
        }
    }
    ticked_at_ = GetTime();
}

int Audio::add_effect(Assets& assets, const SoundPick& pick) {
    const Sound* source = pick.file.empty() ? nullptr : assets.sound(pick.file);
    if (source == nullptr) return kSilent;
    Effect effect;
    // Aliases share the sample data, so a burst of hits can overlap
    // instead of each one cutting off the last.
    for (Sound& voice : effect.voices) voice = LoadSoundAlias(*source);
    effect.count = kVoices;
    effect.pitch = pick.pitch;
    effect.gain = pick.gain;
    effects_.push_back(effect);
    return static_cast<int>(effects_.size()) - 1;
}

void Audio::shutdown() {
    if (!ready_) return;
    for (Effect& effect : effects_) {
        for (int i = 0; i < effect.count; ++i) UnloadSoundAlias(effect.voices[static_cast<std::size_t>(i)]);
        effect.count = 0;
    }
    effects_.clear();
    kind_effects_.clear();
    for (std::size_t index = 0; index < tracks_.size(); ++index) {
        if (has_track_[index]) UnloadMusicStream(tracks_[index]);
        has_track_[index] = false;
    }
    if (has_slide_) UnloadMusicStream(slide_);
    has_slide_ = false;
    for (std::size_t index = 0; index < stingers_.size(); ++index) {
        if (has_stinger_[index]) UnloadSoundAlias(stingers_[index]);
        has_stinger_[index] = false;
    }
}

void Audio::close() {
    if (!ready_) return;
    CloseAudioDevice();
    ready_ = false;
}

void Audio::cue(Cue cue) {
    const auto index = static_cast<std::size_t>(cue);
    if (index < cue_effects_.size()) play(cue_effects_[index], 0.0f, nullptr, 1.0f, 1.0f, true, 0.5f);
}

void Audio::set_volume(float volume) {
    volume_ = std::clamp(volume, 0.0f, 1.0f);
    if (ready_) SetMasterVolume(volume_);
}

void Audio::set_levels(float music, float effects) {
    music_level_ = std::clamp(music, 0.0f, 1.0f);
    effects_level_ = std::clamp(effects, 0.0f, 1.0f);
}

float Audio::jitter() {
    // xorshift32: the client's own, so no play of a sound touches anything
    // the simulation draws on.
    noise_ ^= noise_ << 13;
    noise_ ^= noise_ >> 17;
    noise_ ^= noise_ << 5;
    return static_cast<float>(noise_ >> 8) / static_cast<float>(1u << 23) - 1.0f;
}

float Audio::activity(double now) const {
    return activity_ * static_cast<float>(std::exp(-(now - activity_at_) / kActivitySeconds));
}

void Audio::play(int effect_index, float x, const GameConfig* config, float pitch, float gain, bool important,
                 float spread) {
    if (!ready_ || effect_index < 0 || effect_index >= static_cast<int>(effects_.size())) return;
    Effect& effect = effects_[static_cast<std::size_t>(effect_index)];
    if (effect.count == 0) return;

    const double now = GetTime();
    activity_ = activity(now);
    activity_at_ = now;
    // Routine sounds give way as the mix fills; what matters keeps its level
    // until the very thick of it, and then eases only enough that a pile-up
    // of hits does not clip.
    gain *= effect.gain * (important ? std::min(1.0f, 1.0f / (1.0f + 0.04f * (activity_ - 6.0f)))
                                     : 1.0f / (1.0f + 0.15f * activity_));
    if (effect.played_at >= 0.0 && now - effect.played_at < kRepeatSeconds) {
        // The same sound again at once: only a louder one gets through. The
        // comparison comes before each play's random spread, so the spread
        // alone never lets a repeat through.
        if (gain <= effect.played_gain) return;
        StopSound(effect.voices[static_cast<std::size_t>((effect.next + effect.count - 1) % effect.count)]);
    }
    effect.played_at = now;
    effect.played_gain = gain;
    activity_ += 1.0f;

    const auto slot = static_cast<std::size_t>(effect.next);
    effect.next = (effect.next + 1) % effect.count;
    Sound& voice = effect.voices[slot];
    effect.pitches[slot] = pitch * effect.pitch * (1.0f + kPitchSpread * spread * jitter());
    SetSoundPitch(voice, effect.pitches[slot] * (effect.slows ? slow_ : 1.0f));
    SetSoundVolume(voice, std::clamp(gain * (1.0f + kGainSpread * spread * jitter()), 0.0f, 1.0f) * effects_level_);
    pan_sound(voice, pan_of(x, config));
    PlaySound(voice);
}

int Audio::effect_for(const FxEvent& event, const GameConfig& config, const GameState* state) const {
    const auto index = static_cast<std::size_t>(event.kind);
    if (index >= event_effects_.size()) return kUnset;
    if (const char* kind = monster_kind(event, config, state); kind != nullptr) {
        const auto own = kind_effects_.find(std::string_view(kind));
        if (own != kind_effects_.end() && own->second[index] != kUnset) return own->second[index];
        if (monster_effects_[index] != kUnset) return monster_effects_[index];
    }
    return event_effects_[index];
}

void Audio::stinger(Stinger which) {
    const auto index = static_cast<std::size_t>(which);
    if (!ready_ || !has_stinger_[index]) return;
    // A new stinger cuts off the last: a round won gives way to the match won.
    if (stinger_playing_ >= 0) StopSound(stingers_[static_cast<std::size_t>(stinger_playing_)]);
    const SoundPick& pick = map_.stingers[index];
    Sound& sound = stingers_[index];
    SetSoundVolume(sound, std::clamp(pick.gain * kStingerGain * music_level_, 0.0f, 1.0f));
    SetSoundPitch(sound, pick.pitch);
    PlaySound(sound);
    stinger_playing_ = static_cast<int>(index);
    const double rate = static_cast<double>(sound.stream.sampleRate) * static_cast<double>(pick.pitch);
    stinger_until_ = GetTime() + (rate > 0.0 ? static_cast<double>(sound.frameCount) / rate : 0.0);
}

void Audio::on_event(const FxEvent& event, const GameConfig& config, const GameState* state) {
    if (!ready_) return;
    const float x = fx_to_float(event.position.x);
    const float amount = static_cast<float>(event.amount);
    const bool important = matters(event);
    const int effect = effect_for(event, config, state);

    // The music gives way to what shakes the screen or ends a life.
    const bool boss_fell = event.kind == FxKind::Death && is_boss(map_, monster_kind(event, config, state));
    if (boss_fell || event.kind == FxKind::Explosion || event.kind == FxKind::WorldChanged ||
        (event.kind == FxKind::Death && event.seat < kMaxPlayers)) {
        big_until_ = GetTime() + kBigSeconds;
    }

    switch (event.kind) {
        case FxKind::ArrowFired:
            // A harder draw sounds lower and louder.
            play(effect, x, &config, 1.12f - std::min(amount, 40.0f) / 160.0f, 0.75f + std::min(amount, 40.0f) / 160.0f,
                 important);
            break;
        case FxKind::ArrowHit:
            play(effect, x, &config, 1.0f, 0.6f + std::min(amount, 50.0f) / 125.0f, important);
            break;
        case FxKind::SwordSwing:
            // Each seat's swing pitched a little apart, so a duel's two can be told apart.
            play(effect, x, &config, 0.95f + 0.05f * static_cast<float>(event.seat % 4), 1.0f, important);
            break;
        case FxKind::PickupSpawned:
            // A pair spawns at once; one chime is enough.
            if (event.position.x >= 0) play(effect, 0.0f, &config, 1.0f, 1.0f, important);
            break;
        case FxKind::Jump:
            // A player's jump off a wall, in the air, or on wings, a little higher.
            play(effect, x, &config, event.seat < kMaxPlayers && event.detail != 0 ? 1.15f : 1.0f, 1.0f, important);
            break;
        case FxKind::StageCleared:
            // The last stage cleared is the mission won, which the match won marks.
            if (event.detail + 1 < config.stage_count) stinger(Stinger::StageCleared);
            play(effect, 0.0f, &config, 1.0f, 1.0f, important);
            break;
        case FxKind::StageStarted:
            play(effect, 0.0f, &config, 1.0f, 1.0f, important);
            break;
        default:
            play(effect, x, &config, 1.0f, 1.0f, important);
            break;
    }
}

void Audio::tick(const Frame& frame) {
    if (!ready_) return;
    const double now = GetTime();
    const float seconds = static_cast<float>(std::clamp(now - ticked_at_, 0.0, 0.1));
    ticked_at_ = now;

    // Slowed time: what is already playing slides down with it, and back up.
    const float before = slow_;
    const bool slowing = frame.slowed && slow_ > kSlowPitch;
    slow_ = approach(slow_, frame.slowed ? kSlowPitch : 1.0f,
                     (1.0f - kSlowPitch) / (slowing ? kSlowInSeconds : kSlowOutSeconds), seconds);
    if (slow_ != before) {
        for (Effect& effect : effects_) {
            for (int i = 0; i < effect.count && effect.slows; ++i) {
                const auto slot = static_cast<std::size_t>(i);
                if (!IsSoundPlaying(effect.voices[slot])) continue;
                SetSoundPitch(effect.voices[slot], effect.pitches[slot] * slow_);
            }
        }
    }

    follow_match(frame);
    follow_players(frame, seconds);
    follow_music(frame, seconds, now);
}

void Audio::follow_match(const Frame& frame) {
    if (frame.match == nullptr || frame.config == nullptr) {
        match_seen_ = false;
        countdown_armed_ = false;
        return;
    }
    const Match& match = *frame.match;
    const GameConfig& config = *frame.config;
    // A match begun again from the top, by a restart or a rematch, is new.
    const bool fresh = !match_seen_ || match.tick < seen_tick_;
    const auto ours = [&](int team) {
        if (frame.our_seats == 0) return true;
        for (int seat = 0; seat < config.active_players(); ++seat) {
            if ((frame.our_seats & (1u << seat)) != 0 && config.team_of_player(seat) == team) return true;
        }
        return false;
    };

    // The count-in lines up with the count on screen: its three ticks a third
    // of a second apart, and its chord as the fight starts, a second after it
    // begins. Too late into a countdown to line up, it waits for the next.
    if (match.stage == MatchStage::Countdown && (fresh || seen_stage_ != MatchStage::Countdown)) {
        countdown_armed_ = true;
    }
    if (match.stage != MatchStage::Countdown) countdown_armed_ = false;
    if (countdown_armed_ && match.timer <= kTickRate) {
        countdown_armed_ = false;
        if (match.timer > kTickRate * 3 / 4) stinger(Stinger::Countdown);
    }

    if (!fresh && seen_stage_ == MatchStage::Fighting && match.stage == MatchStage::RoundOver) {
        if (config.pvm()) {
            // Everyone fell. A cleared stage and a won mission have their own.
            if (match.round_winner == kTeamMonsters) stinger(Stinger::Defeat);
        } else if (match.round_winner >= 0 && ours(match.round_winner)) {
            stinger(Stinger::RoundWon);
        }
    }
    if (!fresh && seen_stage_ != MatchStage::Over && match.over()) {
        if (config.pvm()) {
            if (match.round_winner >= 0 && match.round_winner != kTeamMonsters) stinger(Stinger::MatchWon);
        } else {
            int best = -1;
            bool tied = false;
            for (int team = 0; team < kMaxPlayers; ++team) {
                if (best >= 0 && match.wins[team] == match.wins[best]) tied = true;
                if (best < 0 || match.wins[team] > match.wins[best]) {
                    best = team;
                    tied = false;
                }
            }
            if (best >= 0 && !tied && match.wins[best] > 0) stinger(ours(best) ? Stinger::MatchWon : Stinger::Defeat);
        }
    }
    match_seen_ = true;
    seen_stage_ = match.stage;
    seen_tick_ = match.tick;
}

void Audio::follow_players(const Frame& frame, float seconds) {
    int sliding = 0;
    float slide_x = 0.0f;
    if (frame.config != nullptr && frame.game != nullptr) {
        const GameConfig& config = *frame.config;
        const GameState& game = *frame.game;
        // A jump in ticks, back or far ahead, is a new round, a restart, or a
        // seek, with nothing before it to compare.
        const bool fresh = !players_seen_ || game.tick < players_tick_ || game.tick > players_tick_ + 8;
        const bool fighting = frame.match != nullptr ? frame.match->fighting() : game.phase == MatchPhase::Playing;
        for (int seat = 0; seat < kMaxPlayers; ++seat) {
            const PlayerState& player = game.players[seat];
            const PlayerRules& rules = config.player(seat);
            const auto at = static_cast<std::size_t>(seat);
            const bool here = player.present != 0 && player.alive != 0;
            // The bow loosed with an empty quiver. Nothing happens, so the
            // simulation sends no event; the press shows in the buttons it
            // keeps, with no arrow before or after.
            const bool pressed = (player.held_buttons & ~held_[at] & kButtonShoot) != 0;
            if (here && !fresh && fighting && pressed && rules.has_bow != 0 && player.ammo == 0 && ammo_[at] == 0 &&
                player.bow_timer == 0 && player.sword_phase == SwordPhase::Idle) {
                play(dry_fire_effect_, fx_to_float(player.position.x), &config, 1.0f, 1.0f, false);
            }
            held_[at] = player.held_buttons;
            ammo_[at] = player.ammo;
            // Coming down a wall slowly enough to be sliding down it, as the
            // animation decides it.
            if (here && game.world.platforming() && player.grounded == 0 && player.wall_side != 0) {
                const fx falling = player.velocity.dot(game.world.down());
                if (falling > 0 && falling <= rules.wall_slide_speed + kFxOne / 16) {
                    ++sliding;
                    slide_x += fx_to_float(player.position.x);
                }
            }
        }
        players_seen_ = true;
        players_tick_ = game.tick;
        if (sliding > 0) slide_pan_ = pan_of(slide_x / static_cast<float>(sliding), &config);
    } else {
        players_seen_ = false;
    }

    // The slide loops while anyone slides, a touch louder for more of them.
    if (!has_slide_) return;
    slide_level_ = approach(slide_level_, sliding > 0 ? 1.0f : 0.0f, sliding > 0 ? 20.0f : 7.0f, seconds);
    if (slide_level_ <= 0.0f) {
        if (slide_playing_) PauseMusicStream(slide_);
        slide_playing_ = false;
        return;
    }
    if (!slide_playing_) PlayMusicStream(slide_);
    slide_playing_ = true;
    const float many = std::min(1.0f + 0.25f * static_cast<float>(std::max(sliding - 1, 0)), 1.5f);
    SetMusicVolume(slide_, std::clamp(slide_level_ * many * map_.wall_slide.gain, 0.0f, 1.0f) * effects_level_);
    SetMusicPitch(slide_, map_.wall_slide.pitch * slow_);
    pan_music(slide_, slide_pan_);
    UpdateMusicStream(slide_);
}

void Audio::follow_music(const Frame& frame, float seconds, double now) {
    Track wanted = Track::Menu;
    if (frame.config != nullptr && frame.game != nullptr) {
        wanted = boss_due(map_, *frame.config, *frame.game) ? Track::Boss : Track::Match;
    }

    // The music gives way under a stinger, a big moment, and slowed time, and
    // a little as the field fills, so the effects stay readable over it.
    float duck = std::max(0.7f, 1.0f / (1.0f + 0.03f * activity(now)));
    if (now < stinger_until_) {
        duck = std::min(duck, stinger_playing_ == static_cast<int>(Stinger::Countdown) ? kCountdownDuck : kStingerDuck);
    }
    if (now < big_until_) duck = std::min(duck, kBigDuck);
    const float slowed = (1.0f - slow_) / (1.0f - kSlowPitch);
    duck = std::min(duck, 1.0f - slowed * (1.0f - kSlowDuck));
    duck_ += (duck - duck_) * std::min(1.0f, seconds / (duck < duck_ ? kDuckSeconds : kRecoverSeconds));
    if (now >= stinger_until_) stinger_playing_ = -1;

    for (std::size_t index = 0; index < tracks_.size(); ++index) {
        float& level = track_level_[index];
        const bool chosen = static_cast<Track>(index) == wanted;
        level = approach(level, chosen ? 1.0f : 0.0f, 1.0f / (chosen ? kFadeInSeconds : kFadeOutSeconds), seconds);
        if (!has_track_[index]) continue;
        Music& music = tracks_[index];
        // Faded right out, a loop stops, so it starts from the top next time.
        if (level <= 0.0f) {
            if (IsMusicStreamPlaying(music)) StopMusicStream(music);
            continue;
        }
        if (!IsMusicStreamPlaying(music)) PlayMusicStream(music);
        const SoundPick& pick = map_.music[index];
        // Equal power through a crossfade, so it does not dip in the middle.
        SetMusicVolume(music, std::sin(level * kHalfPi) * duck_ * kMusicGain * pick.gain * music_level_);
        SetMusicPitch(music, pick.pitch * (1.0f - 0.5f * (1.0f - slow_)));
        UpdateMusicStream(music);
    }
}

}  // namespace keyumi::client
