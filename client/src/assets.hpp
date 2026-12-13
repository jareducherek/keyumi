// Textures and sounds, loaded from the assets directory on first use.
//
// Every asset is optional. A file that is missing is remembered as missing and
// the caller falls back to drawing primitives or staying silent, so the game
// runs with no art at all, with placeholders, or with any mix of placeholder
// and finished files, and swapping one in needs no code change.

#pragma once

#include <filesystem>
#include <string>
#include <unordered_map>

#include "raylib.h"

namespace keyumi::client {

class Assets {
public:
    // Looks for `requested`, then assets/ next to the working directory, then
    // in the source tree. Returns an empty string when none exists.
    static std::string resolve_root(const std::string& requested);

    explicit Assets(std::string root = {});
    ~Assets();
    Assets(const Assets&) = delete;
    Assets& operator=(const Assets&) = delete;

    [[nodiscard]] const std::string& root() const { return root_; }
    [[nodiscard]] std::string path(const std::string& relative) const;
    [[nodiscard]] bool exists(const std::string& relative) const;

    // nullptr when the file is absent or failed to load. Textures need the
    // window, sounds need the audio device.
    const Texture2D* texture(const std::string& relative);
    const Sound* sound(const std::string& relative);
    // A picture font in the layout raylib reads (LoadFontFromImage): the
    // glyphs from `first` on, divided by `key`. nullptr when the file is
    // absent or holds no glyphs.
    const Font* font(const std::string& relative, Color key = MAGENTA, int first = 32);

    // How a texture is sampled: nearest by default, since all the art is
    // pixel art, and clamped at its edges. Kept with the texture, so a
    // reload samples it the same way.
    void set_filter(const Texture2D* texture, int filter);
    void set_wrap(const Texture2D* texture, int wrap);

    // Loads again every texture and font whose file changed since it was
    // loaded, and any that was missing and now exists. Pointers handed out
    // stay valid. True when anything was reloaded.
    bool reload_changed();

    // Must run before the window and the audio device are closed.
    void unload_all();

private:
    struct TextureEntry {
        Texture2D texture{};  // a zero id marks a file looked for and not found
        std::filesystem::file_time_type modified{};
        int filter = TEXTURE_FILTER_POINT;
        int wrap = TEXTURE_WRAP_CLAMP;
    };
    struct FontEntry {
        Font font{};  // a zero texture id marks a file looked for and not found
        std::filesystem::file_time_type modified{};
        Color key = MAGENTA;
        int first = 32;
    };
    TextureEntry* entry_of(const Texture2D* texture);

    std::string root_;
    std::unordered_map<std::string, TextureEntry> textures_;
    std::unordered_map<std::string, FontEntry> fonts_;
    std::unordered_map<std::string, Sound> sounds_;
};

}  // namespace keyumi::client
