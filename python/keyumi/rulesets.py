"""Rulesets by file, and the named suites training and evaluation spread over.

A tool's ``--config`` takes mode files and suite names side by side:

    --config config/modes/duel.toml
    --config duel                      the seven duel arenas
    --config ffa config/modes/ffa4.toml
    --config solo                      the coop suite for a party of one
    --config trials@pillars            one stage of a suite, by its map's name

A suite lays a mode over each of a list of maps, which the map's entrances
make work for any mode written against named entrance groups, so a policy can
be trained across levels without a file per level. A suite in PARTIES plays
its rulesets with a party of that size, a mission's rivals still in the last
seats, as the client seats one player alone.
"""

from __future__ import annotations

import pathlib
from collections.abc import Sequence

from keyumi import paths
from keyumi._core import GameConfig

# The checkout's rulesets (keyumi.paths), whatever the working directory. With
# no checkout at all (a package installed elsewhere and no KEYUMI_ROOT) there
# are no suites to name, and load_config() gives the built-in rules.
_ROOT = paths.find_root()
CONFIG = _ROOT / "config" if _ROOT is not None else pathlib.Path("config")

_FOUR_SEATS = ("crossroads", "ledges", "loop", "pillars", "spire", "sunken_keep", "thornwood", "yard")
_RIVAL_MAPS = ("avalanche", "belfry", "bog", "crypt", "ember_steps", "forge", "frost_ledges", "gauntlet",
               "glacier_loop", "glade", "pit", "ridge", "thicket", "throne", "totem_hall")


def _campaign() -> list[tuple[str, str | None]]:
    return [(str(path.relative_to(CONFIG)), None) for path in sorted((CONFIG / "campaign").glob("*.toml"))]


def _trials() -> list[tuple[str, str | None]]:
    return [("modes/trials.toml", path.stem) for path in sorted((CONFIG / "maps").glob("trial_*.toml"))]


# Each a list of (mode file under config/, map laid over it or None).
SUITES = {
    "duel": [(f"modes/{name}.toml", None) for name in
             ("duel", "thornwood", "spire", "sunken_keep", "pinwheel", "drawbridge", "loop_arena")],
    "ffa": [("modes/ffa4.toml", name) for name in _FOUR_SEATS],
    "teams": [("training/teams.toml", "pillars_teams" if name == "pillars" else name) for name in _FOUR_SEATS],
    "campaign": _campaign(),
    "coop": [*_campaign(), ("modes/horde.toml", None), ("modes/coop_stages.toml", None)],
    "solo": [*_campaign(), ("modes/horde.toml", None), ("modes/coop_stages.toml", None)],
    "rival": [("training/rival.toml", name) for name in _RIVAL_MAPS],
    "trials": _trials(),
}
# Suites played by a party of this many, whatever their mode files say.
PARTIES = {"solo": 1}


def rival_seats(config: GameConfig) -> int:
    """The seats a PvM ruleset's rivals take, at the end; none outside PvM."""
    seats = int(config.active_players)
    return min(max(int(config.rival_count), 0), seats - 1) if config.pvm else 0


def with_party(config: GameConfig, party: int) -> GameConfig:
    """``config`` for a party of ``party``, its rivals still in the last seats."""
    config.player_count = party + rival_seats(config)
    return config


def load_config(path: str | pathlib.Path | None = None, map: str | None = None) -> GameConfig:
    """A ruleset or mode file, laid over ``map`` when one is named; the shipped ruleset with no path."""
    if path is None:
        path = CONFIG / "ruleset.toml"
        if not path.is_file():
            return GameConfig()
    path = pathlib.Path(path)
    if map is None:
        return GameConfig.from_file(str(path))
    return GameConfig.from_text(f'include = ["{path.name}"]\nmap = "{map}"\n', str(path.parent))


def suite(name: str) -> list[GameConfig]:
    if name not in SUITES:
        raise ValueError(f"no suite named {name!r}; the suites are {', '.join(SUITES)}")
    configs = [load_config(CONFIG / mode, map) for mode, map in SUITES[name]]
    if name in PARTIES:
        configs = [with_party(config, PARTIES[name]) for config in configs]
    return configs


def suite_entries(spec: str) -> list[tuple[str, str | None]] | None:
    """The (mode, map) pairs a suite spec names, or None when it names no suite.

    ``trials`` names the whole suite; ``trials@pillars`` names one stage of it,
    by the stage's name or its map's stem (``pillars`` or ``trial_pillars``).
    """
    if spec in SUITES:
        return SUITES[spec]
    name, at, stage = spec.partition("@")
    if not at or name not in SUITES or not stage:
        return None
    entries = [(mode, map_) for mode, map_ in SUITES[name]
               if map_ is not None and stage in (map_, map_.removeprefix("trial_"))]
    if not entries:
        raise ValueError(f"no stage {stage!r} in the {name} suite; its stages are "
                         + ", ".join(map_.removeprefix("trial_") for _, map_ in SUITES[name] if map_))
    return entries


def load_configs(specs: Sequence[str] | None) -> list[GameConfig]:
    """Mode files and suite names, in order; the shipped ruleset when there are none."""
    if not specs:
        return [load_config()]
    configs = []
    for spec in specs:
        entries = suite_entries(spec)
        if entries is None:
            configs.append(load_config(spec))
        else:
            loaded = [load_config(CONFIG / mode, map_) for mode, map_ in entries]
            if spec in PARTIES:
                loaded = [with_party(config, PARTIES[spec]) for config in loaded]
            configs += loaded
    return configs


def config_keys(specs: Sequence[str] | None) -> list[str]:
    """A name for each ruleset load_configs(specs) gives, in the same order: the mode file's stem, then
    ``@map`` when a map is laid over it (``01_first_blood``, ``ffa4@yard``)."""
    if not specs:
        return ["ruleset"]
    keys = []
    for spec in specs:
        entries = suite_entries(spec) or [(spec, None)]
        keys += [pathlib.Path(mode).stem + (f"@{map}" if map else "") for mode, map in entries]
    return keys
