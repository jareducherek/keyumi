"""The training tools' plumbing: carrying a run on, seats, paths, TOML, bot names, and the ladder file.

Most need torch; they skip cleanly when the training extra is not installed.
"""

from __future__ import annotations

import argparse
import difflib
import os
import pathlib
import re
import shutil
import tomllib

import numpy as np
import pytest
from keyumi import paths
from keyumi.training import _common
from keyumi.training._common import BotSpecError, SpecError

try:
    import torch
except ImportError:  # the training extra is not installed
    torch = None

needs_torch = pytest.mark.skipif(torch is None, reason="training extra not installed")
REPO = pathlib.Path(__file__).resolve().parents[2]
FIXTURE = REPO / "tests" / "fixtures" / "ladder" / "ladder.txt"


# ---------------------------------------------------------------------------
# Seats, TOML strings, picking checkpoints
# ---------------------------------------------------------------------------


def test_seats_are_named_from_p1():
    assert _common.seat_arg("1") == 0 and _common.seat_arg("P2") == 1 and _common.seat_arg("p8") == 7
    for wrong, reason in (("0", "counted from 1"), ("9", "no seat 9"), ("-1", "no seat -1"), ("two", "not a seat")):
        with pytest.raises(argparse.ArgumentTypeError, match=reason):
            _common.seat_arg(wrong)
    assert _common.seat_name(0) == "P1"


@needs_torch
def test_a_seat_of_zero_is_a_clear_error_on_every_command_line(capsys):
    from keyumi.training import evaluate, evolution, imitate, moments, train_selfplay

    for main, argv in ((train_selfplay.main, ["--learner-seat", "0"]), (imitate.main, ["--seat", "0"]),
                       (evaluate.main, ["wins", "scripted:1", "--config", "duel", "--seat", "0"]),
                       (evolution.main, ["runs/none", "--seat", "0"]), (moments.main, ["runs/none", "--seat", "0"])):
        with pytest.raises(SystemExit) as stopped:
            main(argv)
        assert stopped.value.code == 2
        assert "there is no seat 0" in capsys.readouterr().err


def test_toml_strings_survive_quotes_backslashes_and_control_characters():
    for text in ['plain', 'say "hi"', r"C:\Users\robin\bots\hero.kmlp", "tab\tnew\nline\r", "bell\x07 del\x7f",
                 "ünïcødé ✓ 🏹", ""]:
        assert tomllib.loads(f"value = {_common.toml_string(text)}")["value"] == text


def test_evenly_spaced_picks_run_from_the_first_to_the_last():
    assert _common.evenly_spaced(10, 4) == [0, 3, 6, 9]
    assert _common.evenly_spaced(1, 3) == [0, 0, 0] and _common.evenly_spaced(0, 3) == []
    assert _common.spread(list("abcdefghij"), 3) == ["a", "e", "j"]
    assert _common.spread([1, 2], 5) == [1, 2] and _common.spread([1, 2, 3], None) == [1, 2, 3]


def test_checkpoints_are_the_numbered_exports_in_step_order(tmp_path):
    for name in ("policy-3000.kmlp", "policy-100.kmlp", "policy-latest.kmlp", "policy-12.kmlp.bak", "x.kmlp"):
        (tmp_path / name).write_bytes(b"")
    assert [step for step, _ in _common.checkpoints(tmp_path)] == [100, 3000]
    assert _common.checkpoint_step(tmp_path / "policy-latest.kmlp") is None


# ---------------------------------------------------------------------------
# Paths
# ---------------------------------------------------------------------------


@pytest.fixture
def fresh_root(monkeypatch):
    """Clears the cached root around a test that moves it."""
    paths.find_root.cache_clear()
    yield monkeypatch
    paths.find_root.cache_clear()


def test_the_root_is_this_checkout_from_any_working_directory(fresh_root, tmp_path):
    fresh_root.delenv(paths.ENV, raising=False)
    fresh_root.chdir(tmp_path)
    assert paths.root() == REPO
    assert paths.config_dir() == REPO / "config" and paths.runs_dir() == REPO / "runs"
    from keyumi import rulesets

    assert rulesets.CONFIG.resolve() == (REPO / "config").resolve()


def test_keyumi_root_points_the_tools_elsewhere(fresh_root, tmp_path):
    (tmp_path / "config").mkdir()
    shutil.copyfile(REPO / "config" / "ruleset.toml", tmp_path / "config" / "ruleset.toml")
    fresh_root.setenv(paths.ENV, str(tmp_path))
    assert paths.root() == tmp_path.resolve() and paths.bots_dir() == tmp_path.resolve() / "bots"
    fresh_root.setenv(paths.ENV, str(tmp_path / "nowhere"))
    paths.find_root.cache_clear()
    with pytest.raises(paths.RootNotFound, match="KEYUMI_ROOT"):
        paths.root()


# ---------------------------------------------------------------------------
# Bot names
# ---------------------------------------------------------------------------


def test_a_bot_that_names_nothing_is_a_bot_spec_error(tmp_path):
    from keyumi.training.evaluate import parse_agent

    ladder = tmp_path / "ladder.txt"
    ladder.write_text("[tier]\nname = Hero\nkind = mlp\npath = hero.kmlp\n")
    for spec, reason in (("scripted:fast", "not a skill"), (str(tmp_path / "gone.kmlp"), "no policy at"),
                         ("ladder:Nobody", "no ladder tier"), ("ladder:Hero:sidekick", "no role"),
                         ("ladder:Hero", "no policy at"), (f"{tmp_path / 'gone.kmlp'}@tx", "not a temperature")):
        with pytest.raises(BotSpecError, match=reason):
            parse_agent(spec, ladder=ladder)
    assert issubclass(BotSpecError, SpecError) and issubclass(SpecError, ValueError)


def test_the_tools_turn_a_bad_bot_into_a_message(capsys):
    from keyumi.training import evaluate, trials

    for main, argv in ((evaluate.main, ["elo", "scripted:1", "scripted:nope"]),
                       (trials.main, ["scripted:1", "ladder:Nobody:lobby"])):
        with pytest.raises(SystemExit) as stopped:
            main(argv)
        assert stopped.value.code == 2 and "error:" in capsys.readouterr().err


def test_hiscores_are_valid_toml_whatever_the_names(tmp_path):
    from keyumi.training import trials

    stages = trials.find_stages()[:1]
    result = trials.Result('Robin "Hood"', spec=r"C:\bots\hood.kmlp@t1.0")
    result.times[stages[0].name] = np.array([600.0, float("inf")])
    result.replays[stages[0].name] = tmp_path / "best" / stages[0].name / "robin.kreplay"
    path = tmp_path / "hiscores.toml"
    trials.write_hiscores(path, [result], stages)
    runs = tomllib.loads(path.read_text())["runs"]
    assert runs[0]["name"] == 'Robin "Hood"' and runs[0]["seats"] == [r"C:\bots\hood.kmlp@t1.0"]
    assert runs[0]["replay"] == f"best/{stages[0].name}/robin.kreplay"


# ---------------------------------------------------------------------------
# The ladder file: Python writes it, the client and the tools read it
# ---------------------------------------------------------------------------


def write_fixture_ladder(out: pathlib.Path) -> pathlib.Path:
    """The fixture tests/cpp/test_ladder.cpp reads, written by the real writer from made-up runs.

    Run from a folder holding runs/ so the sources it records are relative.
    """
    from keyumi.training import build_ladder
    from keyumi.training.evaluate import KmlpAgent, ScriptedAgent

    class Unplayed(KmlpAgent):
        """A trained competitor whose file is never opened, so the fixture needs no real policy."""

        def __init__(self, path: str, temperature: float = 0.0) -> None:
            self.path, self.temperature, self.seed = pathlib.Path(path), temperature, 1
            self.spec = self.label = path

    sources = ["runs/duel/policy-20000000.kmlp", "runs/duel/policy-40000000.kmlp", "runs/lobby/policy-5000000.kmlp",
               "runs/lobby/policy-40000000.kmlp", "runs/partner/policy-40000000.kmlp",
               "runs/solo/policy-25000000.kmlp"]
    for source in sources:
        pathlib.Path(source).parent.mkdir(parents=True, exist_ok=True)
        pathlib.Path(source).write_bytes(b"not a real policy")
    tiers = [("Novice", 1123.4, ScriptedAgent(0.0)), ("Adept", 1500.0, ScriptedAgent(0.6)),
             ("Mythic", 1990.6, Unplayed(sources[1], 0.5)), ("Champion", 1810.2, Unplayed(sources[0]))]
    roles = {"lobby": [(pathlib.Path(sources[2]), 0.25), (pathlib.Path(sources[3]), 0.5)],
             "partner": [(pathlib.Path(sources[4]), 0.4)], "solo": [(pathlib.Path(sources[5]), 41.5)]}
    header = ("Fixture for tests/cpp/test_ladder.cpp, written by keyumi.training.build_ladder.write_ladder\n"
              "(tests/python/test_tools.py checks the writer still writes exactly this).")
    return build_ladder.write_ladder(out, tiers, 0x0123456789ABCDEF, header, roles)


def test_the_ladder_writer_still_writes_the_fixture_the_client_is_tested_on(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    written = write_fixture_ladder(tmp_path / "bots").read_text()
    expected = FIXTURE.read_text()
    # The observation's size is written too, and is no business of this test's.
    written = re.sub(r"(?m)^observation_size = \d+$", re.search(r"(?m)^observation_size = \d+$", expected)[0],
                     written)
    assert written == expected, (
        "build_ladder.write_ladder no longer writes tests/fixtures/ladder/ladder.txt. If the format changed on "
        "purpose, copy the new file over it and update tests/cpp/test_ladder.cpp, which reads it:\n"
        + "".join(difflib.unified_diff(expected.splitlines(True), written.splitlines(True), "fixture", "written")))
    assert sorted(path.name for path in (tmp_path / "bots").iterdir()) == [
        "champion-lobby.kmlp", "champion-partner.kmlp", "champion-solo.kmlp", "champion.kmlp", "ladder.txt",
        "mythic-lobby.kmlp", "mythic-partner.kmlp", "mythic-solo.kmlp", "mythic.kmlp"]


def test_the_tools_read_the_fixture_as_the_client_does():
    from keyumi.training.evaluate import read_ladder

    tiers = read_ladder(FIXTURE)
    assert list(tiers) == ["novice", "adept", "mythic", "champion"]
    assert tiers["novice"]["kind"] == "scripted" and float(tiers["novice"]["skill"]) == 0.0
    assert tiers["champion"]["path"] == "champion.kmlp" and tiers["champion"]["lobby_path"] == "champion-lobby.kmlp"
    assert tiers["champion"]["monsters_path"] == "champion-partner.kmlp" and "team_path" not in tiers["champion"]
    assert tiers["champion"]["solo_path"] == "champion-solo.kmlp" and float(tiers["mythic"]["solo_score"]) == 41.5
    assert float(tiers["mythic"]["temperature"]) == 0.5
    assert all(int(tier["ruleset_hash"], 0) == 0x0123456789ABCDEF for tier in tiers.values())


def test_solo_policies_go_into_the_ladder_there_is_evenly_spaced_above_the_scripted_bot(tmp_path, monkeypatch):
    from keyumi.training import build_ladder
    from keyumi.training.evaluate import read_ladder

    measured = [(pathlib.Path(f"p{score}.kmlp"), float(score)) for score in (20, 31, 38, 44, 50, 53)]
    # From the scripted bot's 29 up to the best, 53, in two steps: 41 and 53.
    assert [score for _, score in build_ladder.solo_picks(measured, 29.0, 2)] == [38.0, 53.0]
    assert [score for _, score in build_ladder.solo_picks(measured[:1], 29.0, 2)] == [20.0, 20.0]

    monkeypatch.chdir(tmp_path)
    out = tmp_path / "bots"
    before = write_fixture_ladder(out).read_text()
    picks = []
    for name, score in (("weak", 40.0), ("strong", 52.0)):
        (tmp_path / f"{name}.kmlp").write_bytes(name.encode())
        picks.append((tmp_path / f"{name}.kmlp", score))
    build_ladder.add_solo(out, picks[::-1], "Solo policies added by a test, first.")
    build_ladder.add_solo(out, picks, "Solo policies added by a test.")
    # Done twice, the second replaces the first: its tiers' policies and its note.
    assert "first" not in (out / "ladder.txt").read_text()
    tiers = read_ladder(out / "ladder.txt")
    # Weakest first by Elo: Champion (1810) then Mythic (1991).
    assert (out / tiers["champion"]["solo_path"]).read_bytes() == b"weak"
    assert (out / tiers["mythic"]["solo_path"]).read_bytes() == b"strong"
    assert tiers["mythic"]["solo_score"] == "52.0" and tiers["mythic"]["monsters_path"] == "mythic-partner.kmlp"
    assert "# Solo policies added by a test." in (out / "ladder.txt").read_text()
    # Everything else is as it was: only the solo lines and the note differ.
    def without_solo(text: str) -> list[str]:
        return [line for line in text.splitlines()
                if not line.startswith(build_ladder.SOLO_KEYS) and line != "#" and "added by a test" not in line]

    assert without_solo((out / "ladder.txt").read_text()) == without_solo(before)
    # And the solo policies it named before are gone, not left looking current.
    assert sorted(p.name for p in out.glob("*-solo.kmlp")) == ["champion-solo.kmlp", "mythic-solo.kmlp"]


def test_a_ladder_rebuild_that_fails_leaves_the_last_ladder_whole(tmp_path, monkeypatch):
    from keyumi.training import build_ladder
    from keyumi.training.evaluate import KmlpAgent, ScriptedAgent

    monkeypatch.chdir(tmp_path)
    out = tmp_path / "bots"
    write_fixture_ladder(out)
    before = {path.name: path.read_bytes() for path in out.iterdir()}

    class Missing(KmlpAgent):
        def __init__(self) -> None:
            self.path, self.temperature, self.seed = tmp_path / "gone.kmlp", 0.0, 1

    with pytest.raises(FileNotFoundError):
        build_ladder.write_ladder(out, [("Adept", 1500.0, ScriptedAgent(0.6)), ("Hero", 1900.0, Missing())], 1, "x")
    assert {path.name: path.read_bytes() for path in out.iterdir()} == before

    # A rebuild that works takes the old ladder's files away, and nothing else.
    (out / "speedrunner.kmlp").write_bytes(b"not the ladder's")
    build_ladder.write_ladder(out, [("Adept", 1500.0, ScriptedAgent(0.6))], 1, "x")
    assert sorted(path.name for path in out.iterdir()) == ["ladder.txt", "speedrunner.kmlp"]


# ---------------------------------------------------------------------------
# Moments go to runs/moments
# ---------------------------------------------------------------------------


def test_moments_write_under_runs_by_default_not_beside_the_replays(fresh_root, tmp_path):
    from keyumi.rulesets import CONFIG, load_config
    from keyumi.training import moments
    from keyumi.training.evaluate import ScriptedAgent, play

    config = load_config(CONFIG / "modes" / "coop_stages.toml")
    result = play(config, [ScriptedAgent(0.8, 1), ScriptedAgent(0.8, 2)], 1, seed=11, max_ticks=60 * 60, record=True)
    games = tmp_path / "games"
    games.mkdir()
    result.sim.save_replay(0, str(games / "coop.kreplay"))
    before = sorted(path.relative_to(games) for path in games.rglob("*"))

    root = tmp_path / "checkout"
    (root / "config").mkdir(parents=True)
    shutil.copyfile(REPO / "config" / "ruleset.toml", root / "config" / "ruleset.toml")
    fresh_root.setenv(paths.ENV, str(root))
    assert moments.main([str(games), "--seat", "1"]) == 0
    assert (root / "runs" / "moments" / "moments.toml").is_file()
    assert sorted(path.relative_to(games) for path in games.rglob("*")) == before


# ---------------------------------------------------------------------------
# Training: carrying a run on, seats, and small mistakes
# ---------------------------------------------------------------------------

COMMON = ["--config", "config/modes/duel.toml", "--envs", "8", "--n-steps", "16", "--batch-size", "64",
          "--n-epochs", "1", "--hidden", "16", "16", "--device", "cpu", "--snapshot-every", "128"]


def _checkpoint(path: pathlib.Path) -> dict:
    from keyumi.policy import ActorCritic

    return ActorCritic.load(path)[1]


@needs_torch
def test_the_pool_comes_back_as_it_was_saved():
    from keyumi._core import OBSERVATION_SIZE
    from keyumi.opponents import OpponentPool, SnapshotOpponent
    from keyumi.policy import ActorCritic

    pool = OpponentPool(max_snapshots=2, seed=3)
    for step in (10, 20, 30):
        pool.snapshot(ActorCritic((8, 8)), step=step)
    pool.assign(5)
    obs = np.random.default_rng(1).standard_normal((32, OBSERVATION_SIZE)).astype(np.float32)
    assignment = np.array([1, 2] * 16)
    pool.act(assignment, obs)
    state = pool.state_dict()

    again = OpponentPool(max_snapshots=2, seed=99)
    again.load_state_dict(state)
    assert again.labels() == pool.labels() == ["scripted", "step-20", "step-30"]
    assert [e.slot for e in again.entries if isinstance(e, SnapshotOpponent)] == \
        [e.slot for e in pool.entries if isinstance(e, SnapshotOpponent)]
    assert again._free_slots == pool._free_slots and again._next_slot == pool._next_slot
    np.testing.assert_array_equal(again.assign(64), pool.assign(64))
    np.testing.assert_array_equal(again.act(assignment, obs), pool.act(assignment, obs))


@needs_torch
def test_a_checkpoint_brings_back_the_steps_the_pool_and_the_random_state(tmp_path):
    from keyumi.policy import ActorCritic
    from keyumi.ppo import PPO, PPOConfig
    from keyumi.vec_env import KeyumiVecEnv

    config = PPOConfig(n_steps=16, batch_size=64, n_epochs=1)
    ppo = PPO(KeyumiVecEnv(num_envs=8, seed=1), ActorCritic((16,)), config, device="cpu")
    ppo.learn(256, lambda trainer, episodes: trainer.env.opponents.snapshot(trainer.policy, trainer.steps))
    ppo.save(tmp_path / "run.pt")
    saved = _checkpoint(tmp_path / "run.pt")
    torch.rand(100)  # the random state moves on after the save...

    carried = PPO.load(tmp_path / "run.pt", KeyumiVecEnv(num_envs=8, seed=1), device="cpu", carry_on=True)
    # ...and loading puts it back.
    assert carried.steps == 256 and carried.checkpoint["steps"] == 256
    assert torch.equal(torch.get_rng_state(), saved["torch_rng"])
    assert carried._rng.bit_generator.state == saved["numpy_rng"]
    assert carried.env.opponents.labels() == ppo.env.opponents.labels() == ["scripted", "step-128", "step-256"]
    np.testing.assert_array_equal(carried.env.opponents.assign(32), ppo.env.opponents.assign(32))
    # Without carry_on a checkpoint only lends its weights.
    fresh = PPO.load(tmp_path / "run.pt", KeyumiVecEnv(num_envs=8, seed=1), device="cpu")
    assert fresh.steps == 0 and fresh.env.opponents.labels() == ["scripted"]


@needs_torch
def test_a_run_carried_on_picks_up_where_it_stopped(tmp_path, capsys):
    from keyumi.training import train_selfplay

    # 512 steps in one go, and the same run stopped at 256 and carried on from its checkpoint.
    train_selfplay.main([*COMMON, "--steps", "512", "--save-dir", str(tmp_path), "--name", "straight"])
    train_selfplay.main([*COMMON, "--steps", "256", "--save-dir", str(tmp_path), "--name", "stopped"])
    capsys.readouterr()
    stopped = tmp_path / "stopped"
    train_selfplay.main([*COMMON, "--steps", "512", "--resume", str(stopped / "checkpoint-256.pt")])
    assert "carrying stopped on from checkpoint-256.pt at step 256, pool of 3" in capsys.readouterr().out

    straight, carried = _checkpoint(tmp_path / "straight" / "final.pt"), _checkpoint(stopped / "final.pt")
    assert straight["steps"] == carried["steps"] == 512
    assert [s["label"] for s in carried["pool"]["snapshots"]] == [s["label"] for s in straight["pool"]["snapshots"]]
    assert carried["selfplay"] == {**straight["selfplay"], "outcomes": carried["selfplay"]["outcomes"]}
    assert carried["selfplay"]["snapshots"] == 4 and carried["selfplay"]["next_snapshot"] == 640
    assert sorted(p.name for p in stopped.glob("*.kmlp")) == sorted(p.name for p in (tmp_path / "straight").glob(
        "*.kmlp"))
    # Asking for no more steps than it has played does nothing.
    assert train_selfplay.main([*COMMON, "--steps", "512", "--resume", str(stopped / "final.pt")]) == 0
    assert "nothing to do" in capsys.readouterr().out


@needs_torch
def test_a_checkpoint_under_a_new_name_starts_a_new_run(tmp_path, capsys):
    from keyumi.training import train_selfplay

    train_selfplay.main([*COMMON, "--steps", "256", "--save-dir", str(tmp_path), "--name", "first"])
    capsys.readouterr()
    train_selfplay.main([*COMMON, "--steps", "128", "--resume", str(tmp_path / "first" / "final.pt"),
                         "--save-dir", str(tmp_path), "--name", "second"])
    assert "starting from the weights in" in capsys.readouterr().out
    second = _checkpoint(tmp_path / "second" / "final.pt")
    assert second["steps"] == 128 and [s["label"] for s in second["pool"]["snapshots"]] == ["step-128"]


@needs_torch
def test_a_run_folder_in_use_is_refused_without_force(tmp_path, capsys):
    from keyumi.training import train_selfplay

    train_selfplay.main([*COMMON, "--steps", "128", "--save-dir", str(tmp_path), "--name", "taken"])
    with pytest.raises(SystemExit, match="already holds a run"):
        train_selfplay.main([*COMMON, "--steps", "128", "--save-dir", str(tmp_path), "--name", "taken"])
    capsys.readouterr()
    assert train_selfplay.main([*COMMON, "--steps", "128", "--save-dir", str(tmp_path), "--name", "taken",
                                "--force"]) == 0
    assert "--force: writing into" in capsys.readouterr().out
    # A checkpoint from before runs could be carried on is refused as one, not quietly restarted at step 0.
    old = tmp_path / "taken" / "checkpoint-128.pt"
    state = torch.load(old, weights_only=False)
    for key in ("steps", "pool", "numpy_rng", "torch_rng", "selfplay"):
        state.pop(key)
    torch.save(state, old)
    with pytest.raises(SystemExit, match="cannot be carried on"):
        train_selfplay.main([*COMMON, "--steps", "256", "--resume", str(old)])


@needs_torch
def test_rollouts_take_the_performance_cores_unless_told(tmp_path):
    from keyumi._core import DEFAULT_THREADS
    from keyumi.opponents import OpponentPool
    from keyumi.policy import ActorCritic
    from keyumi.ppo import PPO
    from keyumi.vec_env import KeyumiVecEnv

    assert PPO(KeyumiVecEnv(num_envs=4), ActorCritic((8,)), device="cpu")._nets.threads == DEFAULT_THREADS
    assert PPO(KeyumiVecEnv(num_envs=4), ActorCritic((8,)), device="cpu", rollout_threads=2)._nets.threads == 2
    assert OpponentPool()._nets.threads == DEFAULT_THREADS and OpponentPool(threads=3)._nets.threads == 3


@needs_torch
def test_small_mistakes_on_the_command_line_are_messages(tmp_path, capsys):
    from keyumi.training import train_selfplay

    for argv, message in ((["--reward", "foo"], "takes NAME=VALUE"), (["--reward", "kil=1"], "no reward weight"),
                          (["--reward", "kill=lots"], "is not a number"),
                          (["--learner-seat", "3"], "the learner's seat, P3, is not one of"),
                          (["--learner-seat", "2", "--evolution-every", "1"], "no P2, the learner's seat"),
                          (["--evolution-every", "1", "--evolution-modes", "nonsense"], "no mode nonsense")):
        with pytest.raises(SystemExit) as stopped:
            train_selfplay.main([*COMMON, "--save-dir", str(tmp_path), *argv])
        assert stopped.value.code == 2 and message in capsys.readouterr().err, argv
    assert not any(tmp_path.iterdir()), "a refused run should leave nothing behind"


@needs_torch
def test_an_evolution_pass_that_fails_is_reported_and_training_goes_on(tmp_path, capsys, monkeypatch):
    from keyumi.training import evolution, train_selfplay

    def broken(*args, **kwargs):
        raise RuntimeError("the evolution games broke")

    monkeypatch.setattr(evolution, "measure", broken)
    assert train_selfplay.main([*COMMON, "--steps", "256", "--save-dir", str(tmp_path), "--name", "evolving",
                                "--evolution-every", "1", "--evolution-modes", "config/modes/duel.toml"]) == 0
    assert "evolution failed, training goes on: RuntimeError: the evolution games broke" in capsys.readouterr().err
    assert (tmp_path / "evolving" / "final.pt").is_file()


@needs_torch
def test_the_summary_writer_is_closed_even_when_training_stops(tmp_path, monkeypatch):
    from keyumi.ppo import PPO
    from keyumi.training import train_selfplay

    closed = []
    original = train_selfplay.SelfPlay.close
    monkeypatch.setattr(train_selfplay.SelfPlay, "close", lambda self: (closed.append(True), original(self)))

    def interrupted(self, total_steps, callback=None):
        raise KeyboardInterrupt

    monkeypatch.setattr(PPO, "learn", interrupted)
    with pytest.raises(KeyboardInterrupt):
        train_selfplay.main([*COMMON, "--steps", "128", "--save-dir", str(tmp_path), "--name", "stopped"])
    assert closed == [True]


def test_recipes_carry_an_interrupted_run_on_and_name_seats_from_p1(tmp_path):
    from keyumi.training import recipes

    steps = {step.name: step for recipe in recipes.RECIPES.values() for step in recipe}
    assert steps["partner-bc"].args[steps["partner-bc"].args.index("--seat") + 1] == "2"
    assert steps["partner"].args[steps["partner"].args.index("--learner-seat") + 1] == "2"
    assert steps["rival"].args[steps["rival"].args.index("--learner-seat") + 1] == "3"

    duel = tmp_path / "duel"
    duel.mkdir()
    for steps_done in (5_000_000, 10_000_000):
        (duel / f"checkpoint-{steps_done}.pt").write_bytes(b"")
    args = recipes.command(steps["duel"], tmp_path, [])
    assert args[args.index("--resume") + 1] == str(duel / "checkpoint-10000000.pt") and "--force" not in args
    (tmp_path / "duel-bc").mkdir()
    (tmp_path / "duel-bc" / "tb").mkdir()
    assert "--force" in recipes.command(steps["duel-bc"], tmp_path, [])
    os.remove(duel / "checkpoint-5000000.pt")
    (duel / "final.pt").write_bytes(b"")
    args = recipes.command(steps["duel"], tmp_path, [])
    assert args[args.index("--resume") + 1] == str(tmp_path / "duel-bc" / "final.pt")
