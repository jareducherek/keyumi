#include "animation.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <sstream>

#include "looks.hpp"

namespace keyumi::client {
namespace {

constexpr int kFullTurn = 65536;

// Facing indices whose direction points left, which a mirrored sheet leaves
// out: strictly between a quarter and three quarters of the way round.
bool faces_left(int facings, int index) { return facings >= 2 && 4 * index > facings && 4 * index < 3 * facings; }

int mirrored_index(int facings, int index) { return ((facings / 2 - index) % facings + facings) % facings; }

int rows_with(int facings, bool mirror) {
    if (!mirror) return facings;
    int rows = 0;
    for (int index = 0; index < facings; ++index) rows += faces_left(facings, index) ? 0 : 1;
    return rows;
}

FacingCell cell_with(int facings, bool mirror, angle_t angle) {
    facings = std::max(facings, 1);
    const int step = kFullTurn / facings;
    int index = ((static_cast<int>(angle) + step / 2) / step) % facings;
    FacingCell cell;
    if (mirror && faces_left(facings, index)) {
        index = mirrored_index(facings, index);
        cell.flip = true;
    }
    if (!mirror) {
        cell.row = index;
    } else {
        for (int below = 0; below < index; ++below) cell.row += faces_left(facings, below) ? 0 : 1;
    }
    return cell;
}

// The sheets an outfit's sections share, so their defaults match `[player]`.
bool outfit_section(const std::string& name) {
    for (const char* stem : {"player", "rival", "player_blade"}) {
        const std::string text(stem);
        if (name == text || name.rfind(text + " kit=", 0) == 0) return true;
    }
    return false;
}

const char* ability_type_name(std::int32_t type) {
    switch (type) {
        case kAbilityMelee: return "melee";
        case kAbilityProjectile: return "projectile";
        case kAbilityLunge: return "lunge";
        case kAbilitySlam: return "slam";
        case kAbilitySummon: return "summon";
        default: return "attack";
    }
}

WantedAnim wanted(std::string name, std::vector<std::string> fallbacks, int timed = 0) {
    return WantedAnim{std::move(name), std::move(fallbacks), timed};
}

// The player states, in the priority pose_for checks them. A shot with no
// art of its own shows what the body is doing, so it lists nothing to fall
// back to beyond the other shot.
const WantedAnim& player_wanted(std::string_view name) {
    static const std::vector<WantedAnim> table = {
        wanted("idle", {"run"}),
        wanted("run", {"idle"}),
        wanted("jump", {"fall", "idle"}),
        wanted("slide", {"fall", "jump", "idle"}),
        wanted("fall", {"jump", "idle"}),
        wanted("swing", {"idle"}, 1),
        wanted("dash", {"run", "idle"}, 1),
        wanted("shoot", {}, 1),
        wanted("shoot_air", {"shoot"}, 2),
        wanted("dead", {}),
    };
    for (const WantedAnim& entry : table) {
        if (entry.name == name) return entry;
    }
    return table.front();
}

WantedAnim ability_wanted(const AbilityRules& ability) {
    return wanted(ability.name, {ability_type_name(ability.type), "attack", "idle", "move"}, 3);
}

// What resolve() finds for ability_wanted(ability), without building it:
// a monster's pose is worked out every frame.
const AnimSpec* resolve_ability(const SpriteSpec& sprite, const AbilityRules& ability, bool* timed) {
    const std::string_view names[] = {std::string_view(ability.name, strnlen(ability.name, sizeof(ability.name))),
                                      ability_type_name(ability.type), "attack", "idle", "move"};
    for (std::size_t i = 0; i < std::size(names); ++i) {
        if (const AnimSpec* found = sprite.find(names[i])) {
            if (timed != nullptr) *timed = i < 3;
            return found;
        }
    }
    return nullptr;
}

// The states a monster's body can be in, as monster_anims lists them, and
// what each falls back to. A state the body can be in always comes before any
// ability of the same name in that list, so these are what it finds.
const WantedAnim& monster_wanted(std::string_view state) {
    static const WantedAnim table[] = {
        wanted("idle", {"move"}),
        wanted("move", {"idle"}),
        wanted("jump", {"fall", "move", "idle"}),
        wanted("fall", {"jump", "move", "idle"}),
        wanted("land", {"idle"}),
        wanted("hurt", {"idle"}),
    };
    for (const WantedAnim& entry : table) {
        if (entry.name == state) return entry;
    }
    return table[0];
}

const WantedAnim& monster_dead_wanted(bool timed) {
    static const WantedAnim held = wanted("dead", {"hurt", "idle"}, 1);
    static const WantedAnim clocked = wanted("dead", {"hurt", "idle"});
    return timed ? held : clocked;
}

bool parse_int(const std::string& text, int& out) {
    char* end = nullptr;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0') return false;
    out = static_cast<int>(value);
    return true;
}

bool parse_float(const std::string& text, float& out) {
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || *end != '\0') return false;
    out = static_cast<float>(value);
    return true;
}

std::vector<std::string> words(const std::string& text) {
    std::istringstream in(text);
    std::vector<std::string> out;
    std::string word;
    while (in >> word) out.push_back(word);
    return out;
}

// `anim = NAME row=R frames=N [fps=F] [loop=0] [phases=S,A,R] [facings=F] [stride=D]`
bool parse_anim(const std::string& text, AnimSpec& anim, std::string& problem) {
    const std::vector<std::string> parts = words(text);
    if (parts.empty()) {
        problem = "an anim line needs a name";
        return false;
    }
    anim.name = parts[0];
    for (std::size_t i = 1; i < parts.size(); ++i) {
        const auto equals = parts[i].find('=');
        const std::string key = parts[i].substr(0, equals);
        const std::string value = equals == std::string::npos ? "" : parts[i].substr(equals + 1);
        bool ok = true;
        if (key == "row") {
            ok = parse_int(value, anim.row) && anim.row >= 0;
        } else if (key == "frames") {
            ok = parse_int(value, anim.frames) && anim.frames >= 1;
        } else if (key == "fps") {
            ok = parse_float(value, anim.fps) && anim.fps >= 0.0f;
        } else if (key == "facings") {
            ok = parse_int(value, anim.facings) &&
                 (anim.facings == 1 || anim.facings == 2 || anim.facings == 4 || anim.facings == 8);
        } else if (key == "stride") {
            ok = parse_float(value, anim.stride) && anim.stride > 0.0f;
        } else if (key == "loop") {
            int loop = 1;
            ok = parse_int(value, loop);
            anim.loop = loop != 0;
        } else if (key == "phases") {
            std::string spaced = value;
            std::replace(spaced.begin(), spaced.end(), ',', ' ');
            const std::vector<std::string> counts = words(spaced);
            ok = counts.size() == 3;
            for (std::size_t p = 0; ok && p < 3; ++p) ok = parse_int(counts[p], anim.phases[p]) && anim.phases[p] >= 0;
            if (ok && anim.phases[0] + anim.phases[1] + anim.phases[2] != anim.frames) {
                problem = "anim " + anim.name + ": phases add up to " +
                          std::to_string(anim.phases[0] + anim.phases[1] + anim.phases[2]) + " but it has " +
                          std::to_string(anim.frames) + " frames";
                return false;
            }
        } else {
            problem = "anim " + anim.name + ": unknown option '" + key + "'";
            return false;
        }
        if (!ok) {
            problem = "anim " + anim.name + ": bad value in '" + parts[i] + "'";
            return false;
        }
    }
    return true;
}

}  // namespace

const AnimSpec* SpriteSpec::find(std::string_view anim) const {
    for (const AnimSpec& spec : anims) {
        if (spec.name == anim) return &spec;
    }
    return nullptr;
}

int SpriteSpec::rows_per_anim() const { return rows_with(facings, mirror); }

int SpriteSpec::rows_for(const AnimSpec& anim) const {
    return anim.facings > 0 ? rows_with(anim.facings, mirror) : rows_per_anim();
}

int SpriteSpec::needed_width() const {
    int columns = 1;
    for (const AnimSpec& anim : anims) columns = std::max(columns, anim.frames);
    return columns * frame_width;
}

int SpriteSpec::needed_height() const {
    int rows = 1;
    for (const AnimSpec& anim : anims) rows = std::max(rows, anim.row + rows_for(anim));
    return rows * frame_height;
}

const SpriteSpec* SpriteManifest::find(std::string_view name) const {
    for (const SpriteSpec& sprite : sprites) {
        if (sprite.name == name) return &sprite;
    }
    return nullptr;
}

const SpriteSpec* SpriteManifest::player(int seat, int kit, bool rival, bool blade) const {
    if (const SpriteSpec* own = find("player " + std::to_string(seat + 1))) return own;
    // A rival or a seat with no bow keeps that before its outfit, so neither
    // is ever drawn as a plain archer while it has art of its own.
    const std::string outfit = kit > 0 ? " kit=" + std::to_string(kit) : std::string();
    const std::string variant = rival ? "rival" : (blade ? "player_blade" : "player");
    for (const std::string& name : {variant + outfit, variant, "player" + outfit, std::string("player")}) {
        if (const SpriteSpec* sprite = find(name)) return sprite;
    }
    return nullptr;
}

const SpriteSpec* SpriteManifest::player(int seat) const {
    return player(seat, default_look(seat).kit);
}

void parse_sprite_manifest(const std::vector<KvSection>& sections, SpriteManifest& manifest,
                           std::vector<std::string>& warnings) {
    manifest = SpriteManifest{};
    if (sections.empty()) return;

    const KvSection& top = sections.front();
    manifest.pickup_size = static_cast<float>(top.number("pickup_size", manifest.pickup_size));
    manifest.floor_tile = static_cast<float>(top.number("floor_tile", manifest.floor_tile));
    manifest.wall_tile = static_cast<float>(top.number("wall_tile", manifest.wall_tile));
    const std::string filter = top.get("filter", "linear");
    manifest.nearest = filter == "nearest";
    if (filter != "nearest" && filter != "linear") warnings.push_back("filter is linear or nearest, not '" + filter + "'");
    if (sections.size() == 1) {
        warnings.push_back("sprites.txt needs a [section] for each sprite; no sprites loaded");
        return;
    }

    for (std::size_t s = 1; s < sections.size(); ++s) {
        const KvSection& section = sections[s];
        SpriteSpec sprite;
        sprite.name = section.name;
        std::string file = section.name;
        std::replace(file.begin(), file.end(), ' ', '_');
        sprite.sheet = "sprites/" + file + ".png";
        // The outfits' sheets are drawn in neutrals and tinted per seat.
        sprite.tint = outfit_section(section.name);

        for (const auto& [key, value] : section.entries) {
            const std::vector<std::string> parts = words(value);
            bool ok = true;
            if (key == "sheet") {
                sprite.sheet = value;
            } else if (key == "detail") {
                sprite.detail = value;
            } else if (key == "nocked") {
                sprite.nocked = value;
            } else if (key == "frame") {
                int width = 0;
                int height = 0;
                ok = parts.size() == 2 && parse_int(parts[0], width) && parse_int(parts[1], height) && width > 0 &&
                     height > 0;
                if (ok) {
                    sprite.frame_width = width;
                    sprite.frame_height = height;
                }
            } else if (key == "size") {
                float size = 0.0f;
                ok = parse_float(value, size) && size > 0.0f;
                if (ok) sprite.size = size;
            } else if (key == "anchor") {
                float x = 0.0f;
                float y = 0.0f;
                ok = parts.size() == 2 && parse_float(parts[0], x) && parse_float(parts[1], y);
                if (ok) {
                    sprite.anchor_x = x;
                    sprite.anchor_y = y;
                }
            } else if (key == "facings") {
                int facings = 0;
                ok = parse_int(value, facings) && (facings == 1 || facings == 2 || facings == 4 || facings == 8);
                if (ok) sprite.facings = facings;
            } else if (key == "mirror" || key == "tint") {
                int flag = 0;
                ok = parse_int(value, flag);
                if (ok) (key == "mirror" ? sprite.mirror : sprite.tint) = flag != 0;
            } else if (key == "anim") {
                AnimSpec anim;
                std::string problem;
                if (parse_anim(value, anim, problem)) {
                    if (sprite.find(anim.name) != nullptr) {
                        warnings.push_back("[" + sprite.name + "] anim " + anim.name + " is listed twice; using the first");
                    } else {
                        sprite.anims.push_back(anim);
                    }
                } else {
                    warnings.push_back("[" + sprite.name + "] " + problem);
                }
                continue;
            } else {
                warnings.push_back("[" + sprite.name + "] unknown key '" + key + "'");
                continue;
            }
            if (!ok) warnings.push_back("[" + sprite.name + "] bad value for " + key + ": '" + value + "'");
        }
        if (sprite.anims.empty()) warnings.push_back("[" + sprite.name + "] has no animations");
        for (AnimSpec& anim : sprite.anims) {
            if (anim.facings > sprite.facings) {
                warnings.push_back("[" + sprite.name + "] anim " + anim.name + " has more facings than its sheet");
                anim.facings = 0;
            }
        }
        if (manifest.find(sprite.name) != nullptr) {
            warnings.push_back("[" + sprite.name + "] appears twice; using the first");
            continue;
        }
        manifest.sprites.push_back(std::move(sprite));
    }
}

FacingCell facing_cell(const SpriteSpec& sprite, angle_t angle) { return cell_with(sprite.facings, sprite.mirror, angle); }

FacingCell facing_cell(const SpriteSpec& sprite, const AnimSpec& anim, angle_t angle) {
    FacingCell cell = facing_cell(sprite, angle);
    if (anim.facings <= 0 || anim.facings == sprite.facings) return cell;
    // Turned back to face right as the sheet would mirror it, then the
    // nearest of the directions this animation keeps.
    const auto unflipped = static_cast<angle_t>(cell.flip ? (kFullTurn / 2 - static_cast<int>(angle) + kFullTurn) % kFullTurn
                                                         : static_cast<int>(angle));
    cell.row = cell_with(anim.facings, sprite.mirror, unflipped).row;
    return cell;
}

angle_t facing_angle(const SpriteSpec& sprite, int stored_row) {
    const int facings = std::max(sprite.facings, 1);
    int seen = 0;
    for (int index = 0; index < facings; ++index) {
        if (sprite.mirror && faces_left(facings, index)) continue;
        if (seen == stored_row) return static_cast<angle_t>(index * (kFullTurn / facings));
        ++seen;
    }
    return 0;
}

int clock_frame(const AnimSpec& anim, std::uint32_t tick) {
    const int frames = std::max(anim.frames, 1);
    const auto elapsed = static_cast<long long>(static_cast<double>(tick) * anim.fps / kTickRate);
    if (!anim.loop) return static_cast<int>(std::min<long long>(elapsed, frames - 1));
    return static_cast<int>(elapsed % frames);
}

int phased_frame(const AnimSpec& anim, const std::int32_t (&lengths)[3], int phase, int elapsed) {
    const int frames = std::max(anim.frames, 1);
    phase = std::clamp(phase, 0, 2);
    const int given = anim.phases[0] + anim.phases[1] + anim.phases[2];
    if (given == 0) {
        int before = 0;
        int total = 0;
        for (int p = 0; p < 3; ++p) {
            total += std::max(lengths[p], 0);
            if (p < phase) before += std::max(lengths[p], 0);
        }
        return progress_frame(anim, before + elapsed, total);
    }
    int start = 0;
    for (int p = 0; p < phase; ++p) start += anim.phases[p];
    const int count = anim.phases[phase];
    // A phase given no frames holds the last frame before it.
    if (count == 0) return std::clamp(start - 1, 0, frames - 1);
    const int length = std::max(lengths[phase], 1);
    const int within = std::clamp(elapsed, 0, length - 1) * count / length;
    return std::clamp(start + within, 0, frames - 1);
}

int progress_frame(const AnimSpec& anim, int elapsed, int duration) {
    const int frames = std::max(anim.frames, 1);
    if (duration <= 0) return 0;
    return std::clamp(elapsed * frames / duration, 0, frames - 1);
}

int stride_frame(const AnimSpec& anim, fx distance) {
    const int frames = std::max(anim.frames, 1);
    const fx stride = fx_from_double(static_cast<double>(anim.stride));
    if (stride <= 0) return 0;
    // Rounded down, so the frames run on across zero rather than mirroring.
    std::int64_t steps = static_cast<std::int64_t>(distance) / stride;
    if (distance < 0 && static_cast<std::int64_t>(distance) % stride != 0) --steps;
    return static_cast<int>(((steps % frames) + frames) % frames);
}

const AnimSpec* resolve(const SpriteSpec& sprite, const WantedAnim& want, bool* timed) {
    if (const AnimSpec* exact = sprite.find(want.name)) {
        if (timed != nullptr) *timed = want.timed > 0;
        return exact;
    }
    for (std::size_t i = 0; i < want.fallbacks.size(); ++i) {
        if (const AnimSpec* found = sprite.find(want.fallbacks[i])) {
            if (timed != nullptr) *timed = static_cast<int>(i) + 1 < want.timed;
            return found;
        }
    }
    return nullptr;
}

std::vector<WantedAnim> player_anims() {
    std::vector<WantedAnim> out;
    for (const char* name : {"idle", "run", "jump", "fall", "slide", "swing", "dash", "shoot", "shoot_air", "dead"}) {
        out.push_back(player_wanted(name));
    }
    return out;
}

std::vector<WantedAnim> monster_anims(const MonsterRules& kind, const GameConfig& config) {
    std::vector<WantedAnim> out;
    out.push_back(wanted("idle", {"move"}));
    if (kind.locomotion != kLocomotionStill) out.push_back(wanted("move", {"idle"}));
    if (kind.locomotion == kLocomotionWalk || kind.locomotion == kLocomotionHop) {
        out.push_back(wanted("jump", {"fall", "move", "idle"}));
        out.push_back(wanted("fall", {"jump", "move", "idle"}));
    }
    if (kind.locomotion == kLocomotionHop) out.push_back(wanted("land", {"idle"}));
    for (int i = 0; i < kind.ability_count && i < kMaxMonsterAbilities; ++i) {
        out.push_back(ability_wanted(config.ability_of(kind, i)));
    }
    out.push_back(wanted("hurt", {"idle"}));
    out.push_back(wanted("dead", {"hurt", "idle"}, 1));
    return out;
}

Pose monster_dead_pose(const SpriteSpec& sprite, int elapsed, int duration) {
    Pose pose;
    pose.wanted = "dead";
    bool timed = false;
    pose.anim = resolve(sprite, monster_dead_wanted(true), &timed);
    if (pose.anim == nullptr) return pose;
    pose.frame = timed ? progress_frame(*pose.anim, elapsed, duration) : 0;
    return pose;
}

namespace {

// How far along the floor a figure stands, measured the way it faces (across
// gravity, or along x without it), for animations that step by distance.
fx distance_faced(const Vec2& position, angle_t facing, const World& world) {
    const Vec2 down = world.platforming() ? world.down() : Vec2(0, -kFxOne);
    const Vec2 across(-down.y, down.x);
    const fx along = position.dot(across);
    return vec_from_angle(facing, kFxOne).dot(across) < 0 ? -along : along;
}

// A loop's frame on the clock, over frames `first` to the last.
int loop_from(const AnimSpec& anim, std::uint32_t tick, int first) {
    const int count = std::max(anim.frames - first, 1);
    const auto elapsed = static_cast<long long>(static_cast<double>(tick) * anim.fps / kTickRate);
    return std::min(first + static_cast<int>(elapsed % count), std::max(anim.frames - 1, 0));
}

}  // namespace

Pose player_pose(const SpriteSpec& sprite, const PlayerState& player, const PlayerRules& rules,
                 const World& world, std::uint32_t tick, int dead_ticks) {
    Pose pose;
    pose.facing = player.aim;
    std::string_view state = "idle";
    int elapsed = 0;
    int duration = 0;
    bool phased = false;
    std::int32_t lengths[3] = {rules.sword_startup, rules.sword_active, rules.sword_recovery};
    int phase = 0;
    const Vec2 down = world.down();
    const fx falling = player.velocity.dot(down);  // positive coming down

    if (!player.alive) {
        state = "dead";
    } else if (player.dash_timer > 0) {
        state = "dash";
        duration = rules.dash_duration;
        elapsed = rules.dash_duration - player.dash_timer;
    } else if (player.sword_phase != SwordPhase::Idle) {
        // A swing faces the way it was committed rather than the live aim.
        state = "swing";
        pose.facing = player.sword_aim;
        phased = true;
        phase = static_cast<int>(player.sword_phase) - 1;
        elapsed = lengths[phase] - player.sword_timer;
    } else if (world.platforming() && player.grounded == 0) {
        const bool rising = falling < 0;
        // Coming down against a wall slow enough to be sliding down it.
        const bool sliding = !rising && player.wall_side != 0 && falling <= rules.wall_slide_speed + kFxOne / 16;
        state = sliding ? "slide" : (rising ? "jump" : "fall");
        if (sliding) {
            // The hand goes on the wall, whichever way the aim points.
            const Vec2 across(-down.y, down.x);
            pose.facing = angle_from_vec(across.scaled(fx_from_int(player.wall_side)));
        }
    } else {
        const fx threshold = fx_mul(rules.move_speed, fx_from_double(0.2));
        state = player.velocity.length_sq() > fx_sq(threshold) ? "run" : "idle";
    }

    // A shot just loosed shows the release, the bow's recoil, and the next
    // arrow going on the string, over the bow's cooldown, unless the body is
    // busy with something that has frames of its own.
    const bool free = state == "idle" || state == "run" || state == "jump" || state == "fall" || state == "slide";
    if (free && rules.has_bow != 0 && player.bow_timer > 0 && rules.bow_cooldown > 0) {
        const WantedAnim& shot = player_wanted(state == "idle" || state == "run" ? "shoot" : "shoot_air");
        if (const AnimSpec* anim = resolve(sprite, shot)) {
            pose.anim = anim;
            pose.wanted = shot.name;
            pose.facing = player.aim;
            pose.frame = progress_frame(*anim, rules.bow_cooldown - player.bow_timer, rules.bow_cooldown);
            return pose;
        }
    }

    const WantedAnim& want = player_wanted(state);
    pose.wanted = want.name;
    bool timed = false;
    pose.anim = resolve(sprite, want, &timed);
    if (pose.anim == nullptr) return pose;
    const int frames = std::max(pose.anim->frames, 1);
    if (state == "dead") {
        // Down over half a second from the fall, then still; a body nobody
        // saw fall is already still.
        pose.frame = dead_ticks < 0 ? frames - 1 : std::min(dead_ticks * frames / kPlayerFallTicks, frames - 1);
    } else if (timed && phased) {
        pose.frame = phased_frame(*pose.anim, lengths, phase, elapsed);
    } else if (timed) {
        pose.frame = progress_frame(*pose.anim, elapsed, duration);
    } else if (pose.anim->stride > 0.0f) {
        pose.frame = stride_frame(*pose.anim, distance_faced(player.position, pose.facing, world));
    } else if (pose.anim->name == "jump" && falling < 0) {
        // From the take-off to the top as the rise slows.
        const std::int64_t launch = std::max<std::int64_t>(rules.jump_speed, 1);
        const std::int64_t rise = std::clamp<std::int64_t>(-static_cast<std::int64_t>(falling), 0, launch);
        pose.frame = std::clamp(static_cast<int>((launch - rise) * frames / launch), 0, frames - 1);
    } else if (pose.anim->name == "fall" && state != "idle" && state != "run") {
        // The top of the arc, then the cloth fluttering on the way down.
        const fx apex = std::max(fx_mul(rules.apex_speed, fx_from_int(2)), kFxOne);
        pose.frame = fx_abs(falling) < apex ? 0 : loop_from(*pose.anim, tick, 1);
    } else {
        pose.frame = clock_frame(*pose.anim, tick);
    }
    return pose;
}

Pose monster_pose(const SpriteSpec& sprite, const Monster& monster, const GameConfig& config, const World& world,
                  std::uint32_t tick) {
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    Pose pose;
    pose.facing = monster.facing;

    // A slot that has gone inactive is a body, as the viewer shows one: it
    // plays through its fall on the clock, since nothing in the state times it.
    if (monster.active == 0) {
        const AnimSpec* dead = resolve(sprite, monster_dead_wanted(false));
        const int frames = dead != nullptr ? std::max(dead->frames, 1) : 1;
        const int length = std::max(frames * kTickRate / 8, 1);
        Pose corpse = monster_dead_pose(sprite, static_cast<int>(tick % static_cast<std::uint32_t>(length + kTickRate / 2)),
                                        length);
        corpse.facing = monster.facing;
        return corpse;
    }
    // Staggered or dazed comes before anything it was doing.
    if (monster.stun > 0) {
        pose.wanted = "hurt";
        pose.anim = resolve(sprite, monster_wanted("hurt"));
        if (pose.anim != nullptr) pose.frame = clock_frame(*pose.anim, tick);
        return pose;
    }

    if (monster.phase != MonsterPhase::Idle && monster.ability > 0 && monster.ability <= kind.ability_count) {
        const AbilityRules& ability = config.ability_of(kind, monster.ability - 1);
        bool timed = false;
        if (const AnimSpec* anim = resolve_ability(sprite, ability, &timed); anim != nullptr && timed) {
            const std::int32_t lengths[3] = {ability.startup, ability.active, ability.recovery};
            const int phase = static_cast<int>(monster.phase) - 1;
            pose.anim = anim;
            pose.wanted = ability.name;
            pose.frame = phased_frame(*anim, lengths, phase, lengths[phase] - monster.timer);
            return pose;
        }
    }

    const char* state = "idle";
    if (world.platforming() && monster.grounded == 0 &&
        (kind.locomotion == kLocomotionWalk || kind.locomotion == kLocomotionHop)) {
        state = monster.velocity.dot(world.down()) < 0 ? "jump" : "fall";
    } else if (kind.locomotion == kLocomotionHop && monster.move_timer > std::max(kind.hop_interval, 1) - 10) {
        // The first moments of a hopper's rest are its landing.
        state = "land";
    } else if (kind.locomotion != kLocomotionStill) {
        const fx threshold = fx_mul(kind.move_speed, fx_from_double(0.2));
        if (kind.move_speed > 0 && monster.velocity.length_sq() > fx_sq(threshold)) state = "move";
    }
    pose.anim = resolve(sprite, monster_wanted(state));
    // An ability the sheet has nothing for shows whatever the body is doing.
    if (pose.anim == nullptr) pose.anim = sprite.find("idle");
    pose.wanted = state;
    if (pose.anim == nullptr) return pose;
    // A walker's legs keep pace with the ground it covers.
    pose.frame = pose.anim->stride > 0.0f ? stride_frame(*pose.anim, distance_faced(monster.position, monster.facing, world))
                                          : clock_frame(*pose.anim, tick);
    return pose;
}

}  // namespace keyumi::client
