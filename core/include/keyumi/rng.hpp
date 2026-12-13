// Deterministic integer RNG, small enough to live inside GameState.
//
// xorshift64*, chosen for being trivially reproducible across platforms and
// for having no hidden state. Statistical quality is far beyond what spawn
// jitter and opponent sampling need.

#pragma once

#include <cstdint>

#include "keyumi/fixed.hpp"

namespace keyumi {

struct Rng {
    std::uint64_t state = 0x853c49e6748fea9bULL;

    constexpr void seed(std::uint64_t s) {
        // Zero is the one state xorshift cannot escape.
        state = s == 0 ? 0x9e3779b97f4a7c15ULL : s;
    }

    constexpr std::uint64_t next_u64() {
        state ^= state >> 12;
        state ^= state << 25;
        state ^= state >> 27;
        return state * 0x2545f4914f6cdd1dULL;
    }

    constexpr std::uint32_t next_u32() { return static_cast<std::uint32_t>(next_u64() >> 32); }

    // Uniform in [0, bound). Rejection sampled, so there is no modulo bias.
    constexpr std::uint32_t below(std::uint32_t bound) {
        if (bound <= 1) return 0;
        const std::uint32_t limit = 0xFFFFFFFFu - (0xFFFFFFFFu % bound);
        std::uint32_t draw = next_u32();
        while (draw >= limit) draw = next_u32();
        return draw % bound;
    }

    // Uniform in [0, 1) as Q16.16.
    constexpr fx next_unit() { return static_cast<fx>(next_u32() >> 16); }

    // Uniform in [lo, hi].
    constexpr fx range(fx lo, fx hi) {
        if (hi <= lo) return lo;
        const auto span = static_cast<std::uint32_t>(hi - lo);
        return lo + static_cast<fx>(below(span + 1));
    }

    constexpr angle_t next_angle() { return static_cast<angle_t>(next_u32() >> 16); }
};

}  // namespace keyumi
