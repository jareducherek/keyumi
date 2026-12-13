#include "sprites.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "kv_file.hpp"
#include "palette.hpp"

namespace keyumi::client {
namespace {

constexpr const char* kArrowNames[kArrowKindCount] = {"normal", "ricochet", "explosive"};
constexpr const char* kPickupNames[] = {"normal", "ricochet", "explosive", "shield", "quiver", "wings"};
// Art pixels to a world unit, for the one-image sprites sized by their pixels.
constexpr float kArtPixelsPerUnit = 14.0f;

float to_screen_degrees(angle_t angle) { return -static_cast<float>(angle) * (360.0f / 65536.0f); }

Color lighten(Color color, float amount) {
    const auto mix = [amount](unsigned char channel) {
        return static_cast<unsigned char>(static_cast<float>(channel) + (255.0f - static_cast<float>(channel)) * amount);
    };
    return Color{mix(color.r), mix(color.g), mix(color.b), color.a};
}

// A tiled texture covering `area`, repeating every `tile_world` world units.
void draw_tiled(const Texture2D& texture, Rectangle area, float pixels_per_unit, float tile_world) {
    const float tile_pixels = std::max(1.0f, tile_world * pixels_per_unit);
    const Rectangle source{0.0f, 0.0f, area.width / tile_pixels * static_cast<float>(texture.width),
                           area.height / tile_pixels * static_cast<float>(texture.height)};
    DrawTexturePro(texture, source, area, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
}

std::filesystem::file_time_type modified(const std::string& path) {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    return error ? std::filesystem::file_time_type{} : time;
}

}  // namespace

void SpriteSet::load(Assets& assets) {
    warnings_.clear();
    const std::string manifest_path = assets.path("sprites.txt");
    manifest_time_ = modified(manifest_path);
    std::vector<KvSection> sections;
    if (read_kv_file(manifest_path, sections)) {
        parse_sprite_manifest(sections, manifest_, warnings_);
    } else {
        manifest_ = SpriteManifest{};
    }

    // A sheet too small for its layout would sample garbage, so it is
    // treated as missing rather than drawn wrong.
    sheets_.assign(manifest_.sprites.size(), nullptr);
    details_.assign(manifest_.sprites.size(), nullptr);
    nockeds_.assign(manifest_.sprites.size(), nullptr);
    for (std::size_t i = 0; i < manifest_.sprites.size(); ++i) {
        const SpriteSpec& sprite = manifest_.sprites[i];
        const auto overlay = [&](const std::string& path) -> const Texture2D* {
            if (path.empty()) return nullptr;
            const Texture2D* texture = assets.texture(path);
            if (texture == nullptr) {
                warnings_.push_back("[" + sprite.name + "] " + path + " is missing");
            } else if (texture->width < sprite.needed_width() || texture->height < sprite.needed_height()) {
                warnings_.push_back("[" + sprite.name + "] " + path + " is smaller than its layout needs");
                texture = nullptr;
            }
            return texture;
        };
        details_[i] = overlay(sprite.detail);
        nockeds_[i] = overlay(sprite.nocked);
        const Texture2D* texture = assets.texture(sprite.sheet);
        if (texture == nullptr) {
            warnings_.push_back("[" + sprite.name + "] " + sprite.sheet + " is missing");
        } else if (texture->width < sprite.needed_width() || texture->height < sprite.needed_height()) {
            warnings_.push_back("[" + sprite.name + "] " + sprite.sheet + " is " + std::to_string(texture->width) +
                                "x" + std::to_string(texture->height) + " but its layout needs " +
                                std::to_string(sprite.needed_width()) + "x" + std::to_string(sprite.needed_height()));
        } else {
            sheets_[i] = texture;
        }
    }

    for (int kind = 0; kind < kArrowKindCount; ++kind) {
        arrows_[kind] = assets.texture(std::string("sprites/arrow_") + kArrowNames[kind] + ".png");
        arrow_heads_[kind] = assets.texture(std::string("sprites/arrow_") + kArrowNames[kind] + "_detail.png");
    }
    // A ricochet or explosive arrow without its own art still beats a line.
    for (int kind = 1; kind < kArrowKindCount; ++kind) {
        if (arrows_[kind] == nullptr) {
            arrows_[kind] = arrows_[0];
            arrow_heads_[kind] = arrow_heads_[0];
        }
    }
    for (int icon = 0; icon < kPickupIcons; ++icon) {
        pickups_[icon] = assets.texture(std::string("sprites/pickup_") + kPickupNames[icon] + ".png");
    }

    shield_ = assets.texture("sprites/shield.png");
    chest_ = assets.texture("sprites/chest.png");
    floor_ = assets.texture("sprites/floor.png");
    wall_ = assets.texture("sprites/wall.png");
    if (floor_ != nullptr) SetTextureWrap(*floor_, TEXTURE_WRAP_REPEAT);
    if (wall_ != nullptr) SetTextureWrap(*wall_, TEXTURE_WRAP_REPEAT);

    const int filter = manifest_.nearest ? TEXTURE_FILTER_POINT : TEXTURE_FILTER_BILINEAR;
    for (const auto& textures : {sheets_, details_, nockeds_}) {
        for (const Texture2D* texture : textures) {
            if (texture != nullptr) SetTextureFilter(*texture, filter);
        }
    }
    for (const Texture2D* texture : {arrows_[0], arrows_[1], arrows_[2], arrow_heads_[0], arrow_heads_[1], arrow_heads_[2],
                                     floor_, wall_, shield_, chest_}) {
        if (texture != nullptr) SetTextureFilter(*texture, filter);
    }
    for (const Texture2D* texture : pickups_) {
        if (texture != nullptr) SetTextureFilter(*texture, filter);
    }

    for (const std::string& warning : warnings_) std::fprintf(stderr, "sprites: %s\n", warning.c_str());
}

bool SpriteSet::refresh(Assets& assets) {
    const bool textures = assets.reload_changed();
    const bool manifest = modified(assets.path("sprites.txt")) != manifest_time_;
    if (!textures && !manifest) return false;
    load(assets);
    return true;
}

const Texture2D* SpriteSet::sheet_of(const SpriteSpec& sprite) const {
    const auto index = static_cast<std::size_t>(&sprite - manifest_.sprites.data());
    return index < sheets_.size() ? sheets_[index] : nullptr;
}

const SpriteSpec* SpriteSet::player_sprite(int seat, bool blade) const {
    const SpriteSpec* sprite = manifest_.player(seat, seat_look(seat).kit, is_rival_seat(seat), blade);
    if (sprite != nullptr && sheet_of(*sprite) != nullptr) return sprite;
    // An outfit whose sheet did not load falls back to the first one.
    sprite = manifest_.find("player");
    return sprite != nullptr && sheet_of(*sprite) != nullptr ? sprite : nullptr;
}

const SpriteSpec* SpriteSet::monster_sprite(const MonsterRules& kind) const {
    const SpriteSpec* sprite = manifest_.find(kind.name);
    return sprite != nullptr && sheet_of(*sprite) != nullptr ? sprite : nullptr;
}

void SpriteSet::draw_frame(const SpriteSpec& sprite, const AnimSpec& anim, int frame, angle_t facing, Vector2 center,
                           float pixels_per_unit, Color tint, float flash, Vector2 stretch, float alpha,
                           bool nocked) const {
    const Texture2D* sheet = sheet_of(sprite);
    if (sheet == nullptr) return;
    const FacingCell cell = facing_cell(sprite, anim, facing);
    const auto fw = static_cast<float>(sprite.frame_width);
    const auto fh = static_cast<float>(sprite.frame_height);
    const int row = anim.row + cell.row;
    const int column = std::clamp(frame, 0, std::max(anim.frames, 1) - 1);
    // A negative source width is how raylib draws a region mirrored.
    const Rectangle source{static_cast<float>(column) * fw, static_cast<float>(row) * fh, cell.flip ? -fw : fw, fh};

    const float width = sprite.size * pixels_per_unit * stretch.x;
    const float height = sprite.size * pixels_per_unit * fh / fw * stretch.y;
    const float anchor_x = cell.flip ? 1.0f - sprite.anchor_x : sprite.anchor_x;
    const Rectangle dest{center.x, center.y, width, height};
    const Vector2 origin{width * anchor_x, height * sprite.anchor_y};
    const auto see_through = [&](Color color) {
        color.a = static_cast<unsigned char>(static_cast<float>(color.a) * std::clamp(alpha, 0.0f, 1.0f));
        return color;
    };
    DrawTexturePro(*sheet, source, dest, origin, 0.0f, see_through(sprite.tint ? tint : WHITE));
    const auto index = static_cast<std::size_t>(&sprite - manifest_.sprites.data());
    const Texture2D* detail = index < details_.size() ? details_[index] : nullptr;
    if (detail != nullptr) DrawTexturePro(*detail, source, dest, origin, 0.0f, see_through(WHITE));
    const Texture2D* arrow = nocked && index < nockeds_.size() ? nockeds_[index] : nullptr;
    if (arrow != nullptr) DrawTexturePro(*arrow, source, dest, origin, 0.0f, see_through(WHITE));

    if (flash > 0.0f) {
        const Color white{255, 255, 255, static_cast<unsigned char>(255.0f * std::min(flash, 1.0f))};
        BeginBlendMode(BLEND_ADDITIVE);
        DrawTexturePro(*sheet, source, dest, origin, 0.0f, white);
        if (detail != nullptr) DrawTexturePro(*detail, source, dest, origin, 0.0f, white);
        EndBlendMode();
    }
}

bool SpriteSet::draw_player(const PlayerState& player, const PlayerRules& rules, const World& world,
                            const View& view, int seat, std::uint32_t tick, Color seat_color, float flash,
                            float squash, int dead_ticks) const {
    // A seat with no bow is drawn holding its sword instead, when the art has it.
    const SpriteSpec* sprite = player_sprite(seat, rules.has_bow == 0);
    if (sprite == nullptr) return false;
    const Pose pose = player_pose(*sprite, player, rules, world, tick, dead_ticks);
    if (pose.anim == nullptr) return false;
    // Flattened about the feet, so they stay where they landed.
    const Vector2 stretch{1.0f + 0.3f * squash, 1.0f - 0.3f * squash};
    Vector2 center = view.to_screen(player.position);
    center.y += (1.0f - stretch.y) * view.to_pixels(shape_extent(rules.body(), 1));
    // The arrow on the string shows while there is one to shoot.
    const bool nocked = player.alive != 0 && rules.has_bow != 0 && player.ammo > 0;
    draw_frame(*sprite, *pose.anim, pose.frame, pose.facing, center, view.pixels_per_unit, seat_color, flash, stretch,
               1.0f, nocked);
    return true;
}

bool SpriteSet::draw_monster(const Monster& monster, const GameConfig& config, const World& world, Vector2 center,
                             float pixels_per_unit, std::uint32_t tick, Color kind_color, float alpha, float flash,
                             float squash) const {
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    const SpriteSpec* sprite = monster_sprite(kind);
    if (sprite == nullptr) return false;
    const Pose pose = monster_pose(*sprite, monster, config, world, tick);
    if (pose.anim == nullptr) return false;
    // Squashed or stretched about the feet, so they stay where they are.
    const Vector2 stretch{1.0f + 0.25f * squash, 1.0f - 0.25f * squash};
    center.y += (1.0f - stretch.y) * fx_to_float(shape_extent(kind.body(), 1)) * pixels_per_unit;
    draw_frame(*sprite, *pose.anim, pose.frame, pose.facing, center, pixels_per_unit, kind_color, flash, stretch, alpha);
    return true;
}

bool SpriteSet::draw_corpse(const MonsterRules& kind, angle_t facing, Vector2 center, float pixels_per_unit,
                            int elapsed, int duration, Color kind_color, float alpha) const {
    const SpriteSpec* sprite = monster_sprite(kind);
    if (sprite == nullptr) return false;
    const Pose pose = monster_dead_pose(*sprite, elapsed, duration);
    if (pose.anim == nullptr) return false;
    draw_frame(*sprite, *pose.anim, pose.frame, facing, center, pixels_per_unit, kind_color, 0.0f, {1.0f, 1.0f}, alpha);
    return true;
}

bool SpriteSet::draw_arrow(const Arrow& arrow, const View& view, Color owner_color) const {
    const auto kind = std::min(static_cast<int>(arrow.kind), kArrowKindCount - 1);
    const Texture2D* texture = arrows_[kind];
    if (texture == nullptr) return false;

    // Authored pointing along +x with the tip in the right-hand column, at
    // the art's own scale; the arrow's position is a pixel and a half back
    // from its tip, in the middle of the head.
    const float art = view.pixels_per_unit / kArtPixelsPerUnit;
    const float length = static_cast<float>(texture->width) * art;
    const float height = static_cast<float>(texture->height) * art;
    const Vector2 head = view.to_screen(arrow.position);
    const Rectangle source{0.0f, 0.0f, static_cast<float>(texture->width), static_cast<float>(texture->height)};
    const Rectangle dest{head.x, head.y, length, height};
    const Vector2 origin{length - 1.5f * art, height / 2.0f};
    const float rotation = to_screen_degrees(angle_from_vec(arrow.velocity));
    DrawTexturePro(*texture, source, dest, origin, rotation, lighten(owner_color, 0.45f));
    const Texture2D* head_art = arrow_heads_[kind];
    if (head_art != nullptr && head_art->width == texture->width && head_art->height == texture->height) {
        DrawTexturePro(*head_art, source, dest, origin, rotation, WHITE);
    }
    return true;
}

bool SpriteSet::draw_pickup(ArrowKind kind, Vector2 center, float pixels_per_unit, float bob) const {
    const Texture2D* texture = pickups_[std::min(static_cast<int>(kind), kArrowKindCount - 1)];
    if (texture == nullptr) return false;
    const float size = manifest_.pickup_size * pixels_per_unit;
    const Rectangle source{0.0f, 0.0f, static_cast<float>(texture->width), static_cast<float>(texture->height)};
    DrawTexturePro(*texture, source, Rectangle{center.x, center.y - bob, size, size},
                   Vector2{size / 2.0f, size / 2.0f}, 0.0f, WHITE);
    return true;
}

bool SpriteSet::draw_pickup_icon(int contents, Vector2 center, float size, float alpha) const {
    if (contents < 0 || contents >= kPickupIcons || pickups_[contents] == nullptr) return false;
    const Texture2D& texture = *pickups_[contents];
    const Rectangle source{0.0f, 0.0f, static_cast<float>(texture.width), static_cast<float>(texture.height)};
    DrawTexturePro(texture, source, Rectangle{center.x, center.y, size, size}, Vector2{size / 2.0f, size / 2.0f}, 0.0f,
                   Color{255, 255, 255, static_cast<unsigned char>(255.0f * std::clamp(alpha, 0.0f, 1.0f))});
    return true;
}

int SpriteSet::pickup_icon_pixels(int contents) const {
    if (contents < 0 || contents >= kPickupIcons || pickups_[contents] == nullptr) return 0;
    return pickups_[contents]->width;
}

bool SpriteSet::draw_chest(Vector2 bottom, float pixels_per_unit, float tilt) const {
    if (chest_ == nullptr) return false;
    const float width = manifest_.pickup_size * pixels_per_unit;
    const float height = width * static_cast<float>(chest_->height) / static_cast<float>(chest_->width);
    const Rectangle source{0.0f, 0.0f, static_cast<float>(chest_->width), static_cast<float>(chest_->height)};
    DrawTexturePro(*chest_, source, Rectangle{bottom.x, bottom.y, width, height}, Vector2{width / 2.0f, height}, tilt,
                   WHITE);
    return true;
}

bool SpriteSet::draw_shield(Vector2 center, float diameter, float alpha) const {
    if (shield_ == nullptr) return false;
    const Rectangle source{0.0f, 0.0f, static_cast<float>(shield_->width), static_cast<float>(shield_->height)};
    DrawTexturePro(*shield_, source, Rectangle{center.x, center.y, diameter, diameter},
                   Vector2{diameter / 2.0f, diameter / 2.0f}, 0.0f, Color{255, 255, 255, static_cast<unsigned char>(alpha * 255.0f)});
    return true;
}

bool SpriteSet::draw_floor(Rectangle arena, float pixels_per_unit) const {
    if (floor_ == nullptr) return false;
    draw_tiled(*floor_, arena, pixels_per_unit, manifest_.floor_tile);
    return true;
}

bool SpriteSet::draw_wall(Rectangle box, float pixels_per_unit) const {
    if (wall_ == nullptr) return false;
    draw_tiled(*wall_, box, pixels_per_unit, manifest_.wall_tile);
    return true;
}

}  // namespace keyumi::client
