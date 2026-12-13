"""The solo lab: experiments on the bot alone, each judged against the champion on fixed seeds.

    python -m keyumi.training.lab baseline                   # measure the field and crown the first champion
    python -m keyumi.training.lab night --hours 9            # the night's budget starts now
    python -m keyumi.training.lab run exp-01 --recipe solo-tune --hypothesis "a smaller time penalty" \\
        --minutes 30 -- --reward time_penalty=-0.0002
    python -m keyumi.training.lab status                     # the champion, the budget, the last experiments
    python -m keyumi.training.lab promote exp-01             # by hand, for a verdict the rule did not promote
    python -m keyumi.training.lab serve                      # the dashboards on localhost, Watch buttons live

An experiment is one training run, under runs/lab/NAME, made by a recipe
(solo from scratch, solo-tune from the champion, or with --from from another
run's best checkpoint) with any flags after --. The
tests run first unless --no-tests. It trains for at most --minutes, keeping
room for the judge; then its best checkpoint on the live evals is judged:

    1. it and the champion play every course alone from seeds A and B, 64
       games each, the same games for both
    2. it must score at least 1.0 higher on A and on B, and no course's clear
       share (A and B together) may fall more than 15 points
    3. if it does, both play the holdout seeds C, and the gain on C must be
       above 0 and within 1.5 of the mean gain on A and B

Passing all three promotes it: bots/solo/champion.kmlp, champion.pt (to carry
it on from), and champion.toml (where it came from and its results). Failing
2 by a clear margin (1.0 lower on both seed sets, or a course down more than
15 points) is "rejected"; anything else is "noise". Every experiment is a row of
runs/lab/experiments.jsonl, and runs/lab/summary.json and dashboard.html are
drawn again after each. The seeds and this rule are the measuring stick: an
experiment may change anything else.
"""

from __future__ import annotations

import argparse
import dataclasses
import datetime
import http.server
import json
import math
import pathlib
import shutil
import signal
import subprocess
import sys
import time
import tomllib
import urllib.parse
from collections.abc import Sequence

from keyumi import paths
from keyumi._core import OBSERVATION_SIZE
from keyumi.training import metrics, report
from keyumi.training._common import SpecError, checkpoint_step, checkpoints, toml_string
from keyumi.training.evaluate import parse_agent
from keyumi.training.scorecard import commit

JUDGE_GAMES = 64
EVAL_GAMES = 32
GAIN = 1.0          # points of score a candidate must gain on A and on B
COURSE_DROP = 0.15  # the most a course's clear share may fall
HOLDOUT_SLACK = 1.5  # how far the holdout's gain may fall short of A and B's
JUDGE_MINUTES = 8.0  # kept back from an experiment's budget for judging it
STOP_SCORE, STOP_COURSE = 99.0, 0.95
FIELD = ("scripted:1.0", "ladder:Mythic:partner")


def lab_dir() -> pathlib.Path:
    return paths.runs_dir() / "lab"


def champion_dir() -> pathlib.Path:
    return paths.bots_dir() / "solo"


# ---- Files ---------------------------------------------------------------------


def toml_value(value) -> str:
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, (int, float)):
        return "nan" if isinstance(value, float) and not math.isfinite(value) else repr(value)
    if value is None:
        return "nan"
    return toml_string(str(value))


def write_toml(path: pathlib.Path, header: Sequence[str], fields: dict) -> None:
    """``fields`` as TOML: plain values first, then a table for each dict, nested as deep as it goes."""
    lines = [f"# {line}" if line else "#" for line in header]

    def emit(prefix: str, table: dict) -> None:
        plain = {k: v for k, v in table.items() if not isinstance(v, dict)}
        if prefix and plain:
            lines.extend(["", f"[{prefix}]"])
        lines.extend(f"{key} = {toml_value(value)}" for key, value in plain.items())
        for key, value in table.items():
            if isinstance(value, dict):
                emit(f"{prefix}.{key}" if prefix else key, value)

    emit("", fields)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines) + "\n")


def read_champion() -> dict | None:
    path = champion_dir() / "champion.toml"
    return tomllib.loads(path.read_text()) if path.is_file() else None


def read_experiments(folder: pathlib.Path | None = None) -> list[dict]:
    path = (folder or lab_dir()) / "experiments.jsonl"
    return [json.loads(line) for line in path.read_text().splitlines() if line.strip()] if path.is_file() else []


def record(experiment: dict, folder: pathlib.Path | None = None) -> None:
    metrics.append_rows((folder or lab_dir()) / "experiments.jsonl", [metrics.clean(experiment)])


def read_night(folder: pathlib.Path | None = None) -> dict | None:
    path = (folder or lab_dir()) / "night.json"
    return json.loads(path.read_text()) if path.is_file() else None


def budget(folder: pathlib.Path | None = None) -> dict | None:
    night = read_night(folder)
    if night is None:
        return None
    used = sum(float(e.get("minutes") or 0) for e in read_experiments(folder)
               if e.get("started", "") >= night["started"])
    return {"started": night["started"], "minutes": night["minutes"], "used_minutes": used,
            "left_minutes": night["minutes"] - used}


# ---- Measuring and judging ---------------------------------------------------


def checkpoint_for(policy: pathlib.Path) -> pathlib.Path | None:
    """The .pt a policy can be carried on from: checkpoint-N.pt beside policy-N.kmlp, final.pt beside
    policy-latest.kmlp, champion.pt beside champion.kmlp."""
    steps = checkpoint_step(policy)
    names = {"policy-latest.kmlp": "final.pt", "champion.kmlp": "champion.pt"}
    name = f"checkpoint-{steps}.pt" if steps is not None else names.get(policy.name)
    found = policy.parent / name if name else None
    return found if found is not None and found.is_file() else None


def resolve(spec: str) -> tuple[str, pathlib.Path | None]:
    """A bot's spec as the judge plays it, and its .kmlp when it is a policy. A run's folder is its best
    checkpoint on its evals; a ladder tier's partner is named by the run it came from, so its checkpoint is
    found."""
    if pathlib.Path(spec).is_dir():
        policy, _ = best_checkpoint(pathlib.Path(spec))
        return f"{pathlib.Path(spec).name}={policy.as_posix()}", policy
    if spec.startswith("ladder:"):
        from keyumi.training.evaluate import read_ladder

        name, _, role = spec.removeprefix("ladder:").partition(":")
        tier = read_ladder().get(name.lower(), {})
        source = tier.get("partner_source") if role == "partner" else tier.get("source")
        if source and (paths.root() / source).is_file():
            # A label holds no colon: parse_agent would read LABEL=BOT as a path.
            label = tier["name"] + (f"-{role}" if role else "")
            return f"{label}={(paths.root() / source).as_posix()}", paths.root() / source
        return spec, None
    if spec.startswith("scripted:"):
        return spec, None
    label, equals, rest = spec.partition("=")
    named = rest if equals and ":" not in label and "/" not in label else spec
    return spec, pathlib.Path(named.partition("@t")[0])


def results_by_course(rows: list[dict]) -> dict[str, dict]:
    return metrics.results_of({row["course"]: row for row in rows})


def play_seeds(spec: str, seeds: dict[str, int], games: int, kind: str = "judge") -> dict[str, dict[str, dict]]:
    """Each seed set's results by course: ``games`` of every course alone."""
    return {name: results_by_course(metrics.measure(spec, kind, seed, games)) for name, seed in seeds.items()}


def brief(results: dict[str, dict]) -> dict[str, dict]:
    keep = ("games", "cleared", "clear_rate", "low", "high", "median_clear_s", "p90_clear_s", "median_s")
    return {course: {key: result.get(key) for key in keep} for course, result in results.items()}


def course_changes(candidate: dict[str, dict[str, dict]], against: dict[str, dict[str, dict]]) -> dict[str, dict]:
    """Each course's clear share over the seed sets both played, pooled, for each side."""
    seeds = [s for s in candidate if s in against]

    def pooled(side: dict[str, dict[str, dict]], course: str) -> float:
        cleared = sum(side[s][course]["cleared"] for s in seeds)
        games = sum(side[s][course]["games"] for s in seeds)
        return cleared / games if games else 0.0

    return {course: {"candidate": pooled(candidate, course), "against": pooled(against, course)}
            for course in candidate[seeds[0]]}


def verdict(scores: dict[str, dict[str, float]], changes: dict[str, dict]) -> tuple[str, str]:
    """The promotion rule over the judged scores (by seed set, the candidate's and the champion's) and the
    courses' clear shares: ("promoted" | "noise" | "rejected", why)."""
    gains = {name: s["candidate"] - s["against"] for name, s in scores.items()}
    worst = max(changes.items(), key=lambda item: item[1]["against"] - item[1]["candidate"])
    drop = worst[1]["against"] - worst[1]["candidate"]
    if drop > COURSE_DROP:
        return "rejected", f"{worst[0]} clear fell {100 * drop:.0f} points"
    a, b = gains["A"], gains["B"]
    if a <= -GAIN and b <= -GAIN:
        return "rejected", f"score lower on A ({a:+.1f}) and B ({b:+.1f})"
    if min(a, b) < GAIN:
        return "noise", f"gain on A {a:+.1f} and B {b:+.1f}, not {GAIN:g} on both"
    if "C" not in gains:
        return "pending", "passed A and B; the holdout decides"
    c, mean = gains["C"], (a + b) / 2
    if c <= 0 or c < mean - HOLDOUT_SLACK:
        return "noise", f"holdout gain {c:+.1f} against {mean:+.1f} on A and B"
    return "promoted", f"gain {a:+.1f} on A, {b:+.1f} on B, {c:+.1f} on the holdout"


def compare(candidate: str, against: str | None, games: int = JUDGE_GAMES, holdout: bool = True,
            against_results: dict[str, dict[str, dict]] | None = None) -> dict:
    """The candidate against a bot (or results already played, such as a champion that no longer loads) on
    seeds A and B, then on the holdout when A and B pass: the comparison a run's dashboard shows."""
    pars = report.read_pars()
    mine = play_seeds(candidate, metrics.JUDGE_SEEDS, games)
    theirs = dict(against_results or {})
    if against is not None:
        theirs.update(play_seeds(against, {s: v for s, v in metrics.JUDGE_SEEDS.items() if s not in theirs}, games))

    def scores_for(names) -> dict[str, dict[str, float]]:
        return {name: {"candidate": report.solo_score(mine[name], pars)["score"],
                       "against": report.solo_score(theirs[name], pars)["score"]} for name in names}

    scores = scores_for(metrics.JUDGE_SEEDS)
    changes = course_changes(mine, theirs)
    outcome, reason = verdict(scores, changes)
    if outcome == "pending" and holdout:
        name, seed = metrics.HOLDOUT
        mine.update(play_seeds(candidate, {name: seed}, games))
        if name not in theirs:
            if against is None:
                raise SpecError("the champion has no holdout results and cannot be played")
            theirs.update(play_seeds(against, {name: seed}, games))
        scores = scores_for([*metrics.JUDGE_SEEDS, name])
        outcome, reason = verdict(scores, changes)
    return metrics.clean({"candidate": parse_agent(candidate).label,
                          "against": parse_agent(against).label if against else "the champion's results",
                          "candidate_spec": candidate, "against_spec": against, "games": games,
                          "when": datetime.datetime.now().isoformat(timespec="seconds"), "scores": scores,
                          "verdict": outcome, "reason": reason,
                          "course_changes": dict(sorted(changes.items(),
                                                        key=lambda item: item[1]["candidate"] - item[1]["against"])),
                          "results": {"candidate": {n: brief(r) for n, r in mine.items()},
                                      "against": {n: brief(r) for n, r in theirs.items()}}})


def best_checkpoint(run: pathlib.Path) -> tuple[pathlib.Path, int | None]:
    """The run's policy with the best score on its live evals, or its latest when it has none."""
    rows = metrics.read_rows(run / "metrics.jsonl")
    evals = metrics.complete(metrics.by_step(rows, "eval"), len(metrics.solo_courses()))
    exported = dict(checkpoints(run))
    pars = report.read_pars()
    scored = [(metrics.score_of(table, pars)["score"], steps) for steps, table in evals.items() if steps in exported]
    if scored:
        _, steps = max(scored)
        return exported[steps], steps
    latest = run / "policy-latest.kmlp"
    if latest.is_file():
        return latest, None
    if exported:
        steps = max(exported)
        return exported[steps], steps
    raise SpecError(f"no policy in {run}")


# ---- The champion --------------------------------------------------------------


def champion_spec(champion: dict | None) -> str | None:
    """How the judge plays the champion, or None when it cannot be played (its file stopped loading)."""
    if not champion:
        return None
    if champion.get("kind") == "scripted":
        return champion["spec"]
    path = champion_dir() / "champion.kmlp"
    try:
        parse_agent(str(path))
    except SpecError:
        return None
    return f"champion={path.as_posix()}"


def crown(label: str, spec: str, policy: pathlib.Path | None, results: dict[str, dict[str, dict]],
          scores: dict[str, float], source_run: str = "") -> dict:
    """Make this the champion: its files under bots/solo/, and what it scored where."""
    folder = champion_dir()
    folder.mkdir(parents=True, exist_ok=True)
    checkpoint = checkpoint_for(policy) if policy is not None else None
    if policy is not None:
        shutil.copyfile(policy, folder / "champion.kmlp")
        if checkpoint is not None:
            shutil.copyfile(checkpoint, folder / "champion.pt")
        elif (folder / "champion.pt").exists():
            (folder / "champion.pt").unlink()
    fields = {"label": label, "kind": "scripted" if policy is None else "mlp",
              "spec": spec if policy is None else report_path(policy),
              "source": report_path(policy) if policy is not None else spec,
              "checkpoint": report_path(checkpoint) if checkpoint is not None else "", "run": source_run,
              "promoted": datetime.datetime.now().isoformat(timespec="seconds"), "commit": commit(),
              "observation_size": OBSERVATION_SIZE, "scores": scores,
              "results": {name: brief(by_course) for name, by_course in results.items()}}
    write_toml(folder / "champion.toml",
               ["The solo champion: the best bot alone so far, as python -m keyumi.training.lab judged it.",
                "results hold what it scored on each seed set (eval, A, B, and the holdout C), so a",
                "candidate is compared with it on the same games. Written by lab baseline and lab promote."],
               fields)
    return read_champion() or fields


def report_path(path: pathlib.Path | None) -> str:
    if path is None:
        return ""
    try:
        return path.resolve().relative_to(paths.root().resolve()).as_posix()
    except ValueError:
        return path.resolve().as_posix()


def ladder_observation_size() -> int | None:
    ladder = paths.bots_dir() / "ladder.txt"
    for line in ladder.read_text().splitlines() if ladder.is_file() else []:
        if line.strip().startswith("observation_size"):
            return int(line.split("=", 1)[1])
    return None


def observation_warning() -> str | None:
    shipped = ladder_observation_size()
    if shipped is not None and shipped != OBSERVATION_SIZE:
        return (f"the observation changed ({shipped} floats in the shipped ladder, {OBSERVATION_SIZE} now): every "
                ".kmlp in bots/ stops loading, so promoting this means rebuilding the whole ladder "
                "(python -m keyumi.training.recipes all, about 1.5 hours)")
    return None


def promote(experiment: dict, folder: pathlib.Path | None = None) -> dict:
    """The experiment's candidate as the champion, with the results it was judged on."""
    warning = observation_warning()
    if warning:
        print(f"note: {warning}", flush=True)
    run = pathlib.Path(experiment["run"])
    policy = pathlib.Path(experiment["candidate"])
    comparison = json.loads((run / "comparison.json").read_text())
    results = dict(comparison["results"]["candidate"])
    steps = experiment.get("candidate_steps")
    rows = [r for r in metrics.read_rows(run / "metrics.jsonl") if r.get("kind") == "eval" and r["steps"] == steps]
    if len(rows) >= len(metrics.solo_courses()):
        results["eval"] = brief(results_by_course(rows))
    else:
        results["eval"] = brief(results_by_course(metrics.measure(str(policy), "eval", metrics.EVAL_SEED, EVAL_GAMES)))
    pars = report.read_pars()
    scores = {name: report.solo_score(metrics.results_of(by_course), pars)["score"] for name, by_course in
              results.items()}
    champion = crown(experiment["name"], str(policy), policy, results, scores, report_path(run))
    print(f"{experiment['name']} is the champion: {', '.join(f'{k} {v:.1f}' for k, v in scores.items())}", flush=True)
    return champion


# ---- Commands ------------------------------------------------------------------


def run_baseline(args: argparse.Namespace) -> int:
    """Every bot of the field on the eval seeds and on A, B, and C; the best on A and B is crowned, unless
    there is a champion already and --crown is not given."""
    pars = report.read_pars()
    field_results = {}
    for given in args.bots:
        spec, policy = resolve(given)
        label = parse_agent(spec).label
        print(f"measuring {label} alone on the eval seeds, A, B, and C", flush=True)
        results = play_seeds(spec, {**metrics.JUDGE_SEEDS, metrics.HOLDOUT[0]: metrics.HOLDOUT[1]}, args.games)
        results["eval"] = results_by_course(metrics.measure(spec, "eval", metrics.EVAL_SEED, EVAL_GAMES))
        scores = {name: report.solo_score(by_course, pars)["score"] for name, by_course in results.items()}
        print(f"  {label}: " + ", ".join(f"{name} {score:.1f}" for name, score in scores.items()), flush=True)
        field_results[label] = (spec, policy, results, scores)
    folder = lab_dir()
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "baseline.json").write_text(json.dumps(metrics.clean(
        {"when": datetime.datetime.now().isoformat(timespec="seconds"), "commit": commit(),
         "field": {label: {"spec": spec, "scores": scores, "results": {n: brief(r) for n, r in results.items()}}
                   for label, (spec, _, results, scores) in field_results.items()}}), indent=1))
    if read_champion() is None or args.crown:
        label, (spec, policy, results, scores) = max(field_results.items(),
                                                     key=lambda item: item[1][3]["A"] + item[1][3]["B"])
        crown(label, spec, policy, results, scores)
        print(f"crowned {label} the first champion", flush=True)
    from keyumi.training import dashboard

    dashboard.render_lab(folder)
    print(f"wrote {folder / 'baseline.json'} and {folder / 'dashboard.html'}")
    return 0


def run_night(args: argparse.Namespace) -> int:
    folder = lab_dir()
    folder.mkdir(parents=True, exist_ok=True)
    night = {"started": datetime.datetime.now().isoformat(timespec="seconds"), "minutes": args.hours * 60}
    (folder / "night.json").write_text(json.dumps(night) + "\n")
    print(f"the night's budget, {args.hours:g} hours, starts now")
    return 0


def git(*args: str) -> str:
    try:
        return subprocess.run(["git", *args], cwd=paths.root(), capture_output=True, text=True,
                              check=False).stdout.strip()
    except OSError:
        return ""


def stale_extension() -> str | None:
    """A C++ source newer than the Python extension built from it, which the tests would not notice."""
    from keyumi import _core

    built = pathlib.Path(_core.__file__).stat().st_mtime
    newer = [path for folder in ("core", "bindings") for path in (paths.root() / folder).rglob("*")
             if path.suffix in (".cpp", ".hpp", ".h") and path.stat().st_mtime > built]
    if newer:
        return (f"{report_path(newer[0])} is newer than the Python extension; rebuild it with "
                "uv sync --all-extras --reinstall-package keyumi (never plain uv sync)")
    return None


def run_tests(log: pathlib.Path) -> str | None:
    """The build and every test, as the lab requires before training; why they failed, or None."""
    stale = stale_extension()
    if stale:
        return stale
    root = paths.root()
    steps = [(["cmake", "--build", "build", "-j", "10"], root), (["ctest", "-j", "8", "--output-on-failure"],
                                                                  root / "build"),
             ([sys.executable, "-m", "pytest", "tests/python", "-q", "-x", "-p", "no:cacheprovider"], root)]
    log.parent.mkdir(parents=True, exist_ok=True)
    with log.open("w") as out:
        for command, cwd in steps:
            out.write(f"$ {' '.join(command)}\n")
            out.flush()
            if subprocess.run(command, cwd=cwd, stdout=out, stderr=subprocess.STDOUT, check=False).returncode:
                return f"{' '.join(command[:2])} failed; see {report_path(log)}"
    return None


def experiment_steps(recipe: str, name: str, folder: pathlib.Path, steps: int | None, extra: list[str]):
    """The recipe's steps renamed for this experiment (NAME, and NAME-bc for an imitation step), as commands."""
    from keyumi.training import recipes

    if recipe not in recipes.SOLO:
        raise SpecError(f"the lab runs the solo recipes, {', '.join(recipes.SOLO)}; not {recipe}")
    chain = recipes.RECIPES[recipe]
    names = {step.name: (name if index == len(chain) - 1 else f"{name}-{step.name.rsplit('-', 1)[-1]}")
             for index, step in enumerate(chain)}
    out = []
    for index, step in enumerate(chain):
        renamed = dataclasses.replace(step, name=names[step.name],
                                      resume=names.get(step.resume) if step.resume else None)
        last = index == len(chain) - 1
        tail = [*extra, *(["--steps", str(steps)] if steps and last else [])]
        out.append((renamed, recipes.command(renamed, folder, tail if last else [])))
    return out


def train(command: list[str], tool: str, log: pathlib.Path, deadline: float) -> str:
    """One training step in its own process, logged, stopped at ``deadline``: "done", "stopped", or "failed"."""
    log.parent.mkdir(parents=True, exist_ok=True)
    with log.open("a") as out:
        out.write(f"$ python -m keyumi.training.{tool} {' '.join(command)}\n")
        out.flush()
        process = subprocess.Popen([sys.executable, "-m", f"keyumi.training.{tool}", *command], cwd=paths.root(),
                                   stdout=out, stderr=subprocess.STDOUT)
        while process.poll() is None:
            if time.time() > deadline:
                process.send_signal(signal.SIGINT)
                try:
                    process.wait(timeout=60)
                except subprocess.TimeoutExpired:
                    process.kill()
                return "stopped"
            time.sleep(5)
    return "done" if process.returncode == 0 else "failed"


def starting_point(given: pathlib.Path) -> tuple[pathlib.Path, pathlib.Path]:
    """What --from names, a run's folder (its best checkpoint on the evals) or a .pt, as its policy and the
    checkpoint to carry on."""
    if given.is_dir():
        policy, _ = best_checkpoint(given)
        checkpoint = checkpoint_for(policy)
        if checkpoint is None:
            raise SpecError(f"no checkpoint beside {policy} to carry on")
        return policy, checkpoint
    if given.suffix == ".pt" and given.is_file():
        steps = given.stem.removeprefix("checkpoint-")
        policy = given.parent / (f"policy-{steps}.kmlp" if steps.isdigit() else "policy-latest.kmlp")
        if policy.is_file():
            return policy, given
    raise SpecError(f"--from takes a run's folder or a checkpoint-STEPS.pt with its policy beside it, not {given}")


def run_experiment(args: argparse.Namespace, extra: list[str]) -> int:
    folder = lab_dir()
    run = folder / args.name
    if run.exists() and any(run.iterdir()):
        raise SpecError(f"{run} already holds an experiment; name another")
    if any(e["name"] == args.name for e in read_experiments(folder)):
        raise SpecError(f"experiment {args.name} is in the journal already; name another")
    left = budget(folder)
    if left is not None and left["left_minutes"] < args.minutes:
        print(f"the night has {left['left_minutes']:.0f} minutes left, under the {args.minutes:g} this asks for; "
              "stopping", flush=True)
        return 3
    branch = git("rev-parse", "--abbrev-ref", "HEAD")
    if not branch.startswith("lab/") and not args.any_branch:
        raise SpecError(f"experiments run on lab/* branches, and this is {branch}; make one (git switch -c "
                        f"lab/{args.name}) or pass --any-branch")
    champion = read_champion()
    if args.start_from is not None:
        if args.recipe != "solo-tune":
            raise SpecError("--from is for solo-tune, which carries a policy on")
        policy, checkpoint = starting_point(args.start_from)
        extra = [*extra, "--resume", str(checkpoint), "--focus", str(policy)]
    elif args.recipe == "solo-tune" and not (champion_dir() / "champion.pt").is_file():
        raise SpecError("solo-tune carries on the champion, and it has no checkpoint (bots/solo/champion.pt); "
                        "run solo from scratch, or carry another run on with --from RUN")
    started = time.time()
    experiment = {"name": args.name, "hypothesis": args.hypothesis, "recipe": args.recipe, "flags": extra,
                  "from": str(args.start_from) if args.start_from else None,
                  "steps": args.steps, "branch": branch, "commit": git("rev-parse", "--short", "HEAD"),
                  "dirty": bool(git("status", "--porcelain", "--untracked-files=no")),
                  "started": datetime.datetime.now().isoformat(timespec="seconds"), "run": run.as_posix(),
                  "champion_before": (champion or {}).get("label"), "budget_minutes": args.minutes}
    logs = folder / "logs"

    def finish(outcome: str, reason: str, **more) -> int:
        experiment.update(verdict=outcome, reason=reason, minutes=(time.time() - started) / 60, **more)
        record(experiment, folder)
        from keyumi.training import dashboard

        if (run / "metrics.jsonl").is_file():
            dashboard.render_run(run)
        dashboard.render_lab(folder)
        print(f"{args.name}: {outcome} ({reason}) after {experiment['minutes']:.0f} minutes", flush=True)
        return 0 if outcome != "failed" else 1

    if not args.no_tests:
        print("building and testing", flush=True)
        failure = run_tests(logs / f"{args.name}.tests.log")
        if failure:
            return finish("failed", f"tests: {failure}")
    deadline = started + max(args.minutes - JUDGE_MINUTES, 1) * 60
    for step, command in experiment_steps(args.recipe, args.name, folder, args.steps, extra):
        print(f"training {step.name}: python -m keyumi.training.{step.tool} {' '.join(command)}", flush=True)
        state = train(command, step.tool, logs / f"{args.name}.train.log", deadline)
        if state == "failed":
            return finish("failed", f"training {step.name} failed; see {report_path(logs / f'{args.name}.train.log')}")
        if state == "stopped" and step.name != args.name:
            return finish("failed", f"the budget ran out during {step.name}")
    try:
        candidate, steps = best_checkpoint(run)
    except SpecError as error:
        return finish("failed", str(error))
    spec = champion_spec(champion)
    stored = {name: metrics.results_of(by_course) for name, by_course in (champion or {}).get("results", {}).items()
              if name in (*metrics.JUDGE_SEEDS, metrics.HOLDOUT[0])}
    print(f"judging {report_path(candidate)} against {(champion or {}).get('label', 'nothing')}", flush=True)
    if champion is None:
        return finish("failed", "there is no champion to judge against; run lab baseline first")
    comparison = compare(str(candidate), spec, against_results=None if spec else stored)
    (run / "comparison.json").write_text(json.dumps(comparison, indent=1))
    scores = comparison["scores"]
    mine = (scores["A"]["candidate"] + scores["B"]["candidate"]) / 2
    theirs = (scores["A"]["against"] + scores["B"]["against"]) / 2
    outcome = comparison["verdict"]
    if outcome == "promoted" and args.no_promote:
        outcome = "confirmed"
    more = {"candidate": candidate.as_posix(), "candidate_steps": steps, "scores": scores, "score": mine,
            "champion_score": theirs, "delta": mine - theirs,
            "champion_after": mine if outcome == "promoted" else theirs}
    if outcome == "promoted":
        experiment.update(more)
        promote(experiment, folder)
    return finish(outcome, comparison["reason"], **more)


def lab_summary(folder: pathlib.Path | None = None) -> dict:
    """runs/lab/summary.json: the champion and how it does on each course, the budget, the latest
    experiments, whether the stop condition is met, and flags about where the champion is weakest."""
    folder = folder or lab_dir()
    champion = read_champion()
    experiments = read_experiments(folder)
    verdicts: dict[str, int] = {}
    for e in experiments:
        verdicts[e.get("verdict", "?")] = verdicts.get(e.get("verdict", "?"), 0) + 1
    courses = {}
    flags = []
    results = (champion or {}).get("results", {})
    if "A" in results and "B" in results:
        for course in results["A"]:
            cleared = sum(results[s][course]["cleared"] for s in ("A", "B"))
            games = sum(results[s][course]["games"] for s in ("A", "B"))
            courses[course] = {"clear": cleared / games if games else None,
                               "median_clear_s": results["A"][course].get("median_clear_s")}
        weakest = sorted((c for c in courses.items() if c[0] != report.SURVIVAL), key=lambda c: c[1]["clear"] or 0)[:4]
        flags += [f"the champion clears {course} {view['clear']:.0%} of games (A and B)" for course, view in weakest]
    recent = [{key: e.get(key) for key in ("name", "hypothesis", "recipe", "verdict", "reason", "score", "delta",
                                            "minutes", "run")} for e in experiments[-6:]]
    streak = [e for e in experiments if e.get("verdict") in ("promoted", "noise", "rejected", "confirmed")][-2:]
    met = len(streak) == 2 and all((e.get("score") or 0) >= STOP_SCORE for e in streak) and bool(courses) and all(
        (view["clear"] or 0) >= STOP_COURSE for course, view in courses.items() if course != report.SURVIVAL)
    failures = [e for e in experiments[-3:] if e.get("verdict") == "failed"]
    if len(failures) == 3:
        flags.append("the last three experiments failed; read their logs under runs/lab/logs before another")
    warning = observation_warning()
    if warning:
        flags.append(warning)
    baseline = json.loads((folder / "baseline.json").read_text()) if (folder / "baseline.json").is_file() else None
    first = baseline and max(baseline["field"].values(), key=lambda f: f["scores"]["A"] + f["scores"]["B"])
    return metrics.clean({
        "schema": metrics.SCHEMA, "champion": {**(metrics.champion_brief(champion) or {}),
                                               "kind": (champion or {}).get("kind"), "courses": courses} if champion
        else None,
        "baseline_score": (first["scores"]["A"] + first["scores"]["B"]) / 2 if first else None,
        "experiments": len(experiments), "verdicts": verdicts, "recent": recent, "budget": budget(folder),
        "stop": {"met": met, "rule": f"two judged experiments in a row scoring {STOP_SCORE:g} or more, with every "
                                     f"course at {STOP_COURSE:.0%} or more"},
        "flags": flags})


def run_status(_args: argparse.Namespace) -> int:
    from keyumi.training import dashboard

    summary = dashboard.render_lab(lab_dir())
    print((lab_dir() / "dashboard.md").read_text())
    left = summary.get("budget")
    if left:
        print(f"budget: {left['used_minutes']:.0f} of {left['minutes']:.0f} minutes used, "
              f"{left['left_minutes']:.0f} left")
    print(f"stop condition met: {'yes' if summary['stop']['met'] else 'no'} ({summary['stop']['rule']})")
    return 0


def run_promote(args: argparse.Namespace) -> int:
    found = [e for e in read_experiments() if e["name"] == args.name]
    if not found or "candidate" not in found[-1]:
        raise SpecError(f"no judged experiment named {args.name} in {lab_dir() / 'experiments.jsonl'}")
    promote(found[-1])
    from keyumi.training import dashboard

    dashboard.render_lab(lab_dir())
    return 0


class Handler(http.server.SimpleHTTPRequestHandler):
    """The checkout's files, read only, and /watch?replay=PATH or ?playlist=PATH, which opens the client."""

    client: pathlib.Path = pathlib.Path()

    def do_GET(self) -> None:
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path != "/watch":
            return super().do_GET()
        query = urllib.parse.parse_qs(parsed.query)
        kind = "replay" if "replay" in query else "playlist" if "playlist" in query else None
        root = paths.root().resolve()
        target = (root / query[kind][0]).resolve() if kind else None
        if target is None or root not in target.parents or not target.is_file() or target.suffix not in (".kreplay",
                                                                                                          ".toml"):
            return self.reply(400, "watch takes replay= or playlist= and a file in the checkout")
        if not self.client.exists():
            return self.reply(500, f"no client at {self.client}; build it")
        subprocess.Popen([str(self.client), f"--{kind}", str(target)], cwd=root)
        return self.reply(200, f"playing {target.relative_to(root)}")

    def reply(self, code: int, message: str) -> None:
        text = message.encode()
        self.send_response(code)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(text)))
        self.end_headers()
        self.wfile.write(text)

    def log_message(self, format: str, *args) -> None:
        pass


def run_serve(args: argparse.Namespace) -> int:
    from keyumi.training import dashboard

    if (lab_dir() / "experiments.jsonl").is_file() or read_champion():
        dashboard.render_lab(lab_dir())
    Handler.client = args.client or paths.client()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", args.port),
                                             lambda *a, **k: Handler(*a, directory=str(paths.root()), **k))
    page = report_path(lab_dir() / "dashboard.html")
    print(f"serving the checkout on http://127.0.0.1:{args.port}/{page} (Ctrl-C stops it)", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    base = commands.add_parser("baseline", help="measure the field and crown the first champion")
    base.add_argument("bots", nargs="*", default=list(FIELD), help=f"the field; {' '.join(FIELD)} by default")
    base.add_argument("--games", type=int, default=JUDGE_GAMES)
    base.add_argument("--crown", action="store_true", help="crown the best even when there is a champion")
    night = commands.add_parser("night", help="start the night's budget")
    night.add_argument("--hours", type=float, default=9.0)
    run = commands.add_parser("run", help="train one experiment and judge it")
    run.add_argument("name")
    run.add_argument("--recipe", default="solo-tune", help="solo (from scratch) or solo-tune (from the champion)")
    run.add_argument("--from", dest="start_from", type=pathlib.Path, default=None, metavar="RUN",
                     help="solo-tune from this run's best checkpoint (or a checkpoint-STEPS.pt), not the champion")
    run.add_argument("--hypothesis", required=True, help="what the change is and what it should do")
    run.add_argument("--minutes", type=float, default=35.0, help="the experiment's budget, judging included")
    run.add_argument("--steps", type=int, default=None, help="training steps, instead of the recipe's")
    run.add_argument("--no-tests", action="store_true", help="skip the build and tests (a dry run)")
    run.add_argument("--no-promote", action="store_true", help="judge, but leave the champion as it is")
    run.add_argument("--any-branch", action="store_true", help="allow a branch outside lab/*")
    commands.add_parser("status", help="the champion, the budget, and the last experiments")
    promote_ = commands.add_parser("promote", help="make a judged experiment the champion")
    promote_.add_argument("name")
    serve = commands.add_parser("serve", help="the dashboards on 127.0.0.1, with Watch buttons that open the client")
    serve.add_argument("--port", type=int, default=8765)
    serve.add_argument("--client", type=pathlib.Path, default=None)
    argv = sys.argv[1:] if argv is None else argv
    split = argv.index("--") if "--" in argv else len(argv)
    args, extra = parser.parse_args(argv[:split]), argv[split + 1:]
    try:
        if args.command == "baseline":
            return run_baseline(args)
        if args.command == "night":
            return run_night(args)
        if args.command == "run":
            return run_experiment(args, extra)
        if args.command == "status":
            return run_status(args)
        if args.command == "promote":
            return run_promote(args)
        return run_serve(args)
    except SpecError as error:
        parser.error(str(error))
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
