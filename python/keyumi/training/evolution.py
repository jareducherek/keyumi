"""Watch a bot learn: play a training run's checkpoints on the same games and
see what changed from one to the next.

    python -m keyumi.training.evolution runs/duel                         # six checkpoints, on the trials
    python -m keyumi.training.evolution runs/duel --modes duel --steps 5M 20M 40M
    python -m keyumi.training.evolution runs/partner --modes campaign:05_crypt_of_imps horde --seat 2
    python -m keyumi.training.evolution runs/duel --watch stomp           # a stomp from each, in step order
    python -m keyumi.training.evolution runs/duel --show                  # the last table, without playing

The checkpoints are the run's policy-STEPS.kmlp files. --steps picks the
one nearest each count given (5M, 500k, 1234567); otherwise --count spreads
that many evenly from the first to the last.

Every checkpoint plays every mode from the same seeds, --games of each, in
--seat (P1 to P8, counted from 1, as the game numbers them; a partner is
P2), with --others in the other seats and a mode's rivals at their own
skill, and each game is kept as a replay in RUN/evolution/STEPS/. A mode is

    trials           every trial stage, alone against the clock
    campaign:NAME    a mission of config/campaign
    NAME             a mode in config/modes, a suite keyumi.rulesets names
                     (duel, ffa, coop, ...), or a ruleset's path

The replays are scanned for moments (keyumi.training.moments) and a table
shows, per checkpoint: the share of games won, how long the seat lasted, its
falls and kills per game, and its skill moves per game (stomps, catches,
parries, dash-jumps, and near misses). It is kept in RUN/evolution/summary.json.

--watch KIND plays --per moments of that kind from each checkpoint, earliest
first, so a skill can be seen arriving and getting better.

train_selfplay --evolution-every N runs a small pass of this at every Nth
snapshot and logs it to TensorBoard under evolution/.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
from collections import Counter
from dataclasses import dataclass, field

from keyumi import load_configs, paths
from keyumi._core import TICK_RATE, GameConfig
from keyumi.rulesets import CONFIG, SUITES, load_config
from keyumi.training import moments as found
from keyumi.training._common import SpecError, checkpoints, evenly_spaced, seat_arg, seat_name, spread
from keyumi.training.evaluate import Agent, KmlpAgent, lineup, parse_agent, play
from keyumi.training.trials import find_stages

SEED = 4100
SKILLS = found.SKILLS


def parse_steps(text: str) -> int:
    """5M, 500k, 2.5m, or a plain count."""
    match = re.fullmatch(r"([0-9]*\.?[0-9]+)\s*([kKmM]?)", text.strip())
    if not match:
        raise argparse.ArgumentTypeError(f"not a step count: {text!r}")
    scale = {"": 1, "k": 1_000, "m": 1_000_000}[match.group(2).lower()]
    return int(float(match.group(1)) * scale)


def steps_label(steps: int) -> str:
    if steps >= 1_000_000:
        return f"{steps / 1_000_000:.1f}M".replace(".0M", "M")
    if steps >= 1_000:
        return f"{steps / 1_000:.0f}k"
    return str(steps)


def choose(available: list[tuple[int, pathlib.Path]], steps: list[int] | None,
           count: int) -> list[tuple[int, pathlib.Path]]:
    """The checkpoints nearest each of ``steps``, or ``count`` spread from first to last."""
    if not available:
        return []
    if steps:
        picked = {min(available, key=lambda entry: abs(entry[0] - wanted)) for wanted in steps}
        return sorted(picked)
    if count >= len(available):
        return available
    return [available[index] for index in sorted(set(evenly_spaced(len(available), count)))]


@dataclass
class Mode:
    name: str
    config: GameConfig


def resolve_modes(specs: list[str]) -> list[Mode]:
    """The modes a command line names; raises SpecError for one that is not there."""
    modes: list[Mode] = []
    for spec in specs:
        if spec == "trials":
            modes += [Mode(f"trial_{stage.name}", stage.config) for stage in find_stages()]
        elif spec.startswith("campaign:"):
            name = spec.removeprefix("campaign:")
            path = CONFIG / "campaign" / f"{name}.toml"
            if not path.is_file():
                raise SpecError(f"no mission {name}: none at {path}")
            modes.append(Mode(name, load_config(path)))
        elif spec not in SUITES and (CONFIG / "modes" / f"{spec}.toml").is_file():
            modes.append(Mode(spec, load_config(CONFIG / "modes" / f"{spec}.toml")))
        else:
            if spec not in SUITES and not pathlib.Path(spec).is_file():
                raise SpecError(f"no mode {spec}: not a suite ({', '.join(SUITES)}), a mode in {CONFIG / 'modes'}, "
                                "or a ruleset file")
            configs = load_configs([spec])
            stem = pathlib.Path(spec).stem
            modes += [Mode(stem if len(configs) == 1 else f"{stem}{index + 1}", config)
                      for index, config in enumerate(configs)]
    return modes


def seats_of(mode: Mode) -> int:
    """How many seats a mode has for a checkpoint to play in."""
    return int(mode.config.active_players)


@dataclass
class Tally:
    """How one checkpoint's games went, from its seat's side."""

    games: int = 0
    wins: int = 0
    lasted: float = 0.0  # seconds before the seat first fell, or the game ended
    falls: int = 0
    kills: int = 0
    skills: Counter = field(default_factory=Counter)
    unfinished: int = 0

    def row(self) -> dict[str, float]:
        games = max(self.games, 1)
        row = {"games": self.games, "won": self.wins / games, "lasted": self.lasted / games,
               "falls": self.falls / games, "kills": self.kills / games}
        row.update({kind: self.skills.get(kind, 0) / games for kind in SKILLS})
        return row


def play_mode(agent: Agent, mode: Mode, seat: int, others: Agent, games: int, out: pathlib.Path) -> Tally:
    """``games`` of one mode from the fixed seeds, ``agent`` in ``seat`` (from 0), each kept as a replay under
    ``out``, and how they went."""
    config = mode.config
    if seat >= seats_of(mode):
        raise SpecError(f"{mode.name} has {seats_of(mode)} seat{'s' if seats_of(mode) > 1 else ''}, so no "
                        f"{seat_name(seat)}")
    seats = [agent] if seats_of(mode) == 1 else lineup(config, seat, agent, others)
    limit = int(config.round_time) + 1 if int(config.round_time) > 0 else 600 * TICK_RATE
    result = play(config, seats, games, SEED, max_ticks=limit, record=True)
    out.mkdir(parents=True, exist_ok=True)
    tally = Tally()
    for index in range(games):
        replay = out / f"{mode.name}-{index + 1}.kreplay"
        try:
            result.sim.save_replay(index, str(replay))
        except ValueError:
            tally.unfinished += 1
            continue
        scanned, _ = found.scan(replay)
        ticks = int(result.ticks[index])
        fell = next((m.tick for m in scanned if m.kind == "death" and m.seat == seat), None)
        tally.games += 1
        tally.wins += int(result.winners[index] == config.team_of(seat))
        tally.lasted += (fell if fell is not None else ticks) / TICK_RATE
        tally.falls += sum(1 for m in scanned if m.kind == "death" and m.seat == seat)
        # A monster it killed, or another player it felled.
        tally.kills += sum(1 for m in scanned if (m.kind == "kill" and m.seat == seat) or
                           (m.kind == "death" and m.other == seat and m.seat != seat))
        tally.skills.update(m.kind for m in scanned if m.kind in SKILLS and m.seat == seat)
    return tally


def measure(policy: pathlib.Path, modes: list[Mode], seat: int, others: Agent, games: int,
            out: pathlib.Path, temperature: float = 0.0) -> tuple[Tally, dict[str, dict]]:
    """One checkpoint over every mode: the whole tally, and each mode's row."""
    agent = KmlpAgent(policy, temperature, seed=7)
    total = Tally()
    by_mode: dict[str, dict] = {}
    for mode in modes:
        tally = play_mode(agent, mode, seat, others, games, out)
        by_mode[mode.name] = tally.row()
        total.games += tally.games
        total.wins += tally.wins
        total.lasted += tally.lasted
        total.falls += tally.falls
        total.kills += tally.kills
        total.skills.update(tally.skills)
        total.unfinished += tally.unfinished
    return total, by_mode


def print_table(rows: list[dict]) -> None:
    columns = ["won", "lasted", "falls", "kills", *SKILLS]
    print(f"\n{'steps':>8}  {'games':>5}" + "".join(f"{name:>9}" for name in columns))
    for row in rows:
        cells = []
        for name in columns:
            value = row[name]
            cells.append(f"{value:>8.0%} " if name == "won" else f"{value:>8.1f}s" if name == "lasted"
                         else f"{value:>9.2f}")
        print(f"{steps_label(row['steps']):>8}  {row['games']:>5}" + "".join(cells))
    print("\nwon: share of games won; lasted: seconds before the seat first fell; the rest per game")


def watch_kind(evolution: pathlib.Path, rows: list[dict], kind: str, seat: int, per: int,
               client: pathlib.Path) -> int:
    """Plays ``per`` moments of ``kind`` from each checkpoint, in step order."""
    clips = []
    for row in rows:
        folder = evolution / str(row["steps"])
        # Only the games this summary played, not any an earlier pass left there.
        replays = [replay for replay in found.find_replays([folder]) if replay.stem.rsplit("-", 1)[0] in row["modes"]]
        picked = [m for replay in replays for m in found.scan(replay)[0]
                  if m.kind == kind and (m.seat == seat or kind in ("stuck", "whiff", "wave", "stage"))]
        for moment in spread(picked, per):
            clips.append((moment.replay, moment.round, moment.tick, f"{steps_label(row['steps'])}  {moment.label()}"))
        if not picked:
            print(f"  {steps_label(row['steps'])}: no {kind}")
    if not clips:
        print(f"no {kind} at any checkpoint")
        return 1
    playlist = evolution / f"watch-{kind}.toml"
    found.write_playlist(playlist, clips)
    print(f"{len(clips)} clips in {playlist}")
    return found.watch(playlist, client)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("run", type=pathlib.Path, help="a training run's folder, with its policy-STEPS.kmlp files")
    parser.add_argument("--modes", nargs="+", default=["trials"])
    parser.add_argument("--steps", nargs="+", type=parse_steps, default=None, help="checkpoints nearest these counts")
    parser.add_argument("--count", type=int, default=6, help="checkpoints, spread from first to last")
    parser.add_argument("--games", type=int, default=4, help="games of each mode per checkpoint")
    parser.add_argument("--seat", type=seat_arg, default="1", help="the checkpoint's seat, P1 to P8 counted from 1")
    parser.add_argument("--others", default="scripted:0.9", help="the bot in every other seat")
    parser.add_argument("--temperature", type=float, default=0.0, help="sample the checkpoints at this temperature")
    parser.add_argument("--watch", choices=found.KINDS, default=None, help="play this kind of moment from each")
    parser.add_argument("--per", type=int, default=1, help="moments of --watch from each checkpoint")
    parser.add_argument("--show", action="store_true", help="print the last summary and stop")
    parser.add_argument("--client", type=pathlib.Path, default=None, help="the client; the checkout's build's")
    args = parser.parse_args(argv)
    client = args.client if args.client is not None else paths.client()

    evolution = args.run / "evolution"
    summary = evolution / "summary.json"
    seat = args.seat
    if args.show or (args.watch and summary.exists() and not args.steps):
        if not summary.exists():
            raise SystemExit(f"no {summary}; play the checkpoints first")
        saved = json.loads(summary.read_text())
        print_table(saved["rows"])
        if args.watch:
            return watch_kind(evolution, saved["rows"], args.watch, saved.get("seat", seat), args.per, client)
        return 0

    picked = choose(checkpoints(args.run), args.steps, args.count)
    if not picked:
        raise SystemExit(f"no policy-STEPS.kmlp checkpoints in {args.run}")
    try:
        modes = resolve_modes(args.modes)
        others = parse_agent(args.others, seed=SEED + 1)
    except SpecError as error:
        parser.error(str(error))
    unseated = [mode.name for mode in modes if seat >= seats_of(mode)]
    if unseated:
        parser.error(f"no {seat_name(seat)} in {', '.join(unseated)}; pick a --seat every mode has")
    print(f"{len(picked)} checkpoints of {args.run.name} over {len(modes)} rulesets, {args.games} games each, "
          f"as {seat_name(seat)}", flush=True)
    rows = []
    for steps, policy in picked:
        tally, by_mode = measure(policy, modes, seat, others, args.games, evolution / str(steps), args.temperature)
        row = {"steps": steps, "policy": policy.as_posix(), **tally.row(), "modes": by_mode}
        rows.append(row)
        note = f", {tally.unfinished} unfinished" if tally.unfinished else ""
        print(f"  {steps_label(steps):>6}: won {row['won']:.0%}, lasted {row['lasted']:.1f} s, "
              f"{sum(tally.skills.values()) / max(tally.games, 1):.2f} skill moves a game{note}", flush=True)
    print_table(rows)
    evolution.mkdir(parents=True, exist_ok=True)
    summary.write_text(json.dumps({"run": args.run.as_posix(), "modes": args.modes, "seat": seat,
                                   "others": args.others, "games": args.games, "rows": rows}, indent=1))
    print(f"wrote {summary}; the games are under {evolution}/STEPS/")
    if args.watch:
        return watch_kind(evolution, rows, args.watch, seat, args.per, client)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
