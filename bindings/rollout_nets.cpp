#include "rollout_nets.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <string>

#include "keyumi/observation.hpp"

namespace keyumi {
namespace {

// Outputs held in registers per block, and rows sharing each weight load.
constexpr std::size_t kLanes = 16;
constexpr std::size_t kRowBlock = 4;
// Rows of one network per hand-out to a thread.
constexpr std::size_t kTile = 16;

constexpr std::size_t kLogitCount = [] {
    std::size_t total = 0;
    for (const std::int32_t size : kActionSizes) total += static_cast<std::size_t>(size);
    return total;
}();
constexpr std::size_t kWidestComponent = [] {
    std::int32_t widest = 0;
    for (const std::int32_t size : kActionSizes) widest = std::max(widest, size);
    return static_cast<std::size_t>(widest);
}();

std::size_t padded_width(std::size_t width) { return (width + kLanes - 1) / kLanes * kLanes; }

// Eigen's rational approximation of tanh for floats, within 4e-7 of the true
// value everywhere; unlike std::tanh it vectorizes.
inline float tanh_approx(float x) {
    constexpr float kClamp = 7.90531110763549805f;
    x = std::min(std::max(x, -kClamp), kClamp);
    const float x2 = x * x;
    float p = -2.76076847742355e-16f;
    p = p * x2 + 2.00018790482477e-13f;
    p = p * x2 - 8.60467152213735e-11f;
    p = p * x2 + 5.12229709037114e-08f;
    p = p * x2 + 1.48572235717979e-05f;
    p = p * x2 + 6.37261928875436e-04f;
    p = p * x2 + 4.89352455891786e-03f;
    float q = 1.19825839466702e-06f;
    q = q * x2 + 1.18534705686654e-04f;
    q = q * x2 + 2.26843463243900e-03f;
    q = q * x2 + 4.89352518554385e-03f;
    return x * p / q;
}

// `Rows` rows of `padded` outputs, columns [out, out + kLanes).
template <std::size_t Rows>
void block(const float* input, std::size_t inputs, const float* weights, const float* bias, std::size_t padded,
           std::size_t out, float* output) {
    float acc[Rows][kLanes];
    for (std::size_t r = 0; r < Rows; ++r) {
        for (std::size_t o = 0; o < kLanes; ++o) acc[r][o] = bias[out + o];
    }
    for (std::size_t in = 0; in < inputs; ++in) {
        const float* column = weights + in * padded + out;
        for (std::size_t r = 0; r < Rows; ++r) {
            const float value = input[r * inputs + in];
            for (std::size_t o = 0; o < kLanes; ++o) acc[r][o] += column[o] * value;
        }
    }
    for (std::size_t r = 0; r < Rows; ++r) {
        for (std::size_t o = 0; o < kLanes; ++o) output[r * padded + out + o] = acc[r][o];
    }
}

// Samples every component of one row's logits; returns the summed log-probability.
float sample(const float* logits, const float* draws, std::int64_t* actions) {
    float total = 0.0f;
    std::size_t offset = 0;
    for (int component = 0; component < kActionComponents; ++component) {
        const auto size = static_cast<std::size_t>(kActionSizes[component]);
        const float* slice = logits + offset;
        float top = slice[0];
        for (std::size_t option = 1; option < size; ++option) top = std::max(top, slice[option]);
        std::array<float, kWidestComponent> weights{};
        float sum = 0.0f;
        for (std::size_t option = 0; option < size; ++option) {
            weights[option] = std::exp(slice[option] - top);
            sum += weights[option];
        }
        const float draw = draws[component];
        float cumulative = 0.0f;
        std::size_t chosen = 0;
        for (std::size_t option = 0; option < size; ++option) {
            cumulative += weights[option] / sum;
            if (cumulative < draw) ++chosen;
        }
        // Rounding can leave the last cumulative value just under a draw.
        chosen = std::min(chosen, size - 1);
        actions[component] = static_cast<std::int64_t>(chosen);
        total += slice[chosen] - top - std::log(sum);
        offset += size;
    }
    return total;
}

}  // namespace

RolloutNets::RolloutNets(int threads) : pool_(threads) {}

void RolloutNets::set(std::size_t slot, const std::vector<LayerSpec>& layers) {
    if (layers.empty()) throw std::invalid_argument("a network needs at least one layer");
    Net net;
    std::size_t inputs = layers.front().inputs;
    for (std::size_t index = 0; index < layers.size(); ++index) {
        const LayerSpec& spec = layers[index];
        if (index > 0 && spec.inputs != layers[index - 1].outputs) {
            throw std::invalid_argument("layer " + std::to_string(index) + " takes " + std::to_string(spec.inputs) +
                                        " inputs but the layer before gives " +
                                        std::to_string(layers[index - 1].outputs));
        }
        Layer layer;
        layer.inputs = inputs;
        layer.outputs = spec.outputs;
        layer.padded = padded_width(spec.outputs);
        layer.activation = spec.activation;
        layer.weights.assign(layer.inputs * layer.padded, 0.0f);
        layer.bias.assign(layer.padded, 0.0f);
        for (std::size_t out = 0; out < spec.outputs; ++out) {
            for (std::size_t in = 0; in < spec.inputs; ++in) {
                layer.weights[in * layer.padded + out] = spec.weight[out * spec.inputs + in];
            }
            layer.bias[out] = spec.bias[out];
        }
        net.widest = std::max(net.widest, layer.padded);
        inputs = layer.padded;
        net.layers.push_back(std::move(layer));
    }
    if (slot >= nets_.size()) nets_.resize(slot + 1);
    nets_[slot] = std::move(net);
}

void RolloutNets::clear(std::size_t slot) {
    if (slot < nets_.size()) nets_[slot] = Net{};
}

std::size_t RolloutNets::inputs(std::size_t slot) const {
    return has(slot) ? nets_[slot].layers.front().inputs : 0;
}

std::size_t RolloutNets::outputs(std::size_t slot) const {
    return has(slot) ? nets_[slot].layers.back().outputs : 0;
}

const float* RolloutNets::forward(const Net& net, const float* input, std::size_t rows, std::vector<float>& a,
                                  std::vector<float>& b) const {
    const float* source = input;
    float* front = a.data();
    float* back = b.data();
    for (const Layer& layer : net.layers) {
        const std::size_t padded = layer.padded;
        std::size_t row = 0;
        for (; row + kRowBlock <= rows; row += kRowBlock) {
            for (std::size_t out = 0; out < padded; out += kLanes) {
                block<kRowBlock>(source + row * layer.inputs, layer.inputs, layer.weights.data(), layer.bias.data(),
                                 padded, out, back + row * padded);
            }
        }
        for (; row < rows; ++row) {
            for (std::size_t out = 0; out < padded; out += kLanes) {
                block<1>(source + row * layer.inputs, layer.inputs, layer.weights.data(), layer.bias.data(), padded,
                         out, back + row * padded);
            }
        }
        const std::size_t total = rows * padded;
        switch (layer.activation) {
            case Activation::Tanh:
                for (std::size_t i = 0; i < total; ++i) back[i] = tanh_approx(back[i]);
                break;
            case Activation::Relu:
                for (std::size_t i = 0; i < total; ++i) back[i] = std::max(back[i], 0.0f);
                break;
            case Activation::None: break;
        }
        source = back;
        std::swap(front, back);
    }
    return source;
}

void RolloutNets::act(const std::int64_t* slots, std::size_t rows, const float* observations, const float* draws,
                      std::int64_t value_slot, std::int64_t* actions, float* log_probs, float* values) {
    const auto width = static_cast<std::size_t>(kObservationSize);
    std::size_t widest = 0;
    const auto check = [&](std::int64_t slot, std::size_t outputs) {
        if (slot < 0 || !has(static_cast<std::size_t>(slot))) {
            throw std::invalid_argument("no network in slot " + std::to_string(slot));
        }
        const Net& net = nets_[static_cast<std::size_t>(slot)];
        if (net.layers.front().inputs != width) throw std::invalid_argument("a network does not take observations");
        if (outputs != 0 && net.layers.back().outputs != outputs) {
            throw std::invalid_argument("network in slot " + std::to_string(slot) + " emits " +
                                        std::to_string(net.layers.back().outputs) + " values, expected " +
                                        std::to_string(outputs));
        }
        widest = std::max(widest, net.widest);
    };

    // Rows ordered by network, then cut into tiles of one network each.
    std::vector<std::size_t> counts;
    for (std::size_t row = 0; row < rows; ++row) {
        const std::int64_t slot = slots[row];
        if (slot < 0) throw std::invalid_argument("negative network slot");
        if (static_cast<std::size_t>(slot) >= counts.size()) counts.resize(static_cast<std::size_t>(slot) + 1, 0);
        ++counts[static_cast<std::size_t>(slot)];
    }
    std::vector<std::size_t> starts(counts.size() + 1, 0);
    for (std::size_t slot = 0; slot < counts.size(); ++slot) {
        if (counts[slot] != 0) check(static_cast<std::int64_t>(slot), kLogitCount);
        starts[slot + 1] = starts[slot] + counts[slot];
    }
    if (value_slot >= 0) check(value_slot, 0);
    std::vector<std::size_t> order(rows);
    {
        std::vector<std::size_t> next(starts.begin(), starts.end() - 1);
        for (std::size_t row = 0; row < rows; ++row) order[next[static_cast<std::size_t>(slots[row])]++] = row;
    }
    std::vector<std::size_t> tiles;
    for (std::size_t slot = 0; slot < counts.size(); ++slot) {
        for (std::size_t begin = starts[slot]; begin < starts[slot + 1]; begin += kTile) tiles.push_back(begin);
    }
    tiles.push_back(rows);

    pool_.parallel_for(tiles.size() - 1, 1, [&](std::size_t first, std::size_t last) {
        thread_local std::vector<float> gathered;
        thread_local std::vector<float> a;
        thread_local std::vector<float> b;
        gathered.resize(kTile * width);
        a.resize(kTile * widest);
        b.resize(kTile * widest);
        for (std::size_t tile = first; tile < last; ++tile) {
            const std::size_t begin = tiles[tile];
            const std::size_t count = tiles[tile + 1] - begin;
            const std::int64_t slot = slots[order[begin]];
            for (std::size_t i = 0; i < count; ++i) {
                std::copy_n(observations + order[begin + i] * width, width, gathered.data() + i * width);
            }

            const Net& net = nets_[static_cast<std::size_t>(slot)];
            const float* logits = forward(net, gathered.data(), count, a, b);
            const std::size_t stride = net.layers.back().padded;
            for (std::size_t i = 0; i < count; ++i) {
                const std::size_t row = order[begin + i];
                log_probs[row] = sample(logits + i * stride, draws + row * kActionComponents,
                                        actions + row * kActionComponents);
            }
            if (value_slot >= 0) {
                const Net& critic = nets_[static_cast<std::size_t>(value_slot)];
                const float* outputs = forward(critic, gathered.data(), count, a, b);
                const std::size_t value_stride = critic.layers.back().padded;
                for (std::size_t i = 0; i < count; ++i) values[order[begin + i]] = outputs[i * value_stride];
            }
        }
    });
}

}  // namespace keyumi
