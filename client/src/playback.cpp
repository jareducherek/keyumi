#include "playback.hpp"

#include <algorithm>
#include <cstdio>

#include "controls.hpp"
#include "keyumi/version.hpp"
#include "raylib.h"
#include "ui.hpp"

namespace keyumi::client {
namespace {

constexpr double kTickSeconds = 1.0 / static_cast<double>(kTickRate);
// Fast playback still steps a bounded number of ticks per frame.
constexpr int kMaxTicksPerFrame = 64;
// A marker or a clip plays from a little before its moment, and a clip runs
// on a little past it.
constexpr int kLeadTicks = 2 * kTickRate;
constexpr int kTailTicks = 5 * kTickRate / 2;

constexpr std::uint32_t bit(MomentKind kind) { return 1u << static_cast<int>(kind); }

struct MarkerFilter {
    const char* name;
    std::uint32_t kinds;
};

constexpr MarkerFilter kFilters[] = {
    {"all", 0xffffffffu},
    {"falls and hits", bit(MomentKind::Death) | bit(MomentKind::Hit) | bit(MomentKind::NearMiss)},
    {"skill", bit(MomentKind::Stomp) | bit(MomentKind::Catch) | bit(MomentKind::Parry) | bit(MomentKind::DashJump) |
                  bit(MomentKind::NearMiss)},
    {"monsters", bit(MomentKind::Stuck) | bit(MomentKind::Whiff) | bit(MomentKind::Kill)},
    {"stages", bit(MomentKind::WaveStarted) | bit(MomentKind::StageCleared)},
};
constexpr int kFilterCount = static_cast<int>(sizeof(kFilters) / sizeof(kFilters[0]));

Color marker_color(MomentKind kind) {
    switch (kind) {
        case MomentKind::Death: return Color{255, 80, 80, 255};
        case MomentKind::Hit: return Color{255, 160, 80, 255};
        case MomentKind::Kill: return Color{200, 200, 210, 200};
        case MomentKind::Stomp:
        case MomentKind::Catch:
        case MomentKind::Parry:
        case MomentKind::DashJump: return Color{120, 230, 160, 255};
        case MomentKind::NearMiss: return Color{255, 230, 110, 255};
        case MomentKind::Stuck: return Color{200, 120, 255, 255};
        case MomentKind::Whiff: return Color{150, 120, 200, 220};
        case MomentKind::WaveStarted:
        case MomentKind::StageCleared: return Color{255, 215, 120, 255};
    }
    return WHITE;
}

// Taller marks for what matters most.
float marker_height(MomentKind kind) {
    switch (kind) {
        case MomentKind::Death:
        case MomentKind::StageCleared: return 16.0f;
        case MomentKind::Kill:
        case MomentKind::Whiff:
        case MomentKind::Hit: return 7.0f;
        default: return 11.0f;
    }
}

std::string clock_text(int ticks) {
    const double seconds = static_cast<double>(ticks) / kTickRate;
    char text[32];
    std::snprintf(text, sizeof(text), "%d:%04.1f", static_cast<int>(seconds) / 60,
                  seconds - 60.0 * (static_cast<int>(seconds) / 60));
    return text;
}

Rectangle timeline_rect() {
    return Rectangle{18.0f, static_cast<float>(ui_height()) - 72.0f, static_cast<float>(ui_width()) - 36.0f, 6.0f};
}

}  // namespace

bool Playback::load(const std::string& path, std::string& error) {
    if (!load_replay(path, replay_, error)) return false;
    if (!replay_config(replay_, config_, error)) return false;
    if (replay_.rounds.empty()) {
        error = path + " has no rounds";
        return false;
    }
    path_ = path;
    const auto slash = path.find_last_of("/\\");
    name_ = slash == std::string::npos ? path : path.substr(slash + 1);
    verdicts_.assign(replay_.rounds.size(), 0);
    scanned_round_ = -1;
    seeker_.clear();
    seek(0, 0);
    return true;
}

bool Playback::open(const std::string& path, std::string& error) {
    clips_.clear();
    clip_ = -1;
    return load(path, error);
}

bool Playback::open_playlist(const std::string& path, std::string& error) {
    std::vector<Clip> clips;
    if (!read_playlist(path, clips, error)) return false;
    // The first clip that opens starts it; any that do not are skipped.
    clips_ = std::move(clips);
    for (int index = 0; index < static_cast<int>(clips_.size()); ++index) {
        if (open_clip(index)) return true;
    }
    error = path + ": none of its replays would play";
    clips_.clear();
    return false;
}

bool Playback::open_clip(int index) {
    if (index < 0 || index >= static_cast<int>(clips_.size())) return false;
    const Clip& clip = clips_[static_cast<std::size_t>(index)];
    std::string error;
    if (clip.replay != path_ && !load(clip.replay, error)) {
        std::fprintf(stderr, "playlist: %s: %s\n", clip.replay.c_str(), error.c_str());
        return false;
    }
    clip_ = index;
    play_from(clip.round, std::max(clip.tick - kLeadTicks, 0));
    return true;
}

void Playback::pause_at(int round, int tick) {
    seek(round, tick);
    paused_ = true;
}

void Playback::play_from(int round, int tick) {
    seek(round, tick);
    paused_ = false;
}

void Playback::seek(int round, int tick) {
    const int from_round = round_;
    const int from_tick = tick_;
    round_ = std::clamp(round, 0, static_cast<int>(replay_.rounds.size()) - 1);
    tick_ = std::clamp(tick, 0, replay_.ticks(round_));
    seeker_.seek(replay_, config_, round_, tick_, state_, from_round, from_tick);
    previous_ = state_;
    accumulator_ = 0.0;
    jumped_ = true;
    scan_round();
    check_end();
}

void Playback::scan_round() {
    if (scanned_round_ == round_) return;
    MomentScanner scanner(config_);
    scan_replay_round(replay_, config_, round_, scanner);
    moments_ = scanner.moments();
    scanned_round_ = round_;
}

bool Playback::shown(const Moment& moment) const {
    return (kFilters[filter_].kinds & bit(moment.kind)) != 0;
}

void Playback::jump_to_marker(int direction) {
    const Moment* best = nullptr;
    for (const Moment& moment : moments_) {
        if (!shown(moment)) continue;
        const int start = std::max(moment.tick - kLeadTicks, 0);
        if (direction > 0 && start > tick_) {
            best = &moment;
            break;
        }
        // A quarter second's grace, so pressing back just after a jump goes
        // to the marker before rather than the same one again.
        if (direction < 0 && start < tick_ - kTickRate / 4) best = &moment;
    }
    if (best != nullptr) seek(round_, std::max(best->tick - kLeadTicks, 0));
}

void Playback::step(std::vector<FxEvent>& fx) {
    if (tick_ >= replay_.ticks(round_)) return;
    previous_ = state_;
    replay_step(replay_, config_, round_, tick_, state_);
    ++tick_;
    seeker_.stepped(round_, tick_, state_);
    fx.insert(fx.end(), state_.events.fx, state_.events.fx + state_.events.fx_count);
    check_end();
}

void Playback::check_end() {
    if (tick_ < replay_.ticks(round_)) return;
    const bool matched = state_.hash() == replay_.rounds[static_cast<std::size_t>(round_)].final_hash;
    verdicts_[static_cast<std::size_t>(round_)] = matched ? 1 : -1;
}

void Playback::update(float seconds, std::vector<FxEvent>& fx) {
    jumped_ = false;
    const int ticks = replay_.ticks(round_);

    if (IsKeyPressed(KEY_SPACE) || IsKeyPressed(KEY_P) || pad_pressed(GAMEPAD_BUTTON_RIGHT_FACE_DOWN)) paused_ = !paused_;
    if (IsKeyPressed(KEY_UP) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_UP)) speed_ = std::min(speed_ * 2.0, 8.0);
    if (IsKeyPressed(KEY_DOWN) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_DOWN)) speed_ = std::max(speed_ / 2.0, 0.25);
    if (IsKeyPressed(KEY_RIGHT) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_RIGHT)) seek(round_, tick_ + 5 * kTickRate);
    if (IsKeyPressed(KEY_LEFT) || pad_pressed(GAMEPAD_BUTTON_LEFT_FACE_LEFT)) seek(round_, tick_ - 5 * kTickRate);
    if (IsKeyPressed(KEY_N) || IsKeyPressed(KEY_PAGE_DOWN) || pad_pressed(GAMEPAD_BUTTON_RIGHT_TRIGGER_1)) seek(round_ + 1, 0);
    if (IsKeyPressed(KEY_B) || IsKeyPressed(KEY_PAGE_UP) || pad_pressed(GAMEPAD_BUTTON_LEFT_TRIGGER_1)) seek(round_ - 1, 0);
    if (IsKeyPressed(KEY_PERIOD) || pad_pressed(GAMEPAD_BUTTON_RIGHT_TRIGGER_2)) jump_to_marker(1);
    if (IsKeyPressed(KEY_COMMA) || pad_pressed(GAMEPAD_BUTTON_LEFT_TRIGGER_2)) jump_to_marker(-1);
    if (IsKeyPressed(KEY_M)) filter_ = (filter_ + 1) % kFilterCount;
    if (IsKeyPressed(KEY_TAB) && !clips_.empty()) {
        const bool back = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
        open_clip(std::clamp(clip_ + (back ? -1 : 1), 0, static_cast<int>(clips_.size()) - 1));
    }
    if (IsKeyPressed(KEY_LEFT_BRACKET)) {
        paused_ = true;
        seek(round_, tick_ - 1);
    }
    if (IsKeyPressed(KEY_RIGHT_BRACKET)) {
        paused_ = true;
        step(fx);
    }
    // A click on the timeline goes to that moment.
    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        const Rectangle bar = timeline_rect();
        const Vector2 mouse = ui_mouse();
        if (mouse.x >= bar.x && mouse.x <= bar.x + bar.width && mouse.y >= bar.y - 14.0f && mouse.y <= bar.y + 14.0f) {
            const float fraction = (mouse.x - bar.x) / std::max(bar.width, 1.0f);
            seek(round_, static_cast<int>(fraction * static_cast<float>(replay_.ticks(round_))));
        }
    }

    // A clip moves on to the next once it is a little past its moment.
    if (!clips_.empty() && !paused_ && clip_ + 1 < static_cast<int>(clips_.size())) {
        const Clip& clip = clips_[static_cast<std::size_t>(clip_)];
        if (round_ != clip.round || tick_ >= std::min(clip.tick + kTailTicks, replay_.ticks(round_))) {
            open_clip(clip_ + 1);
            return;
        }
    }

    if (paused_ || tick_ >= ticks) return;
    accumulator_ += static_cast<double>(seconds) * speed_;
    int stepped = 0;
    while (accumulator_ >= kTickSeconds && tick_ < ticks && stepped < kMaxTicksPerFrame) {
        accumulator_ -= kTickSeconds;
        step(fx);
        ++stepped;
    }
    if (stepped == kMaxTicksPerFrame) accumulator_ = 0.0;
}

bool Playback::finished() const {
    if (!clips_.empty()) {
        if (clip_ + 1 < static_cast<int>(clips_.size())) return false;
        const Clip& clip = clips_[static_cast<std::size_t>(clip_)];
        return tick_ >= std::min(clip.tick + kTailTicks, replay_.ticks(round_));
    }
    return round_ + 1 >= static_cast<int>(replay_.rounds.size()) && tick_ >= replay_.ticks(round_);
}

float Playback::alpha() const {
    if (paused_ || tick_ >= replay_.ticks(round_)) return 1.0f;
    return static_cast<float>(std::clamp(accumulator_ / kTickSeconds, 0.0, 1.0));
}

std::string Playback::label(const Moment& moment) const {
    const auto who = [&](int id) -> std::string {
        if (id < 0) return "";
        if (id < kMaxPlayers) return "seat " + std::to_string(id + 1);
        if (moment.monster_kind >= 0 && moment.monster_kind < config_.monster_kind_count) {
            return config_.monster_kinds[moment.monster_kind].name;
        }
        return "a monster";
    };
    std::string text = std::string(moment_kind_name(moment.kind)) + "  " + clock_text(moment.tick);
    if (moment.seat >= 0) text += "  seat " + std::to_string(moment.seat + 1);
    switch (moment.kind) {
        case MomentKind::WaveStarted: text += "  wave " + std::to_string(moment.other + 1); break;
        case MomentKind::StageCleared: text += "  stage " + std::to_string(moment.other + 1); break;
        case MomentKind::Kill:
        case MomentKind::Stuck:
        case MomentKind::Whiff: text += "  " + who(moment.other); break;
        case MomentKind::Stomp: text += "  on " + who(moment.other); break;
        default:
            if (moment.other >= 0) text += "  by " + who(moment.other);
            break;
    }
    return text;
}

void Playback::draw_timeline() const {
    const Rectangle bar = timeline_rect();
    const int ticks = std::max(replay_.ticks(round_), 1);
    DrawRectangleRec(bar, style::alpha(style::kRow, 200));
    const float done = bar.width * static_cast<float>(tick_) / static_cast<float>(ticks);
    DrawRectangleRec(Rectangle{bar.x, bar.y, done, bar.height}, style::alpha(style::kStatus, 120));

    const Vector2 mouse = ui_mouse();
    const Moment* hovered = nullptr;
    float hovered_x = 0.0f;
    for (const Moment& moment : moments_) {
        if (!shown(moment)) continue;
        const float x = bar.x + bar.width * static_cast<float>(moment.tick) / static_cast<float>(ticks);
        const float height = marker_height(moment.kind);
        DrawRectangleRec(Rectangle{x - 1.0f, bar.y + bar.height / 2.0f - height / 2.0f, 2.0f, height},
                         marker_color(moment.kind));
        if (std::abs(mouse.x - x) <= 3.0f && std::abs(mouse.y - bar.y) <= 12.0f) {
            hovered = &moment;
            hovered_x = x;
        }
    }
    // Where playback is.
    DrawRectangleRec(Rectangle{bar.x + done - 1.0f, bar.y - 6.0f, 3.0f, bar.height + 12.0f}, style::kBright);

    if (hovered != nullptr) {
        const std::string text = label(*hovered);
        const int width = text_width(text, Type::Caption);
        const float left = std::clamp(hovered_x - static_cast<float>(width) / 2.0f, bar.x, bar.x + bar.width - static_cast<float>(width));
        DrawRectangleRec(Rectangle{left - 4.0f, bar.y - 30.0f, static_cast<float>(width) + 8.0f, 18.0f}, style::alpha(style::kPanel, 220));
        draw_text(text, static_cast<int>(left), static_cast<int>(bar.y) - 27, Type::Caption, marker_color(hovered->kind));
    }
}

std::string Playback::footer() const {
    char speed[16];
    std::snprintf(speed, sizeof(speed), speed_ < 1.0 ? "%.2fx" : "%.0fx", speed_);
    std::string line = "REPLAY " + name_ + "   round " + std::to_string(round_ + 1) + "/" +
                       std::to_string(replay_.rounds.size()) + "   " + clock_text(tick_) + " / " +
                       clock_text(replay_.ticks(round_)) + "   " + speed;
    int count = 0;
    for (const Moment& moment : moments_) count += shown(moment) ? 1 : 0;
    line += "   markers: " + std::string(kFilters[filter_].name) + " (" + std::to_string(count) + ")";
    if (!clips_.empty()) {
        const Clip& clip = clips_[static_cast<std::size_t>(clip_)];
        line += "   clip " + std::to_string(clip_ + 1) + "/" + std::to_string(clips_.size());
        if (!clip.label.empty()) line += ": " + clip.label;
    }
    if (paused_) line += "   PAUSED";
    const int verdict = verdicts_[static_cast<std::size_t>(round_)];
    if (verdict > 0) line += "   matches the recording";
    if (verdict < 0) line += "   DESYNC: this build plays the round differently";
    if (replay_.game_version != kGameVersion) {
        line += "   recorded with " + (replay_.game_version.empty() ? std::string("an older build") : replay_.game_version);
    }
    return line;
}

const char* Playback::hints() {
    return "Space pause   [ ] frame   Left/Right 5s   Up/Down speed   N/B round   , . marker   M markers   "
           "Tab clip   F1 debug   F3 brains   Esc quit";
}

}  // namespace keyumi::client
