#include "keyumi/mlp_policy.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

namespace keyumi {
namespace {

constexpr char kMagic[4] = {'K', 'M', 'L', 'P'};
// Version 2 is the N-player observation with monsters and wall rays, and the
// six-component action with jump. Version 1 files are rejected by version
// before their sizes are even read.
constexpr std::uint32_t kSupportedVersion = 2;

// Far past any policy trained here (three layers of at most 256), and small
// enough that a damaged header cannot ask for more memory than the file
// could ever hold.
constexpr std::uint32_t kMaxLayers = 16;
constexpr std::uint32_t kMaxWidth = 4096;

bool read_exact(std::FILE* file, void* destination, std::size_t bytes) {
    return std::fread(destination, 1, bytes, file) == bytes;
}

bool read_u32(std::FILE* file, std::uint32_t& value) { return read_exact(file, &value, sizeof(value)); }

// The batched kernel works on blocks of rows by outputs held in registers
// across the whole input loop. Each output still starts at its bias and adds
// its terms in input order, which is what keeps it bit-identical to forward().
constexpr std::size_t kRowBlock = 4;
constexpr std::size_t kOutBlock = 16;

struct LayerView {
    const float* weights;  // inputs x outputs
    const float* bias;
    std::size_t inputs;
    std::size_t outputs;
};

void accumulate_block(const LayerView& layer, const float* source, std::size_t row, std::size_t out, float* sums) {
    float acc[kRowBlock][kOutBlock];
    for (std::size_t r = 0; r < kRowBlock; ++r) {
        for (std::size_t o = 0; o < kOutBlock; ++o) acc[r][o] = layer.bias[out + o];
    }
    const float* inputs = source + row * layer.inputs;
    for (std::size_t in = 0; in < layer.inputs; ++in) {
        const float* weights = layer.weights + in * layer.outputs + out;
        for (std::size_t r = 0; r < kRowBlock; ++r) {
            const float value = inputs[r * layer.inputs + in];
            for (std::size_t o = 0; o < kOutBlock; ++o) acc[r][o] += weights[o] * value;
        }
    }
    for (std::size_t r = 0; r < kRowBlock; ++r) {
        for (std::size_t o = 0; o < kOutBlock; ++o) sums[(row + r) * layer.outputs + out + o] = acc[r][o];
    }
}

// The same arithmetic for the ragged blocks at the edges.
void accumulate_edge(const LayerView& layer, const float* source, std::size_t row, std::size_t rows,
                     std::size_t out, std::size_t outs, float* sums) {
    for (std::size_t r = 0; r < rows; ++r) {
        float* target = sums + (row + r) * layer.outputs + out;
        const float* inputs = source + (row + r) * layer.inputs;
        for (std::size_t o = 0; o < outs; ++o) target[o] = layer.bias[out + o];
        for (std::size_t in = 0; in < layer.inputs; ++in) {
            const float* weights = layer.weights + in * layer.outputs + out;
            const float value = inputs[in];
            for (std::size_t o = 0; o < outs; ++o) target[o] += weights[o] * value;
        }
    }
}

}  // namespace

bool MlpPolicy::load(const std::string& path, std::string& error) {
    layers_.clear();

    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        error = "cannot open " + path;
        return false;
    }
    struct Closer {
        std::FILE* handle;
        ~Closer() { std::fclose(handle); }
    } closer{file};

    // Its size, for checking what the header claims before allocating any of it.
    long file_size = -1;
    if (std::fseek(file, 0, SEEK_END) == 0) file_size = std::ftell(file);
    if (file_size < 0 || std::fseek(file, 0, SEEK_SET) != 0) {
        error = "cannot read " + path;
        return false;
    }

    char magic[4] = {};
    if (!read_exact(file, magic, sizeof(magic)) || std::memcmp(magic, kMagic, sizeof(magic)) != 0) {
        error = path + " is not a .kmlp file";
        return false;
    }

    std::uint32_t version = 0;
    std::uint32_t input_dim = 0;
    std::uint32_t layer_count = 0;
    std::uint32_t action_count = 0;
    if (!read_u32(file, version) || !read_u32(file, input_dim) || !read_u32(file, layer_count) ||
        !read_u32(file, action_count)) {
        error = "truncated header";
        return false;
    }

    if (version != kSupportedVersion) {
        error = "unsupported .kmlp version " + std::to_string(version) + " (this build reads version " +
                std::to_string(kSupportedVersion) + "; retrain or re-export the policy)";
        return false;
    }
    // A policy trained against a different observation layout would produce
    // confident nonsense rather than failing, so check rather than trust.
    if (input_dim != static_cast<std::uint32_t>(kObservationSize)) {
        error = "weights expect " + std::to_string(input_dim) + " inputs but this build encodes " +
                std::to_string(kObservationSize);
        return false;
    }
    if (action_count != static_cast<std::uint32_t>(kActionComponents)) {
        error = "weights expect " + std::to_string(action_count) + " action components but this build has " +
                std::to_string(kActionComponents);
        return false;
    }
    if (layer_count == 0) {
        error = "no layers";
        return false;
    }
    if (layer_count > kMaxLayers) {
        error = std::to_string(layer_count) + " layers, more than the " + std::to_string(kMaxLayers) +
                " a policy may have";
        return false;
    }

    for (std::uint32_t i = 0; i < action_count; ++i) {
        std::uint32_t size = 0;
        if (!read_u32(file, size)) {
            error = "truncated action sizes";
            return false;
        }
        if (size != static_cast<std::uint32_t>(kActionSizes[i])) {
            error = "action component " + std::to_string(i) + " has size " + std::to_string(size) +
                    " but this build expects " + std::to_string(kActionSizes[i]);
            return false;
        }
    }

    std::vector<std::uint32_t> widths(layer_count);
    std::vector<std::uint32_t> activations(layer_count);
    for (std::uint32_t i = 0; i < layer_count; ++i) {
        if (!read_u32(file, widths[i]) || !read_u32(file, activations[i])) {
            error = "truncated layer table";
            return false;
        }
        if (activations[i] > 2) {
            error = "unknown activation " + std::to_string(activations[i]);
            return false;
        }
        if (widths[i] == 0 || widths[i] > kMaxWidth) {
            error = "layer " + std::to_string(i) + " is " + std::to_string(widths[i]) + " wide, and should be 1 to " +
                    std::to_string(kMaxWidth);
            return false;
        }
    }

    // Every weight and bias the layers need, against what the file holds.
    const long header = std::ftell(file);
    std::uint64_t needed = header > 0 ? static_cast<std::uint64_t>(header) : 0;
    std::uint64_t fan_in = input_dim;
    for (const std::uint32_t width : widths) {
        needed += (fan_in * width + width) * sizeof(float);
        fan_in = width;
    }
    if (needed != static_cast<std::uint64_t>(file_size)) {
        error = path + " holds " + std::to_string(file_size) + " bytes, but its layers need " + std::to_string(needed);
        return false;
    }

    std::uint32_t inputs = input_dim;
    std::uint32_t widest = input_dim;
    std::vector<float> row_major;
    layers_.reserve(layer_count);
    for (std::uint32_t i = 0; i < layer_count; ++i) {
        Layer layer;
        layer.inputs = inputs;
        layer.outputs = widths[i];
        layer.activation = static_cast<Activation>(activations[i]);
        row_major.resize(static_cast<std::size_t>(layer.inputs) * layer.outputs);
        layer.bias.resize(layer.outputs);

        if (!read_exact(file, row_major.data(), row_major.size() * sizeof(float)) ||
            !read_exact(file, layer.bias.data(), layer.bias.size() * sizeof(float))) {
            error = "truncated weights in layer " + std::to_string(i);
            layers_.clear();
            return false;
        }

        layer.weights.resize(row_major.size());
        for (std::uint32_t out = 0; out < layer.outputs; ++out) {
            for (std::uint32_t in = 0; in < layer.inputs; ++in) {
                layer.weights[static_cast<std::size_t>(in) * layer.outputs + out] =
                    row_major[static_cast<std::size_t>(out) * layer.inputs + in];
            }
        }

        inputs = layer.outputs;
        widest = std::max(widest, layer.outputs);
        layers_.push_back(std::move(layer));
    }

    std::uint32_t expected_logits = 0;
    for (int i = 0; i < kActionComponents; ++i) expected_logits += static_cast<std::uint32_t>(kActionSizes[i]);
    if (inputs != expected_logits) {
        error = "final layer emits " + std::to_string(inputs) + " values, expected " +
                std::to_string(expected_logits) + " logits";
        layers_.clear();
        return false;
    }

    name_ = path;
    // Sized for the widest layer up front, so stepping a match never grows them.
    scratch_a_.reserve(widest);
    scratch_b_.reserve(widest);
    return true;
}

Rng MlpPolicy::seeded_rng(std::uint64_t seed) {
    Rng rng;
    rng.seed(seed ^ 0x6d6c7073ULL);
    return rng;
}

void MlpPolicy::reset(std::uint64_t seed) { rng_ = seeded_rng(seed); }

const std::vector<float>& MlpPolicy::forward(const float* input) const {
    const float* source = input;
    std::vector<float>* front = &scratch_a_;
    std::vector<float>* back = &scratch_b_;

    for (const Layer& layer : layers_) {
        // Every output starts at its bias and adds input terms in order, the
        // same sequence as a row-by-row dot product, so this matches torch
        // and the numpy reference while letting the inner loop vectorize
        // across outputs.
        back->assign(layer.bias.begin(), layer.bias.end());
        float* sums = back->data();
        for (std::uint32_t in = 0; in < layer.inputs; ++in) {
            const float value = source[in];
            const float* column = layer.weights.data() + static_cast<std::size_t>(in) * layer.outputs;
            for (std::uint32_t out = 0; out < layer.outputs; ++out) {
                sums[out] += column[out] * value;
            }
        }
        switch (layer.activation) {
            case Activation::Tanh:
                for (std::uint32_t out = 0; out < layer.outputs; ++out) sums[out] = std::tanh(sums[out]);
                break;
            case Activation::Relu:
                for (std::uint32_t out = 0; out < layer.outputs; ++out) sums[out] = sums[out] > 0.0f ? sums[out] : 0.0f;
                break;
            case Activation::None: break;
        }
        std::swap(front, back);
        source = front->data();
    }

    return *front;
}

void MlpPolicy::forward_batch(const float* inputs, std::size_t count, float* logits, BatchScratch& scratch) const {
    if (layers_.empty()) return;

    std::size_t widest = 0;
    for (const Layer& layer : layers_) widest = std::max<std::size_t>(widest, layer.outputs);
    scratch.a.resize(kBatchTile * widest);
    scratch.b.resize(kBatchTile * widest);

    const std::size_t outputs_last = layers_.back().outputs;
    for (std::size_t first = 0; first < count; first += kBatchTile) {
        const std::size_t rows = std::min(kBatchTile, count - first);
        const float* source = inputs + first * static_cast<std::size_t>(layers_.front().inputs);
        float* front = scratch.a.data();
        float* back = scratch.b.data();

        for (std::size_t index = 0; index < layers_.size(); ++index) {
            const Layer& layer = layers_[index];
            const std::size_t outputs = layer.outputs;
            const bool last = index + 1 == layers_.size();
            float* sums = last ? logits + first * outputs_last : back;
            const LayerView view{layer.weights.data(), layer.bias.data(), layer.inputs, outputs};

            for (std::size_t row = 0; row < rows; row += kRowBlock) {
                for (std::size_t out = 0; out < outputs; out += kOutBlock) {
                    if (row + kRowBlock <= rows && out + kOutBlock <= outputs) {
                        accumulate_block(view, source, row, out, sums);
                    } else {
                        accumulate_edge(view, source, row, std::min(kRowBlock, rows - row), out,
                                        std::min(kOutBlock, outputs - out), sums);
                    }
                }
            }

            float* values = sums;
            const std::size_t total = rows * outputs;
            switch (layer.activation) {
                case Activation::Tanh:
                    for (std::size_t i = 0; i < total; ++i) values[i] = std::tanh(values[i]);
                    break;
                case Activation::Relu:
                    for (std::size_t i = 0; i < total; ++i) values[i] = values[i] > 0.0f ? values[i] : 0.0f;
                    break;
                case Activation::None: break;
            }

            source = sums;
            std::swap(front, back);
        }
    }
}

std::size_t MlpPolicy::pick(const float* logits, std::size_t size, float temperature, Rng& rng) {
    std::size_t best = 0;
    for (std::size_t option = 1; option < size; ++option) {
        if (logits[option] > logits[best]) best = option;
    }
    if (temperature <= 0.0f) return best;

    // Softmax sampling, shifted by the maximum so exp cannot overflow.
    float total = 0.0f;
    for (std::size_t option = 0; option < size; ++option) {
        total += std::exp((logits[option] - logits[best]) / temperature);
    }
    const float draw = static_cast<float>(rng.next_u32() >> 8) / static_cast<float>(1u << 24) * total;
    float running = 0.0f;
    for (std::size_t option = 0; option < size; ++option) {
        running += std::exp((logits[option] - logits[best]) / temperature);
        if (draw < running) return option;
    }
    return best;
}

void MlpPolicy::choose(const float* logits, float temperature, Rng& rng, std::int32_t* action) {
    // The head emits all components' logits concatenated; choose within each
    // component's slice.
    std::size_t offset = 0;
    for (int component = 0; component < kActionComponents; ++component) {
        const auto size = static_cast<std::size_t>(kActionSizes[component]);
        action[component] = static_cast<std::int32_t>(pick(logits + offset, size, temperature, rng));
        offset += size;
    }
}

PlayerInput MlpPolicy::act(const GameState& state, const GameConfig& config, int seat) {
    if (layers_.empty()) return PlayerInput{};

    encode_observation(state, config, seat, observation_.data());
    const std::vector<float>& logits = forward(observation_.data());

    // Greedy play is the default against a human, and both greedy and seeded
    // sampling keep the client reproducible.
    std::int32_t action[kActionComponents] = {};
    choose(logits.data(), temperature_, rng_, action);
    return decode_action(action, seat, config);
}

}  // namespace keyumi
