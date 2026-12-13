"""Results tables: how often bots clear each mission and the survival modes,
and where their trial runs fall on a pro-to-beginner spectrum.

    python -m keyumi.training.report missions ladder:Mythic:partner ladder:Legend:partner scripted:0.9
    python -m keyumi.training.report missions ladder:Mythic:partner --lead scripted:0.6 --only 05 14 survival
    python -m keyumi.training.report trials bots/speedrunner.kmlp@t1.0 scripted:1.0 ladder:Mythic --replays
    python -m keyumi.training.report show
    python -m keyumi.training.report missions scripted:1.0 --party 1 --calibrate-pars
    python -m keyumi.training.report dashboard runs/lab/exp-01
    python -m keyumi.training.report run runs/lab/exp-01 --against scripted:1.0

missions plays every campaign mission, Survival, and Co-op stages --games
times from fixed seeds. Without --lead the bot plays every party seat, as
Watch the bots does in the client; with it, the lead plays P1 and the bot
the rest, as a partner beside a person would. --party sets how many are in
the party (1 plays alone). A mission's rival plays as the client plays it:
the policy campaign.toml names, else the scripted bot at the mission's
rival skill. A game here has no retries, so a clear is a clear at the first
try; the client starts a wiped mission again, so a player sees more clears
than this. Each cell is the share cleared with its 95% interval; the detail
under it gives the median time to clear, how far the failures got, kills a
game, and games that outlasted --minutes.

trials runs every competitor --runs times on each trial and grades each run
against bots/trial_bands.toml: pro within 1.5 times the trial's par (the
best bot's median), mid within 3 times, beginner any slower clear, and a
miss when the clock ran out. --calibrate sets par from this field and
writes the file again. --replays keeps a representative run of each grade
on each trial, from the whole field, under runs/reports/trials/ with a
playlist the client plays (keyumi_client --playlist .../playlist.toml), so
a pro run and a beginner run can be watched side by side.

Every result goes to runs/reports/results.jsonl with the date and commit,
and each report to runs/reports/<kind>-latest.md; show prints the latest
missions table of every bot and lineup.

With --party 1 and no --lead, missions also gives each bot's solo score, as
the solo lab measures it (docs/metrics.md): 100 times the mean over the 16
courses (Survival aside) of clear times (0.8 + 0.2 times speed), speed being
min(1, par / median clear) against bots/mission_pars.toml, which
--calibrate-pars writes from the field's fastest medians. Each result also
gives the 90th percentile time to clear, each stage's median time, and the
party's deaths by cause and by stage, from every game recorded and scanned.
dashboard draws a solo run's dashboard (or the lab's) again, and run plays a
run's best checkpoint against a bot alone on the judge's seeds A and B,
written into that dashboard.
"""

from __future__ import annotations

import argparse
import datetime
import json
import math
import pathlib
import tempfile
import tomllib
from collections.abc import Callable, Sequence
from dataclasses import dataclass, field

import numpy as np

from keyumi import paths
from keyumi._core import DEFAULT_THREADS, EVENT_CHANNELS, MAX_PLAYERS, TICK_RATE, BatchSim, GameConfig, scan_replay
from keyumi.rulesets import CONFIG, SUITES, load_config, rival_seats, with_party
from keyumi.training._common import SpecError, toml_string
from keyumi.training.evaluate import UNFINISHED, Agent, ScriptedAgent, parse_agent, play
from keyumi.training.moments import SKILLS, watch, write_playlist
from keyumi.training.scorecard import commit
from keyumi.training.trials import Stage, find_stages

KILLS = EVENT_CHANNELS.index("kills")
GRADES = ("pro", "mid", "beginner", "miss")
# A grade's limit, in multiples of the trial's par.
PRO, MID = 1.5, 3.0
SURVIVAL = "survival"
# A bot's median sets a course's par only from at least this many clears.
PAR_CLEARS = 8


def reports_dir() -> pathlib.Path:
    return paths.runs_dir() / "reports"


def bands_file() -> pathlib.Path:
    return paths.bots_dir() / "trial_bands.toml"


def pars_file() -> pathlib.Path:
    return paths.bots_dir() / "mission_pars.toml"


def wilson(cleared: int, games: int, z: float = 1.96) -> tuple[float, float]:
    """The 95% interval on a share, which stays honest near 0% and 100% where the normal one does not."""
    if games == 0:
        return 0.0, 1.0
    share = cleared / games
    centre = (share + z * z / (2 * games)) / (1 + z * z / games)
    half = z * math.sqrt(share * (1 - share) / games + z * z / (4 * games * games)) / (1 + z * z / games)
    return max(0.0, centre - half), min(1.0, centre + half)


def clock(seconds: float) -> str:
    if not math.isfinite(seconds):
        return "-"
    minutes, rest = divmod(round(float(seconds)), 60)
    return f"{minutes}:{rest:02d}"


def table(header: Sequence[str], rows: Sequence[Sequence[str]]) -> list[str]:
    """A Markdown table, columns padded so it reads in a terminal too."""
    widths = [max(len(str(cell)) for cell in column) for column in zip(header, *rows)]

    def line(cells: Sequence[str]) -> str:
        return "| " + " | ".join(str(c).ljust(w) for c, w in zip(cells, widths)) + " |"

    return [line(header), "|" + "|".join("-" * (w + 2) for w in widths) + "|", *map(line, rows)]


def log(entries: Sequence[dict]) -> pathlib.Path:
    path = reports_dir() / "results.jsonl"
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a") as out:
        for entry in entries:
            out.write(json.dumps(entry) + "\n")
    return path


def save_report(kind: str, lines: Sequence[str]) -> pathlib.Path:
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    folder = reports_dir()
    folder.mkdir(parents=True, exist_ok=True)
    text = "\n".join(lines) + "\n"
    (folder / f"{kind}-{stamp}.md").write_text(text)
    latest = folder / f"{kind}-latest.md"
    latest.write_text(text)
    return latest


# ---- Missions and survival ---------------------------------------------------


@dataclass
class Content:
    """One course a party plays against monsters: a mission, or a survival mode."""

    key: str      # what --only and the log call it
    title: str
    mode: str     # its mode file, under config/
    rival: str    # the rival's spec as campaign.toml names it, or ""
    survival: bool = False

    def load(self, party: int | None = None) -> GameConfig:
        """Its ruleset, with a party of ``party`` when one is given, its rivals still in the last seats."""
        config = load_config(CONFIG / self.mode)
        return with_party(config, party) if party is not None else config


def find_content() -> list[Content]:
    """The campaign's missions in order, then Survival and Co-op stages."""
    missions = {entry["mode"]: entry
                for entry in tomllib.loads((CONFIG / "campaign.toml").read_text()).get("missions", [])}
    found = []
    for mode, _ in SUITES["campaign"]:
        stem = pathlib.Path(mode).stem
        entry = missions.get(stem, {})
        number = stem.split("_", 1)[0]
        found.append(Content(stem, f"{number} {entry.get('title', stem)}", mode, entry.get("rival", "")))
    found.append(Content(SURVIVAL, "Survival", "modes/horde.toml", "", True))
    found.append(Content("coop_stages", "Co-op stages", "modes/coop_stages.toml", ""))
    return found


def chosen(content: list[Content], only: Sequence[str] | None) -> list[Content]:
    """The content --only names, by key, number, or a piece of the title."""
    if not only:
        return content
    picked = [each for each in content
              if any(word.lower() in each.key.lower() or word.lower() in each.title.lower() for word in only)]
    if not picked:
        raise SpecError(f"nothing called {', '.join(only)}; there are {', '.join(each.key for each in content)}")
    return picked


rivals = rival_seats


def rival_agent(content: Content, config: GameConfig, seed: int) -> Agent:
    """The rival as the client plays it: the named policy (a tier's lobby policy), else the scripted bot."""
    spec = content.rival
    if spec.startswith("mlp:"):
        return parse_agent(str(paths.root() / spec.removeprefix("mlp:")), seed)
    if spec.startswith("ladder:") and spec.count(":") == 1:
        return parse_agent(spec + ":lobby", seed)
    if spec:
        return parse_agent(spec, seed)
    return ScriptedAgent(float(config.rival_skill), seed=7)


@dataclass
class Course:
    """How a lineup did on one content: a row per game."""

    won: np.ndarray       # cleared
    ticks: np.ndarray     # when it ended, or the cap
    stages: np.ndarray    # stages cleared by then
    kills: np.ndarray     # by the party
    timed_out: np.ndarray
    stage_count: int
    # The tick each game cleared each stage on, -1 for a stage it never cleared: (games, stage_count).
    stage_ticks: np.ndarray = field(default_factory=lambda: np.zeros((0, 0), dtype=np.int64))
    # Every party death: (game, tick, stage it fell in from 0, cause).
    deaths: list[tuple[int, int, int, str]] = field(default_factory=list)
    replays: list[pathlib.Path | None] = field(default_factory=list)  # each game's, when kept
    skills: dict[str, int] = field(default_factory=dict)  # the party's skill moves (moments.SKILLS), by kind

    @property
    def games(self) -> int:
        return len(self.won)

    def summary(self) -> dict:
        cleared = int(self.won.sum())
        low, high = wilson(cleared, self.games)
        lost = ~self.won & ~self.timed_out
        clears = self.ticks[self.won] / TICK_RATE
        causes: dict[str, int] = {}
        by_stage: dict[str, int] = {}
        for _, _, stage, cause in self.deaths:
            causes[cause] = causes.get(cause, 0) + 1
            by_stage[str(stage + 1)] = by_stage.get(str(stage + 1), 0) + 1
        return {
            "games": self.games, "cleared": cleared, "clear_rate": cleared / self.games,
            "low": low, "high": high,
            "median_clear_s": float(np.median(clears)) if cleared else math.nan,
            "p90_clear_s": float(np.percentile(clears, 90)) if cleared else math.nan,
            "median_s": float(np.median(self.ticks)) / TICK_RATE,
            "p25_s": float(np.percentile(self.ticks, 25)) / TICK_RATE,
            "p75_s": float(np.percentile(self.ticks, 75)) / TICK_RATE,
            "failed_stages": float(self.stages[lost].mean()) if lost.any() else math.nan,
            "stage_count": self.stage_count,
            "stage_split_s": self.splits(),
            "stage_reached": [float((self.stage_ticks[:, k] >= 0).mean()) for k in range(self.stage_ticks.shape[1])],
            "deaths": len(self.deaths),
            "deaths_by_cause": dict(sorted(causes.items(), key=lambda item: -item[1])),
            "deaths_by_stage": dict(sorted(by_stage.items(), key=lambda item: int(item[0]))),
            "kills": float(self.kills.mean()),
            "timeouts": int(self.timed_out.sum()),
        }

    def splits(self) -> list[float | None]:
        """The median seconds each stage took, over the games that cleared it; None for one never cleared."""
        out: list[float | None] = []
        for k in range(self.stage_ticks.shape[1]):
            end = self.stage_ticks[:, k]
            start = self.stage_ticks[:, k - 1] if k > 0 else np.zeros_like(end)
            took = (end - start)[(end >= 0) & (start >= 0)]
            out.append(float(np.median(took)) / TICK_RATE if took.size else None)
        return out


def death_cause(moment: dict, party: int) -> str:
    """What felled a party seat: a monster kind, the rival, the party itself, or the level."""
    if moment["monster"]:
        return str(moment["monster"])
    other = int(moment["other"])
    if 0 <= other < MAX_PLAYERS:
        return "rival" if other >= party else "own arrow" if other == moment["seat"] else "friendly fire"
    return "hazard"


def play_course(config: GameConfig, seats: Sequence[Agent], games: int, seed: int, max_ticks: int,
                keep: pathlib.Path | None = None, observe: Callable[[BatchSim, int, np.ndarray], None] | None = None,
                name: str = "game", threads: int = DEFAULT_THREADS) -> Course:
    """``games`` at once from ``seed``, each to its end or the cap. Each is recorded and scanned for the
    party's deaths, and its replay kept as ``keep/NAME-N.kreplay`` when ``keep`` is given. ``observe(sim, tick,
    playing)`` is called before every tick, actions chosen, with the games still going. ``threads`` cannot
    change a result."""
    sim = BatchSim(games, config, seed, threads, True)
    if len(seats) != sim.seats:
        raise ValueError(f"{len(seats)} bots for {sim.seats} seats")
    sim.reset(seed)
    party = sim.seats - rivals(config)
    stage_count = int(config.stage_count)
    winners = np.full(games, UNFINISHED, dtype=np.int64)
    ticks = np.full(games, max_ticks, dtype=np.int64)
    stages = np.zeros(games, dtype=np.int64)
    kills = np.zeros(games, dtype=np.int64)
    stage_ticks = np.full((games, stage_count), -1, dtype=np.int64)
    for tick in range(1, max_ticks + 1):
        for seat, agent in enumerate(seats):
            agent.act(sim, seat)
        playing = winners == UNFINISHED
        if observe is not None:
            observe(sim, tick, playing)
        # A match that ends resets inside step(), so how far it got is read before.
        before = sim.stage_indices()
        sim.step()
        kills[playing] += np.asarray(sim.events)[playing, :party, KILLS].sum(axis=1)
        dones = np.asarray(sim.dones, dtype=bool)
        done = dones & playing
        winners[done] = np.asarray(sim.winners)[done]
        ticks[done] = tick
        stages[done] = before[done]
        moved = np.flatnonzero(playing & ~dones & (sim.stage_indices() > before))
        stage_ticks[moved, before[moved]] = tick
        won_now = np.flatnonzero(done & (winners == config.team_of(0)))
        if stage_count and won_now.size:
            stage_ticks[won_now, stage_count - 1] = tick
        if not (winners == UNFINISHED).any():
            break
    timed_out = winners == UNFINISHED
    stages[timed_out] = sim.stage_indices()[timed_out]
    won = winners == config.team_of(0)
    stages[won] = stage_count
    deaths, replays, skills = scan_games(sim, games, party, stage_ticks, ~timed_out, keep, name)
    return Course(won, ticks, stages, kills, timed_out, stage_count, stage_ticks, deaths, replays, skills)


def scan_games(sim: BatchSim, games: int, party: int, stage_ticks: np.ndarray, finished: np.ndarray,
               keep: pathlib.Path | None, name: str) -> tuple[list[tuple[int, int, int, str]], list, dict[str, int]]:
    """Every party death in the finished games, from their replays; the replays kept; and the party's skill
    moves."""
    deaths: list[tuple[int, int, int, str]] = []
    replays: list[pathlib.Path | None] = []
    skills: dict[str, int] = {}
    with tempfile.TemporaryDirectory() as scratch:
        for game in range(games):
            if not finished[game]:
                replays.append(None)
                continue
            path = (keep if keep is not None else pathlib.Path(scratch)) / f"{name}-{game + 1}.kreplay"
            path.parent.mkdir(parents=True, exist_ok=True)
            sim.save_replay(game, str(path))
            replays.append(path if keep is not None else None)
            for moment in scan_replay(str(path))["moments"]:
                if not 0 <= moment["seat"] < party:
                    continue
                if moment["kind"] == "death":
                    cleared = stage_ticks[game]
                    stage = int(((cleared >= 0) & (cleared <= moment["tick"])).sum())
                    deaths.append((game, int(moment["tick"]), stage, death_cause(moment, party)))
                elif moment["kind"] in SKILLS:
                    skills[moment["kind"]] = skills.get(moment["kind"], 0) + 1
    return deaths, replays, skills


def lineup(content: Content, config: GameConfig, bot: Agent, lead: Agent | None, seed: int) -> list[Agent]:
    seats = int(config.active_players)
    party = seats - rivals(config)
    rival = rival_agent(content, config, seed) if party < seats else None
    return [rival if index >= party else lead if index == 0 and lead is not None else bot for index in range(seats)]


def cell(result: dict, survival: bool) -> str:
    if survival:
        return f"lasts {clock(result['median_s'])} ({result['clear_rate']:.0%} clear)"
    return f"{result['clear_rate']:.0%} ({result['low']:.0%}-{result['high']:.0%})"


def missions_report(results: dict[str, dict[str, dict]], content: list[Content], lineup_text: str,
                    games: int, minutes: float) -> list[str]:
    """``results`` by bot label, then content key."""
    labels = list(results)
    lines = [f"# Missions and survival, {datetime.date.today().isoformat()} ({commit() or 'no commit'})", "",
             (f"{games} games each from fixed seeds, {lineup_text}, no retries (a clear is a first-try clear), "
             f"{minutes:g} minutes at most. A cell is the share cleared and its 95% interval; Survival gives "
             "the median time lasted."), ""]
    rows = [[each.title, *(cell(results[label][each.key], each.survival) for label in labels)] for each in content]
    missions = [each for each in content if not each.survival and each.key != "coop_stages"]
    if missions:
        def mean_rate(label: str) -> str:
            rates = [results[label][each.key]["clear_rate"] for each in missions]
            worst = min(missions, key=lambda each: results[label][each.key]["clear_rate"])
            return f"**{np.mean(rates):.0%}**, worst {worst.title.split(' ', 1)[0]}"
        rows.append([f"**Campaign ({len(missions)} missions)**", *(mean_rate(label) for label in labels)])
    lines += table(["", *labels], rows)
    for label in labels:
        lines += ["", f"## {label}", ""]
        detail = []
        for each in content:
            r = results[label][each.key]
            reached = (f"{r['failed_stages']:.1f} of {r['stage_count']}"
                       if math.isfinite(r["failed_stages"]) and not each.survival else "-")
            detail.append([each.title, f"{r['cleared']}/{r['games']}", f"{r['clear_rate']:.0%}",
                           clock(r["median_clear_s"]), f"{clock(r['p25_s'])}-{clock(r['p75_s'])}", reached,
                           f"{r['kills']:.1f}", str(r["timeouts"])])
        lines += table(["", "cleared", "share", "median clear", "middle half of games", "failures reached",
                        "kills a game", "timeouts"], detail)
    return lines


def mode_key(key: str) -> str:
    """A report's name for content as rulesets.config_keys names its ruleset."""
    return "horde" if key == "survival" else key


def focus_weights(label: str, keys: Sequence[str], floor: float = 0.15,
                  results: pathlib.Path | None = None, party: int = 0) -> list[float]:
    """A training weight for each ruleset in ``keys``, from the latest missions report on ``label``: the
    share of games it fails, plus ``floor``, so what it already clears still turns up. A ruleset the report
    has no result for gets the mean. ``party`` is the report's --party, 0 for the missions' own. Raises
    SpecError when there is no report on ``label``."""
    path = results if results is not None else reports_dir() / "results.jsonl"
    rates: dict[str, float] = {}
    lines = path.read_text().splitlines() if path.is_file() else []
    for entry in map(json.loads, lines):
        # The bot in every seat, the lineup a party of it plays, is the one to go by.
        if (entry.get("kind") == "missions" and entry["label"] == label and not entry["lead"]
                and (entry["party"] or 0) == party):
            rates[mode_key(entry["content"])] = float(entry["clear_rate"])
    if not rates:
        raise SpecError(f"no missions report on {label} in {path}; run python -m keyumi.training.report missions "
                        f"{label}{f' --party {party}' if party else ''} first")
    known = [floor + 1.0 - rates[key] for key in keys if key in rates]
    mean = float(np.mean(known)) if known else 1.0
    return [floor + 1.0 - rates[key] if key in rates else mean for key in keys]


# ---- The solo score ------------------------------------------------------------


def read_pars(path: pathlib.Path | None = None) -> dict[str, float]:
    """Each course's par, the fastest median clear in seconds any bot has posted, by content key."""
    path = path if path is not None else pars_file()
    if not path.is_file():
        return {}
    return {key: float(entry["par"]) for key, entry in tomllib.loads(path.read_text()).items()
            if isinstance(entry, dict) and "par" in entry}


def write_pars(path: pathlib.Path, pars: dict[str, tuple[float, str]]) -> None:
    lines = ["# Each course's par: the fastest median first-try clear, in seconds, that any bot",
             "# alone has posted (python -m keyumi.training.report missions --party 1 BOTS",
             f"# --calibrate-pars), from at least {PAR_CLEARS} clears. A course's speed is",
             "# min(1, par / median clear), and the solo score weighs it a fifth. This is part of",
             "# the measuring stick: the lab never writes it, and a bot that beats a par does not",
             "# move it until someone calibrates again."]
    for key, (par, source) in pars.items():
        lines += ["", f"[{key}]", f"par = {par:.2f}", f"source = {toml_string(source)}"]
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines) + "\n")


def calibrate_pars(path: pathlib.Path, results: dict[str, dict[str, dict]]) -> dict[str, tuple[float, str]]:
    """The pars in ``path`` with any faster median from ``results`` (by bot label, then key) put in."""
    written = tomllib.loads(path.read_text()) if path.is_file() else {}
    pars = {key: (float(entry["par"]), str(entry.get("source", ""))) for key, entry in written.items()
            if isinstance(entry, dict) and "par" in entry}
    for label, by_key in results.items():
        for key, result in by_key.items():
            if key == SURVIVAL or result["cleared"] < PAR_CLEARS:
                continue
            median = float(result["median_clear_s"])
            if key not in pars or median < pars[key][0]:
                pars[key] = (median, f"{label}, {result['clear_rate']:.0%} cleared")
    return pars


def course_speed(result: dict, par: float | None) -> float:
    """``min(1, par / median clear)``; 0 for a course never cleared, 1 for one with no par yet."""
    if not result["cleared"]:
        return 0.0
    if par is None:
        return 1.0
    return min(1.0, par / float(result["median_clear_s"]))


def solo_score(results: dict[str, dict], pars: dict[str, float] | None = None) -> dict:
    """The headline numbers from one bot's results by content key: the score, ``100 * mean over courses of
    clear * (0.8 + 0.2 * speed)``; the mean clear share and the mean speed over the courses it clears; and
    Survival's median time lasted and clear share, beside the score rather than in it. Every content but
    Survival is a course."""
    pars = read_pars() if pars is None else pars
    courses = {}
    for key, result in results.items():
        if key == SURVIVAL:
            continue
        speed = course_speed(result, pars.get(key))
        courses[key] = {"clear": float(result["clear_rate"]), "speed": speed,
                        "points": 100 * float(result["clear_rate"]) * (0.8 + 0.2 * speed)}
    cleared = [course["speed"] for key, course in courses.items() if results[key]["cleared"]]
    survival = results.get(SURVIVAL)
    return {
        "score": float(np.mean([c["points"] for c in courses.values()])) if courses else math.nan,
        "clear": float(np.mean([c["clear"] for c in courses.values()])) if courses else math.nan,
        "speed": float(np.mean(cleared)) if cleared else 0.0,
        "survival_s": float(survival["median_s"]) if survival else math.nan,
        "survival_clear": float(survival["clear_rate"]) if survival else math.nan,
        "courses": courses,
    }


def run_missions(args: argparse.Namespace) -> int:
    content = chosen(find_content(), args.only)
    seed = args.seed
    bots = [parse_agent(spec, seed) for spec in args.bots]
    lead = parse_agent(args.lead, seed + 1) if args.lead else None
    party = f"a party of {args.party}" if args.party else "the party"
    lineup_text = (f"{lead.label} as P1 and the bot in the rest of {party}" if lead is not None
                   else f"the bot in every seat of {party}")
    max_ticks = int(args.minutes * 60 * TICK_RATE)
    when, version = datetime.datetime.now().isoformat(timespec="seconds"), commit()
    results: dict[str, dict[str, dict]] = {}
    entries = []
    for bot in bots:
        results[bot.label] = {}
        for each in content:
            config = each.load(args.party)
            seats = lineup(each, config, bot, lead, seed)
            result = play_course(config, seats, args.games, seed, max_ticks).summary()
            results[bot.label][each.key] = result
            print(f"  {bot.label:<24} {each.title:<22} {cell(result, each.survival)}", flush=True)
            entries.append({"when": when, "commit": version, "kind": "missions", "label": bot.label,
                            "spec": bot.spec, "lead": lead.spec if lead else "", "party": args.party or 0,
                            "content": each.key, "title": each.title, "survival": each.survival,
                            "seed": seed, **result})
    if args.calibrate_pars:
        write_pars(args.pars, calibrate_pars(args.pars, results))
        print(f"wrote {args.pars}")
    lines = missions_report(results, content, lineup_text, args.games, args.minutes)
    if args.party == 1 and lead is None:
        lines += solo_lines(results, read_pars(args.pars), len(content) == len(find_content()))
    print("\n" + "\n".join(lines))
    path = save_report("missions", lines)
    print(f"\nwrote {path}; every result is in {log(entries)}")
    return 0


def solo_lines(results: dict[str, dict[str, dict]], pars: dict[str, float], every_course: bool) -> list[str]:
    """Each bot's solo score, as a table under a missions report of a party of one."""
    rows = []
    for label, by_key in results.items():
        solo = solo_score(by_key, pars)
        rows.append([label, f"{solo['score']:.1f}", f"{solo['clear']:.0%}", f"{solo['speed']:.2f}",
                     clock(solo["survival_s"]), f"{solo['survival_clear']:.0%}" if math.isfinite(
                         solo["survival_clear"]) else "-"])
    note = "" if every_course else " These cover only the courses played, so they are not the solo score."
    return ["", "## Solo score", "",
            "100 times the mean over courses of clear times (0.8 + 0.2 times speed), speed being "
            "min(1, par / median clear) against bots/mission_pars.toml; Survival sits beside it." + note, "",
            *table(["bot", "score", "clear", "speed", "survival lasts", "survival clear"], rows)]


# ---- Trials --------------------------------------------------------------------


def read_bands(path: pathlib.Path) -> dict[str, dict[str, float]]:
    """Each trial's par, pro, and mid times in seconds, by stage name."""
    if not path.is_file():
        return {}
    return {name: {key: float(value) for key, value in limits.items()}
            for name, limits in tomllib.loads(path.read_text()).items() if isinstance(limits, dict)}


def write_bands(path: pathlib.Path, pars: dict[str, tuple[float, str]]) -> None:
    lines = ["# What a pro, mid, and beginner run of each trial is, in seconds to clear.",
             "# par is the median of the best bot named, when it was written; a run within",
             f"# pro ({PRO:g} times par) is a pro run, within mid ({MID:g} times) a mid one, any",
             "# slower clear a beginner's, and the clock running out a miss. Written by",
             "# python -m keyumi.training.report trials --calibrate; edit the limits by hand",
             "# as people's runs show where they belong."]
    for name, (par, label) in pars.items():
        # From the par as written, so the file's own numbers agree with each other.
        par = round(par, 2)
        lines += ["", f"[{name}]", f"par = {par:.2f}  # {label}", f"pro = {par * PRO:.2f}", f"mid = {par * MID:.2f}"]
    path.write_text("\n".join(lines) + "\n")


def grade(seconds: float, limits: dict[str, float]) -> str:
    if not math.isfinite(seconds):
        return "miss"
    if seconds <= limits["pro"]:
        return "pro"
    return "mid" if seconds <= limits["mid"] else "beginner"


@dataclass
class TrialRuns:
    label: str
    spec: str
    seconds: dict[str, np.ndarray] = field(default_factory=dict)  # by stage, inf for a miss


def representative(runs: list[tuple[float, str, int]]) -> tuple[float, str, int] | None:
    """Of (seconds, competitor, game) runs in one grade, the one at the grade's median."""
    if not runs:
        return None
    ordered = sorted(runs)
    return ordered[len(ordered) // 2]


def run_trials(args: argparse.Namespace) -> int:
    stages = find_stages()
    if args.stages:
        stages = [stage for stage in stages if stage.name in args.stages]
    agents = [parse_agent(spec, seed=7) for spec in args.bots]
    keep = args.replays is not None
    folder = args.replays if args.replays not in (None, True) else reports_dir() / "trials"
    field_runs = [TrialRuns(agent.label, agent.spec) for agent in agents]
    clips: list[tuple[pathlib.Path, int, int, str]] = []
    pars: dict[str, tuple[float, str]] = {}
    bands = read_bands(args.bands)

    for stage in stages:
        sims = []
        for agent, runs in zip(agents, field_runs):
            seconds, sim = stage_runs(agent, stage, args.runs, args.seed, keep)
            runs.seconds[stage.name] = seconds
            sims.append(sim)
        medians = [(float(np.median(r.seconds[stage.name])), r.label) for r in field_runs
                   if np.isfinite(r.seconds[stage.name]).mean() >= 0.5]
        if medians:
            pars[stage.name] = min(medians)
        if args.calibrate and stage.name in pars:
            par = pars[stage.name][0]
            bands[stage.name] = {"par": par, "pro": par * PRO, "mid": par * MID}
        if stage.name not in bands:
            raise SystemExit(f"no grades for {stage.name} in {args.bands}: run with --calibrate first")
        if keep:
            clips += save_representatives(stage, field_runs, sims, bands[stage.name], folder)
        print(f"  ran {stage.name}", flush=True)

    if args.calibrate:
        write_bands(args.bands, {name: pars[name] for name in pars})
        print(f"wrote {args.bands}")
    lines = trials_report(field_runs, stages, bands, args.runs)
    print("\n" + "\n".join(lines))
    path = save_report("trials", lines)
    when, version = datetime.datetime.now().isoformat(timespec="seconds"), commit()
    entries = []
    for runs in field_runs:
        for stage in stages:
            seconds = runs.seconds[stage.name]
            graded = [grade(s, bands[stage.name]) for s in seconds]
            entries.append({"when": when, "commit": version, "kind": "trials", "label": runs.label, "spec": runs.spec,
                            "content": stage.name, "runs": len(seconds), "seed": args.seed,
                            "cleared": float(np.isfinite(seconds).mean()),
                            **{f"p{q}_s": percentile(seconds, q) for q in (10, 25, 50, 75, 90)},
                            **{g: graded.count(g) / len(graded) for g in GRADES}})
    print(f"\nwrote {path}; every result is in {log(entries)}")
    if keep and clips:
        playlist = folder / "playlist.toml"
        write_playlist(playlist, clips)
        print(f"a run of each grade on each trial: build/keyumi_client --playlist {playlist}")
        if args.watch:
            return watch(playlist)
    return 0


def stage_runs(agent: Agent, stage: Stage, runs: int, seed: int, record: bool) -> tuple[np.ndarray, BatchSim]:
    """Seconds to clear in each run, inf for a miss, and the batch that played them."""
    games = play(stage.config, [agent], runs, seed, max_ticks=stage.limit + 1, record=record)
    seconds = np.where(games.winners == stage.config.team_of(0), games.ticks / TICK_RATE, math.inf).astype(float)
    return seconds, games.sim


def save_representatives(stage: Stage, field_runs: list[TrialRuns], sims: list[BatchSim],
                         limits: dict[str, float], folder: pathlib.Path) -> list[tuple[pathlib.Path, int, int, str]]:
    """A run from the whole field at the middle of each grade, saved, as clips for a playlist."""
    by_grade: dict[str, list[tuple[float, str, int]]] = {g: [] for g in GRADES}
    owner = {runs.label: index for index, runs in enumerate(field_runs)}
    for runs in field_runs:
        for game, seconds in enumerate(runs.seconds[stage.name]):
            by_grade[grade(seconds, limits)].append((seconds if math.isfinite(seconds) else 1e9, runs.label, game))
    clips = []
    for name in GRADES:
        pick = representative(by_grade[name])
        if pick is None:
            continue
        seconds, label, game = pick
        path = folder / stage.name / f"{name}.kreplay"
        path.parent.mkdir(parents=True, exist_ok=True)
        sims[owner[label]].save_replay(game, str(path))
        shown = "out of time" if name == "miss" else f"{seconds:.2f} s"
        clips.append((path, 0, 0, f"{stage.name}  {name}  {shown}  ({label})"))
    return clips


def percentile(seconds: np.ndarray, q: float) -> float | None:
    value = float(np.percentile(seconds, q))
    return value if math.isfinite(value) else None


def trials_report(field_runs: list[TrialRuns], stages: list[Stage], bands: dict[str, dict[str, float]],
                  runs: int) -> list[str]:
    lines = [f"# Trials, {datetime.date.today().isoformat()} ({commit() or 'no commit'})", "",
             (f"{runs} runs of each trial per bot, from fixed seeds. A run is pro within {PRO:g} times the trial's "
             f"par, mid within {MID:g} times, beginner any slower clear, and a miss when the minute ran out "
             f"({bands_file().relative_to(paths.root()) if bands_file().is_file() else 'the grades file'} "
             "holds each trial's limits)."), "", "## Grades", ""]
    rows = []
    for runs_ in field_runs:
        graded = [grade(s, bands[stage.name]) for stage in stages for s in runs_.seconds[stage.name]]
        rows.append([runs_.label, *(f"{graded.count(g) / len(graded):.0%}" for g in GRADES)])
    lines += table(["bot", *GRADES], rows)
    lines += ["", "## The limits", ""]
    lines += table(["trial", "par", "pro within", "mid within"],
                   [[stage.name, f"{bands[stage.name]['par']:.1f} s", f"{bands[stage.name]['pro']:.1f} s",
                     f"{bands[stage.name]['mid']:.1f} s"] for stage in stages])
    for runs_ in field_runs:
        lines += ["", f"## {runs_.label}", ""]
        detail = []
        for stage in stages:
            seconds = runs_.seconds[stage.name]
            graded = [grade(s, bands[stage.name]) for s in seconds]
            spread = [percentile(seconds, q) for q in (10, 25, 50, 75, 90)]
            detail.append([stage.name, f"{np.isfinite(seconds).mean():.0%}",
                           *(f"{value:.1f}" if value is not None else "miss" for value in spread),
                           *(f"{graded.count(g) / len(graded):.0%}" for g in GRADES)])
        lines += table(["trial", "cleared", "best 10%", "25%", "median", "75%", "90%", *GRADES], detail)
    return lines


# ---- A run's dashboard, and a run against a bot -----------------------------------


def run_dashboard(args: argparse.Namespace) -> int:
    from keyumi.training import dashboard, lab

    if args.target == "lab":
        dashboard.render_lab()
        print(f"wrote {lab.lab_dir() / 'dashboard.html'}, dashboard.md, and summary.json")
        return 0
    run = pathlib.Path(args.target)
    if not (run / "metrics.jsonl").is_file():
        raise SpecError(f"no metrics.jsonl in {run}: train with --eval-every or --probe-at, or run report run")
    dashboard.render_run(run)
    print(f"wrote {run / 'dashboard.html'}, dashboard.md, and summary.json")
    return 0


def run_against(args: argparse.Namespace) -> int:
    """A run's best checkpoint on its evals (or --checkpoint) against a bot, alone on every course from the
    judge's seeds A and B, written into the run's dashboard."""
    from keyumi.training import dashboard, lab

    run = pathlib.Path(args.run)
    candidate = args.checkpoint if args.checkpoint is not None else lab.best_checkpoint(run)[0]
    champion = lab.read_champion()
    against = args.against if args.against != "champion" else lab.champion_spec(champion)
    stored = None
    if against is None:
        if not champion:
            raise SpecError("there is no champion; name a bot with --against")
        stored = {name: by_course for name, by_course in champion.get("results", {}).items() if name != "eval"}
    print(f"{candidate} against {args.against} alone on every course, {args.games} games from seeds A and B",
          flush=True)
    comparison = lab.compare(str(candidate), against, args.games, holdout=args.holdout, against_results=stored)
    (run / "comparison.json").write_text(json.dumps(comparison, indent=1))
    for name, scores in comparison["scores"].items():
        print(f"  {name}: {scores['candidate']:.1f} against {scores['against']:.1f}")
    print(f"  {comparison['verdict']}: {comparison['reason']}")
    if (run / "metrics.jsonl").is_file():
        dashboard.render_run(run, comparison=comparison)
        print(f"wrote {run / 'comparison.json'} and {run / 'dashboard.html'}")
    return 0


# ---- Show ---------------------------------------------------------------------------


def show(_args: argparse.Namespace) -> int:
    path = reports_dir() / "results.jsonl"
    latest: dict[tuple[str, str, int, str], dict] = {}
    for line in path.read_text().splitlines() if path.is_file() else []:
        entry = json.loads(line)
        if entry.get("kind") == "missions":
            latest[(entry["label"], entry["lead"], entry["party"], entry["content"])] = entry
    if not latest:
        raise SystemExit(f"no mission results in {path}; run python -m keyumi.training.report missions BOT first")
    lineups = list(dict.fromkeys((label, lead, party) for label, lead, party, _ in latest))
    content = list(dict.fromkeys((key, entry["title"], entry["survival"])
                                 for (_, _, _, key), entry in latest.items()))
    names = [label + (f" beside {lead}" if lead else "") + (f", party of {party}" if party else "")
             for label, lead, party in lineups]
    rows = []
    for key, title, survival in content:
        row = [title]
        for label, lead, party in lineups:
            entry = latest.get((label, lead, party, key))
            row.append(cell(entry, survival) if entry else "")
        rows.append(row)
    print("\n".join(table(["", *names], rows)))
    print(f"\nthe latest result of each; {path} has every one, with its date and commit")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    missions = commands.add_parser("missions", help="clear rates on every mission and survival mode")
    missions.add_argument("bots", nargs="+", help="bots as keyumi.training.evaluate names them; LABEL=BOT labels one")
    missions.add_argument("--lead", default=None, help="the bot in P1, the bot under test in the party's other seats")
    missions.add_argument("--party", type=int, default=None, help="players in the party; the mission's own by default")
    missions.add_argument("--only", nargs="+", default=None,
                          help="only these, by number, name, or a piece of the title")
    missions.add_argument("--games", type=int, default=64, help="games of each")
    missions.add_argument("--minutes", type=float, default=10.0, help="the longest a game may run")
    missions.add_argument("--seed", type=int, default=3000)
    missions.add_argument("--pars", type=pathlib.Path, default=None,
                          help="the pars file; the checkout's bots/mission_pars.toml by default")
    missions.add_argument("--calibrate-pars", action="store_true",
                          help=f"put any faster median clear (from {PAR_CLEARS} clears or more) into the pars file")
    trials = commands.add_parser("trials", help="each bot's trial runs graded pro, mid, beginner, or miss")
    trials.add_argument("bots", nargs="+")
    trials.add_argument("--runs", type=int, default=64, help="runs of each trial per bot")
    trials.add_argument("--stages", nargs="*", default=None, help="only these trials, by name")
    trials.add_argument("--seed", type=int, default=1)
    trials.add_argument("--bands", type=pathlib.Path, default=None,
                        help="the grades file; the checkout's bots/trial_bands.toml by default")
    trials.add_argument("--calibrate", action="store_true",
                        help="set each trial's par from this field's best median and write the grades file")
    trials.add_argument("--replays", type=pathlib.Path, nargs="?", const=True, default=None,
                        help="keep a run of each grade on each trial, here or under runs/reports/trials/")
    trials.add_argument("--watch", action="store_true", help="play the runs kept with --replays in the client")
    commands.add_parser("show", help="the latest missions result of every bot and lineup")
    board = commands.add_parser("dashboard", help="a solo run's dashboard, or the lab's, drawn again")
    board.add_argument("target", help="a run's folder, or lab")
    against = commands.add_parser("run", help="a run's best checkpoint against a bot alone, into its dashboard")
    against.add_argument("run", type=pathlib.Path)
    against.add_argument("--against", default="champion", help="a bot as evaluate names them; the lab's champion "
                                                                "by default")
    against.add_argument("--checkpoint", type=pathlib.Path, default=None,
                         help="this policy rather than the best on the run's evals")
    against.add_argument("--games", type=int, default=64, help="games of each course per seed set")
    against.add_argument("--holdout", action="store_true", help="play the holdout seeds too when A and B pass")
    args = parser.parse_args(argv)
    try:
        if args.command == "missions":
            if args.party is not None and args.party < 1:
                parser.error("a party has at least one player")
            if args.calibrate_pars and (args.party != 1 or args.lead):
                parser.error("pars are for a bot alone: --calibrate-pars takes --party 1 and no --lead")
            args.pars = args.pars or pars_file()
            return run_missions(args)
        if args.command == "trials":
            args.bands = args.bands or bands_file()
            if args.watch and args.replays is None:
                args.replays = True
            return run_trials(args)
        if args.command == "dashboard":
            return run_dashboard(args)
        if args.command == "run":
            return run_against(args)
        return show(args)
    except SpecError as error:
        parser.error(str(error))
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
