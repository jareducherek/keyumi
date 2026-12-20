"""The specialist speedrunner pipeline: how snapshots rank, and how its
hiscores entries land without disturbing the other bots'."""

from __future__ import annotations

import pathlib
import tomllib

import numpy as np
import pytest
from keyumi._core import TICK_RATE
from keyumi.training import specialists
from keyumi.training.trials import find_stages


def candidate(tmp_path: pathlib.Path, stage, times) -> specialists.Candidate:
    return specialists.Candidate(tmp_path / "policy-1.kmlp", None, np.asarray(times, dtype=float), stage)


def test_candidates_rank_reliability_before_speed(tmp_path):
    stage = find_stages()[0]
    steady = candidate(tmp_path, stage, [200.0] * 8)                    # always clears, 3.33 s
    gambler = candidate(tmp_path, stage, [100.0] * 7 + [np.inf])       # faster, but misses
    lucky = candidate(tmp_path, stage, [300.0] * 7 + [90.0])            # always clears, slow but one flier
    ranked = sorted([gambler, lucky, steady], key=lambda entry: entry.rank())
    assert ranked == [steady, lucky, gambler]
    assert steady.median == pytest.approx(200 / TICK_RATE)
    assert gambler.clear == pytest.approx(0.875)


def test_upsert_hiscores_replaces_only_this_tier_on_this_board(tmp_path):
    stage = next(stage for stage in find_stages() if stage.name == "pillars")
    path = tmp_path / "hiscores.toml"
    path.write_text(
        "# header\n"
        '\n[[runs]]\nboard = "trials/trial_crossroads"\nname = "Speedrunner"\nticks = 300\n'
        f'\n[[runs]]\nboard = "trials/trial_pillars"\nname = "{specialists.LABEL}"\nticks = 999\n'
        '\n[[runs]]\nboard = "trials/trial_pillars"\nname = "Scripted bot"\nticks = 262\n')
    replay = tmp_path / "best-runs" / "pillars" / "champion-speedrunner.kreplay"
    specialists.upsert_hiscores(path, stage, 175, replay, "2026-12-20 10:00:00")
    specialists.upsert_hiscores(path, stage, 170, replay, "2026-12-20 11:00:00")
    runs = tomllib.loads(path.read_text())["runs"]
    assert [(run["board"], run["name"], run["ticks"]) for run in runs] == [
        ("trials/trial_crossroads", "Speedrunner", 300),
        ("trials/trial_pillars", "Scripted bot", 262),
        ("trials/trial_pillars", specialists.LABEL, 170),
    ]
    champion = runs[-1]
    assert champion["seats"] == ["bots/specialists/pillars.kmlp"]
    assert champion["replay"] == "best-runs/pillars/champion-speedrunner.kreplay"
    assert champion["rules"] == f"{stage.config.hash():#018x}"
