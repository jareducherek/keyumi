// Verifies the .kmlp reader against hand-built files.
//
// The writer lives in python/keyumi/export.py, which this cannot import, so
// the format is written out here by hand. That is the point: if the two ever
// disagree about the layout, this test fails rather than the client silently
// playing with garbled weights.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "keyumi/mlp_policy.hpp"
#include "keyumi/simulation.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

struct LayerSpec {
    std::uint32_t outputs;
    MlpPolicy::Activation activation;
    std::vector<float> weights;  // row-major, outputs x inputs
    std::vector<float> bias;
};

void write_u32(std::FILE* file, std::uint32_t value) { std::fwrite(&value, sizeof(value), 1, file); }

std::string write_kmlp(const std::string& path, const std::vector<LayerSpec>& layers, const char* magic = "KMLP",
                       std::uint32_t version = 2, std::uint32_t input_dim = kObservationSize,
                       std::uint32_t action_count = kActionComponents) {
    std::FILE* file = std::fopen(path.c_str(), "wb");
    std::fwrite(magic, 1, 4, file);
    write_u32(file, version);
    write_u32(file, input_dim);
    write_u32(file, static_cast<std::uint32_t>(layers.size()));
    write_u32(file, action_count);
    for (std::uint32_t i = 0; i < action_count; ++i) {
        write_u32(file, static_cast<std::uint32_t>(kActionSizes[i]));
    }
    for (const LayerSpec& layer : layers) {
        write_u32(file, layer.outputs);
        write_u32(file, static_cast<std::uint32_t>(layer.activation));
    }
    for (const LayerSpec& layer : layers) {
        std::fwrite(layer.weights.data(), sizeof(float), layer.weights.size(), file);
        std::fwrite(layer.bias.data(), sizeof(float), layer.bias.size(), file);
    }
    std::fclose(file);
    return path;
}

std::uint32_t total_logits() {
    std::uint32_t total = 0;
    for (int i = 0; i < kActionComponents; ++i) total += static_cast<std::uint32_t>(kActionSizes[i]);
    return total;
}

// A single layer straight from observation to logits, with the given biases
// and no weights, so the chosen action depends only on the bias pattern.
LayerSpec bias_only_head(const std::vector<float>& bias) {
    LayerSpec layer;
    layer.outputs = total_logits();
    layer.activation = MlpPolicy::Activation::None;
    layer.weights.assign(static_cast<std::size_t>(kObservationSize) * layer.outputs, 0.0f);
    layer.bias = bias;
    return layer;
}

}  // namespace

KEYUMI_TEST(loads_a_well_formed_file) {
    std::vector<float> bias(total_logits(), 0.0f);
    const std::string path = write_kmlp("scratch_valid.kmlp", {bias_only_head(bias)});

    MlpPolicy policy;
    std::string error;
    CHECK(policy.load(path, error));
    CHECK(policy.loaded());
    CHECK(error.empty());
    std::remove(path.c_str());
}

KEYUMI_TEST(forward_pass_computes_the_right_arithmetic) {
    // One layer whose first output reads observation[0] and whose second
    // reads 2 * observation[1] + 0.5.
    LayerSpec layer = bias_only_head(std::vector<float>(total_logits(), 0.0f));
    layer.weights[0 * kObservationSize + 0] = 1.0f;
    layer.weights[1 * kObservationSize + 1] = 2.0f;
    layer.bias[1] = 0.5f;

    const std::string path = write_kmlp("scratch_math.kmlp", {layer});
    MlpPolicy policy;
    std::string error;
    CHECK(policy.load(path, error));

    std::vector<float> input(kObservationSize, 0.0f);
    input[0] = 0.25f;
    input[1] = -1.5f;

    const std::vector<float>& output = policy.forward(input.data());
    CHECK(std::fabs(output[0] - 0.25f) < 1e-6f);
    CHECK(std::fabs(output[1] - (-2.5f)) < 1e-6f);
    std::remove(path.c_str());
}

KEYUMI_TEST(hidden_layers_and_activations_chain) {
    // observation -> 2 (relu) -> logits. The relu must clamp the negative unit.
    LayerSpec hidden;
    hidden.outputs = 2;
    hidden.activation = MlpPolicy::Activation::Relu;
    hidden.weights.assign(static_cast<std::size_t>(kObservationSize) * 2, 0.0f);
    hidden.weights[0 * kObservationSize + 0] = 1.0f;   // passes through
    hidden.weights[1 * kObservationSize + 0] = -1.0f;  // clamped to zero
    hidden.bias = {0.0f, 0.0f};

    LayerSpec head;
    head.outputs = total_logits();
    head.activation = MlpPolicy::Activation::None;
    head.weights.assign(static_cast<std::size_t>(2) * head.outputs, 0.0f);
    head.weights[0 * 2 + 0] = 1.0f;  // logit 0 = first hidden unit
    head.weights[1 * 2 + 1] = 1.0f;  // logit 1 = second hidden unit
    head.bias.assign(head.outputs, 0.0f);

    const std::string path = write_kmlp("scratch_hidden.kmlp", {hidden, head});
    MlpPolicy policy;
    std::string error;
    CHECK(policy.load(path, error));

    std::vector<float> input(kObservationSize, 0.0f);
    input[0] = 3.0f;
    const std::vector<float>& output = policy.forward(input.data());
    CHECK(std::fabs(output[0] - 3.0f) < 1e-6f);
    CHECK(std::fabs(output[1]) < 1e-6f);
    std::remove(path.c_str());
}

KEYUMI_TEST(argmax_is_taken_per_action_component) {
    // Bias the logits so each component has a distinct, known winner.
    std::vector<float> bias(total_logits(), 0.0f);
    const std::int32_t expected[kActionComponents] = {5, 23, 1, 0, 1, 1};

    std::size_t offset = 0;
    for (int component = 0; component < kActionComponents; ++component) {
        bias[offset + static_cast<std::size_t>(expected[component])] = 10.0f;
        offset += static_cast<std::size_t>(kActionSizes[component]);
    }

    const std::string path = write_kmlp("scratch_argmax.kmlp", {bias_only_head(bias)});
    MlpPolicy policy;
    std::string error;
    CHECK(policy.load(path, error));

    GameConfig config;
    GameState state;
    game_state_reset(state, config, 1);

    // Seat 0's frame is the world frame, so the decoded input is directly
    // comparable to what decode_action would give for `expected`.
    const PlayerInput actual = policy.act(state, config, 0);
    const PlayerInput reference = decode_action(expected, 0, config);

    CHECK_EQ(actual.move_x, reference.move_x);
    CHECK_EQ(actual.move_y, reference.move_y);
    CHECK_EQ(actual.aim, reference.aim);
    CHECK_EQ(actual.buttons, reference.buttons);
    CHECK(actual.pressed(kButtonSwing));
    CHECK(!actual.pressed(kButtonShoot));
    CHECK(actual.pressed(kButtonDash));
    CHECK(actual.pressed(kButtonJump));
    std::remove(path.c_str());
}

KEYUMI_TEST(a_policy_can_actually_play_a_match) {
    std::vector<float> bias(total_logits(), 0.0f);
    bias[1] = 1.0f;                                                 // move +x
    bias[static_cast<std::size_t>(kActionSizes[0]) + 0] = 1.0f;     // aim +x
    const std::string path = write_kmlp("scratch_play.kmlp", {bias_only_head(bias)});

    MlpPolicy policy;
    std::string error;
    CHECK(policy.load(path, error));

    GameConfig config;
    GameState state;
    game_state_reset(state, config, 1);
    ScriptedPolicy opponent(0.8);
    opponent.reset(1);

    int ticks = 0;
    while (!state.finished() && ticks < config.round_time + 10) {
        PlayerInput inputs[kMaxPlayers];
        inputs[0] = policy.act(state, config, 0);
        inputs[1] = opponent.act(state, config, 1);
        simulate_tick(state, config, inputs);
        ++ticks;
    }

    CHECK(state.finished());
    std::remove(path.c_str());
}

KEYUMI_TEST(temperature_sampling_is_seeded_and_varies) {
    // Flat logits on every component: argmax always picks index 0, sampling
    // should spread out, and the same seed must give the same sequence.
    const std::string path = write_kmlp("scratch_temperature.kmlp", {bias_only_head(std::vector<float>(total_logits(), 0.0f))});
    MlpPolicy policy;
    std::string error;
    CHECK(policy.load(path, error));

    GameConfig config;
    GameState state;
    game_state_reset(state, config, 1);

    const auto aims = [&](std::uint64_t seed) {
        policy.reset(seed);
        std::vector<angle_t> seen;
        for (int i = 0; i < 40; ++i) seen.push_back(policy.act(state, config, 0).aim);
        return seen;
    };

    const std::vector<angle_t> greedy = aims(1);
    for (const angle_t aim : greedy) CHECK_EQ(aim, greedy.front());

    policy.set_temperature(1.0f);
    const std::vector<angle_t> first = aims(7);
    const std::vector<angle_t> again = aims(7);
    CHECK(first == again);
    int distinct = 0;
    for (std::size_t i = 1; i < first.size(); ++i) distinct += first[i] != first[0] ? 1 : 0;
    CHECK(distinct > 10);
    std::remove(path.c_str());
}

namespace {

LayerSpec random_layer(std::uint32_t inputs, std::uint32_t outputs, MlpPolicy::Activation activation, Rng& rng) {
    LayerSpec layer;
    layer.outputs = outputs;
    layer.activation = activation;
    const auto uniform = [&] { return static_cast<float>(rng.next_u32() >> 8) / static_cast<float>(1u << 23) - 1.0f; };
    layer.weights.resize(static_cast<std::size_t>(inputs) * outputs);
    for (float& weight : layer.weights) weight = uniform() * 0.2f;
    layer.bias.resize(outputs);
    for (float& bias : layer.bias) bias = uniform() * 0.1f;
    return layer;
}

}  // namespace

KEYUMI_TEST(batched_logits_are_bit_identical_to_single_ones) {
    Rng rng;
    rng.seed(9);
    const std::string path = write_kmlp(
        "scratch_batch.kmlp", {random_layer(kObservationSize, 48, MlpPolicy::Activation::Tanh, rng),
                               random_layer(48, 40, MlpPolicy::Activation::Relu, rng),
                               random_layer(40, total_logits(), MlpPolicy::Activation::None, rng)});
    MlpPolicy policy;
    std::string error;
    CHECK(policy.load(path, error));
    CHECK_EQ(policy.logit_count(), static_cast<std::size_t>(total_logits()));

    // Real observations from a match in progress, not just noise.
    GameConfig config;
    GameState state;
    game_state_reset(state, config, 3);
    ScriptedPolicy bots[2] = {ScriptedPolicy(0.9), ScriptedPolicy(0.4)};
    bots[0].reset(1);
    bots[1].reset(2);

    MlpPolicy::BatchScratch scratch;
    for (const std::size_t count : {std::size_t{1}, std::size_t{5}, MlpPolicy::kBatchTile, std::size_t{37}}) {
        std::vector<float> observations(count * kObservationSize);
        for (std::size_t row = 0; row < count; ++row) {
            PlayerInput inputs[kMaxPlayers] = {bots[0].act(state, config, 0), bots[1].act(state, config, 1)};
            for (int tick = 0; tick < 7; ++tick) simulate_tick(state, config, inputs);
            if (state.finished()) game_state_reset(state, config, 4 + row);
            encode_observation(state, config, static_cast<int>(row % 2), observations.data() + row * kObservationSize);
        }

        std::vector<float> batched(count * policy.logit_count());
        policy.forward_batch(observations.data(), count, batched.data(), scratch);
        bool identical = true;
        for (std::size_t row = 0; row < count; ++row) {
            const std::vector<float>& single = policy.forward(observations.data() + row * kObservationSize);
            identical = identical && std::memcmp(single.data(), batched.data() + row * policy.logit_count(),
                                                 single.size() * sizeof(float)) == 0;
        }
        CHECK(identical);
    }
    std::remove(path.c_str());
}

KEYUMI_TEST(choose_with_a_seeded_rng_matches_act) {
    Rng weights;
    weights.seed(5);
    const std::string path = write_kmlp("scratch_choose.kmlp",
                                        {random_layer(kObservationSize, total_logits(), MlpPolicy::Activation::None, weights)});
    MlpPolicy policy;
    std::string error;
    CHECK(policy.load(path, error));

    GameConfig config;
    GameState state;
    game_state_reset(state, config, 1);
    std::vector<float> observation(kObservationSize);
    encode_observation(state, config, 0, observation.data());
    const std::vector<float> logits = policy.forward(observation.data());

    for (const float temperature : {0.0f, 1.5f}) {
        policy.set_temperature(temperature);
        policy.reset(21);
        Rng rng = MlpPolicy::seeded_rng(21);
        for (int i = 0; i < 30; ++i) {
            std::int32_t action[kActionComponents] = {};
            MlpPolicy::choose(logits.data(), temperature, rng, action);
            const PlayerInput expected = policy.act(state, config, 0);
            const PlayerInput actual = decode_action(action, 0, config);
            CHECK_EQ(actual.aim, expected.aim);
            CHECK_EQ(actual.buttons, expected.buttons);
            CHECK_EQ(actual.move_x, expected.move_x);
        }
    }
    std::remove(path.c_str());
}

KEYUMI_TEST(malformed_files_are_rejected_with_a_reason) {
    MlpPolicy policy;
    std::string error;

    CHECK(!policy.load("definitely_not_here.kmlp", error));
    CHECK(error.find("cannot open") != std::string::npos);

    std::vector<float> bias(total_logits(), 0.0f);

    const std::string bad_magic = write_kmlp("scratch_magic.kmlp", {bias_only_head(bias)}, "NOPE");
    CHECK(!policy.load(bad_magic, error));
    CHECK(error.find("not a .kmlp") != std::string::npos);
    std::remove(bad_magic.c_str());

    const std::string bad_version = write_kmlp("scratch_version.kmlp", {bias_only_head(bias)}, "KMLP", 99);
    CHECK(!policy.load(bad_version, error));
    CHECK(error.find("version") != std::string::npos);
    std::remove(bad_version.c_str());

    // The case that matters most: weights trained against a different
    // observation layout. Loading these would produce confident nonsense.
    const std::string bad_input = write_kmlp("scratch_input.kmlp", {bias_only_head(bias)}, "KMLP", 2, 999);
    CHECK(!policy.load(bad_input, error));
    CHECK(error.find("inputs") != std::string::npos);
    std::remove(bad_input.c_str());

    // A head that emits the wrong number of logits.
    LayerSpec wrong = bias_only_head(bias);
    wrong.outputs = 3;
    wrong.weights.assign(static_cast<std::size_t>(kObservationSize) * 3, 0.0f);
    wrong.bias.assign(3, 0.0f);
    const std::string bad_head = write_kmlp("scratch_head.kmlp", {wrong});
    CHECK(!policy.load(bad_head, error));
    CHECK(error.find("logits") != std::string::npos);
    CHECK(!policy.loaded());
    std::remove(bad_head.c_str());
}

KEYUMI_TEST(a_header_that_asks_for_too_much_is_refused_before_allocating) {
    // Only a header and a layer table: what the file claims is checked
    // against its size before anything that large is allocated.
    const auto header_only = [](const std::string& path, std::uint32_t layers, std::uint32_t width) {
        std::FILE* file = std::fopen(path.c_str(), "wb");
        std::fwrite("KMLP", 1, 4, file);
        write_u32(file, 2);
        write_u32(file, static_cast<std::uint32_t>(kObservationSize));
        write_u32(file, layers);
        write_u32(file, static_cast<std::uint32_t>(kActionComponents));
        for (int i = 0; i < kActionComponents; ++i) write_u32(file, static_cast<std::uint32_t>(kActionSizes[i]));
        for (std::uint32_t i = 0; i < layers && i < 4; ++i) {
            write_u32(file, width);
            write_u32(file, static_cast<std::uint32_t>(MlpPolicy::Activation::None));
        }
        std::fclose(file);
        return path;
    };
    MlpPolicy policy;
    std::string error;

    const std::string many = header_only("scratch_many.kmlp", 1'000'000'000, 64);
    CHECK(!policy.load(many, error));
    CHECK(error.find("1000000000 layers, more than the 16") != std::string::npos);
    std::remove(many.c_str());

    const std::string wide = header_only("scratch_wide.kmlp", 1, 1'000'000'000);
    CHECK(!policy.load(wide, error));
    CHECK(error.find("is 1000000000 wide, and should be 1 to 4096") != std::string::npos);
    std::remove(wide.c_str());

    // Sizes in range, but none of the weights they need.
    const std::string empty = header_only("scratch_empty.kmlp", 3, 4096);
    CHECK(!policy.load(empty, error));
    CHECK(error.find("but its layers need") != std::string::npos);
    std::remove(empty.c_str());

    // And a well-formed file with something after its last layer.
    std::vector<float> bias(total_logits(), 0.0f);
    const std::string padded = write_kmlp("scratch_padded.kmlp", {bias_only_head(bias)});
    std::FILE* file = std::fopen(padded.c_str(), "ab");
    std::fputc(0, file);
    std::fclose(file);
    CHECK(!policy.load(padded, error));
    CHECK(error.find("bytes, but its layers need") != std::string::npos);
    CHECK(!policy.loaded());
    std::remove(padded.c_str());
}

KEYUMI_TEST_MAIN("mlp")
