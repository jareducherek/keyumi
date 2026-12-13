// The screens of the game and the panels over them, as a stack: the menu at
// the bottom, a match pushed over it, the pause menu over the match, and the
// settings over the pause menu. Closing a scene pops it, and the one under it
// is on top again as it was left, its choice where it was, so nothing has to
// remember where to go back to or which row to land on.
//
// No raylib here, so the stack is tested on its own.

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace keyumi::client {

class SceneStack;

// What a scene is, for what the session asks of whatever is showing: the
// music follows a match or a replay, a guest's lobby follows the host into
// each match, the level's look depends on where it is drawn, and the
// settings are written as their panel closes.
enum class SceneKind : std::uint8_t {
    Menu, Join, Lobby, Match, Replay, Replays, Hiscores, Viewer, Maps, Settings, Panel
};

// One screen, or a panel over one. Each frame the scene on top reads the
// frame's input and moves on in update(), then whatever shows draws in
// draw(). A scene changes what is open by pushing, popping, or replacing
// scenes on its stack; a frame that does so draws nothing, so the next scene
// never sees the key that opened it.
class Scene {
public:
    Scene() = default;
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;
    virtual ~Scene() = default;

    [[nodiscard]] virtual SceneKind kind() const = 0;
    // The frame, for the scene on top.
    virtual void update() = 0;
    // The frame for a scene under overlays, which keeps going beneath them:
    // a match plays on behind its pause menu online, and the menu's
    // backdrop behind its panels.
    virtual void update_under() {}
    virtual void draw() = 0;
    // Drawn over the scene under it, rather than in its place.
    [[nodiscard]] virtual bool overlay() const { return false; }
    // An overlay that takes the whole screen over the scene's backdrop, so
    // the menu under it draws its backdrop but not its rows.
    [[nodiscard]] virtual bool covers_rows() const { return false; }
    // The scene above has closed and this one is on top again.
    virtual void resumed() {}
    // Something on screen takes keys as they are typed, a name or an
    // address, so they are not also the volume keys.
    [[nodiscard]] virtual bool takes_keys() const { return false; }
    // The interface's sounds play as the keys move through this scene; in
    // play the same keys move the player instead.
    [[nodiscard]] virtual bool menu_sounds() const { return true; }
    // The window lost the focus while this scene was on top.
    virtual void focus_lost() {}

    // The stack this scene is on, for opening and closing scenes.
    [[nodiscard]] SceneStack& scenes() const { return *stack_; }
    // Whether another scene is over this one.
    [[nodiscard]] bool covered() const;

private:
    friend class SceneStack;
    SceneStack* stack_ = nullptr;
};

class SceneStack {
public:
    SceneStack() = default;
    SceneStack(const SceneStack&) = delete;
    SceneStack& operator=(const SceneStack&) = delete;

    // Opens `scene` over the rest.
    void push(std::unique_ptr<Scene> scene);
    // Closes the scene on top; the one under it, as it was left, is on top
    // again. The closed scene lives to the end of the frame, since it may be
    // the one calling.
    void pop();
    // Closes scenes from the top while `keep` is not on top: back to it.
    void pop_to(const Scene* keep);
    // Closes the scene on top and opens `scene` in its place.
    void replace(std::unique_ptr<Scene> scene);
    // Closes every scene and opens `scene` alone.
    void reset(std::unique_ptr<Scene> scene);

    // One frame's update: the scenes under overlays keep going, bottom up,
    // then the scene on top reads the input. True when the scenes changed,
    // when the frame should draw nothing.
    bool update();
    // Draws whatever shows: the scene on top and those under it down to the
    // first that is not an overlay.
    void draw() const;
    // This frame draws nothing, though no scene opened or closed: the match
    // changed hands under the scene on top.
    void skip_draw() { skip_draw_ = true; }
    // Frees the scenes closed during the frame.
    void collect() { closed_.clear(); }

    [[nodiscard]] bool empty() const { return scenes_.empty(); }
    [[nodiscard]] std::size_t size() const { return scenes_.size(); }
    [[nodiscard]] Scene* top() const { return scenes_.empty() ? nullptr : scenes_.back().get(); }
    // The scene that fills the screen: the top one, or the first under the
    // overlays on top.
    [[nodiscard]] Scene* base() const;
    // The scene directly over `scene`, or null.
    [[nodiscard]] Scene* above(const Scene* scene) const;
    // The nearest scene of `kind` from the top, or null.
    [[nodiscard]] Scene* find(SceneKind kind) const;
    // Counts up with every push and pop, so a caller can tell the scenes changed.
    [[nodiscard]] std::uint64_t changes() const { return changes_; }

private:
    std::vector<std::unique_ptr<Scene>> scenes_;
    std::vector<std::unique_ptr<Scene>> closed_;
    std::uint64_t changes_ = 0;
    bool skip_draw_ = false;
};

}  // namespace keyumi::client
