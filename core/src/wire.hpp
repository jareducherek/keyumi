// Reading and writing datagrams: two magic bytes and a type, then
// little-endian integers, inputs, and short strings, and making text another
// peer sent fit to show. Shared by netplay.cpp and lobby.cpp; nothing else
// includes this.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "keyumi/game_state.hpp"

namespace keyumi::detail {

class Writer {
public:
    Writer(std::uint8_t magic0, std::uint8_t magic1, std::uint8_t type) : bytes_{magic0, magic1, type} {}
    void u8(std::uint32_t value) { bytes_.push_back(static_cast<std::uint8_t>(value)); }
    void u16(std::uint32_t value) { little(value, 2); }
    void u32(std::uint32_t value) { little(value, 4); }
    void u64(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) bytes_.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
    // Up to 255 bytes, longer strings cut short.
    void str(const std::string& text) {
        const std::size_t size = std::min<std::size_t>(text.size(), 255);
        u8(static_cast<std::uint32_t>(size));
        bytes_.insert(bytes_.end(), text.begin(), text.begin() + static_cast<std::ptrdiff_t>(size));
    }
    void raw(const char* data, std::size_t size) { bytes_.insert(bytes_.end(), data, data + size); }
    void input(const PlayerInput& input) {
        u8(static_cast<std::uint8_t>(input.move_x));
        u8(static_cast<std::uint8_t>(input.move_y));
        u8(input.buttons);
        u16(input.aim);
    }
    [[nodiscard]] const std::vector<std::uint8_t>& bytes() const { return bytes_; }

private:
    void little(std::uint32_t value, int width) {
        for (int i = 0; i < width; ++i) bytes_.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
    std::vector<std::uint8_t> bytes_;
};

class Reader {
public:
    // Starts past the magic and type.
    explicit Reader(const std::vector<std::uint8_t>& bytes) : bytes_(bytes) {}
    bool u8(std::uint32_t& value) { return little(value, 1); }
    bool u16(std::uint32_t& value) { return little(value, 2); }
    bool u32(std::uint32_t& value) { return little(value, 4); }
    bool u64(std::uint64_t& value) {
        if (at_ + 8 > bytes_.size()) return false;
        value = 0;
        for (int i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(bytes_[at_++]) << (8 * i);
        return true;
    }
    bool str(std::string& text) {
        std::uint32_t size = 0;
        if (!u8(size) || at_ + size > bytes_.size()) return false;
        text.assign(bytes_.begin() + static_cast<std::ptrdiff_t>(at_),
                    bytes_.begin() + static_cast<std::ptrdiff_t>(at_ + size));
        at_ += size;
        return true;
    }
    bool raw(std::string& text, std::size_t size) {
        if (at_ + size > bytes_.size()) return false;
        text.assign(bytes_.begin() + static_cast<std::ptrdiff_t>(at_),
                    bytes_.begin() + static_cast<std::ptrdiff_t>(at_ + size));
        at_ += size;
        return true;
    }
    bool input(PlayerInput& input) {
        std::uint32_t x = 0, y = 0, buttons = 0, aim = 0;
        if (!u8(x) || !u8(y) || !u8(buttons) || !u16(aim)) return false;
        input.move_x = static_cast<std::int8_t>(static_cast<std::uint8_t>(x));
        input.move_y = static_cast<std::int8_t>(static_cast<std::uint8_t>(y));
        input.buttons = static_cast<std::uint8_t>(buttons);
        input.aim = static_cast<angle_t>(aim);
        return true;
    }

private:
    bool little(std::uint32_t& value, int width) {
        if (at_ + static_cast<std::size_t>(width) > bytes_.size()) return false;
        value = 0;
        for (int i = 0; i < width; ++i) value |= static_cast<std::uint32_t>(bytes_[at_++]) << (8 * i);
        return true;
    }

    const std::vector<std::uint8_t>& bytes_;
    std::size_t at_ = 3;
};

// Text from another peer, such as a name, made fit to show: control
// characters, line breaks, and broken UTF-8 dropped, spaces at either end
// trimmed, and no more than `most` characters kept.
inline std::string clean_text(const std::string& text, std::size_t most) {
    static constexpr std::uint32_t kLeast[] = {0, 0, 0x80, 0x800, 0x10000};  // shortest form, by length
    std::string clean;
    std::size_t kept = 0;
    std::size_t at = 0;
    while (at < text.size() && kept < most) {
        const auto lead = static_cast<std::uint32_t>(static_cast<unsigned char>(text[at]));
        const std::size_t length = lead < 0x80            ? 1
                                   : (lead >> 5) == 0x06  ? 2
                                   : (lead >> 4) == 0x0E  ? 3
                                   : (lead >> 3) == 0x1E  ? 4
                                                          : 0;
        if (length == 0 || at + length > text.size()) {
            ++at;
            continue;
        }
        std::uint32_t code = length == 1 ? lead : lead & (0x7Fu >> length);
        bool whole = true;
        for (std::size_t i = 1; i < length && whole; ++i) {
            const auto next = static_cast<std::uint32_t>(static_cast<unsigned char>(text[at + i]));
            whole = (next & 0xC0) == 0x80;
            code = (code << 6) | (next & 0x3F);
        }
        if (!whole || code < kLeast[length] || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) {
            ++at;
            continue;
        }
        const bool control = code < 0x20 || (code >= 0x7F && code < 0xA0) || code == 0x2028 || code == 0x2029;
        if (!control && !(code == ' ' && clean.empty())) {
            clean.append(text, at, length);
            ++kept;
        }
        at += length;
    }
    while (!clean.empty() && clean.back() == ' ') clean.pop_back();
    return clean;
}

}  // namespace keyumi::detail
