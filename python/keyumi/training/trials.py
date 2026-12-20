"""Speedrun the trials offline: every bot on every stage, then a bracket.

    python -m keyumi.training.trials scripted:0.6 scripted:1.0 ladder:Mythic runs/x/policy-latest.kmlp
    python -m keyumi.training.trials scripted:0.3 scripted:0.6 scripted:0.9 scripted:1.0 --bracket

A stage is the Trials mode on one of the maps tagged for it
(config/maps/trial_*.toml): eight targets, one player, a minute on the clock.
Every competitor runs every stage --runs times from the same seeds, so two
competitors face the same runs, and a run is scored by the time it took to
break the last target, or as a miss when the clock ran out first.

The table ranks the field by the sum of its median times over the stages, a
miss counting as the whole minute. The bracket seeds the field by that rank
and plays it out in single elimination: each match is a race over three
stages, a different three each round, each stage won by the faster median
(the better best time breaking a tie), the match by more stages won.

--replays DIR keeps each competitor's fastest run of every stage, to watch
in the client (keyumi_client --replay DIR/drawbridge/speedrunner.kreplay);
--hiscores puts the runs on the game's boards with their replays, so Hiscores
plays any bot's best from its board.

A competitor is any bot keyumi.training.evaluate names: scripted:SKILL, an
exported .kmlp (PATH@t1.0 samples it at a temperature), or a ladder tier
(ladder:Mythic:partner plays the policy Mythic trained beside monsters).
"""

from __future__ import annotations

import argparse
import datetime
import math
import os
import pathlib
import tomllib
from dataclasses import dataclass, field

import numpy as np

from keyumi._core import TICK_RATE, GameConfig
from keyumi.rulesets import CONFIG, SUITES, load_config
from keyumi.training._common import SpecError, toml_string
from keyumi.training.build_ladder import slug
from keyumi.training.evaluate import Agent, parse_agent, play


@dataclass
class Stage:
    name: str
    config: GameConfig
    stem: str   # the map's file stem
    title: str  # the map's own name

    @property
    def limit(self) -> int:
        return int(self.config.round_time)


def find_stages() -> list[Stage]:
    """The trials suite: the Trials mode on every trial map, in file order."""
    stages = []
    for mode, stem in SUITES["trials"]:
        title = tomllib.loads((CONFIG / "maps" / f"{stem}.toml").read_text()).get("map", {}).get("name", stem)
        stages.append(Stage(stem.removeprefix("trial_"), load_config(CONFIG / mode, stem), stem, title))
    return stages


def run_stage(agent: Agent, stage: Stage, runs: int, seed: int = 1, replay: pathlib.Path | None = None) -> np.ndarray:
    """Ticks to clear for each run, or math.inf for one the clock ran out on.

    With ``replay``, the fastest run that cleared is written there, for the
    client to play back.
    """
    games = play(stage.config, [agent], runs, seed, max_ticks=stage.limit + 1, record=replay is not None)
    times = np.where(games.winners == stage.config.team_of(0), games.ticks, math.inf).astype(float)
    if replay is not None and np.isfinite(times).any():
        replay.parent.mkdir(parents=True, exist_ok=True)
        games.sim.save_replay(int(np.argmin(times)), str(replay))
    return times


@dataclass
class Result:
    label: str
    times: dict[str, np.ndarray] = field(default_factory=dict)  # by stage name
    spec: str = ""  # the competitor as it was named on the command line
    replays: dict[str, pathlib.Path] = field(default_factory=dict)  # its best run's, by stage name

    def median(self, stage: str, limit: int) -> float:
        runs = np.minimum(self.times[stage], limit)
        return float(np.median(runs))

    def best(self, stage: str) -> float:
        return float(np.min(self.times[stage]))

    def clear_rate(self, stage: str) -> float:
        return float(np.isfinite(self.times[stage]).mean())

    def total(self, stages: list[Stage]) -> float:
        return sum(self.median(stage.name, stage.limit) for stage in stages)


def seconds(ticks: float) -> str:
    return "  miss" if not math.isfinite(ticks) else f"{ticks / TICK_RATE:6.2f}"


def print_table(results: list[Result], stages: list[Stage]) -> None:
    names = [stage.name[:10] for stage in stages]
    width = max(26, max(len(result.label) for result in results) + 2)
    print(f"\n{'rank':<5}{'competitor':<{width}}{'total':>8}  " + " ".join(f"{name:>10}" for name in names))
    ranked = sorted(results, key=lambda result: result.total(stages))
    for rank, result in enumerate(ranked, start=1):
        cells = []
        for stage in stages:
            median = result.median(stage.name, stage.limit)
            rate = result.clear_rate(stage.name)
            cells.append(f"{median / TICK_RATE:>6.1f}{'' if rate == 1 else f'/{rate:.0%}':<4}"[:10].rjust(10))
        print(f"{rank:<5}{result.label:<{width}}{result.total(stages) / TICK_RATE:>8.1f}  " + " ".join(cells))
    print("\nmedian seconds to clear each stage; /N% is the share of runs cleared when not all were")
    best = {stage.name: min(results, key=lambda result: result.best(stage.name)) for stage in stages}
    print("fastest runs: " + ", ".join(f"{stage.name} {seconds(best[stage.name].best(stage.name)).strip()} "
                                        f"({best[stage.name].label})" for stage in stages))


def race(first: Result, second: Result, stages: list[Stage]) -> tuple[Result, str]:
    """The winner of a race over `stages`, and how it went, in a line."""
    wins = [0, 0]
    parts = []
    for stage in stages:
        a = (first.median(stage.name, stage.limit), first.best(stage.name))
        b = (second.median(stage.name, stage.limit), second.best(stage.name))
        winner = 0 if a <= b else 1
        wins[winner] += 1
        parts.append(f"{stage.name} {a[0] / TICK_RATE:.1f}-{b[0] / TICK_RATE:.1f}")
    victor = first if wins[0] >= wins[1] else second
    return victor, f"{wins[0]}-{wins[1]} ({', '.join(parts)})"


def bracket(results: list[Result], stages: list[Stage]) -> Result:
    """Single elimination, seeded by total time, byes to the top seeds."""
    seeded = sorted(results, key=lambda result: result.total(stages))
    size = 1 << max(1, math.ceil(math.log2(len(seeded))))
    # Standard seeding: 1 meets the lowest seed, and the top two meet last.
    order = [0]
    while len(order) < size:
        order = [seed for pair in ((s, len(order) * 2 - 1 - s) for s in order) for seed in pair]
    field_: list[Result | None] = [seeded[s] if s < len(seeded) else None for s in order]
    round_number = 0
    while len(field_) > 1:
        round_number += 1
        chosen = [stages[(round_number * 3 + k) % len(stages)] for k in range(min(3, len(stages)))]
        title = "final" if len(field_) == 2 else "semifinals" if len(field_) == 4 else f"round {round_number}"
        print(f"\n{title.upper()}  on {', '.join(stage.name for stage in chosen)}")
        winners: list[Result | None] = []
        for a, b in zip(field_[0::2], field_[1::2]):
            if a is None or b is None:
                winners.append(a or b)
                if (a or b) is not None:
                    print(f"  {(a or b).label} has a bye")
                continue
            victor, how = race(a, b, chosen)
            print(f"  {a.label}  vs  {b.label}:  {victor.label} {how}")
            winners.append(victor)
        field_ = winners
    champion = field_[0]
    assert champion is not None
    print(f"\nCHAMPION: {champion.label}")
    return champion


def write_hiscores(path: pathlib.Path, results: list[Result], stages: list[Stage]) -> None:
    """Each competitor's best run on each stage, as runs in the game's run-log format."""
    now = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
    lines = ["# The bots' runs on the trial boards, beside the player's in the game.",
             "# Written by: uv run python -m keyumi.training.trials \"Scripted bot=scripted:1.0\"",
             "#   \"Speedrunner=bots/speedrunner.kmlp@t1.0\" \"Steady bot=scripted:0.6\" --hiscores bots/hiscores.toml",
             "# Each is its best of the runs it was given, one a bot on a board, on these",
             "# rules (a rules change starts a fresh board, so write this again after one)."]
    for stage in stages:
        # At most one run a bot on a board: the fastest of any entered under
        # its label, with that run's replay.
        winners: dict[str, Result] = {}
        for result in results:
            best = result.best(stage.name)
            if not math.isfinite(best):
                continue
            held = winners.get(result.label)
            if held is None or best < held.best(stage.name):
                winners[result.label] = result
        for result in winners.values():
            best = result.best(stage.name)
            replay = result.replays.get(stage.name)
            # Beside the file, so the game finds it wherever it is installed.
            shown = pathlib.Path(os.path.relpath(replay, path.parent)).as_posix() if replay is not None else ""
            lines += ["", "[[runs]]", f"board = {toml_string('trials/' + stage.stem)}",
                      f"title = {toml_string(stage.title)}", f'rules = "{stage.config.hash():#018x}"',
                      "longer = false", f'when = "{now}"', f"name = {toml_string(result.label)}",
                      f"seats = [{toml_string(result.spec)}]", "humans = 0", 'outcome = "cleared"',
                      f"ticks = {int(best)}", f"replay = {toml_string(shown)}"]
    path.write_text("\n".join(lines) + "\n")


def prune_rules(replays: pathlib.Path, stages: list[Stage]) -> int:
    """Drop the rules sidecars under `replays` that no stage here uses now.

    A replay keeps its rules beside it as STAGE/rules/<hash>.toml, named by
    hash, so a rules change writes a new one and leaves the old behind.
    Without this, every refresh of the shipped best runs would add another
    set; with it, each stage keeps exactly the sidecar its replays name.
    Only the stages given are touched. Returns how many were dropped.
    """
    dropped = 0
    for stage in stages:
        folder = replays / stage.name / "rules"
        if not folder.is_dir():
            continue
        keep = f"{stage.config.hash():016x}.toml"
        for sidecar in folder.glob("*.toml"):
            if sidecar.name != keep:
                sidecar.unlink()
                dropped += 1
    return dropped


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("competitors", nargs="+", help="scripted:SKILL, ladder:TIER[:ROLE], or a .kmlp")
    parser.add_argument("--runs", type=int, default=32, help="runs of each stage per competitor")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--stages", nargs="*", default=None, help="only these stages, by name")
    parser.add_argument("--bracket", action="store_true", help="play the field out in a bracket")
    parser.add_argument("--replays", type=pathlib.Path, default=None,
                        help="write each competitor's fastest run of each stage here, as STAGE/BOT.kreplay")
    parser.add_argument("--hiscores", type=pathlib.Path, default=None,
                        help="write each competitor's best run on each stage, as the game's bot hiscores, with "
                             "its replay in best-runs/ beside the file unless --replays says elsewhere")
    args = parser.parse_args(argv)
    if args.hiscores is not None and args.replays is None:
        args.replays = args.hiscores.parent / "best-runs"

    stages = find_stages()
    if args.stages:
        stages = [stage for stage in stages if stage.name in args.stages]
    if not stages:
        raise SystemExit("no trial stages found")
    try:
        agents = [parse_agent(spec, seed=7) for spec in args.competitors]
    except SpecError as error:
        parser.error(str(error))
    results = []
    for agent in agents:
        result = Result(agent.label, spec=agent.spec)
        for stage in stages:
            replay = args.replays / stage.name / f"{slug(result.label)}.kreplay" if args.replays else None
            result.times[stage.name] = run_stage(agent, stage, args.runs, args.seed, replay)
            if replay is not None and replay.exists():
                result.replays[stage.name] = replay
        results.append(result)
        print(f"  ran {result.label}: {result.total(stages) / TICK_RATE:.1f} s over {len(stages)} stages", flush=True)
    print_table(results, stages)
    if args.bracket and len(results) >= 2:
        bracket(results, stages)
    if args.replays is not None:
        print(f"\nthe fastest runs are in {args.replays}/STAGE/; watch one with\n"
              f"  build/keyumi_client --replay {args.replays}/{stages[0].name}/{slug(results[0].label)}.kreplay")
    if args.hiscores is not None:
        write_hiscores(args.hiscores, results, stages)
        dropped = prune_rules(args.replays, stages)
        print(f"wrote {args.hiscores}; Hiscores in the game plays each bot's run from its board")
        if dropped:
            print(f"dropped {dropped} rules sidecar(s) no replay here names any more")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
