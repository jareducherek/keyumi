"""The solo lab's measurements: one schema for every number, and the summary an agent reads first.

Every measurement of a bot alone (a party of one, a mission's rival in the
second seat) is a row of RUN/metrics.jsonl: an eval or a probe, at a step
count, on one course. summary.json, dashboard.md, and dashboard.html are all
drawn from those rows, so a person and an agent never see different numbers.
docs/metrics.md describes every field.

    eval    --eval-games games of every course from EVAL_SEED, not recorded
    probe   --probe-games games of every course from PROBE_SEED, recorded and
            kept as replays, with what the bot did: its action mix, how much
            it was airborne and how fast it went, its skill moves, its deaths
            by cause and stage, and where it spent its time, for the heatmaps

The seeds are fixed, and part of the measuring stick with the scoring in
report.py and the judging in lab.py: the same games at 100k and at 10M steps
show the same situation handled differently. The judge's seeds A and B and
the holdout C are none of the eval and probe seeds, so a checkpoint picked on
the evals is judged on games it was not picked on.
"""

from __future__ import annotations

import concurrent.futures
import datetime
import json
import math
import pathlib
from collections.abc import Iterable, Sequence

import numpy as np

from keyumi._core import DEFAULT_THREADS, TICK_RATE, BatchSim, GameConfig
from keyumi.training import report
from keyumi.training.evaluate import Agent, parse_agent
from keyumi.training.moments import SKILLS, write_playlist
from keyumi.training.scorecard import commit

SCHEMA = 1
EVAL_SEED = 2000
PROBE_SEED = 4100
JUDGE_SEEDS = {"A": 3000, "B": 5000}
HOLDOUT = ("C", 7000)
MINUTES = 10.0
# Heatmap cells across the arena, and ticks between position samples.
GRID = (40, 30)
SAMPLE_EVERY = 10
BUTTONS = ("swing", "shoot", "dash", "jump")
FLAG_DROP = 15  # points a course's clear has to fall by to be flagged
FLAG_CAUSE = 0.5  # share of a course's deaths one cause has to take to be flagged


def clean(value):
    """``value`` with NaN and infinity as None, so the files are strict JSON."""
    if isinstance(value, float):
        return value if math.isfinite(value) else None
    if isinstance(value, dict):
        return {key: clean(item) for key, item in value.items()}
    if isinstance(value, (list, tuple)):
        return [clean(item) for item in value]
    if isinstance(value, np.generic):
        return clean(value.item())
    return value


# ---- Playing a bot alone -------------------------------------------------------


class Watcher:
    """What seat 0 does in one course's games, sampled as they play, for the behaviour rows."""

    def __init__(self, config: GameConfig, games: int) -> None:
        self.half = (float(config.arena_half_width), float(config.arena_half_height))
        self.stages = max(int(config.stage_count), 1)
        self.frames = 0
        self.idle = 0
        self.moving = 0
        self.held = np.zeros(len(BUTTONS), dtype=np.int64)
        self.presses = np.zeros(len(BUTTONS), dtype=np.int64)
        self.previous = np.zeros((games, len(BUTTONS)), dtype=np.int32)
        self.samples = 0
        self.airborne = 0
        self.speed = 0.0
        self.heat = np.zeros((self.stages, GRID[1], GRID[0]), dtype=np.int64)

    def __call__(self, sim: BatchSim, tick: int, playing: np.ndarray) -> None:
        actions = np.asarray(sim.actions)[:, 0, :]
        buttons = (actions[:, 2:] != 0).astype(np.int32)
        live = actions[playing]
        self.frames += int(playing.sum())
        self.moving += int((live[:, 0] != 0).sum())
        self.idle += int(((live[:, 0] == 0) & (buttons[playing] == 0).all(axis=1)).sum())
        self.held += buttons[playing].sum(axis=0)
        self.presses += ((buttons == 1) & (self.previous == 0))[playing].sum(axis=0)
        self.previous = buttons
        if tick % SAMPLE_EVERY:
            return
        states = np.asarray(sim.player_states(0))
        alive = playing & (states[:, 5] > 0)
        if not alive.any():
            return
        here = states[alive]
        self.samples += len(here)
        self.airborne += int((here[:, 4] == 0).sum())
        self.speed += float(np.hypot(here[:, 2], here[:, 3]).sum())
        column = np.clip(((here[:, 0] + self.half[0]) / (2 * self.half[0]) * GRID[0]).astype(int), 0, GRID[0] - 1)
        row = np.clip(((self.half[1] - here[:, 1]) / (2 * self.half[1]) * GRID[1]).astype(int), 0, GRID[1] - 1)
        stage = np.clip(sim.stage_indices()[alive], 0, self.stages - 1)
        np.add.at(self.heat, (stage, row, column), 1)

    def row(self, games: int) -> dict:
        frames = max(self.frames, 1)
        minutes = self.frames / TICK_RATE / 60
        return {
            "frames": self.frames,
            "idle": self.idle / frames,
            "moving": self.moving / frames,
            "held": {name: float(count) / frames for name, count in zip(BUTTONS, self.held)},
            "presses_per_min": {name: float(count) / max(minutes, 1e-9) for name, count in zip(BUTTONS, self.presses)},
            "airborne": self.airborne / self.samples if self.samples else None,
            "speed": self.speed / self.samples if self.samples else None,
        }

    def heatmap(self) -> dict:
        """Where it spent its time, a sparse [row, column, samples] list per stage."""
        cells = []
        for stage in range(self.stages):
            rows, columns = np.nonzero(self.heat[stage])
            cells.append([[int(r), int(c), int(self.heat[stage, r, c])] for r, c in zip(rows, columns)])
        return {"grid": list(GRID), "every": SAMPLE_EVERY, "stages": cells}


def solo_courses(only: Sequence[str] | None = None) -> list[report.Content]:
    """The courses a bot alone is measured on: the missions, Survival, and Co-op stages."""
    return report.chosen(report.find_content(), only)


def measure(bot: Agent | str, kind: str, seed: int, games: int, steps: int = 0, keep: pathlib.Path | None = None,
            only: Sequence[str] | None = None, minutes: float = MINUTES, policy: str = "") -> list[dict]:
    """A row for each course: ``games`` of the bot alone from ``seed``. A probe is recorded and watched, and
    its replays kept under ``keep`` as COURSE-N.kreplay. The courses play at once, a thread each: a course
    lasts as long as its longest game, and a few dozen games keep one core busy, not all of them."""
    agent = parse_agent(bot, seed) if isinstance(bot, str) else bot
    probe = kind == "probe"
    when, version = datetime.datetime.now().isoformat(timespec="seconds"), commit()
    courses = solo_courses(only)
    # Every seat's agent is made here, on this thread; the threads only play them.
    lineups = []
    for course in courses:
        config = course.load(1)
        lineups.append((course, config, report.lineup(course, config, agent, None, seed)))

    def play(course: report.Content, config: GameConfig, seats: list[Agent]) -> tuple[report.Course, Watcher | None]:
        watcher = Watcher(config, games) if probe else None
        return report.play_course(config, seats, games, seed, int(minutes * 60 * TICK_RATE),
                                  keep=keep if probe else None, observe=watcher, name=course.key,
                                  threads=1), watcher

    with concurrent.futures.ThreadPoolExecutor(max_workers=min(len(courses), DEFAULT_THREADS)) as pool:
        played = list(pool.map(lambda entry: play(*entry), lineups))
    rows = []
    for (course, _, _), (result, watcher) in zip(lineups, played):
        row = {"schema": SCHEMA, "kind": kind, "steps": int(steps), "when": when, "commit": version,
               "bot": agent.label, "policy": policy or agent.spec, "seed": seed, "course": course.key,
               "title": course.title, "survival": course.survival, **result.summary()}
        if probe:
            assert watcher is not None
            row["behaviour"] = {**watcher.row(games), "skills": {kind_: result.skills.get(kind_, 0) / games
                                                                 for kind_ in SKILLS}}
            row["heatmap"] = watcher.heatmap()
            row["games_played"] = [{"replay": path.name if path is not None else None, "won": bool(won),
                                    "seconds": float(ticks) / TICK_RATE}
                                   for path, won, ticks in zip(result.replays, result.won, result.ticks)]
        rows.append(clean(row))
    return rows


def write_playlists(run: pathlib.Path) -> list[pathlib.Path]:
    """RUN/probes/COURSE.playlist.toml for each course: its probe games at every milestone, in order, labelled
    with the step count and how each went, for keyumi_client --playlist."""
    from keyumi.training.evolution import steps_label

    written = []
    probes = by_step(read_rows(run / "metrics.jsonl"), "probe")
    for course in solo_courses():
        clips = []
        for steps, table in probes.items():
            row = table.get(course.key)
            for index, game in enumerate((row or {}).get("games_played") or []):
                replay = run / "probes" / str(steps) / (game["replay"] or "")
                if game["replay"] and replay.is_file():
                    outcome = "cleared" if game["won"] else "failed"
                    clips.append((replay, 0, 0, (f"{steps_label(steps)} steps  game {index + 1}  {outcome} at "
                                                f"{report.clock(game['seconds'])}")))
        if clips:
            path = run / "probes" / f"{course.key}.playlist.toml"
            write_playlist(path, clips)
            written.append(path)
    return written


def append_rows(path: pathlib.Path, rows: Iterable[dict]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a") as out:
        for row in rows:
            out.write(json.dumps(row) + "\n")


def read_rows(path: pathlib.Path) -> list[dict]:
    if not path.is_file():
        return []
    return [json.loads(line) for line in path.read_text().splitlines() if line.strip()]


# ---- Summaries -----------------------------------------------------------------


def by_step(rows: Sequence[dict], kind: str) -> dict[int, dict[str, dict]]:
    """``kind`` rows by step count, then course; a step played twice keeps its last rows."""
    out: dict[int, dict[str, dict]] = {}
    for row in rows:
        if row.get("kind") == kind:
            out.setdefault(int(row["steps"]), {})[row["course"]] = row
    return dict(sorted(out.items()))


def complete(table: dict[int, dict[str, dict]], courses: int) -> dict[int, dict[str, dict]]:
    """Only the steps that measured every course."""
    return {steps: rows for steps, rows in table.items() if len(rows) >= courses}


def results_of(rows: dict[str, dict]) -> dict[str, dict]:
    """Rows by course as solo_score takes them: NaN where a file holds None."""
    return {course: {key: (math.nan if value is None else value) for key, value in row.items()}
            for course, row in rows.items()}


def score_of(rows: dict[str, dict], pars: dict[str, float]) -> dict:
    return report.solo_score(results_of(rows), pars)


def course_view(row: dict, par: float | None) -> dict:
    result = results_of({"x": row})["x"]
    return clean({"title": row["title"], "clear": row["clear_rate"], "low": row["low"], "high": row["high"],
                  "games": row["games"], "median_clear_s": row["median_clear_s"], "p90_clear_s": row["p90_clear_s"],
                  "median_s": row["median_s"], "speed": None if row["survival"] else report.course_speed(result, par),
                  "stage_reached": row.get("stage_reached", []), "deaths_by_cause": row.get("deaths_by_cause", {})})


def run_summary(run: pathlib.Path, pars: dict[str, float] | None = None, champion: dict | None = None) -> dict:
    """What an agent reads first about one run: the latest measurement, its history, each course, how it
    stands against the champion on the same games, and the flags."""
    pars = report.read_pars() if pars is None else pars
    rows = read_rows(run / "metrics.jsonl")
    courses = len(solo_courses())
    evals = complete(by_step(rows, "eval"), courses)
    probes = complete(by_step(rows, "probe"), courses)
    measured, kind = (evals, "eval") if evals else (probes, "probe")
    history = [{"steps": steps, "kind": kind, **{key: value for key, value in score_of(table, pars).items()
                                                  if key != "courses"}}
               for steps, table in measured.items()]
    summary: dict = {"schema": SCHEMA, "run": run.name, "path": run.as_posix(), "measured_by": kind,
                     "milestones": list(probes), "history": clean(history), "latest_step": None, "flags": []}
    champion_summary = champion_brief(champion)
    summary["champion"] = champion_summary
    if not measured:
        summary["flags"] = ["nothing measured yet: train with --eval-every or --probe-at, or run report run"]
        return summary
    latest_step, latest = list(measured.items())[-1]
    headline = score_of(latest, pars)
    summary.update(clean({"latest_step": latest_step, "score": headline["score"], "clear": headline["clear"],
                          "speed": headline["speed"], "survival_s": headline["survival_s"],
                          "survival_clear": headline["survival_clear"],
                          "courses": {course: course_view(row, pars.get(course)) for course, row in latest.items()}}))
    against = (champion or {}).get("results", {}).get(kind)
    if against:
        theirs = report.solo_score(against, pars)
        summary["vs_champion"] = clean({
            "seeds": kind, "score": headline["score"] - theirs["score"], "clear": headline["clear"] - theirs["clear"],
            "courses": {course: latest[course]["clear_rate"] - against[course]["clear_rate"]
                        for course in latest if course in against}})
    summary["flags"] = flags(measured, summary)
    return summary


def champion_brief(champion: dict | None) -> dict | None:
    if not champion:
        return None
    return clean({key: champion.get(key) for key in ("label", "source", "promoted", "commit", "scores")})


def flags(measured: dict[int, dict[str, dict]], summary: dict) -> list[str]:
    """Factual alerts from the numbers, worst first: regressions, a cause taking most deaths, a stage nobody
    gets past, courses never cleared, a score that has stopped rising, and where it stands to the champion."""
    from keyumi.training.evolution import steps_label

    out: list[str] = []
    steps = list(measured)
    latest = measured[steps[-1]]
    for course, row in latest.items():
        earlier = [(measured[s][course]["clear_rate"], s) for s in steps[:-1] if course in measured[s]]
        if earlier:
            best, when = max(earlier)
            drop = round(100 * (best - row["clear_rate"]))
            if drop >= FLAG_DROP:
                out.append(f"{course} clear fell {drop} points since {steps_label(when)} "
                           f"({best:.0%} to {row['clear_rate']:.0%})")
    for course, row in latest.items():
        causes = row.get("deaths_by_cause") or {}
        total = sum(causes.values())
        # On a course with one kind of foe, every death is to it; that says nothing.
        if total >= 5 and len(causes) >= 2:
            cause, count = max(causes.items(), key=lambda item: item[1])
            if count / total >= FLAG_CAUSE:
                out.append(f"{cause} is {count / total:.0%} of deaths on {course}")
        reached = row.get("stage_reached") or []
        for stage in range(1, len(reached)):
            if reached[stage - 1] >= 0.25 and reached[stage] == 0:
                out.append(f"on {course}, {reached[stage - 1]:.0%} clear stage {stage} and none clear stage "
                           f"{stage + 1} of {len(reached)}")
    never = [course for course, row in latest.items() if row["cleared"] == 0 and not row["survival"]]
    if never:
        named = ", ".join(never) if len(never) <= 6 else f"{len(never)} of {len(latest) - 1} courses"
        out.append(f"never cleared at {steps_label(steps[-1])}: {named}")
    history = summary["history"]
    if len(history) >= 4:
        best = max(range(len(history)), key=lambda i: history[i]["score"] or 0)
        if best <= len(history) - 4:
            out.append(f"score has not passed {history[best]['score']:.1f} (at {steps_label(history[best]['steps'])}) "
                       f"in the {len(history) - 1 - best} measurements since")
    versus = summary.get("vs_champion")
    if versus and versus["score"] is not None:
        out.append(f"score is {abs(versus['score']):.1f} {'above' if versus['score'] >= 0 else 'below'} the "
                   f"champion's on the {versus['seeds']} games")
    return out
