#include "assets.hpp"

#include "paths.hpp"

#include <utility>

namespace keyumi::client {

std::string Assets::resolve_root(const std::string& requested) {
    if (!requested.empty()) return DirectoryExists(requested.c_str()) ? requested : std::string();
    const std::string found = data_path("assets");
    return DirectoryExists(found.c_str()) ? found : std::string();
}

Assets::Assets(std::string root) : root_(std::move(root)) {}

Assets::~Assets() { unload_all(); }

std::string Assets::path(const std::string& relative) const { return root_ + "/" + relative; }

bool Assets::exists(const std::string& relative) const {
    return !root_.empty() && FileExists(path(relative).c_str());
}

namespace {

std::filesystem::file_time_type modified(const std::string& path) {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    return error ? std::filesystem::file_time_type{} : time;
}

// A font from a picture, or an empty one when the picture holds no glyphs.
// raylib hands back its own font for a picture it cannot read, which is
// not this file's to keep or unload.
Font load_picture_font(const std::string& file, Color key, int first) {
    Image image = LoadImage(file.c_str());
    if (image.data == nullptr) return Font{};
    Font font = LoadFontFromImage(image, key, first);
    UnloadImage(image);
    if (font.texture.id == 0 || font.glyphCount <= 0 || font.texture.id == GetFontDefault().texture.id) return Font{};
    SetTextureFilter(font.texture, TEXTURE_FILTER_POINT);
    return font;
}

}  // namespace

const Texture2D* Assets::texture(const std::string& relative) {
    auto found = textures_.find(relative);
    if (found == textures_.end()) {
        TextureEntry entry;
        if (exists(relative)) {
            entry.modified = modified(path(relative));
            entry.texture = LoadTexture(path(relative).c_str());
            if (entry.texture.id != 0) {
                SetTextureFilter(entry.texture, entry.filter);
                SetTextureWrap(entry.texture, entry.wrap);
            }
        }
        found = textures_.emplace(relative, entry).first;
    }
    return found->second.texture.id != 0 ? &found->second.texture : nullptr;
}

const Font* Assets::font(const std::string& relative, Color key, int first) {
    auto found = fonts_.find(relative);
    if (found == fonts_.end()) {
        FontEntry entry;
        entry.key = key;
        entry.first = first;
        if (exists(relative)) {
            entry.modified = modified(path(relative));
            entry.font = load_picture_font(path(relative), key, first);
        }
        found = fonts_.emplace(relative, entry).first;
    }
    return found->second.font.texture.id != 0 ? &found->second.font : nullptr;
}

Assets::TextureEntry* Assets::entry_of(const Texture2D* texture) {
    for (auto& [relative, entry] : textures_) {
        if (&entry.texture == texture) return &entry;
    }
    return nullptr;
}

void Assets::set_filter(const Texture2D* texture, int filter) {
    TextureEntry* entry = entry_of(texture);
    if (entry == nullptr) return;
    entry->filter = filter;
    if (entry->texture.id != 0) SetTextureFilter(entry->texture, filter);
}

void Assets::set_wrap(const Texture2D* texture, int wrap) {
    TextureEntry* entry = entry_of(texture);
    if (entry == nullptr) return;
    entry->wrap = wrap;
    if (entry->texture.id != 0) SetTextureWrap(entry->texture, wrap);
}

bool Assets::reload_changed() {
    bool changed = false;
    for (auto& [relative, entry] : textures_) {
        const bool present = exists(relative);
        const auto time = present ? modified(path(relative)) : std::filesystem::file_time_type{};
        if (present == (entry.texture.id != 0) && time == entry.modified) continue;
        // A file caught halfway through being written fails to load; the
        // old texture stays, and the next poll tries again.
        Texture2D fresh = present ? LoadTexture(path(relative).c_str()) : Texture2D{};
        if (present && fresh.id == 0) continue;
        if (entry.texture.id != 0) UnloadTexture(entry.texture);
        if (fresh.id != 0) {
            SetTextureFilter(fresh, entry.filter);
            SetTextureWrap(fresh, entry.wrap);
        }
        entry.texture = fresh;
        entry.modified = time;
        changed = true;
    }
    for (auto& [relative, entry] : fonts_) {
        const bool present = exists(relative);
        const auto time = present ? modified(path(relative)) : std::filesystem::file_time_type{};
        if (present == (entry.font.texture.id != 0) && time == entry.modified) continue;
        const Font fresh = present ? load_picture_font(path(relative), entry.key, entry.first) : Font{};
        if (present && fresh.texture.id == 0) continue;
        if (entry.font.texture.id != 0) UnloadFont(entry.font);
        entry.font = fresh;
        entry.modified = time;
        changed = true;
    }
    return changed;
}

const Sound* Assets::sound(const std::string& relative) {
    if (!IsAudioDeviceReady()) return nullptr;
    auto found = sounds_.find(relative);
    if (found == sounds_.end()) {
        Sound sound{};
        if (exists(relative)) sound = LoadSound(path(relative).c_str());
        found = sounds_.emplace(relative, sound).first;
    }
    return found->second.frameCount != 0 ? &found->second : nullptr;
}

void Assets::unload_all() {
    for (auto& [name, entry] : textures_) {
        if (entry.texture.id != 0) UnloadTexture(entry.texture);
    }
    textures_.clear();
    for (auto& [name, entry] : fonts_) {
        if (entry.font.texture.id != 0) UnloadFont(entry.font);
    }
    fonts_.clear();
    for (auto& [name, sound] : sounds_) {
        if (sound.frameCount != 0) UnloadSound(sound);
    }
    sounds_.clear();
}

}  // namespace keyumi::client
