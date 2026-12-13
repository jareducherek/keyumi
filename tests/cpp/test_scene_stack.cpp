// The stack of scenes the client moves between: a scene closed goes back to
// the one under it as it was left, overlays draw over what is under them and
// let it keep going, and a scene may close itself while it runs.

#include <memory>
#include <string>
#include <vector>

#include "scene.hpp"
#include "test_harness.hpp"

using namespace keyumi::client;

namespace {

// Writes what happens to it in a shared log, and does what it is told the
// next time it updates.
class Probe final : public Scene {
public:
    enum class Then { Nothing, PopSelf, PushOverlay, ReplaceSelf, ResetToFresh };

    Probe(std::string name, std::vector<std::string>& log, bool overlay = false)
        : name_(std::move(name)), log_(log), overlay_(overlay) {}

    [[nodiscard]] SceneKind kind() const override { return overlay_ ? SceneKind::Panel : SceneKind::Menu; }
    [[nodiscard]] bool overlay() const override { return overlay_; }
    void update() override {
        log_.push_back(name_ + " update");
        const Then then = then_;
        then_ = Then::Nothing;
        switch (then) {
            case Then::PopSelf: scenes().pop(); break;
            case Then::PushOverlay: scenes().push(std::make_unique<Probe>(name_ + "+", log_, true)); break;
            case Then::ReplaceSelf: scenes().replace(std::make_unique<Probe>(name_ + "'", log_)); break;
            case Then::ResetToFresh: scenes().reset(std::make_unique<Probe>("fresh", log_)); break;
            case Then::Nothing: break;
        }
        // Still alive here, though it may have closed itself.
        log_.push_back(name_ + " done");
    }
    void update_under() override { log_.push_back(name_ + " under"); }
    void draw() override { log_.push_back(name_ + " draw"); }
    void resumed() override { log_.push_back(name_ + " resumed"); }

    int choice = 0;
    Then then_ = Then::Nothing;

private:
    std::string name_;
    std::vector<std::string>& log_;
    bool overlay_;
};

bool contains(const std::vector<std::string>& log, const std::string& line) {
    for (const std::string& entry : log) {
        if (entry == line) return true;
    }
    return false;
}

}  // namespace

KEYUMI_TEST(popping_goes_back_to_the_scene_under_as_it_was_left) {
    std::vector<std::string> log;
    SceneStack stack;
    auto menu = std::make_unique<Probe>("menu", log);
    Probe* menu_scene = menu.get();
    stack.push(std::move(menu));
    menu_scene->choice = 3;
    stack.push(std::make_unique<Probe>("hiscores", log));
    CHECK_EQ(stack.size(), std::size_t{2});
    stack.pop();
    CHECK(stack.top() == menu_scene);
    CHECK_EQ(menu_scene->choice, 3);
    CHECK(contains(log, "menu resumed"));
}

KEYUMI_TEST(a_scene_can_close_itself_while_it_runs) {
    std::vector<std::string> log;
    SceneStack stack;
    stack.push(std::make_unique<Probe>("menu", log));
    auto panel = std::make_unique<Probe>("panel", log, true);
    panel->then_ = Probe::Then::PopSelf;
    stack.push(std::move(panel));
    CHECK(stack.update());
    // It finished its update after popping itself; it is freed only at the frame's end.
    CHECK(contains(log, "panel done"));
    CHECK_EQ(stack.size(), std::size_t{1});
    stack.collect();
    CHECK(!stack.update());
}

KEYUMI_TEST(overlays_draw_over_what_keeps_going_under_them) {
    std::vector<std::string> log;
    SceneStack stack;
    stack.push(std::make_unique<Probe>("menu", log));
    stack.push(std::make_unique<Probe>("match", log));
    stack.push(std::make_unique<Probe>("pause", log, true));
    stack.push(std::make_unique<Probe>("settings", log, true));
    CHECK(stack.base() != nullptr);
    log.clear();
    CHECK(!stack.update());
    // The match and the pause menu keep going; the menu, covered by the
    // match, does not; only the top reads the keys.
    const std::vector<std::string> updated = {"match under", "pause under", "settings update", "settings done"};
    CHECK(log == updated);
    log.clear();
    stack.draw();
    const std::vector<std::string> drawn = {"match draw", "pause draw", "settings draw"};
    CHECK(log == drawn);
}

KEYUMI_TEST(a_change_of_scene_draws_nothing) {
    std::vector<std::string> log;
    SceneStack stack;
    auto menu = std::make_unique<Probe>("menu", log);
    menu->then_ = Probe::Then::PushOverlay;
    stack.push(std::move(menu));
    CHECK(stack.update());
    CHECK_EQ(stack.size(), std::size_t{2});
    CHECK(stack.top()->overlay());
    CHECK(!stack.update());
    // A frame held without a change of scene draws nothing too, once.
    stack.skip_draw();
    CHECK(!stack.update());
}

KEYUMI_TEST(replace_and_reset_close_what_they_take_the_place_of) {
    std::vector<std::string> log;
    SceneStack stack;
    stack.push(std::make_unique<Probe>("menu", log));
    auto lobby = std::make_unique<Probe>("lobby", log);
    lobby->then_ = Probe::Then::ReplaceSelf;
    stack.push(std::move(lobby));
    CHECK(stack.update());
    CHECK_EQ(stack.size(), std::size_t{2});
    CHECK(contains(log, "lobby done"));
    // The menu under it was never on top, so it was not resumed.
    CHECK(!contains(log, "menu resumed"));
    auto match = std::make_unique<Probe>("match", log);
    match->then_ = Probe::Then::ResetToFresh;
    stack.push(std::move(match));
    CHECK(stack.update());
    CHECK_EQ(stack.size(), std::size_t{1});
    stack.collect();
}

KEYUMI_TEST(pop_to_and_find) {
    std::vector<std::string> log;
    SceneStack stack;
    stack.push(std::make_unique<Probe>("menu", log));
    Scene* menu = stack.top();
    stack.push(std::make_unique<Probe>("pause", log, true));
    CHECK(stack.find(SceneKind::Panel) == stack.top());
    CHECK(stack.find(SceneKind::Menu) == menu);
    CHECK(stack.find(SceneKind::Match) == nullptr);
    CHECK(stack.above(menu) == stack.top());
    CHECK(stack.top()->covered() == false);
    CHECK(menu->covered());
    stack.pop_to(menu);
    CHECK(stack.top() == menu);
    CHECK(stack.base() == menu);
    // Closing the last scene leaves the stack empty: the session ends.
    stack.pop();
    CHECK(stack.empty());
    CHECK(stack.base() == nullptr);
    stack.collect();
}

KEYUMI_TEST_MAIN("scene_stack")
