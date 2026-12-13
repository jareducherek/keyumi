// Hitbox shapes.
//
// Every body, player or monster, has a shape rather than a radius. A shape is
// a convex core swept by a radius:
//
//   circle    a point grown by `radius`
//   box       an axis-aligned rectangle of half-extents `half`, its corners
//             rounded by `radius` (zero for sharp corners)
//   capsule   the segment from -half to +half grown by `radius`, so a
//             vertical capsule is (0, h) and a horizontal one is (w, 0)
//
// Treating all three as "core plus radius" means every query reduces to
// distances between a point, a segment, or a box, plus the two radii, and
// adding a shape later means adding its core and nothing else. Shapes are
// fixed in the world: a box does not turn with its owner's aim.
//
// All of it is integer arithmetic, like the rest of the simulation. Offsets
// passed in are relative to the shape's center and already wrapped by the
// caller through shortest_delta.

#pragma once

#include <cstdint>

#include "keyumi/fixed.hpp"

namespace keyumi {

enum ShapeKind : std::int32_t {
    kShapeCircle = 0,
    kShapeBox = 1,
    kShapeCapsule = 2,
};

struct Shape {
    std::int32_t kind = kShapeCircle;
    fx radius = 0;
    Vec2 half;  // box half-extents, or the capsule's half-segment

    static constexpr Shape circle(fx radius) { return Shape{kShapeCircle, radius, Vec2()}; }
    static constexpr Shape box(Vec2 half, fx rounding = 0) { return Shape{kShapeBox, rounding, half}; }
    static constexpr Shape capsule(Vec2 half, fx radius) { return Shape{kShapeCapsule, radius, half}; }
};

// How far the shape reaches from its center along x (axis 0) or y (axis 1),
// in either direction. This is what keeps a body inside a solid arena edge
// and where its feet are on a platform.
fx shape_extent(const Shape& shape, int axis);

// Radius of the smallest circle around the center that holds the shape. Used
// for broad-phase rejection, spawn clearance, and the observation's size.
fx shape_bounding_radius(const Shape& shape);

// The point of the shape's core nearest `point`.
Vec2 shape_core_closest(const Shape& shape, const Vec2& point);

// Distance from `point` to the shape's surface, zero if inside.
fx shape_distance(const Shape& shape, const Vec2& point);

struct ShapeContact {
    bool touching = false;
    Vec2 normal;   // unit, pointing from the first shape toward the second
    fx depth = 0;  // how far they overlap along `normal`
};

// Overlap between shape `a` and shape `b` whose center sits at `delta` from
// a's. Pushing `b` along `normal` by `depth`, or `a` against it, separates
// them.
ShapeContact shape_contact(const Shape& a, const Vec2& delta, const Shape& b);

// Whether a moving circle of radius `grow` travelling from `from` to `to`
// touches the shape. On a hit, `on_path` is the point of the path nearest
// the shape and `along_sq` its squared distance from `from`, which orders
// several targets the same sweep reaches.
bool shape_swept_by(const Shape& shape, const Vec2& from, const Vec2& to, fx grow, std::int64_t& along_sq,
                    Vec2& on_path);

// Whether the shape, centered at `offset` from an origin, overlaps the
// sector there facing `facing` with full angular width `arc` and radius
// `reach`. Exact for every convex shape: the shape is in the sector if its
// nearest point to the origin is, or if it crosses either edge of the
// sector.
bool shape_in_sector(const Shape& shape, const Vec2& offset, angle_t facing, angle_t arc, fx reach);

// Slab test of a moving point against a box of half-extents `half`
// centered on the origin. `start` is relative to the box center. On contact,
// `t` is the fraction of the step travelled and `axis` is 0 for an x face or
// 1 for a y face. A start already inside counts as contact at t = 0 on the
// nearest face.
bool point_sweeps_box(const Vec2& start, const Vec2& step, const Vec2& half, fx& t, int& axis);

}  // namespace keyumi
