// Hitbox geometry: every shape is a core (point, segment, or box) grown by a
// radius, and every query reduces to distances between cores.

#include <cstdint>

#include "keyumi/config.hpp"
#include "keyumi/shape.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

Vec2 v(double x, double y) { return Vec2(fx_from_double(x), fx_from_double(y)); }
fx f(double value) { return fx_from_double(value); }

}  // namespace

KEYUMI_TEST(extents_and_bounds_follow_the_core) {
    const Shape circle = Shape::circle(f(0.5));
    const Shape box = Shape::box(v(0.7, 0.3), f(0.1));
    const Shape capsule = Shape::capsule(v(0.0, 0.4), f(0.3));

    CHECK_EQ(shape_extent(circle, 0), f(0.5));
    CHECK_NEAR(shape_extent(box, 0), f(0.8), 2);
    CHECK_NEAR(shape_extent(box, 1), f(0.4), 2);
    CHECK_EQ(shape_extent(capsule, 0), f(0.3));
    CHECK_NEAR(shape_extent(capsule, 1), f(0.7), 2);
    CHECK_NEAR(shape_bounding_radius(capsule), f(0.7), 4);
    CHECK_NEAR(shape_bounding_radius(box), f(0.7616 + 0.1), 32);
}

KEYUMI_TEST(two_circles_touch_exactly_as_two_radii) {
    const Shape a = Shape::circle(f(0.5));
    const Shape b = Shape::circle(f(0.25));
    const ShapeContact close = shape_contact(a, v(0.6, 0.0), b);
    CHECK(close.touching);
    CHECK_NEAR(close.depth, f(0.15), 4);
    CHECK_EQ(close.normal.x, kFxOne);
    CHECK_EQ(close.normal.y, 0);
    CHECK(!shape_contact(a, v(0.8, 0.0), b).touching);

    // Stacked exactly: separate along +x, so the outcome is still a pure
    // function of the inputs.
    const ShapeContact stacked = shape_contact(a, Vec2(), b);
    CHECK(stacked.touching);
    CHECK_EQ(stacked.normal.x, kFxOne);
    CHECK_EQ(stacked.depth, f(0.75));
}

KEYUMI_TEST(overlapping_boxes_separate_along_the_shallower_axis) {
    const Shape a = Shape::box(v(1.0, 1.0));
    const Shape b = Shape::box(v(0.5, 0.5));
    // Overlapping by 0.2 in x and 1.3 in y: x is the way out.
    const ShapeContact contact = shape_contact(a, v(1.3, 0.2), b);
    CHECK(contact.touching);
    CHECK_EQ(contact.normal.x, kFxOne);
    CHECK_EQ(contact.normal.y, 0);
    CHECK_NEAR(contact.depth, f(0.2), 2);
    CHECK(!shape_contact(a, v(1.6, 0.0), b).touching);
}

KEYUMI_TEST(a_rounded_corner_is_round) {
    // A box with rounded corners does not touch a point diagonally off its
    // core corner by less than the square corner would, only by less than
    // the radius.
    const Shape box = Shape::box(v(1.0, 1.0), f(0.3));
    const Shape point = Shape::circle(0);
    CHECK(!shape_contact(box, v(1.25, 1.25), point).touching);  // 0.35 from the core corner
    CHECK(shape_contact(box, v(1.2, 1.2), point).touching);     // 0.28 from it
    CHECK(shape_contact(box, v(1.29, 0.0), point).touching);    // straight off a face
}

KEYUMI_TEST(a_capsule_standing_on_a_box_is_pushed_straight_up) {
    const Shape capsule = Shape::capsule(v(0.0, 0.4), f(0.3));
    const Shape floor = Shape::box(v(3.0, 0.5));
    // Capsule center 1.15 above the floor's center: its bottom, 0.7 below
    // that, sits 0.05 inside the floor's top face.
    const ShapeContact contact = shape_contact(capsule, v(0.2, -1.15), floor);
    CHECK(contact.touching);
    CHECK_EQ(contact.normal.x, 0);
    CHECK_EQ(contact.normal.y, -kFxOne);  // the floor is below
    CHECK_NEAR(contact.depth, f(0.05), 8);
}

KEYUMI_TEST(two_crossing_capsules_find_their_closest_points) {
    const Shape across = Shape::capsule(v(1.0, 0.0), f(0.2));
    const Shape upright = Shape::capsule(v(0.0, 1.0), f(0.2));
    // Upright one is beside the end of the horizontal one, 0.5 clear of it.
    CHECK(!shape_contact(across, v(1.9, 0.0), upright).touching);
    const ShapeContact near = shape_contact(across, v(1.3, 0.0), upright);
    CHECK(near.touching);
    CHECK_NEAR(near.depth, f(0.1), 8);
    CHECK_EQ(near.normal.x, kFxOne);
}

KEYUMI_TEST(distance_measures_to_the_surface) {
    const Shape box = Shape::box(v(1.0, 0.5));
    CHECK_EQ(shape_distance(box, v(3.0, 0.0)), f(2.0));
    CHECK_EQ(shape_distance(box, v(0.2, 0.1)), 0);
    const Shape capsule = Shape::capsule(v(0.0, 1.0), f(0.5));
    CHECK_NEAR(shape_distance(capsule, v(2.0, 0.5)), f(1.5), 4);
    CHECK_NEAR(shape_distance(capsule, v(0.0, 3.0)), f(1.5), 4);
}

KEYUMI_TEST(a_sweep_finds_a_box_it_passes_through_and_misses_one_it_passes) {
    const Shape box = Shape::box(v(0.5, 0.5));
    std::int64_t along = 0;
    Vec2 at;
    CHECK(shape_swept_by(box, v(-5.0, 0.2), v(5.0, 0.2), f(0.1), along, at));
    // It enters at the near face, 4.5 units in.
    CHECK_NEAR(fx_sqrt_q32(along), f(4.5), 64);
    CHECK(!shape_swept_by(box, v(-5.0, 0.7), v(5.0, 0.7), f(0.1), along, at));
    // Grazing a corner is still a hit when the sweep's own radius reaches.
    CHECK(shape_swept_by(box, v(-5.0, 0.65), v(5.0, 0.65), f(0.2), along, at));
}

KEYUMI_TEST(a_sector_reaches_the_nearest_part_of_a_body) {
    const Shape box = Shape::box(v(1.0, 0.3));
    const angle_t right = 0;
    const angle_t arc = deg(60.0);

    // Center well inside the arc and in reach.
    CHECK(shape_in_sector(box, v(1.5, 0.0), right, arc, f(1.0)));
    // A long box whose center is behind the arc's edge but whose end pokes
    // into it: the nearest part counts, not the center.
    CHECK(shape_in_sector(box, v(1.0, 1.2), right, arc, f(2.0)));
    // Directly behind, or past the reach.
    CHECK(!shape_in_sector(box, v(-2.0, 0.0), right, arc, f(1.5)));
    CHECK(!shape_in_sector(box, v(3.5, 0.0), right, arc, f(2.0)));
    // A body on top of the origin is always in.
    CHECK(shape_in_sector(box, v(0.2, 0.0), kAngleHalf, arc, f(0.1)));
}

KEYUMI_TEST(a_sector_matches_the_old_circle_rule_for_circles) {
    // For a circle the nearest point lies toward its center, so the arc test
    // agrees with "center within reach plus radius, and within the arc" away
    // from the edges.
    const Shape circle = Shape::circle(f(0.45));
    const angle_t arc = deg(100.0);
    CHECK(shape_in_sector(circle, v(1.0, 0.0), 0, arc, f(1.9)));
    CHECK(shape_in_sector(circle, v(2.3, 0.0), 0, arc, f(1.9)));
    CHECK(!shape_in_sector(circle, v(2.4, 0.0), 0, arc, f(1.9)));
    CHECK(!shape_in_sector(circle, v(0.0, 1.0), 0, arc, f(1.9)));  // 90 degrees off a 50-degree half arc
}

KEYUMI_TEST_MAIN("shapes")
