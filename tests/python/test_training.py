"""Reward shaping, the opponent pool, the network and PPO, export, and the training tools.

Most need torch; they skip cleanly when the training extra is not installed.
"""

from __future__ import annotations

import numpy as np
import pytest
from keyumi import GameConfig
from keyumi._core import ACTION_COMPONENTS, EVENT_CHANNELS, MAX_PLAYERS, OBSERVATION_SIZE
from keyumi.opponents import OpponentPool
from keyumi.rewards import RewardConfig, compute_rewards

torch = pytest.importorskip("torch", reason="training extra not installed")

from keyumi.export import export_policy
from keyumi.policy import ActorCritic
from keyumi.vec_env import KeyumiVecEnv

# ---------------------------------------------------------------------------
# Rewards
# ---------------------------------------------------------------------------


def _events(**channels: float) -> np.ndarray:
    events = np.zeros((1, MAX_PLAYERS, len(EVENT_CHANNELS)), dtype=np.int32)
    for name, value in channels.items():
        events[0, 0, EVENT_CHANNELS.index(name)] = value
    return events


def test_winning_is_worth_more_than_any_shaping_term():
    config = RewardConfig()
    win = compute_rewards(
        _events(), np.array([1], dtype=np.uint8), np.array([0], dtype=np.int8), config
    )[0]
    damage = compute_rewards(
        _events(damage_dealt=100), np.array([0], dtype=np.uint8), np.array([-1], dtype=np.int8), config
    )[0]

    assert win > damage, "shaping outweighs the objective; lower the damage weight"


def test_outcomes_map_to_the_right_sign():
    config = RewardConfig()
    done = np.array([1], dtype=np.uint8)
    no_events = _events()

    assert compute_rewards(no_events, done, np.array([0], dtype=np.int8), config)[0] > 0
    assert compute_rewards(no_events, done, np.array([1], dtype=np.int8), config)[0] < 0
    draw = compute_rewards(no_events, done, np.array([-1], dtype=np.int8), config)[0]
    assert abs(draw - config.draw - config.time_penalty) < 1e-6


def test_a_teammates_win_is_a_win():
    config = RewardConfig()
    done = np.array([1], dtype=np.uint8)
    # Seat 0 plays on team 2; team 2 winning is a win even though no seat 2
    # is involved, and team 0 winning is someone else's victory.
    assert compute_rewards(_events(), done, np.array([2], dtype=np.int8), config, seat=0, team=2)[0] > 0
    assert compute_rewards(_events(), done, np.array([0], dtype=np.int8), config, seat=0, team=2)[0] < 0


def test_kills_can_be_rewarded():
    config = RewardConfig(kill=0.1)
    not_done = np.array([0], dtype=np.uint8)
    reward = compute_rewards(_events(kills=1), not_done, np.array([-1], dtype=np.int8), config)[0]
    assert reward == pytest.approx(0.1 + config.time_penalty)


def test_damage_taken_is_penalized():
    config = RewardConfig()
    not_done = np.array([0], dtype=np.uint8)
    winners = np.array([-1], dtype=np.int8)

    dealt = compute_rewards(_events(damage_dealt=50), not_done, winners, config)[0]
    taken = compute_rewards(_events(damage_taken=50), not_done, winners, config)[0]
    assert dealt > 0 > taken


def test_a_cleared_stage_pays_when_asked_and_seats_can_differ_by_match():
    not_done, winners = np.array([0, 0], dtype=np.uint8), np.array([-1, -1], dtype=np.int8)
    events = np.zeros((2, MAX_PLAYERS, len(EVENT_CHANNELS)), dtype=np.int32)
    events[0, 1, EVENT_CHANNELS.index("stages_cleared")] = 1
    events[1, 0, EVENT_CHANNELS.index("kills")] = 1
    plain = compute_rewards(events, not_done, winners, RewardConfig(time_penalty=0.0), seat=np.array([1, 0]))
    assert plain[0] == 0.0
    paid = compute_rewards(events, not_done, winners, RewardConfig(time_penalty=0.0, stage_clear=0.5, kill=0.3),
                           seat=np.array([1, 0]), team=np.array([0, 0]))
    assert paid[0] == pytest.approx(0.5) and paid[1] == pytest.approx(0.3)


def test_parrying_is_rewarded():
    config = RewardConfig()
    reward = compute_rewards(
        _events(arrows_parried=1), np.array([0], dtype=np.uint8), np.array([-1], dtype=np.int8), config
    )[0]
    assert reward > 0


# ---------------------------------------------------------------------------
# Opponent pool
# ---------------------------------------------------------------------------


def test_pool_starts_with_only_the_scripted_bot():
    pool = OpponentPool(seed=0)
    assert pool.size == 1
    assert pool.labels() == ["scripted"]
    assert np.all(pool.assign(16) == 0)


def test_pool_evicts_the_oldest_snapshot_but_keeps_the_scripted_bot():
    pool = OpponentPool(max_snapshots=3, seed=0)
    policy = ActorCritic((8, 8))

    for step in range(6):
        pool.snapshot(policy, step=step)

    assert pool.size == 4  # scripted plus three snapshots
    assert pool.labels()[0] == "scripted"
    assert pool.labels()[1:] == ["step-3", "step-4", "step-5"]


def test_snapshots_are_frozen_copies():
    pool = OpponentPool(seed=0)
    policy = ActorCritic((8, 8))
    pool.snapshot(policy, step=0)

    frozen = pool.entries[1].policy
    assert frozen is not policy
    assert not any(parameter.requires_grad for parameter in frozen.parameters())

    # Training the live policy must not move the snapshot.
    before = next(frozen.parameters()).detach().clone()
    with torch.no_grad():
        for parameter in policy.parameters():
            parameter.add_(1.0)
    assert torch.equal(next(frozen.parameters()), before)


def test_pool_assignment_covers_every_entry():
    pool = OpponentPool(seed=1)
    policy = ActorCritic((8, 8))
    for step in range(3):
        pool.snapshot(policy, step=step)

    assignment = pool.assign(4000)
    assert set(np.unique(assignment)) == set(range(pool.size))


def test_snapshot_layers_compute_the_policys_logits():
    pool = OpponentPool(seed=0)
    for step in range(2):
        pool.snapshot(ActorCritic((16, 16)), step=step)

    observations = np.random.default_rng(0).normal(size=(8, OBSERVATION_SIZE)).astype(np.float32)
    for entry in pool.entries[1:]:
        hidden = torch.as_tensor(observations)
        for weight, bias, activation in entry.layers:
            hidden = torch.addmm(bias, hidden, weight.T)
            if activation is not None:
                hidden = activation(hidden)
        with torch.no_grad():
            expected = entry.policy.logits(torch.as_tensor(observations))
        torch.testing.assert_close(hidden, expected, rtol=1e-5, atol=1e-5)


def test_snapshot_actions_follow_the_softmax():
    from keyumi._core import ACTION_SIZES
    from keyumi.policy import CategoricalSampler

    sampler = CategoricalSampler(seed=3)
    logits = torch.zeros(20000, int(sum(ACTION_SIZES)))
    logits[:, :3] = torch.tensor([0.0, 1.0, 2.0])
    logits[:, ACTION_SIZES[0]] = 30.0  # aim: all but certain

    draws = sampler(logits)
    assert draws.shape == (20000, ACTION_COMPONENTS)
    for component, size in enumerate(ACTION_SIZES):
        assert int(draws[:, component].min()) >= 0 and int(draws[:, component].max()) < size

    expected = torch.softmax(torch.tensor([0.0, 1.0, 2.0] + [0.0] * (ACTION_SIZES[0] - 3)), 0)
    observed = torch.bincount(draws[:, 0], minlength=ACTION_SIZES[0]).float() / draws.shape[0]
    torch.testing.assert_close(observed, expected, atol=0.015, rtol=0.0)
    assert float((draws[:, 1] == 0).float().mean()) > 0.999


def test_pool_acts_only_for_network_matches():
    pool = OpponentPool(seed=0)
    pool.snapshot(ActorCritic((8, 8)), step=0)
    assignment = np.array([0, 1, 0, 1, 1, 0])
    observations = np.random.default_rng(1).normal(size=(6, OBSERVATION_SIZE)).astype(np.float32)

    actions = pool.act(assignment, observations)
    assert actions.shape == (6, ACTION_COMPONENTS) and actions.dtype == np.int32
    assert np.all(actions[assignment == 0] == 0)


def _sampled_with(logits: torch.Tensor, draws: torch.Tensor) -> torch.Tensor:
    """CategoricalSampler's choice for ``logits`` against the given uniforms."""
    from keyumi.policy import CategoricalSampler

    sampler = CategoricalSampler()
    rows = logits.shape[0]
    padded = torch.full((rows, ACTION_COMPONENTS * sampler._width), float("-inf"))
    padded[:, sampler._columns] = logits
    cdf = torch.softmax(padded.view(rows, ACTION_COMPONENTS, sampler._width), dim=-1).cumsum_(dim=-1)
    return torch.minimum((cdf < draws.reshape(rows, ACTION_COMPONENTS, 1)).sum(dim=-1), sampler._last)


@pytest.mark.parametrize("activation", ["tanh", "relu"])
def test_a_widened_policy_plays_as_it_did(activation):
    torch.manual_seed(0)
    narrow = ActorCritic((16, 8), activation)
    wide = narrow.widened((40, 24))
    assert wide.hidden == [40, 24]
    observations = torch.randn(64, OBSERVATION_SIZE) * 2
    with torch.no_grad():
        torch.testing.assert_close(wide.logits(observations), narrow.logits(observations))
        torch.testing.assert_close(wide.value(observations), narrow.value(observations))
    # The new units are live: their inputs are a fresh network's, not zeros.
    assert float(wide.actor[0].weight[16:].detach().abs().sum()) > 0


def test_a_policy_cannot_be_widened_narrower_or_deeper():
    narrow = ActorCritic((16, 8))
    for hidden in [(8, 8), (16, 8, 8), (32,)]:
        with pytest.raises(ValueError):
            narrow.widened(hidden)


@pytest.mark.parametrize("hidden, activation", [((24, 8), "tanh"), ((40,), "relu"), ((64, 64), "tanh")])
def test_rollout_nets_play_the_policy(hidden, activation):
    from keyumi._core import RolloutNets
    from keyumi.policy import layer_arrays, log_prob, log_softmax_parts

    torch.manual_seed(0)
    policies = [ActorCritic(hidden, activation) for _ in range(2)]
    nets = RolloutNets(threads=3)
    nets.set(0, layer_arrays(policies[0].actor_layers()))
    nets.set(3, layer_arrays(policies[1].actor_layers()))
    nets.set(1, layer_arrays(policies[0].critic_layers()))
    rows = 203
    observations = torch.randn(rows, OBSERVATION_SIZE) * 2
    draws = torch.rand(rows, ACTION_COMPONENTS)
    slots = np.random.default_rng(0).choice([0, 3], size=rows)

    actions, log_probs, values = nets.act(slots, observations.numpy(), draws.numpy(), value_slot=1)
    with torch.no_grad():
        for slot, policy in zip((0, 3), policies):
            mine = torch.from_numpy(np.flatnonzero(slots == slot))
            logits = policy.logits(observations[mine])
            expected = _sampled_with(logits, draws[mine])
            # A draw within rounding of a boundary may fall either side of it.
            agree = (torch.from_numpy(actions[mine.numpy()]) == expected).all(dim=1)
            assert float(agree.float().mean()) > 0.97
            expected_log_prob = log_prob(log_softmax_parts(logits), torch.from_numpy(actions[mine.numpy()]))
            np.testing.assert_allclose(log_probs[mine.numpy()], expected_log_prob.numpy(), atol=1e-4)
        np.testing.assert_allclose(values, policies[0].value(observations).numpy(), atol=1e-4)
    assert actions.dtype == np.int64 and actions.shape == (rows, ACTION_COMPONENTS)

    with pytest.raises(ValueError):
        nets.act(np.full(rows, 2), observations.numpy(), draws.numpy())


def test_the_pool_plays_its_snapshots_as_torch_did():
    from keyumi.policy import CategoricalSampler

    torch.manual_seed(1)
    pool = OpponentPool(seed=4, max_snapshots=3)
    for step in range(5):
        pool.snapshot(ActorCritic((32, 32)), step=step)
    assignment = pool.assign(300)
    observations = np.random.default_rng(2).normal(size=(300, OBSERVATION_SIZE)).astype(np.float32)

    # The torch path the pool used to take, with its generator seeded alike.
    sampler = CategoricalSampler(pool.seed)
    rows, logits = [], []
    with torch.no_grad():
        for index in sorted(set(assignment.tolist()) - {0}):
            selected = torch.from_numpy(np.flatnonzero(assignment == index))
            logits.append(pool.entries[index].policy.logits(torch.from_numpy(observations[selected.numpy()])))
            rows.append(selected)
    expected = np.zeros((300, ACTION_COMPONENTS), dtype=np.int32)
    expected[torch.cat(rows).numpy()] = sampler(torch.cat(logits)).numpy()

    actions = pool.act(assignment, observations)
    assert float((actions == expected).all(axis=1).mean()) > 0.97
    assert np.all(actions[assignment == 0] == 0)


# ---------------------------------------------------------------------------
# The network and PPO
# ---------------------------------------------------------------------------


def test_the_policys_probabilities_are_torchs_categoricals():
    from keyumi._core import ACTION_SIZES
    from keyumi.policy import ActorCritic

    policy = ActorCritic((16, 16))
    observations = torch.as_tensor(np.random.default_rng(0).normal(size=(64, OBSERVATION_SIZE)), dtype=torch.float32)
    actions = torch.stack([torch.randint(0, int(size), (64,)) for size in ACTION_SIZES], dim=1)
    with torch.no_grad():
        log_prob, entropy, value = policy.evaluate(observations, actions)
        parts = policy.logits(observations).split(list(ACTION_SIZES), dim=1)
        dists = [torch.distributions.Categorical(logits=part) for part in parts]
        torch.testing.assert_close(log_prob, sum(d.log_prob(actions[:, i]) for i, d in enumerate(dists)))
        torch.testing.assert_close(entropy, sum(d.entropy() for d in dists))
        assert value.shape == (64,)
        greedy, greedy_log_prob, _ = policy.act(observations, deterministic=True)
        assert torch.equal(greedy, torch.stack([part.argmax(dim=1) for part in parts], dim=1))
        torch.testing.assert_close(greedy_log_prob, policy.evaluate(observations, greedy)[0])


def test_a_new_policy_starts_near_uniform():
    from keyumi._core import ACTION_SIZES
    from keyumi.policy import ActorCritic

    observations = torch.as_tensor(np.random.default_rng(1).normal(size=(32, OBSERVATION_SIZE)), dtype=torch.float32)
    with torch.no_grad():
        _, entropy, _ = ActorCritic().evaluate(observations, torch.zeros(32, ACTION_COMPONENTS))
    uniform = sum(np.log(size) for size in ACTION_SIZES)
    assert float(entropy.min()) > 0.99 * uniform


def test_advantages_match_a_direct_computation():
    from keyumi.ppo import advantages

    gamma, lam = 0.9, 0.8
    rewards = np.array([[1.0], [0.0], [2.0]], dtype=np.float32)
    values = np.array([[0.5], [0.4], [0.3]], dtype=np.float32)
    # An episode ends after step 0: step 1 starts a new one.
    starts = np.array([[1.0], [1.0], [0.0]], dtype=np.float32)
    got = advantages(rewards, values, starts, np.array([0.2], dtype=np.float32), np.array([0.0], dtype=np.float32),
                     gamma, lam)
    delta2 = 2.0 + gamma * 0.2 - 0.3
    delta1 = 0.0 + gamma * 0.3 - 0.4
    delta0 = 1.0 - 0.5  # nothing after the episode's end
    np.testing.assert_allclose(got[:, 0], [delta0, delta1 + gamma * lam * delta2, delta2], rtol=1e-6)


def test_ppo_trains_saves_and_carries_on(tmp_path):
    from keyumi.policy import ActorCritic
    from keyumi.ppo import PPO, PPOConfig

    config = PPOConfig(n_steps=32, batch_size=64, n_epochs=2)
    ppo = PPO(KeyumiVecEnv(num_envs=8, seed=1), ActorCritic((16, 16)), config, device="cpu")
    before = [parameter.detach().clone() for parameter in ppo.policy.parameters()]
    seen = []
    ppo.learn(512, lambda trainer, episodes: seen.append((trainer.steps, dict(trainer.stats))))
    assert [steps for steps, _ in seen] == [256, 512]
    assert all(np.isfinite(value) for name, value in seen[-1][1].items() if name != "explained_variance")
    assert any(not torch.equal(a, b) for a, b in zip(before, ppo.policy.parameters()))

    ppo.save(tmp_path / "run.pt")
    resumed = PPO.load(tmp_path / "run.pt", KeyumiVecEnv(num_envs=8, seed=1), {"learning_rate": 1e-5}, device="cpu")
    assert resumed.config.n_epochs == 2 and resumed.config.learning_rate == 1e-5
    assert resumed.optimizer.param_groups[0]["lr"] == 1e-5 and resumed.optimizer.state_dict()["state"]
    for a, b in zip(ppo.policy.parameters(), resumed.policy.parameters()):
        assert torch.equal(a, b)
    # A checkpoint with no PPO in it, as imitation writes, starts fresh settings.
    ppo.policy.save(tmp_path / "bare.pt")
    fresh = PPO.load(tmp_path / "bare.pt", KeyumiVecEnv(num_envs=8, seed=1), device="cpu")
    assert fresh.config == PPOConfig() and not fresh.optimizer.state_dict()["state"]


def test_overlapped_ppo_trains_on_the_rollout_before_last():
    from keyumi.policy import ActorCritic
    from keyumi.ppo import PPO, PPOConfig

    config = PPOConfig(n_steps=32, batch_size=64, n_epochs=2, overlap=True)
    ppo = PPO(KeyumiVecEnv(num_envs=8, seed=1), ActorCritic((16, 16)), config, device="cpu")
    assert ppo.actor is not ppo.policy
    played = []
    collect = ppo.collect

    def recording(observations, starts):
        played.append([parameter.detach().clone() for parameter in ppo.actor.parameters()])
        return collect(observations, starts)

    ppo.collect = recording
    seen = []
    ppo.learn(768, lambda trainer, episodes: seen.append(trainer.steps))
    assert seen == [256, 512, 768] and len(played) == 3
    # The second rollout plays while the first trains, so it has the starting weights too.
    assert all(torch.equal(a, b) for a, b in zip(played[0], played[1]))
    assert any(not torch.equal(a, b) for a, b in zip(played[1], played[2]))
    for a, b in zip(ppo.policy.parameters(), ppo.actor.parameters()):
        assert torch.equal(a, b)


@pytest.mark.skipif(not torch.backends.mps.is_available(), reason="needs a second device")
def test_ppo_rolls_out_on_one_device_and_trains_on_another():
    from keyumi.policy import ActorCritic
    from keyumi.ppo import PPO, PPOConfig

    ppo = PPO(KeyumiVecEnv(num_envs=8, seed=1), ActorCritic((16, 16)), PPOConfig(n_steps=32, batch_size=64),
              device="mps", rollout_device="cpu")
    ppo.learn(512)
    assert next(ppo.policy.parameters()).device.type == "mps"
    assert next(ppo.actor.parameters()).device.type == "cpu"
    # The rollout copy plays the weights just trained.
    for a, b in zip(ppo.policy.parameters(), ppo.actor.parameters()):
        assert torch.equal(a.cpu(), b)


# ---------------------------------------------------------------------------
# Export
# ---------------------------------------------------------------------------


def test_export_writes_a_readable_file(tmp_path):
    path = export_policy(ActorCritic((32, 32)), tmp_path / "policy.kmlp")

    from keyumi._core import MlpPolicy

    MlpPolicy(str(path))  # the loader validates every header field


def test_exported_logits_match_torch(tmp_path):
    """The C++ forward pass is reimplemented here in numpy and compared.

    This is what guarantees the client plays the policy that was trained, not
    a transposed or mis-sliced version of it.
    """
    import struct

    policy = ActorCritic((16, 16))
    path = export_policy(policy, tmp_path / "policy.kmlp")

    with path.open("rb") as handle:
        assert handle.read(4) == b"KMLP"
        _version, input_dim, layer_count, action_count = struct.unpack("<IIII", handle.read(16))
        struct.unpack(f"<{action_count}I", handle.read(4 * action_count))
        shapes = [struct.unpack("<II", handle.read(8)) for _ in range(layer_count)]

        layers = []
        inputs = input_dim
        for outputs, activation in shapes:
            weight = np.frombuffer(handle.read(4 * outputs * inputs), dtype="<f4").reshape(outputs, inputs)
            bias = np.frombuffer(handle.read(4 * outputs), dtype="<f4")
            layers.append((weight, bias, activation))
            inputs = outputs

    rng = np.random.default_rng(0)
    observation = rng.normal(size=(1, OBSERVATION_SIZE)).astype(np.float32)

    activations = observation[0]
    for weight, bias, activation in layers:
        activations = weight @ activations + bias
        if activation == 0:
            activations = np.tanh(activations)
        elif activation == 1:
            activations = np.maximum(activations, 0.0)

    with torch.no_grad():
        expected = policy.logits(torch.as_tensor(observation)).numpy()[0]

    np.testing.assert_allclose(activations, expected, rtol=1e-4, atol=1e-5)


def test_cpp_policy_plays_what_torch_would_play_greedily(tmp_path):
    """Ratings come from the C++ path, so it has to agree with the trained network."""
    from keyumi._core import ACTION_SIZES, BatchSim, MlpPolicy

    network = ActorCritic((32, 32))
    policy = MlpPolicy(str(export_policy(network, tmp_path / "policy.kmlp")))

    sim = BatchSim(16, GameConfig(), 3)
    rng = np.random.default_rng(2)
    for _ in range(40):
        sim.actions[:] = rng.integers(0, 2, size=sim.actions.shape, dtype=np.int32)
        sim.step()

    observations = np.array(sim.observations[:, 0, :], dtype=np.float32, copy=True)
    with torch.no_grad():
        logits = network.logits(torch.as_tensor(observations)).numpy()

    for row in range(observations.shape[0]):
        np.testing.assert_allclose(policy.forward(observations[row]), logits[row], rtol=1e-4, atol=1e-5)

    # Seat 0 sees the world unmirrored, so the chosen indices are directly
    # comparable to a per-component argmax of the torch logits.
    sim.fill_mlp_actions(0, policy, 1)
    offsets = np.cumsum([0, *ACTION_SIZES])
    expected = np.stack(
        [logits[:, offsets[i] : offsets[i + 1]].argmax(axis=1) for i in range(len(ACTION_SIZES))], axis=1
    )
    # Aim is re-quantized on the way through encode_action, which is exact for
    # bucketed aims, so every component must match.
    assert np.array_equal(np.asarray(sim.actions[:, 0, :]), expected)


def test_cpp_policy_plays_the_same_on_any_thread_count(tmp_path):
    from keyumi._core import BatchSim, MlpPolicy

    path = export_policy(ActorCritic((32, 32)), tmp_path / "policy.kmlp")
    for temperature in (0.0, 1.0):
        policy = MlpPolicy(str(path), temperature)
        sims = [BatchSim(37, GameConfig(), 3, threads) for threads in (1, 4)]
        for _ in range(60):
            for sim in sims:
                sim.fill_mlp_actions(0, policy, 5)
                sim.fill_mlp_actions(1, policy, 6)
                sim.step()
            assert np.array_equal(sims[0].actions, sims[1].actions)


def test_ladder_tiers_are_the_scripted_skills_then_even_steps_up_to_the_best():
    from keyumi.training.build_ladder import choose_tiers

    ratings = [1500.0, 1300.0, 1620.0, 1700.0, 1780.0, 1900.0, 1950.0, 2200.0, 1580.0]
    scripted, trained = [0, 1, 2], [3, 4, 5, 6, 7, 8]
    # Steps of 145 from 1620: 1765, 1910, 2055, 2200.
    assert choose_tiers(ratings, scripted, trained, 4) == [1, 0, 2, 4, 5, 6, 7]
    assert choose_tiers(ratings, scripted, trained, 1) == [1, 0, 2, 7]
    assert choose_tiers(ratings, scripted, [8], 4) == [1, 0, 2]


def test_the_gauntlet_connects_every_competitor_to_the_anchor():
    from keyumi.training.build_ladder import gauntlet

    scripted, policies, variants = [0, 1, 2], [3, 4, 5, 6], [7]
    pairs = gauntlet(scripted, policies, variants)
    reached = {0}
    for _ in range(8):
        for a, b in pairs:
            if a in reached or b in reached:
                reached |= {a, b}
    assert reached == set(range(8))
    assert all(a < b for a, b in pairs)


def test_build_ladder_writes_a_manifest_the_client_can_read(tmp_path):
    from keyumi.training import build_ladder

    run = tmp_path / "run"
    for step in (1000, 2000):
        export_policy(ActorCritic((8, 8)), run / f"policy-{step}.kmlp")

    config_path = tmp_path / "short.toml"
    config_path.write_text("[match]\nround_time = 120\n")
    out = tmp_path / "bots"
    build_ladder.main([
        str(run), "--episodes", "2", "--skills", "0", "0.6", "--temperatures", "1.0",
        "--out", str(out), "--config", str(config_path),
    ])

    text = (out / "ladder.txt").read_text()
    assert "[tier]" in text
    assert f"observation_size = {OBSERVATION_SIZE}" in text
    assert "ruleset_hash = 0x" in text
    # Any policy tier points at a copy that sits next to the manifest.
    for line in text.splitlines():
        if line.startswith("path = "):
            assert (out / line.split(" = ", 1)[1]).is_file()


def test_only_activations_the_cpp_forward_pass_knows():
    with pytest.raises(ValueError, match="no activation"):
        ActorCritic((8,), "silu")


def test_build_ladder_rates_the_scripted_bot_alone(tmp_path):
    from keyumi.training import build_ladder

    config_path = tmp_path / "short.toml"
    config_path.write_text("[match]\nround_time = 120\n")
    out = tmp_path / "bots"
    build_ladder.main([
        "--scripted-only", "--episodes", "2", "--skills", "0", "0.6", "1",
        "--out", str(out), "--config", str(config_path),
    ])
    text = (out / "ladder.txt").read_text()
    assert "kind = scripted" in text
    assert "kind = mlp" not in text
    assert list(out.glob("*.kmlp")) == []


def test_build_ladder_gives_trained_tiers_their_role_policies_weakest_first(tmp_path):
    from keyumi.training import build_ladder
    from keyumi.training.evaluate import KmlpAgent, ScriptedAgent

    duel, weak, strong = (tmp_path / f"{name}.kmlp" for name in ("duel", "weak", "strong"))
    for path in (duel, weak, strong):
        export_policy(ActorCritic((8, 8)), path)
    out = tmp_path / "bots"
    tiers = [("Adept", 1500.0, ScriptedAgent(0.6, 1)), ("Champion", 1800.0, KmlpAgent(duel, seed=1)),
             ("Hero", 1900.0, KmlpAgent(duel, seed=1))]
    roles = {"lobby": [(weak, 0.1), (strong, 0.5)], "partner": [(strong, 0.4)]}
    out.mkdir()
    (out / "speedrunner.kmlp").write_bytes(b"not the ladder's")
    build_ladder.write_ladder(out, tiers, 1, "test", roles)
    text = (out / "ladder.txt").read_text()
    assert "lobby_source = " + weak.as_posix() in text.split("name = Hero")[0]
    assert "lobby_source = " + strong.as_posix() in text.split("name = Hero")[1]
    assert text.count("monsters_path = ") == 2 and "team_path" not in text
    assert (out / "hero-lobby.kmlp").is_file() and (out / "champion-partner.kmlp").is_file()
    # A rebuild takes the last ladder's files away and leaves everything else.
    build_ladder.write_ladder(out, tiers[:2], 1, "test", roles)
    assert not (out / "hero.kmlp").exists() and not (out / "hero-lobby.kmlp").exists()
    assert (out / "speedrunner.kmlp").read_bytes() == b"not the ladder's"
    assert build_ladder.spread(5, 3) == [0, 2, 4] and build_ladder.spread(1, 3) == [0, 0, 0]


def test_imitation_learns_the_scripted_bot_and_saves_a_resumable_model(tmp_path, capsys):
    from keyumi.training import imitate

    imitate.main([
        "--config", "config/campaign/01_first_blood.toml",
        "--seat", "2", "--steps", "6000", "--envs", "16", "--collect", "8", "--updates", "4",
        "--batch-size", "256", "--replay", "8000", "--hidden", "32", "32", "--device", "cpu",
        "--report-every", "2000", "--save-dir", str(tmp_path), "--name", "bc",
    ])
    out = capsys.readouterr().out
    assert "agrees on" in out
    assert (tmp_path / "bc" / "policy-latest.kmlp").exists()
    policy, saved = ActorCritic.load(tmp_path / "bc" / "final.pt")
    assert policy.hidden == [32, 32] and "ppo" not in saved


def test_a_resumed_run_takes_the_settings_given_and_keeps_the_rest(tmp_path):
    from keyumi.training import train_selfplay

    common = ["--config", "config/modes/duel.toml", "--envs", "8", "--snapshot-every", "100000",
              "--hidden", "16", "16", "--device", "cpu", "--save-dir", str(tmp_path)]
    train_selfplay.main([*common, "--steps", "512", "--n-steps", "32", "--batch-size", "128", "--name", "first"])
    from keyumi.ppo import PPOConfig

    first = ActorCritic.load(tmp_path / "first" / "final.pt")[1]["ppo"]
    assert first["n_steps"] == 32 and first["gamma"] == PPOConfig().gamma

    train_selfplay.main([*common, "--steps", "256", "--resume", str(tmp_path / "first" / "final.pt"),
                         "--learning-rate", "1e-5", "--name", "second"])
    second = ActorCritic.load(tmp_path / "second" / "final.pt")[1]["ppo"]
    assert second["learning_rate"] == 1e-5 and second["n_steps"] == 32


def test_bots_are_named_one_way_everywhere(tmp_path):
    from keyumi.training._common import BotSpecError
    from keyumi.training.evaluate import KmlpAgent, ScriptedAgent, parse_agent

    assert isinstance(parse_agent("scripted:0.9"), ScriptedAgent)
    named = parse_agent("Steady=scripted:0.9")
    assert named.label == "Steady" and named.spec == "scripted:0.9"
    path = export_policy(ActorCritic((8, 8)), tmp_path / "bots" / "hero-partner.kmlp")
    sampled = parse_agent(f"{path}@t1.0")
    assert isinstance(sampled, KmlpAgent) and sampled.temperature == 1.0
    ladder = tmp_path / "bots" / "ladder.txt"
    ladder.write_text("[tier]\nname = Hero\nkind = mlp\npath = hero-partner.kmlp\nmonsters_path = hero-partner.kmlp\n")
    partner = parse_agent("ladder:hero:partner", ladder=ladder)
    assert partner.path == path and partner.label == "Hero:partner"
    with pytest.raises(BotSpecError, match="no lobby policy"):
        parse_agent("ladder:Hero:lobby", ladder=ladder)


def test_wins_count_the_same_way_every_time():
    from keyumi import load_config
    from keyumi.training.evaluate import ScriptedAgent, lineup, wins

    mission = load_config("config/campaign/01_first_blood.toml")
    first = wins(ScriptedAgent(1.0), mission, games=4, seat=1, seed=7)
    assert 0 <= first <= 4 and first == wins(ScriptedAgent(1.0), mission, games=4, seat=1, seed=7)
    rivals = load_config("config/modes/rival_practice.toml")
    bot, others = ScriptedAgent(1.0), ScriptedAgent(0.9)
    seats = lineup(rivals, 0, bot, others)
    assert seats[:2] == [bot, others] and seats[2].skill == pytest.approx(float(rivals.rival_skill))


def test_recipes_run_in_order_and_every_step_parses():
    import importlib
    import pathlib

    from keyumi.training import recipes

    steps = [step for recipe in recipes.RECIPES.values() for step in recipe]
    names = [step.name for step in steps]
    for step in steps:
        assert step.resume is None or names.index(step.resume) < names.index(step.name)
        if step.tool != "build_ladder":
            tool = importlib.import_module(f"keyumi.training.{step.tool}")
            tool.build_parser().parse_args(recipes.command(step, pathlib.Path("runs"), ["--sim-threads", "2"]))
    assert recipes.main(["--list"]) == 0


def test_trials_times_runs_and_plays_a_bracket(capsys, tmp_path):
    import math

    from keyumi.training import trials
    from keyumi.training.evaluate import parse_agent

    stages = trials.find_stages()
    assert len(stages) >= 10 and all(stage.config.active_players == 1 for stage in stages)
    stage = next(stage for stage in stages if stage.name == "pillars")
    times = trials.run_stage(parse_agent("scripted:1.0"), stage, runs=4, seed=3)
    assert times.shape == (4,) and all(t > 0 for t in times)
    replay = tmp_path / "best" / "pillars" / "bot.kreplay"
    again = trials.run_stage(parse_agent("scripted:1.0"), stage, runs=4, seed=3, replay=replay)
    assert list(times) == list(again)
    # The fastest run, kept, plays back to the very tick it was timed at.
    from keyumi._core import replay_outcome

    outcome = replay_outcome(str(replay))
    assert outcome["cleared"] and outcome["ticks"] == int(min(times)) and outcome["rules"] == stage.config.hash()

    # A bracket of three: the top seed has a bye, and the fastest field wins.
    fast, mid, slow = (trials.Result(name) for name in ("fast", "mid", "slow"))
    for result, base in ((fast, 300.0), (mid, 600.0), (slow, math.inf)):
        result.times = {s.name: np.full(4, base) for s in stages}
    assert trials.bracket([slow, mid, fast], stages).label == "fast"
    assert "CHAMPION: fast" in capsys.readouterr().out

    # And the bots' hiscores, a run a stage for each that cleared it.
    import tomllib

    path = tmp_path / "hiscores.toml"
    fast.replays = {stages[0].name: tmp_path / "best" / stages[0].name / "fast.kreplay"}
    trials.write_hiscores(path, [fast, slow], stages)
    runs = tomllib.loads(path.read_text())["runs"]
    assert len(runs) == len(stages) and {run["name"] for run in runs} == {"fast"}
    assert runs[0]["rules"] == f"{stages[0].config.hash():#018x}"
    # A replay is named from beside the file, and a run without one says so.
    assert runs[0]["replay"] == f"best/{stages[0].name}/fast.kreplay" and runs[1]["replay"] == ""

    # The same bot entered twice keeps one run a stage: its fastest, with
    # that run's replay, whichever order they are entered in.
    again = trials.Result("fast")
    again.times = {s.name: np.full(4, 900.0) for s in stages}
    again.replays = {stages[0].name: tmp_path / "best" / stages[0].name / "slow.kreplay"}
    trials.write_hiscores(path, [again, fast], stages)
    runs = tomllib.loads(path.read_text())["runs"]
    assert len(runs) == len(stages) and {run["name"] for run in runs} == {"fast"}
    assert runs[0]["ticks"] == 300 and runs[0]["replay"] == f"best/{stages[0].name}/fast.kreplay"

    # A refresh drops the rules sidecars its replays no longer name, and
    # only for the stages it ran.
    replays = tmp_path / "best"
    for stage in stages:
        folder = replays / stage.name / "rules"
        folder.mkdir(parents=True, exist_ok=True)
        (folder / f"{stage.config.hash():016x}.toml").write_text("current")
        (folder / "0123456789abcdef.toml").write_text("stale")
    other = replays / "untouched" / "rules"
    other.mkdir(parents=True)
    (other / "0123456789abcdef.toml").write_text("stale but not ours")
    assert trials.prune_rules(replays, stages) == len(stages)
    for stage in stages:
        kept = [sidecar.name for sidecar in (replays / stage.name / "rules").glob("*.toml")]
        assert kept == [f"{stage.config.hash():016x}.toml"]
    assert (other / "0123456789abcdef.toml").exists()
    assert trials.prune_rules(replays, stages) == 0


def test_a_scorecard_plays_a_tier_by_its_role_and_shows_the_latest(tmp_path, capsys):
    import json

    from keyumi.training import scorecard

    assert scorecard.mode_spec("ladder:Hero", "partner") == "ladder:Hero:partner"
    assert scorecard.mode_spec("ladder:Hero", "duel") == "ladder:Hero"
    assert scorecard.mode_spec("ladder:Hero:lobby", "teams") == "ladder:Hero:lobby"
    assert scorecard.mode_spec("scripted:0.9", "lobby") == "scripted:0.9"
    assert scorecard.mode_spec("Old=ladder:Hero", "lobby") == "Old=ladder:Hero:lobby"
    log = tmp_path / "scorecards.jsonl"
    rows = [("Old", "duel", {"elo": [1500.0, 1520.0]}), ("Old", "duel", {"elo": [1600.0, 1620.0]}),
            ("New", "trials", {"seconds": [80.0, 82.0], "cleared": [0.9, 1.0]})]
    log.write_text("".join(json.dumps({"label": a, "mode": b, "values": c}) + "\n" for a, b, c in rows))
    scorecard.main(["--show", "--log", str(log)])
    out = capsys.readouterr().out
    assert "1610" in out and "1510" not in out and "81.0" in out and "95.0%" in out


def test_a_report_tables_each_mission_and_grades_each_trial_run(tmp_path, capsys, monkeypatch):
    import json
    import math
    import tomllib

    from keyumi.training import report

    monkeypatch.setattr(report, "reports_dir", lambda: tmp_path / "reports")
    # An interval that stays inside 0 to 1 at either end.
    low, high = report.wilson(0, 10)
    assert low == 0.0 and 0.2 < high < 0.35
    low, high = report.wilson(10, 10)
    assert high == 1.0 and 0.65 < low < 0.8
    limits = {"par": 4.0, "pro": 6.0, "mid": 12.0}
    assert [report.grade(s, limits) for s in (5.0, 6.0, 9.0, 30.0, math.inf)] == \
        ["pro", "pro", "mid", "beginner", "miss"]

    content = report.find_content()
    assert len(content) == 17 and content[-2].survival and not content[0].survival
    assert [each.key for each in report.chosen(content, ["05", "survival"])] == ["05_crypt_of_imps", "survival"]
    rival = report.chosen(content, ["05"])[0]
    # Alone, the rival is the second seat.
    assert rival.load(1).active_players == 2 and rival.load().active_players == 3

    assert report.main(["missions", "scripted:0.9", "--only", "01", "--games", "3", "--minutes", "2"]) == 0
    out = capsys.readouterr().out
    assert "01 First Blood" in out and "first-try clear" in out
    assert (tmp_path / "reports" / "missions-latest.md").is_file()
    entry = json.loads((tmp_path / "reports" / "results.jsonl").read_text().splitlines()[-1])
    assert entry["content"] == "01_first_blood" and entry["games"] == 3
    assert entry["cleared"] == 0 or entry["median_clear_s"] > 0
    assert report.main(["show"]) == 0
    assert "scripted:0.9" in capsys.readouterr().out
    # Training weights from it: more where it fails, the floor where it clears, the mean where unmeasured.
    rate = entry["clear_rate"]
    weights = report.focus_weights("scripted:0.9", ["01_first_blood", "horde"], floor=0.15)
    assert weights == pytest.approx([1.15 - rate, 1.15 - rate])
    with pytest.raises(report.SpecError):
        report.focus_weights("nobody", ["01_first_blood"])

    bands, replays = tmp_path / "bands.toml", tmp_path / "runs"
    assert report.main(["trials", "bots/speedrunner.kmlp@t1.0", "--stages", "pillars", "--runs", "4",
                        "--calibrate", "--bands", str(bands), "--replays", str(replays)]) == 0
    written = tomllib.loads(bands.read_text())["pillars"]
    assert written["pro"] == pytest.approx(written["par"] * report.PRO, abs=0.01)
    # A run of the speedrunner's own median is within par, so pro.
    assert (replays / "pillars" / "pro.kreplay").is_file() and (replays / "playlist.toml").is_file()
    assert "| bot" in capsys.readouterr().out


# ---------------------------------------------------------------------------
# Moments and the evolution of a run
# ---------------------------------------------------------------------------


def _recorded_coop_games(tmp_path, games=3):
    from keyumi.rulesets import CONFIG, load_config
    from keyumi.training.evaluate import ScriptedAgent, play

    config = load_config(CONFIG / "modes" / "coop_stages.toml")
    seats = [ScriptedAgent(0.8, 1), ScriptedAgent(0.8, 2)]
    result = play(config, seats, games, seed=11, max_ticks=60 * 60, record=True)
    paths = []
    for index in range(games):
        path = tmp_path / "games" / f"coop-{index + 1}.kreplay"
        path.parent.mkdir(parents=True, exist_ok=True)
        try:
            result.sim.save_replay(index, str(path))
        except ValueError:
            continue
        paths.append(path)
    return paths


def test_scanning_a_recorded_game_finds_its_falls_and_kills(tmp_path):
    from keyumi._core import scan_replay

    paths = _recorded_coop_games(tmp_path)
    assert paths
    found = scan_replay(str(paths[0]))
    kinds = [moment["kind"] for moment in found["moments"]]
    assert "kill" in kinds and "wave" in kinds
    # In tick order, each on a round the replay has.
    ticks = [moment["tick"] for moment in found["moments"]]
    assert ticks == sorted(ticks)
    assert all(0 <= moment["round"] < len(found["round_ticks"]) for moment in found["moments"])
    # A monster that felled someone is named; its kind fought and is counted.
    for moment in found["moments"]:
        if moment["kind"] == "death" and moment["other"] >= MAX_PLAYERS:
            assert moment["monster"] in found["kinds"]
    assert sum(stats["spawned"] for stats in found["kinds"].values()) >= sum(k == "kill" for k in kinds)


def test_moments_filter_and_their_playlist_reads_back(tmp_path):
    import tomllib

    from keyumi.training import moments

    paths = _recorded_coop_games(tmp_path)
    all_found = [m for path in paths for m in moments.scan(path)[0]]
    kills = [m for m in all_found if moments.keep(m, ["kill"], None, None)]
    assert kills and all(m.kind == "kill" for m in kills)
    by_monster = [m for m in all_found if moments.keep(m, None, None, "monster")]
    assert all(m.monster is not None for m in by_monster)
    seat_two = [m for m in all_found if moments.keep(m, None, 1, None)]
    assert all(m.seat == 1 for m in seat_two)
    assert len(moments.spread(list(range(10)), 3)) == 3 and moments.spread([1, 2], 5) == [1, 2]

    playlist = tmp_path / "out" / "playlist.toml"
    clips = [(m.replay, m.round, m.tick, m.label()) for m in kills[:3]]
    moments.write_playlist(playlist, clips)
    read = tomllib.loads(playlist.read_text())["clip"]
    assert len(read) == len(clips)
    assert (playlist.parent / read[0]["replay"]).resolve() == clips[0][0].resolve()
    assert read[0]["round"] == clips[0][1] + 1 and read[0]["tick"] == clips[0][2] and read[0]["label"] == clips[0][3]

    assert moments.main([str(tmp_path / "games"), "--kind", "kill", "--out", str(tmp_path / "found")]) == 0
    assert (tmp_path / "found" / "moments.toml").exists() and (tmp_path / "found" / "playlist.toml").exists()


def test_evolution_plays_each_checkpoint_on_the_same_games(tmp_path, capsys):
    import json

    from keyumi.training import evolution

    torch.manual_seed(0)
    for steps in (1000, 2000, 3000):
        export_policy(ActorCritic((16,)), tmp_path / f"policy-{steps}.kmlp")
    export_policy(ActorCritic((16,)), tmp_path / "policy-latest.kmlp")
    available = evolution.checkpoints(tmp_path)
    assert [steps for steps, _ in available] == [1000, 2000, 3000]
    assert [s for s, _ in evolution.choose(available, None, 2)] == [1000, 3000]
    assert [s for s, _ in evolution.choose(available, [evolution.parse_steps("2.2k")], 6)] == [2000]
    assert evolution.parse_steps("5M") == 5_000_000 and evolution.steps_label(25_000_000) == "25M"

    assert evolution.main([str(tmp_path), "--modes", "config/modes/duel.toml", "--count", "2", "--games", "2"]) == 0
    summary = json.loads((tmp_path / "evolution" / "summary.json").read_text())
    assert [row["steps"] for row in summary["rows"]] == [1000, 3000]
    assert all(row["games"] >= 1 for row in summary["rows"])
    assert (tmp_path / "evolution" / "1000").is_dir()
    assert "won" in capsys.readouterr().out
