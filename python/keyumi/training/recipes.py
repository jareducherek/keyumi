"""Every shipped bot, from nothing: the steps that train it, in order.

    python -m keyumi.training.recipes --list
    python -m keyumi.training.recipes duel lobby teams partner ladder
    python -m keyumi.training.recipes all -- --sim-threads 4

Each step is a run under --runs (the checkout's ``runs/`` by default),
skipped when its ``final.pt`` is already there, so a recipe whose earlier
steps are done runs only the rest. A self-play step that was interrupted is
carried on from its last checkpoint; an imitation step starts over.
Arguments after ``--`` go to every training step.

The recipes are what the experiments found works (architecture.md §10): copy
the scripted bot by DAgger, then carry on with PPO, gently where the copy
is already good. ``ladder`` rates the duel run's checkpoints into tiers and
gives them the lobby, team, and partner runs' policies, measured; the rival
and the speedrunner are copied into the checkout's ``bots/`` as the client
expects them. Seats are the game's P1 to P8: the partner plays P2, and the
rival the last of three seats, P3.

solo-bc, solo, and solo-tune make the bot that plays alone, and are what
keyumi.training.lab runs; `all` is the shipped bots and leaves them out.
"""

from __future__ import annotations

import argparse
import importlib
import pathlib
import re
import shutil
import sys
from dataclasses import dataclass

from keyumi import paths
from keyumi.rulesets import CONFIG

GENTLE = ["--learning-rate", "1e-5", "--clip-range", "0.1", "--ent-coef", "0.002"]
# A loss costing 3, learning rate 1e-4, and entropy 0.0002 promoted the lab's exp-06 (+6.3 and +6.7 on seeds
# A and B): one hit ends a solo game, so dying has to cost more than a course's kills pay. Annealing the rate
# to nothing over each run promoted exp-10 (+1.6 and +2.7), where without it the policy swung between
# checkpoints rather than settling.
# Paying for skill moves on their own event channels (stomp=0.15, catch=0.02, dash_jump=0.002)
# promoted exp-35 (+3.1 and +3.3) once the reheat stopped knocking the policy down: carried in
# at learning-rate 5e-5 for that run, since 1e-4 kept selecting near-untouched checkpoints.
# A smaller stomp bonus (0.05) and chests worth 0.1 promoted exp-41 (+1.2 and +1.4, +3.0 on the
# holdout): at 0.15 the bot dived at wolves and slimes rather than shoot, and at 0 (exp-39) it gave
# up the stomps that clear imps, grunts, and bats.
SOLO_PPO = ["--scripted-skill", "1.0", "--reward", "kill=0.3", "--reward", "damage_taken=-0.5",
            "--reward", "stage_clear=0.5", "--reward", "stomp=0.05", "--reward", "pickup=0.1",
            "--reward", "catch=0.02",
            "--reward", "dash_jump=0.002", "--reward", "time_penalty=-0.0005", "--reward", "loss=-3",
            "--gamma", "0.999", "--learning-rate", "1e-4", "--clip-range", "0.1", "--ent-coef", "0.0002",
            "--anneal", "--snapshot-every", "2500000", "--eval-every", "5000000", "--probe-at"]


@dataclass
class Step:
    name: str
    tool: str              # a module in keyumi.training
    args: list[str]
    resume: str | None = None   # the step whose final.pt this one continues
    install: str | None = None  # where its policy-latest.kmlp is copied, under the checkout
    always: bool = False         # run even when done, as the ladder is


# Two duel arenas beside the solo suite, about a tenth of the matches, promoted exp-14 (+2.2 on seeds A and
# B): missions end with rivals who play as a player does, and the bot lost those fights. Loop wraps every
# edge, as Glacier Loop does.
SOLO_CONFIG = ["--config", "solo", "{config}/modes/duel.toml", "{config}/modes/loop_arena.toml"]
# The champion widened from 512x512 to 1024x1024 promoted exp-36 (+1.2 and +2.2), its first gain since the
# swordless rules to come from mid-run rather than from a checkpoint near the start.
SOLO_BC = Step("solo-bc", "imitate", ["--config", "solo", "--seat", "1", "--teacher-skill", "1.0",
                                      "--steps", "30000000", "--hidden", "1024", "1024"])

RECIPES: dict[str, list[Step]] = {
    "duel": [
        Step("duel-bc", "imitate", ["--config", "duel", "--partner-skill", "1.0", "--steps", "30000000"]),
        Step("duel", "train_selfplay", ["--config", "duel", "--scripted-skill", "1.0", "--scripted-weight", "1.0",
                                        "--steps", "40000000", "--snapshot-every", "5000000"], resume="duel-bc"),
    ],
    "lobby": [
        Step("lobby", "train_selfplay", ["--config", "ffa", "--reward", "kill=0.3", "--steps", "40000000",
                                         "--snapshot-every", "5000000"], resume="duel"),
    ],
    "teams": [
        Step("teams", "train_selfplay", ["--config", "teams", "--reward", "kill=0.2", "--steps", "40000000",
                                         "--snapshot-every", "5000000"], resume="duel"),
    ],
    "partner": [
        Step("partner-bc", "imitate", ["--config", "coop", "--seat", "2", "--steps", "30000000",
                                       "--hidden", "512", "512"]),
        Step("partner", "train_selfplay", ["--config", "coop", "--learner-seat", "2", "--scripted-skill", "0.6",
                                           "--scripted-weight", "100", "--reward", "kill=0.3",
                                           "--reward", "damage_taken=-0.5", *GENTLE, "--steps", "40000000",
                                           "--snapshot-every", "5000000"], resume="partner-bc"),
    ],
    # The partner taught to finish missions: every stage cleared pays, the
    # discount reaches 17 seconds ahead rather than 3, it plays every party
    # seat beside its own snapshots as often as beside the scripted bot,
    # matches start at every stage, and they go where the partner fails.
    "mission": [
        Step("mission", "train_selfplay", ["--config", "coop", "--learner-seat", "party", "--stage-starts",
                                           "--focus", "{runs}/partner/policy-latest.kmlp",
                                           "--scripted-skill", "0.6", "--scripted-weight", "0.5",
                                           "--reward", "kill=0.3", "--reward", "damage_taken=-0.5",
                                           "--reward", "stage_clear=0.5", "--gamma", "0.999",
                                           "--learning-rate", "3e-5", "--clip-range", "0.1", "--ent-coef", "0.002",
                                           "--steps", "40000000", "--snapshot-every", "2500000"], resume="partner"),
    ],
    "rival": [
        Step("rival", "train_selfplay", ["--config", "rival", "--learner-seat", "3", "--scripted-skill", "0.9",
                                         "--scripted-weight", "1.0", "--reward", "kill=0.3", "--steps", "40000000",
                                         "--snapshot-every", "10000000"], resume="lobby",
             install="bots/rivals/champion.kmlp"),
    ],
    "speedrunner": [
        Step("speedrunner-bc", "imitate", ["--config", "trials", "--steps", "30000000", "--hidden", "512", "512"]),
        Step("speedrunner", "train_selfplay", ["--config", "trials", "--reward", "kill=0.1",
                                               "--reward", "time_penalty=-0.003", *GENTLE, "--steps", "30000000",
                                               "--snapshot-every", "5000000"], resume="speedrunner-bc",
             install="bots/speedrunner.kmlp"),
    ],
    # The speedrunner with no pre-training: no imitation step, no resumed weights, and no scripted
    # opponent in the pool (trials seats only the learner anyway). Same network and rewards as the
    # pre-trained run; the rates are PPO's from-scratch defaults rather than GENTLE, which only
    # fine-tunes a copy that already plays, annealed to nothing so the policy settles by the end.
    # 60M steps is the pre-trained run's whole budget (30M imitation + 30M PPO): at 30M the
    # from-scratch run in runs/trials-compare cleared 93.3% in 209.1 s on the trials scorecard,
    # and at 60M 97.3% in 98.2 s, against the re-trained pre-trained run's 99.7% in 62.4 s.
    "speedrunner-scratch": [
        Step("speedrunner-scratch", "train_selfplay", ["--config", "trials", "--reward", "kill=0.1",
                                                       "--reward", "time_penalty=-0.003",
                                                       "--scripted-weight", "0", "--hidden", "512", "512",
                                                       "--learning-rate", "3e-4", "--clip-range", "0.2",
                                                       "--ent-coef", "0.005", "--anneal",
                                                       "--steps", "60000000", "--snapshot-every", "5000000"]),
    ],
    # One specialist a trial (keyumi.training.specialists): the speedrunner's weights carried on
    # stage by stage, each installed under bots/specialists/ and entered on its hiscores board as
    # the Champion speedrunner. It orchestrates its own runs, so it takes no step arguments.
    "specialists": [
        Step("specialists", "specialists", [], always=True),
    ],
    "ladder": [
        Step("ladder", "build_ladder", ["{runs}/duel", "--full", "--lobby", "{runs}/lobby", "--teams", "{runs}/teams",
                                        "--partner", "{runs}/partner"], always=True),
    ],
    # The bot alone (keyumi.training.lab): every mission, Survival, and Co-op
    # stages with a party of one, as P1. It copies the scripted bot, then
    # learns to finish courses as the mission recipe does, with a small cost
    # on every tick so a faster clear is worth more, its live evals and
    # milestone probes on. solo-tune carries the lab's champion on.
    "solo-bc": [SOLO_BC],
    "solo": [
        SOLO_BC,
        Step("solo", "train_selfplay", [*SOLO_CONFIG, "--learner-seat", "1", "--stage-starts",
                                        "--focus", "{resumed}/policy-latest.kmlp", *SOLO_PPO,
                                        "--steps", "40000000"], resume="solo-bc"),
    ],
    "solo-tune": [
        Step("solo-tune", "train_selfplay", [*SOLO_CONFIG, "--learner-seat", "1", "--stage-starts",
                                             "--focus", "{champion}/champion.kmlp", "--resume",
                                             "{champion}/champion.pt", *SOLO_PPO, "--steps", "20000000"]),
    ],
    # The solo bot with no pre-training: no imitation step and no resumed weights, and no --focus
    # (that spreads matches by a resumed policy's failures, which a new run has not got). Same
    # rulesets, stage starts, rewards, and 1024x1024 network as solo; the SOLO_PPO rates that
    # follow are overridden with PPO's from-scratch defaults, as in speedrunner-scratch. 70M steps
    # is the pre-trained run's whole budget (30M imitation + 40M PPO). Its evals are sparser than
    # solo's and its only probe the last step: a policy that clears nothing plays every eval game
    # out to the timeout, so solo's probe milestones cost more time than the training between them.
    # Tried in runs/mission-compare (December 2026): two from-scratch attempts, these rates and
    # SOLO_PPO's own, both scored under 1 on the eval seeds at 10M steps and were stopped, where
    # the re-trained solo scored 36.8; judged on seeds A and B the best from-scratch policy
    # scored 0.2 and 0.2 against solo's 37.1 and 34.7. Unlike the trials, missions do not
    # yield to PPO from a random start in this budget: one hit kills, and a random archer
    # meets a monster before it learns anything.
    "solo-scratch": [
        Step("solo-scratch", "train_selfplay", [*SOLO_CONFIG, "--learner-seat", "1", "--stage-starts",
                                                "--hidden", "1024", "1024", *SOLO_PPO,
                                                "--learning-rate", "3e-4", "--clip-range", "0.2",
                                                "--ent-coef", "0.005", "--eval-every", "10000000",
                                                "--probe-at", "70000000", "--steps", "70000000"]),
    ],
}
# The lab's recipes, which `all` (the shipped bots) leaves out.
SOLO = ("solo-bc", "solo", "solo-tune", "solo-scratch")


def last_checkpoint(run: pathlib.Path) -> pathlib.Path | None:
    """The latest checkpoint-STEPS.pt an interrupted self-play run left, if any."""
    numbered = [(int(match.group(1)), path) for path in run.glob("checkpoint-*.pt")
                if (match := re.fullmatch(r"checkpoint-(\d+)\.pt", path.name))]
    return max(numbered)[1] if numbered else None


def command(step: Step, runs: pathlib.Path, extra: list[str]) -> list[str]:
    """The step's arguments. A run started before and stopped is carried on from its last checkpoint
    when it is self-play, and started over when it is imitation, which keeps no state to carry on."""
    resumed = runs / step.resume if step.resume else runs
    args = [arg.format(runs=runs, resumed=resumed, champion=paths.bots_dir() / "solo", config=CONFIG)
            for arg in step.args]
    if step.tool in ("build_ladder", "specialists"):
        return args
    run = runs / step.name
    interrupted = run.is_dir() and any(run.iterdir()) and not (run / "final.pt").exists()
    checkpoint = last_checkpoint(run) if interrupted and step.tool == "train_selfplay" else None
    if checkpoint is not None:
        args += ["--resume", str(checkpoint)]
    elif step.resume is not None:
        args += ["--resume", str(runs / step.resume / "final.pt")]
    if interrupted and checkpoint is None:
        args.append("--force")
    return [*args, *extra, "--name", step.name, "--save-dir", str(runs)]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("recipes", nargs="*", help=f"any of {', '.join(RECIPES)}, or all")
    parser.add_argument("--runs", type=pathlib.Path, default=None, help="where the runs go; the checkout's runs/")
    parser.add_argument("--list", action="store_true", help="print every step's command and stop")
    argv = sys.argv[1:] if argv is None else argv
    split = argv.index("--") if "--" in argv else len(argv)
    args, extra = parser.parse_args(argv[:split]), argv[split + 1 :]
    runs = args.runs if args.runs is not None else paths.runs_dir()
    shipped = [name for name in RECIPES if name not in SOLO]
    names = (shipped if "all" in args.recipes else list(RECIPES) if args.list and not args.recipes
             else args.recipes)
    unknown = [name for name in names if name not in RECIPES]
    if unknown or not names:
        parser.error(f"name recipes from {', '.join(RECIPES)}, or all" + (f"; not {unknown}" if unknown else ""))

    for name in names:
        for step in RECIPES[name]:
            line = f"python -m keyumi.training.{step.tool} {' '.join(command(step, runs, extra))}"
            if args.list:
                print(f"{name:<12} {line}")
                continue
            if not step.always and (runs / step.name / "final.pt").exists():
                print(f"{step.name}: done already", flush=True)
            else:
                print(f"{step.name}: {line}", flush=True)
                importlib.import_module(f"keyumi.training.{step.tool}").main(command(step, runs, extra))
            if step.install is not None:
                installed = paths.root() / step.install
                shutil.copyfile(runs / step.name / "policy-latest.kmlp", installed)
                print(f"  installed {installed}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
