"""The solo lab: the suite, the score and pars, the metrics rows and summary, the dashboard, the judge's
rule, and training's live evals and probes."""

from __future__ import annotations

import json
import math
import pathlib

import numpy as np
import pytest
from keyumi import load_config
from keyumi._core import TICK_RATE, BatchSim
from keyumi.rulesets import PARTIES, config_keys, rival_seats, suite
from keyumi.training import metrics, report

REPO = pathlib.Path(__file__).resolve().parents[2]


# ---------------------------------------------------------------------------
# The suite and the bindings the heatmaps draw from
# ---------------------------------------------------------------------------


def test_the_solo_suite_is_every_coop_ruleset_for_a_party_of_one():
    solo, coop = suite("solo"), suite("coop")
    assert PARTIES["solo"] == 1 and len(solo) == len(coop) == 17
    assert config_keys(["solo"]) == config_keys(["coop"])
    for alone, together in zip(solo, coop):
        assert alone.active_players == 1 + rival_seats(alone)
        assert rival_seats(alone) == rival_seats(together)
    # A mission with a rival keeps it, in the second seat.
    assert any(rival_seats(config) == 1 and config.active_players == 2 for config in solo)


def test_a_ruleset_gives_its_walls_and_ledges_and_a_batch_its_seats_at_once():
    pillars = load_config()
    assert len(pillars.walls) == pillars.wall_count == 17 and len(pillars.platforms) == pillars.platform_count == 3
    assert pillars.walls[1] == pytest.approx((0.0, 7.0, 3.0, 0.5))
    assert pillars.platforms[0] == pytest.approx((-4.5, 4.5, 1.5, False))
    sim = BatchSim(3, pillars, 5, 1)
    for _ in range(30):
        sim.step()
    states = np.asarray(sim.player_states(1))
    assert states.shape == (3, 6) and set(states[:, 5]) <= {0.0, 1.0}
    for index in range(3):
        assert tuple(states[index, :2]) == pytest.approx(sim.player_position(index, 1))


# ---------------------------------------------------------------------------
# The score and the pars
# ---------------------------------------------------------------------------


def _result(clear: float, median: float | None, games: int = 10, survival_s: float = 30.0) -> dict:
    cleared = round(clear * games)
    return {"games": games, "cleared": cleared, "clear_rate": cleared / games,
            "median_clear_s": median if cleared else math.nan, "median_s": survival_s}


def test_the_solo_score_weighs_clears_by_four_fifths_and_speed_by_one():
    results = {"a": _result(1.0, 20.0), "b": _result(0.5, 40.0), "c": _result(0.0, None),
               "survival": _result(0.1, 50.0, survival_s=95.0)}
    pars = {"a": 20.0, "b": 20.0}
    solo = report.solo_score(results, pars)
    # a: 100 * 1 * (0.8 + 0.2); b: 100 * 0.5 * (0.8 + 0.2 * 0.5); c: 0. Survival is not a course.
    assert solo["score"] == pytest.approx((100 + 45 + 0) / 3)
    assert solo["clear"] == pytest.approx(0.5) and solo["speed"] == pytest.approx(0.75)
    assert solo["survival_s"] == 95.0 and solo["survival_clear"] == pytest.approx(0.1)
    assert report.course_speed(_result(0.5, 10.0), 20.0) == 1.0  # faster than par counts as par
    assert report.course_speed(_result(0.5, 40.0), None) == 1.0  # no par yet
    assert report.course_speed(_result(0.0, None), 20.0) == 0.0


def test_pars_only_get_faster_and_need_enough_clears(tmp_path):
    path = tmp_path / "pars.toml"
    first = {"slow": {"a": _result(0.5, 30.0, games=20), "b": _result(0.2, 10.0, games=20)}}
    report.write_pars(path, report.calibrate_pars(path, first))
    assert report.read_pars(path) == {"a": 30.0}  # b cleared 4, under PAR_CLEARS
    second = {"fast": {"a": _result(0.5, 25.0, games=20)}, "slower": {"a": _result(1.0, 40.0, games=20)}}
    report.write_pars(path, report.calibrate_pars(path, second))
    assert report.read_pars(path) == {"a": 25.0}
    assert "fast, 50% cleared" in path.read_text()


def test_a_course_splits_its_stages_and_names_what_killed_the_party():
    stage_ticks = np.array([[60, 180, 300], [120, -1, -1], [-1, -1, -1]])
    course = report.Course(won=np.array([True, False, False]), ticks=np.array([300, 400, 90]),
                           stages=np.array([3, 1, 0]), kills=np.zeros(3), timed_out=np.zeros(3, dtype=bool),
                           stage_count=3, stage_ticks=stage_ticks,
                           deaths=[(1, 400, 1, "slime"), (2, 90, 0, "slime"), (2, 80, 0, "rival")])
    summary = course.summary()
    assert summary["stage_split_s"] == pytest.approx([90 / TICK_RATE, 2.0, 2.0])
    assert summary["stage_reached"] == pytest.approx([2 / 3, 1 / 3, 1 / 3])
    assert summary["deaths_by_cause"] == {"slime": 2, "rival": 1}
    assert summary["deaths_by_stage"] == {"1": 2, "2": 1}
    assert summary["p90_clear_s"] == pytest.approx(5.0)
    assert report.death_cause({"monster": "imp", "other": 9, "seat": 0}, 1) == "imp"
    assert report.death_cause({"monster": None, "other": 1, "seat": 0}, 1) == "rival"
    assert report.death_cause({"monster": None, "other": 0, "seat": 0}, 1) == "own arrow"
    assert report.death_cause({"monster": None, "other": -1, "seat": 0}, 1) == "hazard"


def test_focus_reads_the_report_on_the_party_it_trains():
    import tempfile

    rows = [{"kind": "missions", "label": "bot", "lead": "", "party": party, "content": "01_first_blood",
             "clear_rate": rate} for party, rate in ((0, 0.9), (1, 0.2))]
    with tempfile.NamedTemporaryFile("w", suffix=".jsonl", delete=False) as out:
        out.write("".join(json.dumps(row) + "\n" for row in rows))
    log = pathlib.Path(out.name)
    assert report.focus_weights("bot", ["01_first_blood"], results=log) == pytest.approx([0.25])
    assert report.focus_weights("bot", ["01_first_blood"], results=log, party=1) == pytest.approx([0.95])
    log.unlink()


# ---------------------------------------------------------------------------
# Rows, summaries, and the dashboard
# ---------------------------------------------------------------------------


def _row(course: report.Content, steps: int, clear: float, kind: str = "eval", causes: dict | None = None) -> dict:
    games = 20
    cleared = round(clear * games)
    row = {"schema": 1, "kind": kind, "steps": steps, "course": course.key, "title": course.title,
           "survival": course.survival, "games": games, "cleared": cleared, "clear_rate": cleared / games,
           "low": max(0.0, clear - 0.2), "high": min(1.0, clear + 0.2), "median_clear_s": 30.0 if cleared else None,
           "p90_clear_s": 45.0 if cleared else None, "median_s": 28.0, "stage_count": 2,
           "stage_split_s": [10.0, 20.0], "stage_reached": [0.8, clear], "deaths": sum((causes or {}).values()),
           "deaths_by_cause": causes or {}, "deaths_by_stage": {"1": sum((causes or {}).values())}}
    if kind == "probe":
        row["behaviour"] = {"idle": 0.1, "moving": 0.8, "held": {}, "presses_per_min": {"shoot": 30.0},
                            "airborne": 0.4, "speed": 5.0, "skills": {"stomp": 0.5}}
        row["heatmap"] = {"grid": [40, 30], "every": 10, "stages": [[[3, 4, 9], [10, 20, 2]], []]}
        row["games_played"] = [{"replay": f"{course.key}-1.kreplay", "won": True, "seconds": 31.0},
                               {"replay": f"{course.key}-2.kreplay", "won": False, "seconds": 12.0}]
    return row


def _write_run(run: pathlib.Path) -> None:
    rows = []
    for steps, clears in ((1_000_000, 0.5), (2_000_000, 0.6), (3_000_000, 0.3)):
        for course in metrics.solo_courses():
            bog = course.key == "04_the_bog"
            rows.append(_row(course, steps, clears if bog else 0.5, causes={"slime": 6, "grunt": 2} if bog else None))
    rows += [_row(course, 3_000_000, 0.4, "probe") for course in metrics.solo_courses()]
    metrics.append_rows(run / "metrics.jsonl", rows)


def test_a_runs_summary_is_strict_json_with_its_history_and_factual_flags(tmp_path):
    run = tmp_path / "exp"
    _write_run(run)
    summary = metrics.run_summary(run, pars={}, champion=None)
    assert summary["latest_step"] == 3_000_000 and summary["measured_by"] == "eval"
    assert [h["steps"] for h in summary["history"]] == [1_000_000, 2_000_000, 3_000_000]
    assert summary["milestones"] == [3_000_000]
    assert summary["courses"]["04_the_bog"]["clear"] == pytest.approx(0.3)
    assert "04_the_bog clear fell 30 points since 2M (60% to 30%)" in summary["flags"]
    assert "slime is 75% of deaths on 04_the_bog" in summary["flags"]
    json.loads(json.dumps(summary), parse_constant=lambda name: pytest.fail(f"{name} in summary.json"))


def test_the_dashboard_is_one_page_that_needs_nothing_from_elsewhere(tmp_path, monkeypatch):
    from keyumi.training import dashboard, lab

    monkeypatch.setattr(lab, "champion_dir", lambda: tmp_path / "bots")
    run = tmp_path / "exp"
    _write_run(run)
    summary = dashboard.render_run(run, pars={})
    page = (run / "dashboard.html").read_text()
    assert summary["score"] is not None and "04 The Bog" in page and "<svg" in page
    assert "data:image/png;base64," in page  # the heatmaps
    assert "http://" not in page and "https://" not in page and "src=" not in page
    markdown = (run / "dashboard.md").read_text()
    assert "| 04 The Bog" in markdown and "## Flags" in markdown and "from 2M to 3M" in markdown
    assert json.loads((run / "summary.json").read_text())["run"] == "exp"
    # A PNG the standard library can write and read back.
    image = dashboard.png(2, 1, bytes([255, 0, 0, 255, 0, 255, 0, 128]))
    assert image.startswith(b"\x89PNG") and b"IEND" in image


# ---------------------------------------------------------------------------
# The judge
# ---------------------------------------------------------------------------


def _scores(a: float, b: float, c: float | None = None) -> dict:
    scores = {"A": {"candidate": 30 + a, "against": 30.0}, "B": {"candidate": 30 + b, "against": 30.0}}
    if c is not None:
        scores["C"] = {"candidate": 30 + c, "against": 30.0}
    return scores


def test_a_candidate_is_promoted_only_when_both_seed_sets_and_the_holdout_agree():
    from keyumi.training import lab

    even = {"x": {"candidate": 0.5, "against": 0.5}}
    assert lab.verdict(_scores(2.0, 1.5), even)[0] == "pending"
    assert lab.verdict(_scores(2.0, 1.5, 1.0), even)[0] == "promoted"
    assert lab.verdict(_scores(2.0, 1.5, 0.1), even) == ("noise", "holdout gain +0.1 against +1.8 on A and B")
    assert lab.verdict(_scores(2.0, 1.5, -0.5), even)[0] == "noise"
    assert lab.verdict(_scores(2.0, 0.5), even)[0] == "noise"
    assert lab.verdict(_scores(-1.5, -2.0), even)[0] == "rejected"
    dropped = {"x": {"candidate": 0.3, "against": 0.5}}
    assert lab.verdict(_scores(5.0, 5.0, 5.0), dropped) == ("rejected", "x clear fell 20 points")


def test_an_experiments_steps_are_renamed_into_the_lab(tmp_path):
    from keyumi.training import lab

    steps = lab.experiment_steps("solo", "exp-01", tmp_path, 1_000_000, ["--envs", "64"])
    (bc, bc_args), (ppo, ppo_args) = steps
    assert bc.name == "exp-01-bc" and ppo.name == "exp-01" and ppo.resume == "exp-01-bc"
    assert ppo_args[ppo_args.index("--focus") + 1] == str(tmp_path / "exp-01-bc" / "policy-latest.kmlp")
    assert ppo_args[ppo_args.index("--resume") + 1] == str(tmp_path / "exp-01-bc" / "final.pt")
    assert ppo_args[-6:] == ["--steps", "1000000", "--name", "exp-01", "--save-dir", str(tmp_path)]
    assert "--envs" in ppo_args and "--envs" not in bc_args
    tune = lab.experiment_steps("solo-tune", "exp-02", tmp_path, None, [])[0][1]
    assert tune[tune.index("--resume") + 1].endswith("bots/solo/champion.pt")
    with pytest.raises(report.SpecError):
        lab.experiment_steps("duel", "exp-03", tmp_path, None, [])


def test_a_policy_is_carried_on_from_the_checkpoint_beside_it(tmp_path):
    from keyumi.training import lab

    for name in ("policy-100.kmlp", "checkpoint-100.pt", "policy-latest.kmlp", "final.pt", "policy-200.kmlp"):
        (tmp_path / name).write_bytes(b"")
    assert lab.checkpoint_for(tmp_path / "policy-100.kmlp") == tmp_path / "checkpoint-100.pt"
    assert lab.checkpoint_for(tmp_path / "policy-latest.kmlp") == tmp_path / "final.pt"
    assert lab.checkpoint_for(tmp_path / "policy-200.kmlp") is None


def test_the_field_names_a_tiers_partner_by_its_run_and_a_run_by_its_best_checkpoint(tmp_path, monkeypatch):
    from keyumi.training import evaluate, lab

    pytest.importorskip("torch", reason="training extra not installed")
    from keyumi.export import export_policy
    from keyumi.policy import ActorCritic

    run = tmp_path / "runs" / "mission"
    run.mkdir(parents=True)
    export_policy(ActorCritic((8,)), run / "policy-100.kmlp")
    (run / "checkpoint-100.pt").write_bytes(b"")
    monkeypatch.setattr(lab.paths, "root", lambda: tmp_path)
    ladder = {"mythic": {"name": "Mythic", "partner_source": "runs/mission/policy-100.kmlp"}}
    monkeypatch.setattr(evaluate, "read_ladder", lambda path=None: ladder)
    spec, policy = lab.resolve("ladder:Mythic:partner")
    assert policy == run / "policy-100.kmlp" and evaluate.parse_agent(spec).label == "Mythic-partner"
    spec, policy = lab.resolve(str(run))
    assert policy == run / "policy-100.kmlp" and evaluate.parse_agent(spec).label == "mission"
    assert lab.checkpoint_for(policy) == run / "checkpoint-100.pt"


def test_the_champion_file_reads_back_with_its_results(tmp_path, monkeypatch):
    from keyumi.training import lab

    monkeypatch.setattr(lab, "champion_dir", lambda: tmp_path)
    results = {"A": {"01_first_blood": {"games": 64, "cleared": 60, "clear_rate": 0.9375,
                                        "median_clear_s": 18.5, "median_s": 18.0, "p90_clear_s": math.nan}}}
    champion = lab.crown("scripted:1", "scripted:1.0", None, results, {"A": 30.4})
    assert champion["kind"] == "scripted" and champion["scores"]["A"] == pytest.approx(30.4)
    assert champion["results"]["A"]["01_first_blood"]["cleared"] == 60
    assert math.isnan(champion["results"]["A"]["01_first_blood"]["p90_clear_s"])
    assert lab.champion_spec(champion) == "scripted:1.0"


def test_the_labs_summary_counts_the_budget_and_the_stop_condition(tmp_path, monkeypatch):
    from keyumi.training import dashboard, lab

    monkeypatch.setattr(lab, "champion_dir", lambda: tmp_path / "bots")
    folder = tmp_path / "lab"
    folder.mkdir()
    (folder / "night.json").write_text(json.dumps({"started": "2026-11-21T00:00:00", "minutes": 120}))
    for name, started, verdict, score in (("exp-00", "2026-11-20T22:00:00", "noise", 30.0),
                                          ("exp-01", "2026-11-21T00:10:00", "promoted", 99.5),
                                          ("exp-02", "2026-11-21T00:50:00", "noise", 99.2)):
        lab.record({"name": name, "started": started, "verdict": verdict, "score": score, "minutes": 30,
                    "hypothesis": "h", "run": str(folder / name)}, folder)
    assert lab.budget(folder) == {"started": "2026-11-21T00:00:00", "minutes": 120, "used_minutes": 60,
                                  "left_minutes": 60}
    summary = lab.lab_summary(folder)
    assert summary["experiments"] == 3 and summary["verdicts"] == {"noise": 2, "promoted": 1}
    assert not summary["stop"]["met"]  # two scores of 99, but no champion's courses to check
    dashboard.render_lab(folder)
    assert "exp-01" in (folder / "dashboard.html").read_text() and (folder / "summary.json").is_file()


# ---------------------------------------------------------------------------
# Training's evals and probes
# ---------------------------------------------------------------------------


def test_annealing_takes_the_learning_rate_down_to_nothing_by_the_end():
    pytest.importorskip("torch", reason="training extra not installed")
    from keyumi.policy import ActorCritic
    from keyumi.ppo import PPO, PPOConfig
    from keyumi.vec_env import KeyumiVecEnv

    ppo = PPO(KeyumiVecEnv(num_envs=4), ActorCritic((8,)), PPOConfig(n_steps=8, batch_size=16, n_epochs=1,
                                                                    learning_rate=1e-3, anneal=True), device="cpu")
    rates = []
    ppo.learn(128, lambda ppo, episodes: rates.append(ppo.optimizer.param_groups[0]["lr"]))
    assert rates[0] == pytest.approx(1e-3) and rates == sorted(rates, reverse=True)
    assert rates[-1] == pytest.approx(1e-3 / 4)  # the last of four updates, a quarter of the way from nothing


def test_milestones_are_log_spaced_up_to_the_run():
    from keyumi.training.train_selfplay import milestones

    assert milestones(40_000_000) == [100_000, 300_000, 1_000_000, 3_000_000, 10_000_000, 30_000_000, 40_000_000]
    assert milestones(250_000) == [100_000, 250_000]


def test_training_measures_the_bot_alone_and_draws_its_dashboard(tmp_path, monkeypatch):
    pytest.importorskip("torch", reason="training extra not installed")
    from keyumi.training import lab, train_selfplay

    monkeypatch.setattr(lab, "champion_dir", lambda: tmp_path / "bots")
    # Two courses keep it quick: one mission, and Survival.
    monkeypatch.setattr(metrics, "solo_courses",
                        lambda only=None: report.chosen(report.find_content(), ["01_first_blood", "survival"]))
    # 17 rulesets, a match each, 16 ticks an update: 272 steps an update.
    assert train_selfplay.main(["--config", "solo", "--envs", "17", "--n-steps", "16", "--batch-size", "68",
                                "--n-epochs", "1", "--hidden", "16", "16", "--device", "cpu", "--snapshot-every",
                                "272", "--steps", "544", "--eval-every", "272", "--eval-games", "3", "--probe-at",
                                "300", "--probe-games", "2", "--save-dir", str(tmp_path), "--name", "solo"]) == 0
    run = tmp_path / "solo"
    rows = metrics.read_rows(run / "metrics.jsonl")
    assert {(row["kind"], row["steps"]) for row in rows} == {("eval", 272), ("eval", 544), ("probe", 544)}
    probe = next(row for row in rows if row["kind"] == "probe" and row["course"] == "01_first_blood")
    assert probe["games"] == 2 and set(probe["behaviour"]) >= {"idle", "airborne", "skills"}
    assert all((run / "probes" / "544" / game["replay"]).is_file() for game in probe["games_played"])
    assert (run / "probes" / "01_first_blood.playlist.toml").is_file()
    assert (run / "dashboard.html").is_file() and json.loads((run / "summary.json").read_text())["latest_step"] == 544
    # The best checkpoint on the evals is the one the judge takes.
    assert lab.best_checkpoint(run)[0].name in ("policy-272.kmlp", "policy-544.kmlp")
