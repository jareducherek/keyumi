// The networks training plays during rollouts, run in C++.
//
// A rollout steps a few hundred matches a tick, and each tick the learner and
// every frozen snapshot in the opponent pool play their rows. Through torch
// that is a dozen small forward passes, each paying a fixed cost per call and
// a scalar tanh per element, which together cost more than the simulation.
// Here every row of every network runs in one call on one pool, and tanh is a
// rational approximation within a few ulp that vectorizes.
//
// This is training's inference only. The client and the bot ladder play
// exported policies through MlpPolicy, whose results are held bit for bit.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "keyumi/worker_pool.hpp"

namespace keyumi {

class RolloutNets {
public:
    enum class Activation : std::uint8_t { None, Tanh, Relu };

    // One dense layer as torch stores it: `weight` is outputs x inputs, row major.
    struct LayerSpec {
        const float* weight = nullptr;
        const float* bias = nullptr;
        std::size_t inputs = 0;
        std::size_t outputs = 0;
        Activation activation = Activation::None;
    };

    // `threads` counts the caller.
    explicit RolloutNets(int threads);

    [[nodiscard]] int threads() const { return pool_.threads(); }

    // Stores a chain of layers in `slot`, replacing what was there. Throws
    // std::invalid_argument when consecutive layers do not fit together.
    void set(std::size_t slot, const std::vector<LayerSpec>& layers);
    void clear(std::size_t slot);
    [[nodiscard]] bool has(std::size_t slot) const { return slot < nets_.size() && !nets_[slot].layers.empty(); }
    [[nodiscard]] std::size_t inputs(std::size_t slot) const;
    [[nodiscard]] std::size_t outputs(std::size_t slot) const;

    // For each of `rows` observations, runs the network in slot slots[row]
    // and samples every action component from the softmax of its slice of
    // the logits by inverse CDF against draws[row][component]: the option
    // whose cumulative probability first reaches the draw, as
    // keyumi.policy.CategoricalSampler picks. Writes the actions and the
    // summed log-probability of each row's choice; with `value_slot` set,
    // also runs that network and writes its first output to `values`.
    void act(const std::int64_t* slots, std::size_t rows, const float* observations, const float* draws,
             std::int64_t value_slot, std::int64_t* actions, float* log_probs, float* values);

private:
    struct Layer {
        // inputs x padded outputs, so a row of outputs is contiguous; the
        // padding is zeros, and so are the rows for a padded input.
        std::vector<float> weights;
        std::vector<float> bias;
        std::size_t inputs = 0;
        std::size_t outputs = 0;
        std::size_t padded = 0;
        Activation activation = Activation::None;
    };
    struct Net {
        std::vector<Layer> layers;
        std::size_t widest = 0;
    };

    // Runs `net` over `rows` observations gathered into `input`, leaving the
    // output rows, `padded` wide, in one of the two buffers; returns it.
    const float* forward(const Net& net, const float* input, std::size_t rows, std::vector<float>& a,
                         std::vector<float>& b) const;

    std::vector<Net> nets_;
    WorkerPool pool_;
};

}  // namespace keyumi
