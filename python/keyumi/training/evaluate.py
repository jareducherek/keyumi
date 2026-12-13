"""Measure bots: Elo from head-to-head duels, or how often a bot wins among scripted ones.

    python -m keyumi.training.evaluate elo scripted:0.6 scripted:1.0 runs/my-run/policy-*.kmlp --config duel
    python -m keyumi.training.evaluate wins bots/mythic-lobby.kmlp --config ffa
    python -m keyumi.training.evaluate wins scripted:1.0 bots/mythic-partner.kmlp --config campaign --seat 2 \
        --others scripted:0.6

A bot is named the same way everywhere in the training tools:

    scripted:SKILL         the hand-written bot, SKILL in [0, 1]
    PATH.kmlp              an exported policy, greedy; PATH.kmlp@tT samples at temperature T
    ladder:TIER[:ROLE]     a tier of the checkout's bots/ladder.txt, ROLE one of lobby, teams, partner, or solo
    LABEL=BOT              any of these under another name

``elo`` plays every pair half its games on each seat, which cancels any seat
advantage, and fits ratings anchored with the first bot at 1500; several
rulesets average their ratings. ``wins`` puts the bot in --seat (P1 to P8,
counted from 1; P1 by default) and the --others bot in every other seat (a
ruleset's rivals play at its own rival skill), and counts the games the
bot's side wins. Every game starts from
fixed seeds, the same for every bot, so two bots' numbers compare directly.

Policies are played by the C++ forward pass the client runs, so a number
describes the exact file a player will face.
"""

from __future__ import annotations

import argparse
import itertools
import pathlib
import sys
from collections.abc import Sequence
from dataclasses import dataclass, field
from typing import NamedTuple

import numpy as np

from keyumi import load_configs, paths
from keyumi._core import DEFAULT_THREADS, TICK_RATE, BatchSim, GameConfig, MlpPolicy
from keyumi.training._common import BotSpecError, SpecError, seat_arg

UNFINISHED = -2
MAX_SECONDS = 600


@dataclass(frozen=True)
class Role:
    """A job a trained tier has a policy for beyond the duel, and how it is measured."""

    key: str     # the tier's field in ladder.txt
    suffix: str  # its file's suffix in bots/
    suite: str   # the rulesets it is measured on
    seat: int    # the seat it plays, from 0


ROLES = {
    "lobby": Role("lobby_path", "lobby", "ffa", 0),
    "teams": Role("team_path", "teams", "teams", 0),
    "partner": Role("monsters_path", "partner", "campaign", 1),
    # Alone against monsters, measured by its solo score (keyumi.training.metrics) rather than wins.
    "solo": Role("solo_path", "solo", "solo", 0),
}


class Agent:
    """Something that can fill one seat of a batched simulation."""

    label: str
    spec: str

    def act(self, sim: BatchSim, seat: int) -> None:
        raise NotImplementedError


class ScriptedAgent(Agent):
    def __init__(self, skill: float, seed: int = 1):
        self.skill = skill
        self.seed = seed
        self.spec = self.label = f"scripted:{skill:g}"

    def act(self, sim: BatchSim, seat: int) -> None:
        # Per seat, so one bot in several seats does not play them in lockstep.
        sim.fill_scripted_actions(seat, self.skill, self.seed + seat)


class KmlpAgent(Agent):
    """An exported policy, played exactly as the client plays it."""

    def __init__(self, path: pathlib.Path, temperature: float = 0.0, seed: int = 1):
        self.path = pathlib.Path(path)
        self.temperature = float(temperature)
        self.seed = seed
        self.policy = MlpPolicy(str(self.path), self.temperature)
        suffix = f"@t{self.temperature:g}" if self.temperature > 0 else ""
        self.spec = f"{self.path.as_posix()}{suffix}"
        self.label = f"{self.path.parent.name}/{self.path.stem}{suffix}"

    def act(self, sim: BatchSim, seat: int) -> None:
        sim.fill_mlp_actions(seat, self.policy, self.seed)


def default_ladder() -> pathlib.Path:
    """The checkout's ladder, bots/ladder.txt."""
    return paths.bots_dir() / "ladder.txt"


def read_ladder(path: pathlib.Path | None = None) -> dict[str, dict[str, str]]:
    """A ladder.txt's tiers by lowercased name, each a dict of its fields."""
    tiers: dict[str, dict[str, str]] = {}
    current: dict[str, str] | None = None
    for line in (path or default_ladder()).read_text().splitlines():
        line = line.strip()
        if line == "[tier]":
            current = {}
        elif current is not None and "=" in line and not line.startswith("#"):
            key, _, value = (part.strip() for part in line.partition("="))
            current[key] = value
            if key == "name":
                tiers[value.lower()] = current
    return tiers


def parse_agent(spec: str, seed: int = 1, ladder: pathlib.Path | None = None) -> Agent:
    """The bot ``spec`` names; raises BotSpecError when it names nothing playable."""
    label, equals, rest = spec.partition("=")
    if equals and ":" not in label and "/" not in label:
        agent = parse_agent(rest, seed, ladder)
        agent.label = label
        return agent
    agent = _agent(spec, seed, ladder)
    agent.spec = spec
    return agent


def _number(text: str, what: str, spec: str) -> float:
    try:
        return float(text)
    except ValueError:
        raise BotSpecError(f"{spec}: {text!r} is not a {what}") from None


def _kmlp(path: pathlib.Path, temperature: float, seed: int, spec: str) -> KmlpAgent:
    if not path.is_file():
        raise BotSpecError(f"{spec}: no policy at {path}")
    try:
        return KmlpAgent(path, temperature, seed)
    except ValueError as reason:
        raise BotSpecError(f"{spec}: {reason}") from None


def _agent(spec: str, seed: int, ladder: pathlib.Path | None) -> Agent:
    if spec.startswith("scripted:"):
        return ScriptedAgent(_number(spec.removeprefix("scripted:"), "skill", spec), seed)
    if spec.startswith("ladder:"):
        ladder = ladder or default_ladder()
        name, _, role = spec.removeprefix("ladder:").partition(":")
        if not ladder.is_file():
            raise BotSpecError(f"{spec}: no ladder at {ladder}")
        tier = read_ladder(ladder).get(name.lower())
        if tier is None:
            raise BotSpecError(f"no ladder tier named {name}")
        if role and role not in ROLES:
            raise BotSpecError(f"no role {role!r}; the roles are {', '.join(ROLES)}")
        if tier.get("kind") == "scripted":
            agent: Agent = ScriptedAgent(_number(tier.get("skill", "1"), "skill", spec), seed)
        else:
            file = tier.get(ROLES[role].key) if role else tier.get("path")
            if file is None:
                raise BotSpecError(f"{tier['name']} has no {role or 'duel'} policy")
            agent = _kmlp(ladder.parent / file, _number(tier.get("temperature", "0"), "temperature", spec), seed,
                          spec)
        agent.label = tier["name"] + (f":{role}" if role else "")
        return agent
    path, _, temperature = spec.partition("@t")
    return _kmlp(pathlib.Path(path), _number(temperature or "0", "temperature", spec), seed, spec)


class Games(NamedTuple):
    winners: np.ndarray  # the winning team of each, -1 a draw, UNFINISHED if it outlasted max_ticks
    ticks: np.ndarray    # the tick each ended on
    sim: BatchSim        # with ``record``, sim.save_replay(i, path) writes game i


def play(config: GameConfig, seats: Sequence[Agent], games: int, seed: int = 1,
         max_ticks: int = MAX_SECONDS * TICK_RATE, record: bool = False) -> Games:
    """Play ``games`` matches at once, ``seats[i]`` in seat i, each once to its end."""
    sim = BatchSim(games, config, seed, DEFAULT_THREADS, record)
    if len(seats) != sim.seats:
        raise ValueError(f"{len(seats)} bots for {sim.seats} seats")
    sim.reset(seed)
    winners = np.full(games, UNFINISHED, dtype=np.int64)
    ticks = np.zeros(games, dtype=np.int64)
    for tick in range(1, max_ticks + 1):
        for seat, agent in enumerate(seats):
            agent.act(sim, seat)
        sim.step()
        done = np.asarray(sim.dones, dtype=bool) & (winners == UNFINISHED)
        winners[done] = np.asarray(sim.winners)[done]
        ticks[done] = tick
        if not (winners == UNFINISHED).any():
            break
    return Games(winners, ticks, sim)


def lineup(config: GameConfig, seat: int, agent: Agent, others: Agent) -> list[Agent]:
    """``agent`` in ``seat``, the ruleset's rivals at their own skill, and ``others`` everywhere else."""
    seats = int(config.active_players)
    first_rival = seats - max(int(config.rival_count), 0)
    rival = ScriptedAgent(float(config.rival_skill), seed=7)
    return [agent if index == seat else rival if index >= first_rival else others for index in range(seats)]


def wins(agent: Agent, config: GameConfig, games: int, seat: int = 0, others: Agent | None = None,
         seed: int = 3000) -> int:
    """Games out of ``games`` that ``agent``'s side wins from ``seat`` (from 0), ``others`` (the scripted bot at 0.9)
    elsewhere."""
    others = others or ScriptedAgent(0.9, seed + 1)
    winners = play(config, lineup(config, seat, agent, others), games, seed).winners
    return int((winners == config.team_of(seat)).sum())


@dataclass
class Record:
    wins: int = 0
    losses: int = 0
    draws: int = 0

    @property
    def games(self) -> int:
        return self.wins + self.losses + self.draws

    @property
    def score(self) -> float:
        return (self.wins + 0.5 * self.draws) / self.games if self.games else 0.5


@dataclass
class Tournament:
    agents: list[Agent]
    config: GameConfig
    episodes: int = 200
    seed: int = 1
    results: dict[tuple[int, int], Record] = field(default_factory=dict)

    def __post_init__(self) -> None:
        if self.config.active_players != 2 or self.config.pvm:
            raise ValueError("a tournament needs a two-player pvp ruleset")
        if self.config.team_of(0) == self.config.team_of(1):
            raise ValueError("a tournament needs the two seats on different teams")

    def play_pair(self, first: int, second: int) -> None:
        """Play ``episodes`` matches, half with each agent on each seat."""
        record = self.results.setdefault((first, second), Record())
        for swap in (False, True):
            seats = [self.agents[second], self.agents[first]] if swap else [self.agents[first], self.agents[second]]
            winners = play(self.config, seats, self.episodes // 2, self.seed + swap).winners
            record.wins += int((winners == self.config.team_of(int(swap))).sum())
            record.losses += int((winners == self.config.team_of(1 - int(swap))).sum())
            record.draws += int((winners < 0).sum())

    def run(self, pairs: list[tuple[int, int]] | None = None, verbose: bool = True) -> None:
        """Play every pairing, or only ``pairs``: Elo needs the results connected, not complete."""
        schedule = pairs if pairs is not None else list(itertools.combinations(range(len(self.agents)), 2))
        for number, (first, second) in enumerate(schedule, start=1):
            self.play_pair(first, second)
            record = self.results[(first, second)]
            if verbose:
                print(
                    f"  [{number:>3}/{len(schedule)}] {self.agents[first].label:>24} vs "
                    f"{self.agents[second].label:<24} {record.wins}W {record.losses}L {record.draws}D "
                    f"({record.score:.1%})"
                )

    def elo(self, anchor: int = 0, anchor_rating: float = 1500.0, passes: int = 400) -> list[float]:
        """Iteratively fit Elo ratings to the recorded results.

        Repeated small updates over the full result set converge to the
        Bradley-Terry maximum likelihood fit without needing an optimizer.
        """
        ratings = np.full(len(self.agents), anchor_rating, dtype=np.float64)
        for step in range(passes):
            k = 32.0 * (1.0 - step / passes) + 1.0
            for (first, second), record in self.results.items():
                if record.games == 0:
                    continue
                expected = 1.0 / (1.0 + 10.0 ** ((ratings[second] - ratings[first]) / 400.0))
                delta = k * (record.score - expected)
                ratings[first] += delta
                ratings[second] -= delta
            # Pin the anchor so the whole scale cannot drift.
            ratings += anchor_rating - ratings[anchor]
        return ratings.tolist()


def rate(agents: list[Agent], configs: list[GameConfig], episodes: int, seed: int = 1, anchor: int = 0,
         pairs: list[tuple[int, int]] | None = None, verbose: bool = True) -> list[float]:
    """Elo over each ruleset, averaged."""
    ratings = np.zeros(len(agents))
    for config in configs:
        tournament = Tournament(agents=agents, config=config, episodes=episodes, seed=seed)
        tournament.run(pairs, verbose)
        ratings += np.asarray(tournament.elo(anchor=anchor)) / len(configs)
    return ratings.tolist()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    elo = commands.add_parser("elo", help="rate bots against each other in duels")
    elo.add_argument("bots", nargs="+")
    elo.add_argument("--config", nargs="+", default=["duel"], help="duel rulesets or suites")
    elo.add_argument("--episodes", type=int, default=200, help="games per pairing")
    elo.add_argument("--seed", type=int, default=1)
    counted = commands.add_parser("wins", help="count each bot's wins among scripted bots")
    counted.add_argument("bots", nargs="+")
    counted.add_argument("--config", nargs="+", required=True, help="rulesets or suites")
    counted.add_argument("--seat", type=seat_arg, default="1", help="the seat each bot plays, P1 to P8 counted from 1")
    counted.add_argument("--others", default="scripted:0.9", help="the bot in every other seat")
    counted.add_argument("--games", type=int, default=40, help="games per ruleset")
    counted.add_argument("--seed", type=int, default=3000)
    args = parser.parse_args(argv)

    configs = load_configs(args.config)
    try:
        agents = [parse_agent(spec, args.seed) for spec in args.bots]
        others = parse_agent(args.others, args.seed + 1) if args.command == "wins" else None
    except SpecError as error:
        parser.error(str(error))
    if args.command == "elo":
        if len(agents) < 2:
            parser.error("elo needs at least two bots")
        print(f"round robin: {len(agents)} bots, {args.episodes} games a pairing, {len(configs)} rulesets")
        ratings = rate(agents, configs, args.episodes, args.seed)
        print(f"\n{'rank':<6}{'elo':<8}bot")
        for rank, index in enumerate(sorted(range(len(agents)), key=lambda i: -ratings[i]), start=1):
            print(f"{rank:<6}{ratings[index]:<8.0f}{agents[index].label}")
        return 0

    for config in configs:
        if args.seat >= int(config.active_players):
            print(f"no P{args.seat + 1} in a ruleset of {int(config.active_players)} seats", file=sys.stderr)
            return 2
    for agent in agents:
        counts = [wins(agent, config, args.games, args.seat, others, args.seed) for config in configs]
        print(f"{sum(counts):>5}/{args.games * len(configs):<5} {' '.join(f'{n:>3}' for n in counts)}  {agent.label}",
              flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
