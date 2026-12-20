"""The vectorized environment and the rulesets it is built from."""

from __future__ import annotations

import numpy as np
import pytest
from keyumi import GameConfig, load_config, load_configs
from keyumi._core import ACTION_COMPONENTS, ACTION_SIZES, OBSERVATION_SIZE
from keyumi.opponents import OpponentPool
from keyumi.rulesets import CONFIG, SUITES, config_keys, suite
from keyumi.vec_env import KeyumiVecEnv


def _zeros(env: KeyumiVecEnv) -> np.ndarray:
    return np.zeros((env.num_envs, ACTION_COMPONENTS), dtype=np.int64)


RNG = np.random.default_rng(0)


def _random(env: KeyumiVecEnv) -> np.ndarray:
    return np.stack([RNG.integers(0, ACTION_SIZES) for _ in range(env.num_envs)])


def _play_until_done(env: KeyumiVecEnv, ticks: int, actions=None) -> list[dict]:
    """The matches that ended on the first step any did."""
    for _ in range(ticks):
        _, rewards, dones, ended = env.step(_zeros(env) if actions is None else actions())
        assert np.all(np.isfinite(rewards))
        if dones.any():
            assert sorted(episode["index"] for episode in ended) == list(np.flatnonzero(dones))
            return ended
    pytest.fail(f"no match ended within {ticks} ticks")


def test_shapes_and_stepping():
    env = KeyumiVecEnv(num_envs=8, seed=1)
    observations = env.reset()
    assert observations.shape == (8, OBSERVATION_SIZE) and observations.dtype == np.float32
    assert len(ACTION_SIZES) == ACTION_COMPONENTS
    for _ in range(50):
        observations, rewards, dones, ended = env.step(_random(env))
        assert observations.shape == (8, OBSERVATION_SIZE) and np.all(np.isfinite(observations))
        assert rewards.shape == dones.shape == (8,) and len(ended) == int(dones.sum())
        assert np.all(np.isfinite(rewards))


def test_finished_episodes_are_reported():
    config = GameConfig()
    config.round_time = 25
    env = KeyumiVecEnv(num_envs=4, config=config, seed=1)
    env.reset()
    for episode in _play_until_done(env, 60):
        assert episode["outcome"] in {"win", "draw", "loss"} and episode["winner"] in {-1, 0, 1}
        assert episode["length"] <= 26 and np.isfinite(episode["return"])


def test_same_seed_replays_identically():
    envs = [KeyumiVecEnv(num_envs=4, seed=11) for _ in range(2)]
    first, second = (env.reset() for env in envs)
    np.testing.assert_array_equal(first, second)
    rng = np.random.default_rng(0)
    for _ in range(200):
        actions = np.stack([[rng.integers(0, size) for size in ACTION_SIZES] for _ in range(4)])
        a, b = (env.step(actions) for env in envs)
        for x, y in zip(a[:3], b[:3]):
            np.testing.assert_array_equal(x, y)


def test_a_team_win_counts_as_a_win():
    # Seats 0 and 2 against seat 1: an idle seat 0 still wins when seat 2 does.
    config = GameConfig.from_text("[match]\nplayer_count = 3\n[player.3]\nteam = 0\n")
    env = KeyumiVecEnv(num_envs=4, config=config, opponents=OpponentPool(scripted_skill=1.0), seed=2)
    env.reset()
    for episode in _play_until_done(env, int(config.round_time) + 5):
        assert episode["outcome"] == {0: "win", 1: "loss", -1: "draw"}[episode["winner"]]


def test_pvm_episodes_run_and_end():
    config = GameConfig.from_text(
        '[match]\nmode = "pvm"\nround_time = 600\n'
        '[[stages]]\n[[stages.waves]]\nspawns = [{ monster = "grunt", count = 2, delay = 0, interval = 30 }]\n'
        "[monster.grunt]\nhp = 20\n"
    )
    env = KeyumiVecEnv(num_envs=2, config=config, seed=1)
    env.reset()
    for episode in _play_until_done(env, 605, lambda: _random(env)):
        assert episode["outcome"] in {"win", "loss"}


def test_the_learner_can_play_another_seat():
    env = KeyumiVecEnv(num_envs=4, seed=1, learner_seat=1)
    env.reset()
    for _ in range(5):
        observations, *_ = env.step(_random(env))
    assert observations.shape == (4, OBSERVATION_SIZE)
    with pytest.raises(ValueError):
        KeyumiVecEnv(num_envs=2, seed=1, learner_seat=5)


def test_network_opponents_are_actually_played():
    pytest.importorskip("torch", reason="training extra not installed")
    from keyumi.policy import ActorCritic

    pool = OpponentPool(seed=0, scripted_weight=0.0)
    pool.snapshot(ActorCritic((8, 8)), step=0)
    env = KeyumiVecEnv(num_envs=8, opponents=pool, seed=1)
    env.reset()
    for _ in range(30):
        env.step(_zeros(env))
    # Seat 1 is driven by the snapshot, so its actions must not stay at the
    # zeros the learner is sending.
    assert np.any(env.sims[0].actions[:, 1, :] != 0)


def test_matches_spread_over_rulesets_of_different_sizes():
    configs = [load_config("config/modes/duel.toml"), load_config("config/modes/ffa4.toml")]
    env = KeyumiVecEnv(num_envs=7, config=configs, seed=1)
    assert [sim.count for sim in env.sims] == [4, 3] and [sim.seats for sim in env.sims] == [2, 4]
    assert env.reset().shape == (7, OBSERVATION_SIZE)
    for _ in range(4):
        observations, rewards, dones, _ = env.step(_random(env))
    assert observations.shape[0] == rewards.shape[0] == dones.shape[0] == 7
    # The scripted bot fills a lobby's every other seat.
    assert np.any(env.sims[1].actions[:, 3, :] != 0)
    with pytest.raises(ValueError):
        KeyumiVecEnv(num_envs=1, config=configs)


def test_rivals_play_at_their_rulesets_skill():
    config = load_config("config/modes/rival_practice.toml")
    env = KeyumiVecEnv(num_envs=2, config=config, seed=1)
    env.reset()
    env.step(_zeros(env))
    reference = KeyumiVecEnv(num_envs=2, config=config, seed=1)
    reference.reset()
    reference.sims[0].fill_scripted_actions(2, float(config.rival_skill), reference._parts[0].seed + 2)
    # The rival's seat was filled before the step, as the reference fills it.
    np.testing.assert_array_equal(env.sims[0].actions[:, 2, :], reference.sims[0].actions[:, 2, :])


def test_scripted_labels_are_the_learners_seat():
    env = KeyumiVecEnv(num_envs=3, config=load_configs(["config/modes/duel.toml"] * 2), seed=1, learner_seat=1)
    env.reset()
    labels = env.scripted_actions(1.0, 5)
    assert labels.shape == (3, ACTION_COMPONENTS)
    np.testing.assert_array_equal(labels[:2], env.sims[0].actions[:, 1, :])


def test_the_learner_takes_every_party_seat_and_every_starting_stage():
    config = load_config("config/campaign/02_wolf_run.toml")
    stages = int(config.stage_count)
    env = KeyumiVecEnv(num_envs=12, config=config, seed=1, learner_seat="party", stage_starts=True)
    part = env._parts[0]
    # Every pairing of a seat and a stage, and each match begins where it was told.
    assert len({(int(seat), stage) for seat, stage in zip(part.seats, part.sim.start_stages)}) == 2 * stages
    np.testing.assert_array_equal(part.sim.stage_indices(), part.sim.start_stages)
    observations = env.reset()
    np.testing.assert_array_equal(observations, part.sim.observations[np.arange(12), part.seats])
    actions = _random(env)
    env.step(actions)
    # The learner's actions went to its own seat in each match, and the scripted bot played the other.
    np.testing.assert_array_equal(part.sim.actions[np.arange(12), part.seats], actions)
    assert np.any(part.sim.actions[np.arange(12), 1 - part.seats] != actions)
    with pytest.raises(ValueError):
        KeyumiVecEnv(num_envs=2, seed=1, learner_seat="party")


def test_matches_spread_by_weight():
    from keyumi.vec_env import split

    assert split(10, [1, 3, 0.5]) == [2, 6, 2] and sum(split(512, [0.3] * 17)) == 512
    configs = [load_config("config/modes/duel.toml")] * 2
    # One each, then the other six in proportion.
    assert [sim.count for sim in KeyumiVecEnv(num_envs=8, config=configs, weights=[1, 3]).sims] == [3, 5]
    with pytest.raises(ValueError):
        KeyumiVecEnv(num_envs=8, config=configs, weights=[1])


def test_every_suite_loads_and_lays_its_mode_over_each_map():
    for name, entries in SUITES.items():
        configs = suite(name)
        assert len(configs) == len(entries) > 0, name
    trials = suite("trials")
    assert len({config.hash() for config in trials}) == len(trials) >= 10
    assert all(config.active_players == 1 for config in trials)
    assert load_configs(["ffa", "config/modes/duel.toml"])[-1].hash() == load_config(CONFIG / "modes/duel.toml").hash()
    with pytest.raises(ValueError, match="no suite"):
        suite("nonesuch")


def test_a_suite_stage_loads_on_its_own():
    pillars = load_config(CONFIG / "modes/trials.toml", "trial_pillars")
    assert [config.hash() for config in load_configs(["trials@pillars"])] == [pillars.hash()]
    assert [config.hash() for config in load_configs(["trials@trial_pillars"])] == [pillars.hash()]
    assert config_keys(["trials@pillars"]) == ["trials@trial_pillars"]
    with pytest.raises(ValueError, match="no stage 'nonesuch'"):
        load_configs(["trials@nonesuch"])
