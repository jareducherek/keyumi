// Validates the fixed-point layer against the double-precision reference it is
// standing in for. Tolerances are expressed in Q16.16 least-significant bits
// for magnitudes and in binary radians for angles.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>

#include "keyumi/fixed.hpp"
#include "keyumi/rng.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

// A handful of compile-time checks: everything in fixed.hpp must be usable in
// constant expressions, which also proves it is free of hidden global state.
static_assert(kFxOne == 65536);
static_assert(fx_from_int(3) == 196608);
static_assert(fx_mul(kFxOne, kFxOne) == kFxOne);
static_assert(fx_div(kFxOne, fx_from_int(2)) == kFxHalf);
static_assert(fx_sqrt(fx_from_int(4)) == fx_from_int(2));
static_assert(fx_sin(0) == 0);
static_assert(fx_sin(kAngleQuarter) == kFxOne);
static_assert(fx_cos(0) == kFxOne);
static_assert(angle_diff(0, 1) == 1);
static_assert(Vec2(fx_from_int(3), fx_from_int(4)).length() == fx_from_int(5));

double to_double(fx v) { return static_cast<double>(v) / static_cast<double>(kFxOne); }

}  // namespace

KEYUMI_TEST(conversions_round_trip) {
    CHECK_EQ(fx_from_int(0), 0);
    CHECK_EQ(fx_from_int(-3), -196608);
    CHECK_EQ(fx_floor_int(fx_from_int(7)), 7);
    CHECK_EQ(fx_floor_int(kFxHalf), 0);
    // Floor, not truncation toward zero: -0.5 floors to -1.
    CHECK_EQ(fx_floor_int(-kFxHalf), -1);
    CHECK_EQ(fx_from_double(1.0), kFxOne);
    CHECK_EQ(fx_from_double(-0.5), -kFxHalf);
    CHECK_EQ(fx_ratio(3, 4), 49152);
    CHECK_EQ(fx_ratio(-1, 2), -kFxHalf);
}

KEYUMI_TEST(multiply_and_divide) {
    CHECK_EQ(fx_mul(fx_from_int(6), fx_from_int(7)), fx_from_int(42));
    CHECK_EQ(fx_mul(kFxHalf, kFxHalf), kFxOne / 4);
    CHECK_EQ(fx_mul(fx_from_int(-3), fx_from_int(5)), fx_from_int(-15));
    CHECK_EQ(fx_div(fx_from_int(42), fx_from_int(7)), fx_from_int(6));
    CHECK_EQ(fx_div(fx_from_int(1), fx_from_int(4)), kFxOne / 4);

    // Large coordinates must not overflow: 30000 units squared is far outside
    // int32 in raw Q16.16, which is exactly why fx_sq returns Q32.32.
    const fx big = fx_from_int(30000);
    CHECK_EQ(fx_sq(big), static_cast<std::int64_t>(big) * big);
}

KEYUMI_TEST(sqrt_matches_reference) {
    for (int i = 0; i <= 2000; ++i) {
        const fx value = fx_from_int(i);
        const fx actual = fx_sqrt(value);
        const auto expected = static_cast<fx>(std::floor(std::sqrt(static_cast<double>(i)) * kFxOne));
        CHECK_NEAR(actual, expected, 1);
    }
    CHECK_EQ(fx_sqrt(0), 0);
    CHECK_EQ(fx_sqrt(-fx_from_int(5)), 0);
    CHECK_EQ(fx_sqrt(fx_from_int(144)), fx_from_int(12));
}

KEYUMI_TEST(sqrt_is_exactly_the_bitwise_root) {
    // Lengths decide collisions, so the fast root has to agree with the slow
    // one on every input, not just come close: every value up to 2^24, either
    // side of every power of two and of a spread of perfect squares, and a
    // few million more at random across the whole range.
    std::int64_t wrong = 0;
    const auto check = [&](std::int64_t value) {
        const auto expected = static_cast<fx>(detail::sqrt_bitwise(static_cast<std::uint64_t>(value)));
        if (fx_sqrt_q32(value) != expected) ++wrong;
    };
    for (std::int64_t value = 0; value < (std::int64_t{1} << 24); ++value) check(value);
    for (int bit = 0; bit < 63; ++bit) {
        for (std::int64_t offset = -3; offset <= 3; ++offset) {
            check(std::max<std::int64_t>((std::int64_t{1} << bit) + offset, 0));
        }
    }
    for (std::int64_t root = 1; root < 3037000499; root += 7919) {
        for (std::int64_t offset = -2; offset <= 2; ++offset) check(std::max<std::int64_t>(root * root + offset, 0));
    }
    check(std::numeric_limits<std::int64_t>::max());
    std::uint64_t bits = 88172645463325252ull;
    for (int i = 0; i < 4000000; ++i) {
        bits ^= bits << 13;
        bits ^= bits >> 7;
        bits ^= bits << 17;
        check(static_cast<std::int64_t>(bits >> (1 + i % 63)));
    }
    CHECK_EQ(wrong, 0);
}

KEYUMI_TEST(sin_cos_match_reference) {
    // Every representable angle, not a sample: the table plus interpolation
    // must be accurate across the whole domain.
    std::int64_t worst = 0;
    for (std::uint32_t a = 0; a < kAngleSteps; ++a) {
        const auto angle = static_cast<angle_t>(a);
        const double radians = (static_cast<double>(a) / kAngleSteps) * 2.0 * std::numbers::pi;

        const auto expected_sin = static_cast<std::int64_t>(std::llround(std::sin(radians) * kFxOne));
        const auto expected_cos = static_cast<std::int64_t>(std::llround(std::cos(radians) * kFxOne));
        const std::int64_t sin_delta = std::llabs(fx_sin(angle) - expected_sin);
        const std::int64_t cos_delta = std::llabs(fx_cos(angle) - expected_cos);
        worst = std::max({worst, sin_delta, cos_delta});
    }
    // Table rounding plus one interpolation step; 3 LSB out of 65536 is about
    // five parts per million.
    CHECK(worst <= 3);
    std::printf("      worst sin/cos error: %lld LSB\n", static_cast<long long>(worst));
}

KEYUMI_TEST(sin_cos_identity_holds) {
    for (std::uint32_t a = 0; a < kAngleSteps; a += 7) {
        const auto angle = static_cast<angle_t>(a);
        const std::int64_t magnitude = fx_sq(fx_sin(angle)) + fx_sq(fx_cos(angle));
        CHECK_NEAR(magnitude, fx_sq(kFxOne), 600000);
    }
}

KEYUMI_TEST(cardinal_angles_are_exact) {
    CHECK_EQ(fx_cos(0), kFxOne);
    CHECK_EQ(fx_sin(0), 0);
    CHECK_EQ(fx_cos(kAngleQuarter), 0);
    CHECK_EQ(fx_sin(kAngleQuarter), kFxOne);
    CHECK_EQ(fx_cos(kAngleHalf), -kFxOne);
    CHECK_EQ(fx_sin(kAngleHalf), 0);
    CHECK_EQ(fx_cos(static_cast<angle_t>(kAngleQuarter * 3)), 0);
    CHECK_EQ(fx_sin(static_cast<angle_t>(kAngleQuarter * 3)), -kFxOne);
}

KEYUMI_TEST(angle_difference_takes_short_way) {
    CHECK_EQ(angle_diff(0, 100), 100);
    CHECK_EQ(angle_diff(100, 0), -100);
    // Across the wrap point.
    CHECK_EQ(angle_diff(65500, 36), 72);
    CHECK_EQ(angle_diff(36, 65500), -72);
    CHECK_EQ(angle_diff(0, kAngleHalf), -32768);
    CHECK_EQ(angle_diff(1000, 1000), 0);
}

KEYUMI_TEST(quantize_snaps_to_bucket_grid) {
    constexpr std::uint32_t kBuckets = 64;
    constexpr std::uint32_t kStep = kAngleSteps / kBuckets;  // 1024

    for (std::uint32_t bucket = 0; bucket < kBuckets; ++bucket) {
        const angle_t exact = angle_from_bucket(bucket, kBuckets);
        CHECK_EQ(static_cast<std::uint32_t>(exact), bucket * kStep);
        CHECK_EQ(angle_quantize(exact, kBuckets), exact);
        // Anything within half a step snaps back to the same direction.
        CHECK_EQ(angle_quantize(static_cast<angle_t>(exact + 100), kBuckets), exact);
        if (bucket > 0) {
            CHECK_EQ(angle_quantize(static_cast<angle_t>(exact - 100), kBuckets), exact);
        }
    }
    // Just past the last bucket's midpoint wraps to bucket 0, not to 65536.
    CHECK_EQ(angle_quantize(65535, kBuckets), 0);
}

KEYUMI_TEST(atan2_matches_reference) {
    std::int64_t worst = 0;
    for (std::uint32_t a = 0; a < kAngleSteps; a += 13) {
        const auto angle = static_cast<angle_t>(a);
        const Vec2 direction = vec_from_angle(angle, fx_from_int(10));
        const angle_t recovered = angle_from_vec(direction);
        worst = std::max<std::int64_t>(worst, std::abs(angle_diff(angle, recovered)));
    }
    // Rajan's approximation is good to roughly a tenth of a degree.
    CHECK(worst <= 30);
    std::printf("      worst atan2 error: %lld brads (%.4f deg)\n", static_cast<long long>(worst),
                static_cast<double>(worst) * 360.0 / kAngleSteps);

    CHECK_EQ(angle_from_vec(0, 0), 0);
    CHECK_EQ(angle_from_vec(fx_from_int(1), 0), 0);
    CHECK_NEAR(angle_from_vec(0, fx_from_int(1)), kAngleQuarter, 2);
    CHECK_NEAR(angle_from_vec(-fx_from_int(1), 0), kAngleHalf, 2);
}

KEYUMI_TEST(vector_operations) {
    const Vec2 a(fx_from_int(3), fx_from_int(4));
    const Vec2 b(fx_from_int(1), fx_from_int(2));

    CHECK(a + b == Vec2(fx_from_int(4), fx_from_int(6)));
    CHECK(a - b == Vec2(fx_from_int(2), fx_from_int(2)));
    CHECK(-a == Vec2(fx_from_int(-3), fx_from_int(-4)));
    CHECK_EQ(a.length(), fx_from_int(5));
    CHECK_EQ(a.length_sq(), fx_sq(fx_from_int(5)));
    CHECK_EQ(a.dot(b), fx_from_int(11));
    CHECK_EQ(a.cross(b), fx_from_int(2));
    CHECK_EQ(a.scaled(fx_from_int(2)).length(), fx_from_int(10));

    const Vec2 unit = a.normalized();
    CHECK_NEAR(unit.length(), kFxOne, 2);
    CHECK_EQ(Vec2().normalized(), Vec2());

    // Shorter than the cap: untouched. Longer: rescaled exactly.
    CHECK(b.clamped_length(fx_from_int(10)) == b);
    CHECK_NEAR(a.clamped_length(fx_from_int(2)).length(), fx_from_int(2), 2);
}

KEYUMI_TEST(unit_vectors_stay_unit_length) {
    for (std::uint32_t a = 0; a < kAngleSteps; a += 11) {
        const fx length = vec_from_angle(static_cast<angle_t>(a)).length();
        CHECK_NEAR(length, kFxOne, 2);
    }
}

KEYUMI_TEST(rng_is_reproducible) {
    Rng first;
    Rng second;
    first.seed(12345);
    second.seed(12345);
    for (int i = 0; i < 1000; ++i) {
        CHECK_EQ(first.next_u64(), second.next_u64());
    }

    Rng diverged;
    diverged.seed(12346);
    Rng baseline;
    baseline.seed(12345);
    CHECK(diverged.next_u64() != baseline.next_u64());

    // A zero seed must not collapse the generator.
    Rng zero;
    zero.seed(0);
    CHECK(zero.next_u64() != 0);
    CHECK(zero.next_u64() != 0);
}

KEYUMI_TEST(rng_respects_bounds) {
    Rng rng;
    rng.seed(0xfeedbeef);

    int buckets[8] = {};
    for (int i = 0; i < 80000; ++i) {
        const std::uint32_t draw = rng.below(8);
        CHECK(draw < 8);
        ++buckets[draw];
    }
    // Uniform enough that no bucket is starved; 10000 expected per bucket.
    for (const int count : buckets) {
        CHECK(count > 9000 && count < 11000);
    }

    CHECK_EQ(rng.below(0), 0u);
    CHECK_EQ(rng.below(1), 0u);

    for (int i = 0; i < 1000; ++i) {
        const fx value = rng.next_unit();
        CHECK(value >= 0 && value < kFxOne);
        const fx bounded = rng.range(fx_from_int(-5), fx_from_int(5));
        CHECK(bounded >= fx_from_int(-5) && bounded <= fx_from_int(5));
    }
}

KEYUMI_TEST(float_conversion_is_render_accurate) {
    CHECK(std::abs(static_cast<double>(fx_to_float(kFxOne)) - 1.0) < 1e-9);
    CHECK(std::abs(static_cast<double>(fx_to_float(kFxHalf)) - 0.5) < 1e-9);
    CHECK(std::abs(to_double(fx_from_double(3.25)) - 3.25) < 1e-4);
}

KEYUMI_TEST_MAIN("fixed")
