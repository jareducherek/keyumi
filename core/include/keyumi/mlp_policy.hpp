// Inference for exported policies, with no dependencies.
//
// Policies here are a few dense layers over a ~500-float observation, which is
// small enough that a hand-written forward pass is both shorter and faster to
// start up than linking an inference runtime. If policies ever grow into
// something with convolutions or recurrence, this is the seam where ONNX
// Runtime would slot in behind IPolicy.
//
// The file format is written by python/keyumi/export.py, which documents the
// layout.

#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "keyumi/observation.hpp"
#include "keyumi/policy.hpp"

namespace keyumi {

class MlpPolicy final : public IPolicy {
public:
    enum class Activation : std::uint32_t {
        Tanh = 0,
        Relu = 1,
        None = 2,
    };

    // Returns false and fills `error` rather than throwing, so the client can
    // report a bad path and keep running.
    bool load(const std::string& path, std::string& error);

    [[nodiscard]] bool loaded() const { return !layers_.empty(); }

    PlayerInput act(const GameState& state, const GameConfig& config, int seat) override;
    void reset(std::uint64_t seed) override;
    [[nodiscard]] const char* name() const override { return name_.c_str(); }

    // Zero, the default, plays the argmax of every action component. Above
    // zero, each component is sampled from softmax(logits / temperature)
    // using a generator seeded by reset(), which makes a policy weaker in a
    // controlled and reproducible way. The difficulty ladder uses this to
    // fill gaps between checkpoints.
    void set_temperature(float temperature) { temperature_ = temperature > 0.0f ? temperature : 0.0f; }
    [[nodiscard]] float temperature() const { return temperature_; }

    // Exposed for tests: runs the network over a raw observation and returns
    // the concatenated logits.
    [[nodiscard]] const std::vector<float>& forward(const float* input) const;

    // ---- Batched inference, for rating a policy over many matches --------
    //
    // A single forward pass streams every weight through the cache once per
    // observation. A tile of observations shares each weight load, which is
    // where the batched path's speed comes from. Each output still starts at
    // its bias and adds its terms in input order, so every row's logits are
    // bit-identical to forward() on that row.

    static constexpr std::size_t kBatchTile = 16;

    // Working memory for forward_batch, one per thread; it grows on first use.
    struct BatchScratch {
        std::vector<float> a;
        std::vector<float> b;
    };

    [[nodiscard]] std::size_t logit_count() const { return layers_.empty() ? 0 : layers_.back().outputs; }

    // Runs `count` observations stored back to back and writes `count` rows of
    // logit_count() logits. Const and free of shared state, so threads may
    // call it on one policy at once, each with its own scratch.
    void forward_batch(const float* inputs, std::size_t count, float* logits, BatchScratch& scratch) const;

    // The action act() would take for these logits, with `temperature` and
    // `rng` standing in for the policy's own, so each match can keep its own
    // generator while sharing one copy of the weights.
    static void choose(const float* logits, float temperature, Rng& rng, std::int32_t* action);

    // The generator reset(seed) would give this policy.
    [[nodiscard]] static Rng seeded_rng(std::uint64_t seed);

private:
    struct Layer {
        std::uint32_t inputs = 0;
        std::uint32_t outputs = 0;
        Activation activation = Activation::None;
        // Stored transposed, inputs x outputs, so the forward pass walks
        // memory in order. Each output still sums its terms in input order,
        // which keeps the result bit-identical to the row-major file layout.
        std::vector<float> weights;
        std::vector<float> bias;
    };

    static std::size_t pick(const float* logits, std::size_t size, float temperature, Rng& rng);

    std::vector<Layer> layers_;
    std::string name_ = "mlp";
    float temperature_ = 0.0f;
    Rng rng_;

    // Reused across calls so stepping a match allocates nothing.
    std::vector<float> observation_ = std::vector<float>(kObservationSize, 0.0f);
    mutable std::vector<float> scratch_a_;
    mutable std::vector<float> scratch_b_;
};

}  // namespace keyumi
