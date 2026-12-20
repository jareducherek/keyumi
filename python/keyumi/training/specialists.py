"""Train a specialist speedrunner for each trial: one bot tier, a policy a stage.

    python -m keyumi.training.specialists                    # every trial stage
    python -m keyumi.training.specialists --stages pillars   # just the one
    python -m keyumi.training.recipes specialists            # the same, as a recipe

The shipped Speedrunner is a generalist: it imitates the scripted bot on all
ten trials, then fine-tunes gently, so no stage gets a route of its own (and a
stage whose layout changes after it was trained can leave it looping). A
specialist starts from that run's weights and trains on one stage only, in
two phases the Pillars experiment (runs/pillars-pilot, runs/pillars-consolidate)
found necessary:

    explore      a hot, high-entropy run (lr 1e-4, ent-coef 0.01, a tick
                 costing 0.01) whose snapshots are graded on the stage; the
                 best snapshot is often mid-run, still messy, but it has
                 found routes the settled policy never tries
    consolidate  a gentler annealed run (lr 5e-5, ent-coef 0.005) from that
                 snapshot, settling onto its fast route until it is reliable

Each phase's snapshots are graded with keyumi.training.trials on fixed seeds
(clear share first, then median time, then best time), the winner validated
on fresh seeds, and only then installed: bots/specialists/STAGE.kmlp, its
provenance in bots/specialists/specialists.toml, and -- its best validated
run, replay included -- an entry on that stage's hiscores board under the
name "Champion speedrunner", replacing any older entry of that name and
leaving every other bot's entries untouched. Runs live under
runs/specialists/, and a phase whose final.pt is already there is skipped,
so an interrupted night carries on where it stopped.
"""

from __future__ import annotations

import argparse
import dataclasses
import datetime
import math
import pathlib
import re
import shutil

import numpy as np

from keyumi import paths
from keyumi._core import TICK_RATE
from keyumi.training import trials
from keyumi.training._common import checkpoints, toml_string
from keyumi.training.build_ladder import slug
from keyumi.training.evaluate import parse_agent
from keyumi.training.trials import Stage, find_stages, run_stage

LABEL = "Champion speedrunner"
EXPLORE = ["--learning-rate", "1e-4", "--clip-range", "0.2", "--ent-coef", "0.01"]
CONSOLIDATE = ["--learning-rate", "5e-5", "--clip-range", "0.15", "--ent-coef", "0.005"]
REWARD = ["--reward", "kill=0.1", "--reward", "time_penalty=-0.01", "--gamma", "0.999"]


@dataclasses.dataclass
class Candidate:
    policy: pathlib.Path
    checkpoint: pathlib.Path | None
    times: np.ndarray
    stage: Stage

    @property
    def clear(self) -> float:
        return float(np.isfinite(self.times).mean())

    @property
    def median(self) -> float:
        """Median seconds, a miss counting as the whole clock."""
        return float(np.median(np.minimum(self.times, self.stage.limit))) / TICK_RATE

    @property
    def best(self) -> float:
        finite = self.times[np.isfinite(self.times)]
        return float(finite.min()) / TICK_RATE if len(finite) else math.inf

    def rank(self) -> tuple:
        """Reliability first, then the typical run, then the fastest: a specialist
        a human cannot beat must be fast on an ordinary run, not a lucky one."""
        return (-self.clear, self.median, self.best)


def grade(policy: pathlib.Path, stage: Stage, runs: int, seed: int) -> Candidate:
    """A policy's runs on its stage, and the checkpoint it can be carried on from."""
    times = run_stage(parse_agent(policy.as_posix(), seed=7), stage, runs, seed)
    checkpoint = policy.parent / f"checkpoint-{policy.stem.removeprefix('policy-')}.pt"
    if policy.name == "policy-latest.kmlp":
        checkpoint = policy.parent / "final.pt"
    return Candidate(policy, checkpoint if checkpoint.is_file() else None, times, stage)


def snapshots(run: pathlib.Path, stage: Stage, runs: int, seed: int) -> list[Candidate]:
    """Every exported snapshot of a run, graded, best first. The final policy is
    graded too: a run shorter than its snapshot interval exports nothing else,
    and a longer one's last snapshot is not quite its final weights."""
    import hashlib

    policies = [policy for _, policy in checkpoints(run)]
    if (run / "policy-latest.kmlp").is_file():
        policies.append(run / "policy-latest.kmlp")
    seen, unique = set(), []
    for policy in policies:
        digest = hashlib.sha256(policy.read_bytes()).digest()
        if digest not in seen:
            seen.add(digest)
            unique.append(policy)
    graded = [grade(policy, stage, runs, seed) for policy in unique]
    return sorted(graded, key=lambda candidate: candidate.rank())


def train(name: str, stage: Stage, resume: pathlib.Path, steps: int, snapshot_every: int,
          rates: list[str], seed: int, runs: pathlib.Path) -> pathlib.Path:
    """One phase under runs/NAME, skipped when its final.pt is already there."""
    from keyumi.training import train_selfplay

    run = runs / name
    if (run / "final.pt").is_file():
        print(f"{name}: done already", flush=True)
        return run
    train_selfplay.main([
        "--config", f"trials@{stage.name}", "--resume", str(resume), "--name", name,
        "--save-dir", str(runs), "--steps", str(steps), "--snapshot-every", str(snapshot_every),
        *REWARD, *rates, "--anneal", "--scripted-weight", "0", "--seed", str(seed)])
    return run


def upsert_hiscores(path: pathlib.Path, stage: Stage, ticks: int, replay: pathlib.Path, when: str) -> None:
    """This tier's entry on one stage's board, in the game's hiscores file.

    Every other entry is kept word for word (trials.write_hiscores would
    rewrite the whole file from only the competitors it was given), and an
    older entry of this tier on this board is replaced.
    """
    text = path.read_text()
    head, _, body = text.partition("[[runs]]")
    blocks = [("[[runs]]" + block).strip() for block in body.split("[[runs]]") if block.strip()] if body else []
    board = f'trials/{stage.stem}'

    def field(block: str, name: str) -> str:
        match = re.search(rf'^{name} = "([^"]*)"', block, re.MULTILINE)
        return match.group(1) if match else ""

    blocks = [block for block in blocks
              if not (field(block, "board") == board and field(block, "name") == LABEL)]
    order = {other.stem: index for index, other in enumerate(find_stages())}
    mine = order[stage.stem]
    at = next((index for index, block in enumerate(blocks)
               if order.get(field(block, "board").removeprefix("trials/"), -1) > mine), len(blocks))
    shown = pathlib.Path(replay).relative_to(path.parent).as_posix() if replay.is_absolute() else replay.as_posix()
    entry = "\n".join([
        "[[runs]]", f"board = {toml_string(board)}", f"title = {toml_string(stage.title)}",
        f'rules = "{stage.config.hash():#018x}"', "longer = false", f'when = "{when}"',
        f"name = {toml_string(LABEL)}",
        f"seats = [{toml_string(f'bots/specialists/{stage.name}.kmlp')}]",
        "humans = 0", 'outcome = "cleared"', f"ticks = {ticks}",
        f"replay = {toml_string(shown)}"])
    blocks.insert(at, entry)
    path.write_text(head.rstrip() + "\n\n" + "\n\n".join(blocks) + "\n")


def write_provenance(folder: pathlib.Path, stage: Stage, source: pathlib.Path, runs: int,
                     seed: int, candidate: Candidate, when: str) -> None:
    """bots/specialists/specialists.toml: what each installed policy is and how it measured."""
    import tomllib

    path = folder / "specialists.toml"
    table = tomllib.loads(path.read_text()) if path.is_file() else {}
    try:
        shown = source.resolve().relative_to(paths.root().resolve()).as_posix()
    except ValueError:
        shown = str(source)
    table[stage.name] = {"policy": f"bots/specialists/{stage.name}.kmlp", "source": shown,
                         "validated": when, "seed": seed, "runs": runs, "clear": candidate.clear,
                         "median_s": candidate.median, "best_s": candidate.best}
    lines = ["# The Champion speedrunner tier: a specialist policy a trial stage, each trained",
             "# from the shipped Speedrunner's weights by python -m keyumi.training.specialists.",
             "# median_s and best_s are its validated runs (fresh seeds, after selection)."]
    for name in sorted(table):
        lines += ["", f"[{name}]"] + [
            f"{key} = {toml_string(value) if isinstance(value, str) else round(value, 4) if isinstance(value, float) else value}"
            for key, value in table[name].items()]
    path.write_text("\n".join(lines) + "\n")


def specialist(stage: Stage, args: argparse.Namespace, index: int) -> Candidate:
    """Explore, consolidate, validate: the stage's installed champion."""
    root = paths.root()
    seed = args.seed + index
    explore = train(f"{stage.name}-explore", stage, args.base, args.explore_steps, 1_000_000,
                    EXPLORE, seed, args.runs)
    hopeful = snapshots(explore, stage, args.eval_runs, args.seed)
    if not hopeful or hopeful[0].checkpoint is None:
        raise SystemExit(f"{stage.name}: the explore run left no checkpoint to consolidate from")
    print(f"{stage.name}: explore best {hopeful[0].policy.name} clears {hopeful[0].clear:.0%} "
          f"at a {hopeful[0].median:.2f} s median", flush=True)
    tuned = train(f"{stage.name}-tune", stage, hopeful[0].checkpoint, args.tune_steps, 2_000_000,
                  CONSOLIDATE, seed + 100, args.runs)
    field = snapshots(tuned, stage, args.eval_runs, args.seed) + hopeful[:1]
    winner = field[0]
    print(f"{stage.name}: winner {winner.policy} clears {winner.clear:.0%} at a {winner.median:.2f} s median",
          flush=True)

    replay = root / "bots" / "best-runs" / stage.name / f"{slug(LABEL)}.kreplay"
    times = run_stage(parse_agent(winner.policy.as_posix(), seed=7), stage, args.final_runs,
                      args.final_seed, replay=replay if not args.no_hiscores else None)
    validated = Candidate(winner.policy, winner.checkpoint, times, stage)
    when = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
    installed = root / "bots" / "specialists"
    installed.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(winner.policy, installed / f"{stage.name}.kmlp")
    write_provenance(installed, stage, winner.policy, args.final_runs, args.final_seed, validated, when)
    if not args.no_hiscores:
        upsert_hiscores(root / "bots" / "hiscores.toml", stage, int(np.nanmin(times)), replay, when)
    print(f"{stage.name}: installed bots/specialists/{stage.name}.kmlp; validated clear {validated.clear:.0%}, "
          f"median {validated.median:.2f} s, best {validated.best:.2f} s over {args.final_runs} fresh runs",
          flush=True)
    return validated


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--stages", nargs="*", default=None, help="only these trials, by name")
    parser.add_argument("--base", type=pathlib.Path, default=None,
                        help="checkpoint every specialist starts from; the speedrunner run's final.pt")
    parser.add_argument("--runs", type=pathlib.Path, default=None,
                        help="where the runs go; the checkout's runs/specialists/ by default")
    parser.add_argument("--explore-steps", type=int, default=3_000_000)
    parser.add_argument("--tune-steps", type=int, default=10_000_000)
    parser.add_argument("--eval-runs", type=int, default=64, help="runs grading each snapshot")
    parser.add_argument("--final-runs", type=int, default=256, help="fresh runs validating the winner")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--final-seed", type=int, default=999)
    parser.add_argument("--no-hiscores", action="store_true", help="install policies but leave the boards alone")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    args.base = args.base or paths.runs_dir() / "speedrunner" / "final.pt"
    args.runs = args.runs or paths.runs_dir() / "specialists"
    if not args.base.is_file():
        raise SystemExit(f"no base checkpoint at {args.base}; train the speedrunner first "
                         "(python -m keyumi.training.recipes speedrunner)")
    stages = find_stages()
    if args.stages:
        stages = [stage for stage in stages if stage.name in args.stages]
        if not stages:
            raise SystemExit("no trial stages found")
    results = [specialist(stage, args, index) for index, stage in enumerate(stages)]
    print(f"\n{LABEL}: median seconds a stage, over {args.final_runs} fresh runs each")
    for stage, result in zip(stages, results):
        print(f"  {stage.name:<12} clear {result.clear:5.1%}  median {result.median:5.2f}  best {result.best:5.2f}")
    print(f"  {'total':<12} {'':>7}  median {sum(result.median for result in results):5.2f}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
