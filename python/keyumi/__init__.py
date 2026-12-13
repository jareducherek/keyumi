"""Keyumi: a deterministic action game for up to eight players, and its RL environment.

The simulation itself lives in the compiled ``keyumi._core`` extension; its
constants and types are there. This package wraps it for the training stack:

    from keyumi import load_configs
    from keyumi.vec_env import KeyumiVecEnv

    env = KeyumiVecEnv(num_envs=256, config=load_configs(["duel"]))
    obs = env.reset()

A ruleset is a ``GameConfig``. Load one from a mode file to train on that
mode; the number of seats, the teams, and each seat's loadout all come from
it. ``keyumi.rulesets`` names the suites of them training spreads over.
"""

from __future__ import annotations

import pathlib as _pathlib
from importlib import metadata as _metadata

from keyumi._core import GameConfig
from keyumi.rulesets import load_config, load_configs


def _version() -> str:
    """The VERSION file of the checkout this package runs from, else the installed package's (built from it)."""
    checkout = _pathlib.Path(__file__).resolve().parents[2] / "VERSION"
    if checkout.is_file():
        return checkout.read_text().strip()
    try:
        return _metadata.version("keyumi")
    except _metadata.PackageNotFoundError:
        return "0+unknown"


__version__ = _version()

__all__ = ["GameConfig", "load_config", "load_configs"]
