#include "scene.hpp"

namespace keyumi::client {

bool Scene::covered() const { return stack_ != nullptr && stack_->top() != this; }

void SceneStack::push(std::unique_ptr<Scene> scene) {
    if (!scene) return;
    scene->stack_ = this;
    scenes_.push_back(std::move(scene));
    ++changes_;
}

void SceneStack::pop() {
    if (scenes_.empty()) return;
    closed_.push_back(std::move(scenes_.back()));
    scenes_.pop_back();
    ++changes_;
    if (!scenes_.empty()) scenes_.back()->resumed();
}

void SceneStack::pop_to(const Scene* keep) {
    while (!scenes_.empty() && scenes_.back().get() != keep) pop();
}

void SceneStack::replace(std::unique_ptr<Scene> scene) {
    if (!scenes_.empty()) {
        closed_.push_back(std::move(scenes_.back()));
        scenes_.pop_back();
    }
    push(std::move(scene));
}

void SceneStack::reset(std::unique_ptr<Scene> scene) {
    while (!scenes_.empty()) {
        closed_.push_back(std::move(scenes_.back()));
        scenes_.pop_back();
    }
    push(std::move(scene));
}

bool SceneStack::update() {
    skip_draw_ = false;
    if (scenes_.empty()) return false;
    const std::uint64_t before = changes_;
    // What shows under the top: the base and the overlays over it.
    std::size_t first = scenes_.size() - 1;
    while (first > 0 && scenes_[first]->overlay()) --first;
    for (std::size_t index = first; index + 1 < scenes_.size(); ++index) {
        scenes_[index]->update_under();
        if (changes_ != before) return true;
    }
    scenes_.back()->update();
    return changes_ != before || skip_draw_;
}

void SceneStack::draw() const {
    const Scene* bottom = base();
    bool drawing = false;
    for (const auto& scene : scenes_) {
        drawing = drawing || scene.get() == bottom;
        if (drawing) scene->draw();
    }
}

Scene* SceneStack::base() const {
    for (auto scene = scenes_.rbegin(); scene != scenes_.rend(); ++scene) {
        if (!(*scene)->overlay()) return scene->get();
    }
    return scenes_.empty() ? nullptr : scenes_.front().get();
}

Scene* SceneStack::above(const Scene* scene) const {
    for (std::size_t index = 0; index + 1 < scenes_.size(); ++index) {
        if (scenes_[index].get() == scene) return scenes_[index + 1].get();
    }
    return nullptr;
}

Scene* SceneStack::find(SceneKind kind) const {
    for (auto scene = scenes_.rbegin(); scene != scenes_.rend(); ++scene) {
        if ((*scene)->kind() == kind) return scene->get();
    }
    return nullptr;
}

}  // namespace keyumi::client
