"""A bot's numbers in every mode, from fixed seeds, logged for comparison.

    python -m keyumi.training.scorecard ladder:Mythic New=runs/duel/policy-latest.kmlp
    python -m keyumi.training.scorecard bots/speedrunner.kmlp@t1.0 --modes trials
    python -m keyumi.training.scorecard --show

Every mode is measured the same way every time, once on each of two sets of
seeds. When the two sets disagree by more than two bots do, the difference
between the bots is not real yet.

    duel      Elo on the duel suite, anchored with the scripted bot at 0.6 at 1500,
              against it and the scripted bot at 0.9 and 1.0
    lobby     share of four-seat games won as P1 among scripted bots at 0.9 (ffa suite)
    teams     share of two-on-two games won as P1, the rest scripted at 0.9 (teams suite)
    partner   share of missions cleared as P2 beside a scripted lead at 0.9, and at 0.6
    trials    the ten trials' median seconds to clear, summed (a miss counts the whole
              minute), and the share of runs cleared

A ladder tier plays each mode with the policy the client plays it with
there: its lobby, team, or partner policy. Each scorecard is appended to
the checkout's runs/scorecards.jsonl (or --log) with the date and commit;
--show prints the latest of each bot.
"""

from __future__ import annotations

import argparse
import datetime
import json
import math
import pathlib
import subprocess

import numpy as np

from keyumi import load_configs, paths
from keyumi.training._common import SpecError
from keyumi.training.evaluate import Agent, ScriptedAgent, parse_agent, rate, wins
from keyumi.training.trials import find_stages, run_stage

SEEDS = (1000, 2000)
# The role a ladder tier plays each mode with.
ROLE = {"lobby": "lobby", "teams": "teams", "partner": "partner"}


def duel(spec: str, seed: int) -> dict[str, float]:
    anchors: list[Agent] = [ScriptedAgent(skill, seed) for skill in (0.6, 0.9, 1.0)]
    pairs = [(0, 1), (0, 2), (1, 2), (0, 3), (1, 3), (2, 3)]
    ratings = rate([*anchors, parse_agent(spec, seed)], load_configs(["duel"]), 40, seed, pairs=pairs, verbose=False)
    return {"elo": ratings[3]}


def share_won(spec: str, suite: str, seat: int, games: int, seed: int, lead: float = 0.9) -> float:
    agent = parse_agent(spec, seed)
    configs = load_configs([suite])
    won = sum(wins(agent, config, games, seat, ScriptedAgent(lead, seed + 1), seed) for config in configs)
    return won / (games * len(configs))


def trials(spec: str, seed: int) -> dict[str, float]:
    agent = parse_agent(spec, seed)
    total, cleared = 0.0, []
    for stage in find_stages():
        times = run_stage(agent, stage, 32, seed)
        total += float(np.median(np.minimum(times, stage.limit))) / 60.0
        cleared.append(float(np.isfinite(times).mean()))
    return {"seconds": total, "cleared": sum(cleared) / len(cleared)}


MODES = {
    "duel": duel,
    "lobby": lambda spec, seed: {"wins": share_won(spec, "ffa", 0, 40, seed)},
    "teams": lambda spec, seed: {"wins": share_won(spec, "teams", 0, 40, seed)},
    # As P2, beside a scripted lead.
    "partner": lambda spec, seed: {f"lead {lead}": share_won(spec, "campaign", 1, 20, seed, lead)
                                   for lead in (0.9, 0.6)},
    "trials": trials,
}


def mode_spec(spec: str, mode: str) -> str:
    label, equals, bot = spec.rpartition("=")
    if bot.startswith("ladder:") and bot.count(":") == 1 and mode in ROLE:
        return f"{label}{equals}{bot}:{ROLE[mode]}"
    return spec


def shown(metric: str, value: float) -> str:
    if not math.isfinite(value):
        return "-"
    if metric == "elo":
        return f"{value:.0f}"
    if metric == "seconds":
        return f"{value:.1f}"
    return f"{value:.1%}"


def commit() -> str:
    """The checkout's commit, marked when it has uncommitted changes, as the game's version names it."""
    try:
        return subprocess.run(["git", "describe", "--always", "--dirty", "--abbrev=7", "--exclude=*"],
                              capture_output=True, text=True, check=True, cwd=paths.root()).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return ""


def show(log: pathlib.Path) -> None:
    latest: dict[tuple[str, str], dict] = {}
    for line in log.read_text().splitlines() if log.exists() else []:
        entry = json.loads(line)
        latest[(entry["label"], entry["mode"])] = entry
    if not latest:
        raise SystemExit(f"no scorecards in {log}")
    labels = list(dict.fromkeys(label for label, _ in latest))
    columns = [(mode, metric) for mode in MODES for metric in
               next((entry["values"] for (_, m), entry in latest.items() if m == mode), {})]
    width = max(12, *(len(label) for label in labels)) + 2
    print(f"{'bot':<{width}}" + "".join(f"{mode + ' ' + metric:>18}" for mode, metric in columns))
    for label in labels:
        cells = []
        for mode, metric in columns:
            entry = latest.get((label, mode))
            values = entry["values"].get(metric) if entry else None
            cells.append(shown(metric, sum(values) / len(values)) if values else "")
        print(f"{label:<{width}}" + "".join(f"{cell:>18}" for cell in cells))
    print(f"\nthe mean of {len(SEEDS)} seed sets; {log} has each")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("bots", nargs="*", help="bots as keyumi.training.evaluate names them; LABEL=BOT labels one")
    parser.add_argument("--modes", nargs="+", choices=list(MODES), default=list(MODES))
    parser.add_argument("--log", type=pathlib.Path, default=None,
                        help="the scorecards file; the checkout's runs/scorecards.jsonl by default")
    parser.add_argument("--show", action="store_true", help="print the latest scorecard of each bot and stop")
    args = parser.parse_args(argv)
    log = args.log if args.log is not None else paths.runs_dir() / "scorecards.jsonl"
    if args.show:
        show(log)
        return 0
    if not args.bots:
        parser.error("name a bot, or pass --show")
    try:
        labels = [parse_agent(spec).label for spec in args.bots]
    except SpecError as error:
        parser.error(str(error))

    log.parent.mkdir(parents=True, exist_ok=True)
    when, version = datetime.datetime.now().isoformat(timespec="seconds"), commit()
    for spec, label in zip(args.bots, labels):
        print(label, flush=True)
        for mode in args.modes:
            try:
                runs = [MODES[mode](mode_spec(spec, mode), seed) for seed in SEEDS]
            except SpecError as missing:
                # A tier with no policy for this mode's role, say.
                print(f"  {mode:<8} {missing}", flush=True)
                continue
            values = {metric: [run[metric] for run in runs] for metric in runs[0]}
            for metric, both in values.items():
                print(f"  {mode:<8} {metric:<10} {shown(metric, sum(both) / len(both)):>8}   "
                      f"({', '.join(shown(metric, value) for value in both)})", flush=True)
            entry = {"when": when, "commit": version, "label": label, "spec": spec, "mode": mode, "values": values}
            with log.open("a") as out:
                out.write(json.dumps(entry) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
