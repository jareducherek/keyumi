// Q16.16 fixed-point arithmetic and integer trigonometry.
//
// Every value that participates in simulation state is an integer. The
// simulation never touches floating point, which is what makes it bit-exact
// across compilers, optimization levels, and machines - the property both
// rollback netcode and reproducible RL rollouts depend on. Floats appear only
// at the boundaries: reading tuning values from config, producing observations
// for a policy, and drawing pixels.
//
// World units: the arena is roughly 32 x 18 units, so coordinates stay well
// under 2^15 and all intermediate products in this header fit comfortably in
// int64. The renderer scales units to pixels.

#pragma once

#include <bit>
#include <cstdint>

#include "keyumi/trig_table.hpp"

namespace keyumi {

using fx = std::int32_t;

// Angles are unsigned 16-bit binary radians: a full turn is 65536 and
// wraparound is the natural overflow of the type, so angle arithmetic never
// needs a modulo.
using angle_t = std::uint16_t;

inline constexpr int kFxShift = 16;
inline constexpr fx kFxOne = fx{1} << kFxShift;
inline constexpr fx kFxHalf = kFxOne >> 1;

inline constexpr angle_t kAngleQuarter = 16384;
inline constexpr angle_t kAngleHalf = 32768;
inline constexpr std::uint32_t kAngleSteps = 65536;

// ---------------------------------------------------------------------------
// Conversions
// ---------------------------------------------------------------------------

constexpr fx fx_from_int(std::int32_t v) { return static_cast<fx>(static_cast<std::uint32_t>(v) << kFxShift); }

// Truncates toward negative infinity.
constexpr std::int32_t fx_floor_int(fx v) { return v >> kFxShift; }

constexpr float fx_to_float(fx v) { return static_cast<float>(v) / static_cast<float>(kFxOne); }

// Config loading and tests only. Never call this from simulation code.
constexpr fx fx_from_double(double v) {
    const double scaled = v * static_cast<double>(kFxOne);
    return static_cast<fx>(scaled >= 0.0 ? scaled + 0.5 : scaled - 0.5);
}

// A constant written as a decimal, for the tick, the brains, and the bots:
// 0.7 reads better than 45875. It only compiles for a value known at compile
// time, so a double computed at run time cannot get into the simulation this
// way. Unlike the trig table, nothing here depends on how a compiler folds
// floating point: a scale by a power of two and one rounding add, which IEEE
// pins down exactly, so it is the value fx_from_double gives at run time.
consteval fx fx_lit(double v) { return fx_from_double(v); }

// For numbers read from outside the program: rule files, rulesets from
// another machine, tuning sliders. Converting a double past what an int32
// holds is undefined, and x86 and ARM really do disagree on it, so a value
// out of range saturates instead, and NaN reads as zero. Every value in
// range converts exactly as fx_from_double does.
constexpr fx fx_from_double_saturating(double v) {
    const double scaled = v * static_cast<double>(kFxOne);
    if (scaled != scaled) return 0;
    if (scaled >= 2147483647.0) return INT32_MAX;
    if (scaled <= -2147483648.0) return INT32_MIN;
    return fx_from_double(v);
}

// Ratio of two integers, e.g. fx_ratio(3, 4) == 0.75.
constexpr fx fx_ratio(std::int32_t num, std::int32_t den) {
    return static_cast<fx>((static_cast<std::int64_t>(num) << kFxShift) / den);
}

// ---------------------------------------------------------------------------
// Arithmetic
// ---------------------------------------------------------------------------

// C++20 guarantees arithmetic (sign-propagating) right shift on signed types,
// so this truncates toward negative infinity on every conforming compiler.
constexpr fx fx_mul(fx a, fx b) {
    return static_cast<fx>((static_cast<std::int64_t>(a) * static_cast<std::int64_t>(b)) >> kFxShift);
}

constexpr fx fx_div(fx a, fx b) {
    return static_cast<fx>((static_cast<std::int64_t>(a) << kFxShift) / static_cast<std::int64_t>(b));
}

// Full-precision square, kept as Q32.32 so large coordinates cannot overflow.
constexpr std::int64_t fx_sq(fx a) { return static_cast<std::int64_t>(a) * static_cast<std::int64_t>(a); }

constexpr fx fx_abs(fx a) { return a < 0 ? -a : a; }
constexpr fx fx_min(fx a, fx b) { return a < b ? a : b; }
constexpr fx fx_max(fx a, fx b) { return a > b ? a : b; }
constexpr fx fx_clamp(fx v, fx lo, fx hi) { return v < lo ? lo : (v > hi ? hi : v); }

namespace detail {

// The exact floor of a square root, a bit at a time: bit-by-bit restoring,
// with no division and no floating point. It costs a step per bit of the
// answer, so it only builds the table below, and the tests hold
// fx_sqrt_q32 to it.
constexpr std::uint64_t sqrt_bitwise(std::uint64_t value) {
    std::uint64_t result = 0;
    // Highest power of four <= 2^62.
    std::uint64_t bit = std::uint64_t{1} << 62;
    while (bit > value) bit >>= 2;
    while (bit != 0) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1) + bit;
        } else {
            result >>= 1;
        }
        bit >>= 2;
    }
    return result;
}

// The root of (top + 1) * 2^16 for every top byte, rounded up: where
// fx_sqrt_q32 starts, never below the answer, and above it by under one part
// in a hundred once the value has eight bits or more.
struct SqrtStarts {
    std::uint16_t root[256] = {};
    constexpr SqrtStarts() {
        for (std::uint64_t top = 0; top < 256; ++top) {
            const std::uint64_t square = (top + 1) << 16;
            std::uint64_t value = sqrt_bitwise(square);
            if (value * value < square) ++value;
            root[top] = static_cast<std::uint16_t>(value);
        }
    }
};
inline constexpr SqrtStarts kSqrtStarts{};

}  // namespace detail

// Integer square root of a Q32.32 value, returning Q16.16: the exact floor,
// with no floating point. The table gives the root of the value's top bits,
// from above. Two Newton steps bring it to within a unit or two, and never
// below the answer, so stepping down to the last root whose square fits makes
// it exact. It returns what sqrt_bitwise does for every input, several times
// faster.
constexpr fx fx_sqrt_q32(std::int64_t v) {
    if (v <= 0) return 0;
    const auto value = static_cast<std::uint64_t>(v);
    // The top seven or eight bits, by an even shift, so the root shifts by half as much.
    const int bits = static_cast<int>(std::bit_width(value));
    const int shift = bits > 8 ? (bits - 7) & ~1 : 0;
    const int half = shift / 2;
    const std::uint64_t start = detail::kSqrtStarts.root[value >> shift];
    std::uint64_t root = half >= 8 ? start << (half - 8) : (start + (std::uint64_t{1} << (8 - half)) - 1) >> (8 - half);
    root = (root + value / root) >> 1;
    root = (root + value / root) >> 1;
    while (root * root > value) --root;
    return static_cast<fx>(root);
}

// Square root of a Q16.16 value: sqrt(a) == sqrt(a << 16) in Q32.32 terms.
constexpr fx fx_sqrt(fx a) { return fx_sqrt_q32(static_cast<std::int64_t>(a) << kFxShift); }

// ---------------------------------------------------------------------------
// Trigonometry
// ---------------------------------------------------------------------------

namespace detail {

// Sine over the first quadrant, for t in [0, kAngleQuarter]. Linearly
// interpolates between table entries; each entry spans 16 binary radians.
constexpr fx sin_quarter(std::uint32_t t) {
    const std::uint32_t index = t >> 4;
    const std::uint32_t frac = t & 0xF;
    if (index >= static_cast<std::uint32_t>(kTrigQuarterEntries)) return kSinQuarter[kTrigQuarterEntries];
    const std::int32_t lo = kSinQuarter[index];
    const std::int32_t hi = kSinQuarter[index + 1];
    return static_cast<fx>(lo + (((hi - lo) * static_cast<std::int32_t>(frac)) >> 4));
}

}  // namespace detail

constexpr fx fx_sin(angle_t a) {
    const std::uint32_t quadrant = static_cast<std::uint32_t>(a) >> 14;
    const std::uint32_t offset = static_cast<std::uint32_t>(a) & 0x3FFF;
    switch (quadrant) {
        case 0: return detail::sin_quarter(offset);
        case 1: return detail::sin_quarter(kAngleQuarter - offset);
        case 2: return -detail::sin_quarter(offset);
        default: return -detail::sin_quarter(kAngleQuarter - offset);
    }
}

constexpr fx fx_cos(angle_t a) { return fx_sin(static_cast<angle_t>(a + kAngleQuarter)); }

// Shortest signed distance from `from` to `to`, in binary radians, always in
// [-32768, 32767]. Relies on uint16 wraparound.
constexpr std::int32_t angle_diff(angle_t from, angle_t to) {
    return static_cast<std::int16_t>(static_cast<std::uint16_t>(to - from));
}

// Snaps an angle to one of `buckets` evenly spaced directions. `buckets` must
// divide 65536. This is what keeps policy aim on a coarse grid while human
// mouse input keeps the full 16-bit resolution.
constexpr angle_t angle_quantize(angle_t a, std::uint32_t buckets) {
    const std::uint32_t step = kAngleSteps / buckets;
    const std::uint32_t half = step >> 1;
    return static_cast<angle_t>(((static_cast<std::uint32_t>(a) + half) / step) * step);
}

constexpr angle_t angle_from_bucket(std::uint32_t bucket, std::uint32_t buckets) {
    return static_cast<angle_t>(bucket * (kAngleSteps / buckets));
}

// ---------------------------------------------------------------------------
// 2D vectors
// ---------------------------------------------------------------------------

struct Vec2 {
    fx x = 0;
    fx y = 0;

    constexpr Vec2() = default;
    constexpr Vec2(fx x_, fx y_) : x(x_), y(y_) {}

    constexpr Vec2 operator+(const Vec2& o) const { return {x + o.x, y + o.y}; }
    constexpr Vec2 operator-(const Vec2& o) const { return {x - o.x, y - o.y}; }
    constexpr Vec2 operator-() const { return {-x, -y}; }
    constexpr Vec2& operator+=(const Vec2& o) {
        x += o.x;
        y += o.y;
        return *this;
    }
    constexpr Vec2& operator-=(const Vec2& o) {
        x -= o.x;
        y -= o.y;
        return *this;
    }
    constexpr bool operator==(const Vec2& o) const { return x == o.x && y == o.y; }

    constexpr Vec2 scaled(fx s) const { return {fx_mul(x, s), fx_mul(y, s)}; }

    // Q32.32, so this never overflows for any int32 component.
    constexpr std::int64_t length_sq() const { return fx_sq(x) + fx_sq(y); }
    constexpr fx length() const { return fx_sqrt_q32(length_sq()); }

    constexpr fx dot(const Vec2& o) const { return fx_mul(x, o.x) + fx_mul(y, o.y); }
    // Z component of the 3D cross product; sign tells you which side `o` is on.
    constexpr fx cross(const Vec2& o) const { return fx_mul(x, o.y) - fx_mul(y, o.x); }

    constexpr Vec2 normalized() const {
        const fx len = length();
        if (len == 0) return {};
        return {fx_div(x, len), fx_div(y, len)};
    }

    // Rescales to `target` length, or returns unchanged if already shorter.
    constexpr Vec2 clamped_length(fx target) const {
        if (length_sq() <= fx_sq(target)) return *this;
        return normalized().scaled(target);
    }
};

constexpr Vec2 vec_from_angle(angle_t a) { return {fx_cos(a), fx_sin(a)}; }
constexpr Vec2 vec_from_angle(angle_t a, fx magnitude) { return {fx_mul(fx_cos(a), magnitude), fx_mul(fx_sin(a), magnitude)}; }

namespace detail {

// atan(r) for r in [0, 1], in binary radians. Rajan's polynomial approximation
// with coefficients scaled from radians to brads (65536 / 2pi). Worst-case
// error is about 16 brads, roughly a tenth of a degree.
constexpr fx atan_unit(fx r) {
    constexpr fx kPiOver4 = fx_from_int(8192);
    constexpr fx kC1 = fx_from_int(2552);
    constexpr fx kC2 = fx_from_int(691);
    const fx term = fx_mul(r, r - kFxOne);
    return fx_mul(kPiOver4, r) - fx_mul(term, kC1 + fx_mul(kC2, r));
}

}  // namespace detail

// Deterministic integer atan2. Returns the direction of (y, x) in binary
// radians, measured counter-clockwise from the +x axis.
constexpr angle_t angle_from_vec(fx x, fx y) {
    if (x == 0 && y == 0) return 0;
    const fx ax = fx_abs(x);
    const fx ay = fx_abs(y);
    fx octant_angle;
    if (ax >= ay) {
        octant_angle = fx_floor_int(detail::atan_unit(fx_div(ay, ax)) + kFxHalf);
    } else {
        octant_angle = kAngleQuarter - fx_floor_int(detail::atan_unit(fx_div(ax, ay)) + kFxHalf);
    }
    std::int32_t result;
    if (x >= 0) {
        result = y >= 0 ? octant_angle : -octant_angle;
    } else {
        result = y >= 0 ? (kAngleHalf - octant_angle) : (kAngleHalf + octant_angle);
    }
    return static_cast<angle_t>(static_cast<std::uint32_t>(result));
}

constexpr angle_t angle_from_vec(const Vec2& v) { return angle_from_vec(v.x, v.y); }

}  // namespace keyumi
