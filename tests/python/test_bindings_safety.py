"""What the bindings promise beyond the numbers: buffers only Python should
write are the only writable ones, a batch refuses a second thread instead of
racing it, a reset batch plays as a new one would, and a value Python hands a
config converts the way the ruleset reader converts it."""

from __future__ import annotations

import math
import pathlib
import sys
import threading

import numpy as np
import pytest
from keyumi import GameConfig, load_config
from keyumi._core import BatchSim, MlpPolicy, SimGroup

ROOT = pathlib.Path(__file__).resolve().parents[2]
POLICY = ROOT / "bots" / "hero.kmlp"


def mode(name: str) -> GameConfig:
    return load_config(ROOT / "config" / "modes" / f"{name}.toml")


def test_only_the_actions_are_writable():
    sim = BatchSim(2, mode("duel"))
    sim.actions[0, 0, 0] = 1
    assert sim.actions[0, 0, 0] == 1
    for name in ("observations", "terminal_observations", "events", "dones", "winners"):
        view = getattr(sim, name)
        assert not view.flags.writeable, name
        with pytest.raises(ValueError):
            view[(0,) * view.ndim] = 1


def test_a_second_thread_on_a_busy_batch_is_refused():
    # The step lets go of the GIL, so the other thread runs while it is under
    # way, and finds the batch busy rather than stepping it at the same time.
    sim = BatchSim(512, mode("brawl8"), threads=1)
    refused = []
    done = threading.Event()

    def keep_stepping():
        for _ in range(100):
            sim.step()
        done.set()

    worker = threading.Thread(target=keep_stepping)
    worker.start()
    while not done.is_set() and not refused:
        try:
            sim.step()
        except RuntimeError as error:
            refused.append(str(error))
    worker.join()
    assert refused and "busy" in refused[0]
    # And it is fine once the other is done with it.
    sim.step()


def test_a_group_takes_its_batches_for_its_step():
    first, second = BatchSim(2, mode("duel")), BatchSim(2, mode("duel"))
    group = SimGroup([first, second], threads=2)
    group.step()
    first.step()


@pytest.mark.skipif(not POLICY.exists(), reason="no shipped policy to load")
def test_a_policy_is_held_once_not_once_a_call():
    sim = BatchSim(4, mode("duel"))
    policy = MlpPolicy(str(POLICY), temperature=1.0)
    sim.fill_mlp_actions(1, policy, seed=3)
    held = sys.getrefcount(policy)
    for _ in range(50):
        sim.fill_mlp_actions(1, policy, seed=3)
    assert sys.getrefcount(policy) == held
    with pytest.raises(TypeError):
        sim.fill_mlp_actions(1, object(), seed=3)


@pytest.mark.skipif(not POLICY.exists(), reason="no shipped policy to load")
def test_a_reset_batch_samples_a_policy_as_a_new_one_would():
    sim = BatchSim(8, mode("duel"))
    policy = MlpPolicy(str(POLICY), temperature=1.0)

    def play():
        sim.reset(5)
        chosen = []
        for _ in range(40):
            sim.fill_mlp_actions(1, policy, seed=11)
            chosen.append(np.array(sim.actions[:, 1, :], copy=True))
            sim.step()
        return np.stack(chosen)

    assert np.array_equal(play(), play())


def test_out_of_range_values_saturate_as_the_reader_does():
    config = GameConfig()
    config.arena_half_width = 1e300
    assert config.arena_half_width == pytest.approx(2147483647 / 65536)
    config.arena_half_width = -1e300
    assert config.arena_half_width == pytest.approx(-2147483648 / 65536)
    config.arena_half_width = math.nan
    assert config.arena_half_width == 0.0
    config.round_time = 1e300
    assert config.round_time == 2147483647
    config.sword_arc = 1e300
    assert 0.0 <= config.sword_arc < 360.0
