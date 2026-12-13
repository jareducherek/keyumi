// The one list every screen chooses from, and the one way text wraps: the
// selection skips rows that cannot be chosen and goes round where the list
// wraps, the list scrolls to keep it in sight with marks for what is above
// and below, and the pointer, a click, and the wheel do what the keys do.

#include <string>
#include <vector>

#include "list_view.hpp"
#include "test_harness.hpp"
#include "wrap.hpp"

using namespace keyumi::client;

namespace {

ListInput keys(int step, bool confirm = false) {
    ListInput input;
    input.step = step;
    input.confirm = confirm;
    return input;
}

ListInput pointer(int row, bool moved, bool clicked) {
    ListInput input;
    input.pointed = row;
    input.pointer_moved = moved;
    input.clicked = clicked;
    return input;
}

// Measures a character a unit, as a monospaced font would.
int characters(const std::string& text) { return static_cast<int>(text.size()); }

}  // namespace

KEYUMI_TEST(next_fitting_skips_and_goes_round) {
    const RowFits even = [](int index) { return index % 2 == 0; };
    CHECK_EQ(next_fitting(6, 0, 1, even), 2);
    CHECK_EQ(next_fitting(6, 4, 1, even), 0);
    CHECK_EQ(next_fitting(6, 0, -1, even), 4);
    // Without going round, the end keeps where it was.
    CHECK_EQ(next_fitting(6, 4, 1, even, false), 4);
    CHECK_EQ(next_fitting(6, 2, -1, even, false), 0);
    // Nothing else fits: where it started.
    CHECK_EQ(next_fitting(4, 1, 1, [](int index) { return index == 1; }), 1);
    CHECK_EQ(next_fitting(4, 2, 1, [](int) { return false; }), 2);
    CHECK_EQ(next_fitting(0, 3, 1, {}), 3);
}

KEYUMI_TEST(keys_step_over_disabled_rows_and_wrap) {
    ListView list;
    list.resize(4, 10);
    const RowFits enabled = [](int row) { return row != 1; };
    list.update(keys(1), enabled);
    CHECK_EQ(list.selected(), 2);
    list.update(keys(1), enabled);
    CHECK_EQ(list.selected(), 3);
    list.update(keys(1), enabled);
    CHECK_EQ(list.selected(), 0);
    list.update(keys(-1), enabled);
    CHECK_EQ(list.selected(), 3);
}

KEYUMI_TEST(a_list_that_does_not_wrap_stops_at_its_ends) {
    ListView list(ListView::Follow::Edges, false);
    list.resize(3, 10);
    list.update(keys(-1));
    CHECK_EQ(list.selected(), 0);
    list.select(2);
    list.update(keys(1));
    CHECK_EQ(list.selected(), 2);
}

KEYUMI_TEST(a_disabled_selection_moves_to_the_next_enabled_row) {
    ListView list;
    list.resize(3, 10);
    list.select(0);
    const RowFits enabled = [](int row) { return row == 2; };
    list.update(ListInput{}, enabled);
    CHECK_EQ(list.selected(), 2);
    // Selecting lands forward on the first row that can be chosen.
    list.select(0, enabled);
    CHECK_EQ(list.selected(), 2);
}

KEYUMI_TEST(confirm_picks_the_selection_but_not_a_disabled_one) {
    ListView list;
    list.resize(3, 10);
    list.select(1);
    CHECK_EQ(list.update(keys(0, true)), 1);
    CHECK_EQ(list.update(keys(0)), -1);
    CHECK_EQ(list.update(keys(0, true), [](int) { return false; }), -1);
}

KEYUMI_TEST(the_pointer_chooses_and_a_click_picks) {
    ListView list;
    list.resize(5, 10);
    // A pointer that rests over a row does not take the selection from the keys.
    list.update(pointer(3, false, false));
    CHECK_EQ(list.selected(), 0);
    list.update(pointer(3, true, false));
    CHECK_EQ(list.selected(), 3);
    CHECK_EQ(list.update(pointer(4, false, true)), 4);
    CHECK_EQ(list.selected(), 4);
    // A disabled row is passed over by the pointer too.
    CHECK_EQ(list.update(pointer(1, true, true), [](int row) { return row != 1; }), -1);
    CHECK_EQ(list.selected(), 4);
}

KEYUMI_TEST(the_wheel_steps_without_going_round) {
    ListView list;
    list.resize(4, 10);
    ListInput down;
    down.wheel = -1;
    list.update(down);
    CHECK_EQ(list.selected(), 1);
    ListInput up;
    up.wheel = 3;
    list.update(up);
    CHECK_EQ(list.selected(), 0);
}

KEYUMI_TEST(edges_scroll_just_far_enough_with_marks) {
    ListView list;
    list.resize(10, 4);
    CHECK_EQ(list.scroll(), 0);
    CHECK(!list.more_above());
    CHECK(list.more_below());
    list.select(5);
    CHECK_EQ(list.scroll(), 2);
    CHECK_EQ(list.position(5), 3);
    CHECK_EQ(list.position(1), -1);
    CHECK_EQ(list.row_at(0), 2);
    CHECK(list.more_above());
    list.select(9);
    CHECK_EQ(list.scroll(), 6);
    CHECK(!list.more_below());
    list.select(7);
    CHECK_EQ(list.scroll(), 6);
}

KEYUMI_TEST(a_pinned_row_stays_while_the_rest_scroll) {
    ListView list;
    list.resize(10, 4, 1);
    CHECK_EQ(list.scroll(), 1);
    CHECK(!list.more_above());
    list.select(6);
    CHECK_EQ(list.position(0), 0);
    CHECK_EQ(list.position(6), 3);
    CHECK_EQ(list.row_at(0), 0);
    CHECK_EQ(list.row_at(1), 4);
    CHECK(list.more_above());
    // Choosing the pinned row leaves the rest where they were.
    list.select(0);
    CHECK_EQ(list.scroll(), 4);
}

KEYUMI_TEST(middle_keeps_the_selection_centred) {
    ListView list(ListView::Follow::Middle);
    list.resize(20, 5);
    list.select(10);
    CHECK_EQ(list.scroll(), 8);
    CHECK_EQ(list.position(10), 2);
    list.select(1);
    CHECK_EQ(list.scroll(), 0);
    list.select(19);
    CHECK_EQ(list.scroll(), 15);
}

KEYUMI_TEST(a_shrinking_list_keeps_its_selection_inside) {
    ListView list;
    list.resize(8, 4);
    list.select(7);
    list.resize(3, 4);
    CHECK_EQ(list.selected(), 2);
    CHECK_EQ(list.scroll(), 0);
    CHECK_EQ(list.shown(), 3);
    list.resize(0, 4);
    CHECK_EQ(list.update(keys(1, true)), -1);
}

KEYUMI_TEST(words_wrap_at_their_spaces) {
    const std::vector<std::string> lines = wrap_words("the quick brown fox jumps", 10, characters);
    CHECK_EQ(lines.size(), std::size_t{3});
    CHECK_EQ(lines[0], std::string("the quick"));
    CHECK_EQ(lines[1], std::string("brown fox"));
    CHECK_EQ(lines[2], std::string("jumps"));
    // A word too long for any line has one to itself.
    const std::vector<std::string> long_word = wrap_words("a abcdefghijkl b", 5, characters);
    CHECK_EQ(long_word.size(), std::size_t{3});
    CHECK_EQ(long_word[1], std::string("abcdefghijkl"));
    CHECK(wrap_words("", 10, characters).empty());
}

KEYUMI_TEST(splitting_keeps_runs_of_separators) {
    const std::vector<std::string> pieces = split_text("a  b", " ");
    CHECK_EQ(pieces.size(), std::size_t{3});
    CHECK_EQ(pieces[1], std::string());
    CHECK_EQ(pack_lines(pieces, " ", 100, characters).front(), std::string("a  b"));
    CHECK_EQ(split_text("2 seats, teams, wraps", ", ").size(), std::size_t{3});
}

KEYUMI_TEST(pieces_pack_with_their_own_glue) {
    const std::vector<std::string> lines = pack_lines({"0:12", "0:30", "1:05", "1:40"}, "  ", 10, characters);
    CHECK_EQ(lines.size(), std::size_t{2});
    CHECK_EQ(lines[0], std::string("0:12  0:30"));
    CHECK_EQ(lines[1], std::string("1:05  1:40"));
}

KEYUMI_TEST_MAIN("list_view")
