#include "keyumi/shape.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace keyumi {
namespace {

// Products of two Q32.32 values need more than 64 bits. GCC and Clang have a
// native 128-bit integer; MSVC does not, so it gets this one, which does the
// same exact two's-complement arithmetic, only the operations used below.
// Integer arithmetic is exact either way, so the choice costs determinism
// nothing. KEYUMI_PORTABLE_WIDE forces it anywhere, to check that claim.
#if defined(_MSC_VER) || defined(KEYUMI_PORTABLE_WIDE)
class wide {
public:
    constexpr wide(std::int64_t value = 0)  // NOLINT: converts like the built-in
        : lo_(static_cast<std::uint64_t>(value)), hi_(value < 0 ? ~std::uint64_t{0} : 0) {}

    friend wide operator+(wide a, wide b) {
        wide sum;
        sum.lo_ = a.lo_ + b.lo_;
        sum.hi_ = a.hi_ + b.hi_ + (sum.lo_ < a.lo_ ? 1 : 0);
        return sum;
    }
    friend wide operator-(wide a) {
        wide negated;
        negated.lo_ = ~a.lo_ + 1;
        negated.hi_ = ~a.hi_ + (negated.lo_ == 0 ? 1 : 0);
        return negated;
    }
    friend wide operator-(wide a, wide b) { return a + -b; }
    friend wide operator*(wide a, wide b) {
        // The low 128 bits of the product, the same for signed and unsigned.
        wide product = multiply(a.lo_, b.lo_);
        product.hi_ += a.lo_ * b.hi_ + a.hi_ * b.lo_;
        return product;
    }
    friend wide operator<<(wide a, int bits) {
        if (bits == 0) return a;
        wide shifted;
        shifted.hi_ = (a.hi_ << bits) | (a.lo_ >> (64 - bits));
        shifted.lo_ = a.lo_ << bits;
        return shifted;
    }
    // Truncates toward zero, as the built-in does.
    friend wide operator/(wide a, wide b) {
        const bool negative = a.negative() != b.negative();
        wide quotient = divide(a.negative() ? -a : a, b.negative() ? -b : b);
        return negative ? -quotient : quotient;
    }
    friend bool operator<(wide a, wide b) {
        const auto a_hi = static_cast<std::int64_t>(a.hi_);
        const auto b_hi = static_cast<std::int64_t>(b.hi_);
        return a_hi != b_hi ? a_hi < b_hi : a.lo_ < b.lo_;
    }
    friend bool operator>(wide a, wide b) { return b < a; }
    friend bool operator<=(wide a, wide b) { return !(b < a); }
    friend bool operator>=(wide a, wide b) { return !(a < b); }
    explicit operator std::int32_t() const { return static_cast<std::int32_t>(lo_); }

private:
    [[nodiscard]] bool negative() const { return (hi_ >> 63) != 0; }

    static wide multiply(std::uint64_t a, std::uint64_t b) {
        wide product;
#if defined(_MSC_VER)
        product.lo_ = _umul128(a, b, &product.hi_);
#else
        const std::uint64_t a_lo = a & 0xFFFFFFFFu, a_hi = a >> 32;
        const std::uint64_t b_lo = b & 0xFFFFFFFFu, b_hi = b >> 32;
        const std::uint64_t low = a_lo * b_lo;
        const std::uint64_t cross1 = a_hi * b_lo + (low >> 32);
        const std::uint64_t cross2 = a_lo * b_hi + (cross1 & 0xFFFFFFFFu);
        product.lo_ = (cross2 << 32) | (low & 0xFFFFFFFFu);
        product.hi_ = a_hi * b_hi + (cross1 >> 32) + (cross2 >> 32);
#endif
        return product;
    }
    // Both non-negative: shift and subtract, one bit at a time. Kept for a
    // zero divisor, which the hardware divide rejects.
    static wide divide_bits(wide numerator, wide denominator) {
        wide quotient;
        wide remainder;
        for (int bit = 127; bit >= 0; --bit) {
            remainder = remainder << 1;
            const std::uint64_t word = bit >= 64 ? numerator.hi_ >> (bit - 64) : numerator.lo_ >> bit;
            remainder.lo_ |= word & 1u;
            if (remainder >= denominator) {
                remainder = remainder - denominator;
                if (bit >= 64) {
                    quotient.hi_ |= std::uint64_t{1} << (bit - 64);
                } else {
                    quotient.lo_ |= std::uint64_t{1} << bit;
                }
            }
        }
        return quotient;
    }
    // Both non-negative. Closest-point tests divide 128-bit products, and a
    // bit loop over all 128 bits is what made the MSVC tick miss the training
    // throughput floor.
    static wide divide(wide numerator, wide denominator) {
        wide quotient;
#if defined(_MSC_VER)
        if (denominator.hi_ == 0 && denominator.lo_ == 0) return divide_bits(numerator, denominator);
        if (denominator.hi_ == 0) {
            const std::uint64_t divisor = denominator.lo_;
            if (numerator.hi_ < divisor) {
                std::uint64_t remainder = 0;
                quotient.lo_ = _udiv128(numerator.hi_, numerator.lo_, divisor, &remainder);
            } else {
                quotient.hi_ = numerator.hi_ / divisor;
                std::uint64_t remainder = 0;
                quotient.lo_ = _udiv128(numerator.hi_ % divisor, numerator.lo_, divisor, &remainder);
            }
            return quotient;
        }
        // Divisor >= 2^64, so the quotient fits in 64 bits. Normalize until
        // the divisor's high bit is set, estimate with the top limb, then
        // correct the estimate against the low limb.
        unsigned long msb = 0;
        _BitScanReverse64(&msb, denominator.hi_);
        const unsigned shift = 63u - static_cast<unsigned>(msb);
        std::uint64_t d1 = 0, d0 = 0, n2 = 0, n1 = 0, n0 = 0;
        if (shift == 0) {
            d1 = denominator.hi_;
            d0 = denominator.lo_;
            n1 = numerator.hi_;
            n0 = numerator.lo_;
        } else {
            d1 = (denominator.hi_ << shift) | (denominator.lo_ >> (64 - shift));
            d0 = denominator.lo_ << shift;
            n2 = numerator.hi_ >> (64 - shift);
            n1 = (numerator.hi_ << shift) | (numerator.lo_ >> (64 - shift));
            n0 = numerator.lo_ << shift;
        }
        std::uint64_t remainder = 0;
        std::uint64_t estimated = _udiv128(n2, n1, d1, &remainder);
        for (int step = 0; step < 2; ++step) {
            std::uint64_t product_hi = 0;
            const std::uint64_t product_lo = _umul128(estimated, d0, &product_hi);
            if (product_hi < remainder || (product_hi == remainder && product_lo <= n0)) break;
            --estimated;
            const std::uint64_t before = remainder;
            remainder += d1;
            if (remainder < before) break;
        }
        quotient.lo_ = estimated;
        return quotient;
#else
        const unsigned __int128 value =
            (static_cast<unsigned __int128>(numerator.hi_) << 64) | numerator.lo_;
        const unsigned __int128 divisor =
            (static_cast<unsigned __int128>(denominator.hi_) << 64) | denominator.lo_;
        const unsigned __int128 divided = value / divisor;
        quotient.lo_ = static_cast<std::uint64_t>(divided);
        quotient.hi_ = static_cast<std::uint64_t>(divided >> 64);
        return quotient;
#endif
    }

    std::uint64_t lo_ = 0;
    std::uint64_t hi_ = 0;
};
#else
__extension__ typedef __int128 wide;
#endif

// Dot product kept at full precision, as Q32.32.
std::int64_t dot64(const Vec2& a, const Vec2& b) {
    return static_cast<std::int64_t>(a.x) * b.x + static_cast<std::int64_t>(a.y) * b.y;
}

// num / den clamped to [0, 1], as Q16.16. Both are in the same fixed-point
// scale, so it cancels.
fx unit_ratio(wide num, wide den) {
    if (den <= 0 || num <= 0) return 0;
    if (num >= den) return kFxOne;
    return static_cast<fx>((num << kFxShift) / den);
}

bool is_segment(const Shape& shape) { return shape.kind == kShapeCapsule; }

Vec2 closest_on_segment(const Vec2& point, const Vec2& a, const Vec2& b) {
    const Vec2 span = b - a;
    const std::int64_t length_sq = dot64(span, span);
    if (length_sq == 0) return a;
    return a + span.scaled(unit_ratio(dot64(point - a, span), length_sq));
}

Vec2 clamp_to_box(const Vec2& point, const Vec2& half) {
    return Vec2(fx_clamp(point.x, -half.x, half.x), fx_clamp(point.y, -half.y, half.y));
}

// Closest points between segments p1-q1 and p2-q2 (Ericson, Real-Time
// Collision Detection 5.1.9), in fixed point.
void closest_segments(const Vec2& p1, const Vec2& q1, const Vec2& p2, const Vec2& q2, Vec2& on_first,
                      Vec2& on_second) {
    const Vec2 d1 = q1 - p1;
    const Vec2 d2 = q2 - p2;
    const Vec2 r = p1 - p2;
    const std::int64_t a = dot64(d1, d1);
    const std::int64_t e = dot64(d2, d2);
    const std::int64_t f = dot64(d2, r);
    fx s = 0;
    fx t = 0;

    if (a == 0 && e != 0) {
        t = unit_ratio(f, e);
    } else if (a != 0) {
        const std::int64_t c = dot64(d1, r);
        if (e == 0) {
            s = unit_ratio(-static_cast<wide>(c), a);
        } else {
            const std::int64_t b = dot64(d1, d2);
            const wide denominator = static_cast<wide>(a) * e - static_cast<wide>(b) * b;
            s = denominator > 0 ? unit_ratio(static_cast<wide>(b) * f - static_cast<wide>(c) * e, denominator) : 0;
            // t = (b s + f) / e, carried at Q48.48 so the division lands in Q16.16.
            const wide t_num = static_cast<wide>(b) * s + (static_cast<wide>(f) << kFxShift);
            if (t_num <= 0) {
                t = 0;
                s = unit_ratio(-static_cast<wide>(c), a);
            } else if (t_num >= (static_cast<wide>(e) << kFxShift)) {
                t = kFxOne;
                s = unit_ratio(static_cast<wide>(b) - c, a);
            } else {
                t = static_cast<fx>(t_num / e);
            }
        }
    }
    on_first = p1 + d1.scaled(s);
    on_second = p2 + d2.scaled(t);
}

// Closest points between the shape's core and the segment a-b, both in the
// shape's frame.
void closest_core_segment(const Shape& shape, const Vec2& a, const Vec2& b, Vec2& on_core, Vec2& on_segment) {
    if (is_segment(shape)) {
        closest_segments(-shape.half, shape.half, a, b, on_core, on_segment);
        return;
    }

    // A segment that passes through the box touches it where it enters. The
    // entry point is on the box by construction, so both points are it;
    // clamping it instead could leave the two a rounding step apart and
    // miss a box with sharp corners.
    fx t = 0;
    int axis = 0;
    if ((shape.half.x > 0 || shape.half.y > 0) && point_sweeps_box(a, b - a, shape.half, t, axis)) {
        on_segment = a + (b - a).scaled(t);
        on_core = on_segment;
        return;
    }

    // Otherwise the nearest pair has a vertex of one of them: an endpoint
    // of the segment, or a corner of the box. A circle's core is a box with
    // no extent, so its four corners are one point.
    std::int64_t best = -1;
    const auto consider = [&](const Vec2& core_point, const Vec2& segment_point) {
        const std::int64_t distance = (segment_point - core_point).length_sq();
        if (best < 0 || distance < best) {
            best = distance;
            on_core = core_point;
            on_segment = segment_point;
        }
    };
    consider(clamp_to_box(a, shape.half), a);
    consider(clamp_to_box(b, shape.half), b);
    const fx xs[2] = {-shape.half.x, shape.half.x};
    const fx ys[2] = {-shape.half.y, shape.half.y};
    for (const fx x : xs) {
        for (const fx y : ys) {
            const Vec2 corner(x, y);
            consider(corner, closest_on_segment(corner, a, b));
        }
    }
}

// The closest pair of points between two box cores along one axis, in the
// first box's frame. Overlapping intervals meet in the middle of the overlap.
void closest_on_axis(fx half_a, fx center_b, fx half_b, fx& on_a, fx& on_b) {
    const fx low = std::max(-half_a, center_b - half_b);
    const fx high = std::min(half_a, center_b + half_b);
    if (low <= high) {
        on_a = on_b = low + (high - low) / 2;
    } else if (center_b > 0) {
        on_a = half_a;
        on_b = center_b - half_b;
    } else {
        on_a = -half_a;
        on_b = center_b + half_b;
    }
}

// Closest points between the cores of `a` at the origin and `b` at `delta`,
// both in a's frame.
void closest_cores(const Shape& a, const Vec2& delta, const Shape& b, Vec2& on_a, Vec2& on_b) {
    if (!is_segment(a) && !is_segment(b)) {
        closest_on_axis(a.half.x, delta.x, b.half.x, on_a.x, on_b.x);
        closest_on_axis(a.half.y, delta.y, b.half.y, on_a.y, on_b.y);
        return;
    }
    if (!is_segment(a)) {
        closest_core_segment(a, delta - b.half, delta + b.half, on_a, on_b);
        return;
    }
    if (!is_segment(b)) {
        // Solve in b's frame, then move back.
        Vec2 on_b_core;
        Vec2 on_a_segment;
        closest_core_segment(b, -delta - a.half, -delta + a.half, on_b_core, on_a_segment);
        on_a = on_a_segment + delta;
        on_b = on_b_core + delta;
        return;
    }
    closest_segments(-a.half, a.half, delta - b.half, delta + b.half, on_a, on_b);
}

}  // namespace

fx shape_extent(const Shape& shape, int axis) {
    const fx half = axis == 0 ? shape.half.x : shape.half.y;
    return fx_abs(half) + shape.radius;
}

fx shape_bounding_radius(const Shape& shape) { return shape.half.length() + shape.radius; }

Vec2 shape_core_closest(const Shape& shape, const Vec2& point) {
    if (is_segment(shape)) return closest_on_segment(point, -shape.half, shape.half);
    return clamp_to_box(point, shape.half);
}

fx shape_distance(const Shape& shape, const Vec2& point) {
    return fx_max(0, (point - shape_core_closest(shape, point)).length() - shape.radius);
}

ShapeContact shape_contact(const Shape& a, const Vec2& delta, const Shape& b) {
    Vec2 on_a;
    Vec2 on_b;
    closest_cores(a, delta, b, on_a, on_b);

    const fx reach = a.radius + b.radius;
    const Vec2 between = on_b - on_a;
    const std::int64_t distance_sq = between.length_sq();
    ShapeContact contact;
    if (distance_sq >= fx_sq(reach) && distance_sq > 0) return contact;

    const fx distance = fx_sqrt_q32(distance_sq);
    if (distance > 0) {
        contact.touching = true;
        contact.normal = between.normalized();
        contact.depth = reach - distance;
        return contact;
    }

    // The cores themselves overlap. Two boxes separate along the axis of
    // least overlap, which is also how a body whose center ends up inside a
    // wall leaves by the nearest face. Anything else separates along the
    // line between centers, or along +x when they are perfectly stacked so
    // the outcome stays a pure function of the inputs.
    contact.touching = true;
    if (!is_segment(a) && !is_segment(b)) {
        const fx overlap_x = a.half.x + b.half.x - fx_abs(delta.x);
        const fx overlap_y = a.half.y + b.half.y - fx_abs(delta.y);
        if (overlap_x <= overlap_y) {
            contact.normal = Vec2(delta.x >= 0 ? kFxOne : -kFxOne, 0);
            contact.depth = overlap_x + reach;
        } else {
            contact.normal = Vec2(0, delta.y >= 0 ? kFxOne : -kFxOne);
            contact.depth = overlap_y + reach;
        }
        return contact;
    }
    contact.normal = delta.length_sq() > 0 ? delta.normalized() : Vec2(kFxOne, 0);
    contact.depth = reach;
    return contact;
}

bool shape_swept_by(const Shape& shape, const Vec2& from, const Vec2& to, fx grow, std::int64_t& along_sq,
                    Vec2& on_path) {
    Vec2 on_core;
    closest_core_segment(shape, from, to, on_core, on_path);
    if ((on_path - on_core).length_sq() > fx_sq(shape.radius + grow)) return false;
    along_sq = (on_path - from).length_sq();
    return true;
}

bool shape_in_sector(const Shape& shape, const Vec2& offset, angle_t facing, angle_t arc, fx reach) {
    // The core point nearest the origin, in the origin's frame. The nearest
    // point of the surface lies the same way, `radius` closer.
    const Vec2 nearest = shape_core_closest(shape, -offset) + offset;
    const std::int64_t distance_sq = nearest.length_sq();
    if (distance_sq <= fx_sq(shape.radius)) return true;  // the origin is inside it
    if (fx_sqrt_q32(distance_sq) - shape.radius > reach) return false;

    const std::int32_t half_arc = static_cast<std::int32_t>(arc) / 2;
    if (std::abs(angle_diff(facing, angle_from_vec(nearest))) <= half_arc) return true;

    // The nearest point is outside the arc but within reach, so the shape is
    // in the sector exactly when it crosses one of the sector's edges.
    for (const int side : {-1, 1}) {
        const Vec2 edge = vec_from_angle(static_cast<angle_t>(facing + side * half_arc), reach);
        Vec2 on_core;
        Vec2 on_segment;
        closest_core_segment(shape, -offset, edge - offset, on_core, on_segment);
        if ((on_segment - on_core).length_sq() <= fx_sq(shape.radius)) return true;
    }
    return false;
}

bool point_sweeps_box(const Vec2& start, const Vec2& step, const Vec2& half, fx& t, int& axis) {
    constexpr std::int64_t kFar = std::int64_t{1} << 40;
    const fx origin[2] = {start.x, start.y};
    const fx delta[2] = {step.x, step.y};
    const fx extent[2] = {half.x, half.y};

    std::int64_t enter = -kFar;
    std::int64_t leave = kFar;
    int entered_on = 0;
    for (int a = 0; a < 2; ++a) {
        if (delta[a] == 0) {
            if (origin[a] <= -extent[a] || origin[a] >= extent[a]) return false;
            continue;
        }
        std::int64_t near_t = (static_cast<std::int64_t>(-extent[a] - origin[a]) << kFxShift) / delta[a];
        std::int64_t far_t = (static_cast<std::int64_t>(extent[a] - origin[a]) << kFxShift) / delta[a];
        if (near_t > far_t) std::swap(near_t, far_t);
        if (near_t > enter) {
            enter = near_t;
            entered_on = a;
        }
        leave = std::min(leave, far_t);
    }

    if (enter > leave || leave <= 0 || enter > kFxOne) return false;
    if (enter < 0) {
        // Started inside, e.g. an arrow loosed point-blank into a wall.
        const fx room_x = extent[0] - fx_abs(origin[0]);
        const fx room_y = extent[1] - fx_abs(origin[1]);
        entered_on = room_x <= room_y ? 0 : 1;
        enter = 0;
    }
    t = static_cast<fx>(enter);
    axis = entered_on;
    return true;
}

}  // namespace keyumi
