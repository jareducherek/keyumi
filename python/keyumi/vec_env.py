"""Vectorized environment backed by the batched C++ simulation.

One ``step()`` advances every match inside one C++ call per ruleset, so
Python pays interpreter overhead once per batch instead of once per match.
The learner occupies seat 0 (P1) unless ``learner_seat``, an index from 0,
says otherwise (a rival's, say, which is the last); ``learner_seat="party"``
spreads it over every seat of a PvM party instead, a match at a time, so a
partner learns to lead as well as to follow. Every seat sees the world from
its own point of view, with the right-hand seat of a duel mirrored left to
right in C++, so the learner's experience generalizes to any seat it is
later asked to play.

Given several rulesets, the matches are split between them, a few more to the
first when they do not divide evenly, or in proportion to ``weights``. A
policy trained on one arena learns that arena; spreading the matches over
several makes it learn the game. ``stage_starts`` starts the matches of a
PvM ruleset at each of its stages in turn, so the last stage of a hard
mission is played as often as the first rather than only by the few games
that get that far.

Every other seat is played by an opponent drawn from ``OpponentPool`` when a
match starts and held for the whole episode; in a lobby of more than two, all
of a match's other seats share that draw, and in PvM those seats are the
learner's teammates. A ruleset's rivals are part of the mission rather than
opponents, and play as the scripted bot at the ruleset's own rival skill.
"""

from __future__ import annotations

from collections.abc import Sequence
from dataclasses import dataclass

import numpy as np

from keyumi._core import DEFAULT_THREADS, BatchSim, GameConfig, SimGroup
from keyumi.opponents import OpponentPool
from keyumi.rewards import RewardConfig, compute_rewards

PARTY = "party"


def outcome(winner: int, team: int) -> str:
    """How a finished match went for a player on ``team``."""
    if winner == team:
        return "win"
    return "draw" if winner < 0 else "loss"


@dataclass
class _Part:
    """One ruleset's matches: rows ``rows`` of the env, the learner in ``seats[i]`` of match i."""

    sim: BatchSim
    config: GameConfig
    rows: slice
    seed: int
    seats: np.ndarray
    teams: np.ndarray

    @property
    def local(self) -> np.ndarray:
        return np.arange(self.sim.count)

    def is_rival(self, seat: int) -> bool:
        return self.config.rival_count > 0 and seat >= self.config.active_players - self.config.rival_count


def party_size(config: GameConfig) -> int:
    seats = int(config.active_players)
    rivals = min(max(int(config.rival_count), 0), seats - 1) if config.pvm else 0
    return seats - rivals


def split(num_envs: int, weights: Sequence[float]) -> list[int]:
    """``num_envs`` matches in proportion to ``weights``, at least one each, the remainder to the largest shares."""
    weights = np.asarray(weights, dtype=np.float64)
    if weights.min() <= 0:
        raise ValueError("every ruleset's weight has to be above 0")
    spare = num_envs - len(weights)
    shares = weights / weights.sum() * spare
    counts = np.floor(shares).astype(int)
    for index in np.argsort(-(shares - counts), kind="stable")[: spare - counts.sum()]:
        counts[index] += 1
    return (counts + 1).tolist()


class KeyumiVecEnv:
    """``num_envs`` independent matches stepped together, over one ruleset or several."""

    def __init__(
        self,
        num_envs: int = 256,
        config: GameConfig | Sequence[GameConfig] | None = None,
        opponents: OpponentPool | None = None,
        reward_config: RewardConfig | None = None,
        seed: int = 1,
        sim_threads: int | None = None,
        learner_seat: int | str = 0,
        weights: Sequence[float] | None = None,
        stage_starts: bool = False,
    ) -> None:
        configs = [GameConfig()] if config is None else [config] if isinstance(config, GameConfig) else list(config)
        if not 0 < len(configs) <= num_envs:
            raise ValueError(f"{num_envs} matches cannot be spread over {len(configs)} rulesets")
        if weights is not None and len(weights) != len(configs):
            raise ValueError(f"{len(weights)} weights for {len(configs)} rulesets")
        if learner_seat == PARTY and not all(each.pvm for each in configs):
            raise ValueError("the learner can only take turns in every party seat against monsters")
        threads = DEFAULT_THREADS if sim_threads is None else sim_threads
        counts = split(num_envs, weights) if weights is not None else [
            len(rows) for rows in np.array_split(np.arange(num_envs), len(configs))]
        self._parts: list[_Part] = []
        start = 0
        for index, (each, count) in enumerate(zip(configs, counts)):
            part_seed = seed + index * 7919
            # Single-threaded: the group below steps every ruleset's matches
            # on one shared pool.
            sim = BatchSim(count, each, part_seed, 1)
            party = party_size(each)
            seat_choices = list(range(party)) if learner_seat == PARTY else [int(learner_seat)]
            for seat in seat_choices:
                if not 0 <= seat < sim.seats:
                    raise ValueError(f"the learner's seat, P{seat + 1}, is not one of ruleset {index + 1}'s "
                                     f"{sim.seats} seats")
            stages = max(int(each.stage_count), 1) if stage_starts and each.pvm else 1
            # Every pairing of a seat and a starting stage, in turn down the rows.
            combos = [(seat, stage) for stage in range(stages) for seat in seat_choices]
            seats = np.array([combos[row % len(combos)][0] for row in range(count)], dtype=np.int64)
            if stages > 1:
                sim.start_stages = [combos[row % len(combos)][1] for row in range(count)]
                sim.reset(part_seed)
            teams = np.array([each.team_of(int(seat)) for seat in seats], dtype=np.int64)
            self._parts.append(_Part(sim, each, slice(start, start + count), part_seed, seats, teams))
            start += count
        self._group = SimGroup([part.sim for part in self._parts], threads)
        self.num_envs = num_envs
        self._opponents = opponents if opponents is not None else OpponentPool(seed=seed)
        self._rewards = reward_config if reward_config is not None else RewardConfig()

        # Which opponent each match is currently facing. Chosen at reset and
        # held until that match ends.
        self._assignment = self._opponents.assign(num_envs)
        self._episode_reward = np.zeros(num_envs, dtype=np.float64)
        self._episode_length = np.zeros(num_envs, dtype=np.int64)

    def reset(self) -> np.ndarray:
        """Every match from its start; the learner's observations."""
        for part in self._parts:
            part.sim.reset(part.seed)
        self._assignment = self._opponents.assign(self.num_envs)
        self._episode_reward[:] = 0.0
        self._episode_length[:] = 0
        return self._learner_observations()

    def step(self, actions: np.ndarray) -> tuple[np.ndarray, np.ndarray, np.ndarray, list[dict]]:
        """One tick of every match, the learner's ``actions`` in its seat.

        Returns the observations, the rewards, which matches ended (already
        restarted, so their observations begin the next episode), and an
        entry for each that ended: its index, the winning team, the outcome
        for the learner, the opponent, the return, and the length.
        """
        actions = np.asarray(actions, dtype=np.int32)
        # The others first: the scripted bot fills whole seats, and the
        # learner's actions then go over its own.
        self._write_opponent_actions()
        for part in self._parts:
            part.sim.actions[part.local, part.seats, :] = actions[part.rows]

        self._group.step()
        rewards, dones = [], []
        for part in self._parts:
            rewards.append(compute_rewards(part.sim.events, part.sim.dones, part.sim.winners, self._rewards,
                                           seat=part.seats, team=part.teams))
            dones.append(part.sim.dones.astype(bool))
        rewards = np.concatenate(rewards).astype(np.float32)
        dones = np.concatenate(dones)
        self._episode_reward += rewards
        self._episode_length += 1

        labels = self._opponents.labels()
        ended = []
        for part in self._parts:
            for local in np.flatnonzero(part.sim.dones):
                index = part.rows.start + int(local)
                winner = int(part.sim.winners[local])
                ended.append({
                    "index": index,
                    "winner": winner,
                    "outcome": outcome(winner, int(part.teams[local])),
                    "opponent": labels[int(self._assignment[index])],
                    "return": float(self._episode_reward[index]),
                    "length": int(self._episode_length[index]),
                })
        finished = np.flatnonzero(dones)
        if finished.size:
            # The C++ side already restarted these matches; pick fresh
            # opponents for the episodes that just began.
            self._episode_reward[finished] = 0.0
            self._episode_length[finished] = 0
            self._assignment[finished] = self._opponents.assign(finished.size)
        return self._learner_observations(), rewards, dones, ended

    # -- for imitation -----------------------------------------------------

    def scripted_actions(self, skill: float, seed: int) -> np.ndarray:
        """What the scripted bot at ``skill`` would play in the learner's seat of every match."""
        out = np.zeros((self.num_envs, self._parts[0].sim.actions.shape[2]), dtype=np.int32)
        for seat in sorted({int(seat) for part in self._parts for seat in part.seats}):
            entries = [(index, skill, seed + index) for index, part in enumerate(self._parts)
                       if (part.seats == seat).any()]
            self._group.fill_scripted_actions(seat, entries)
            for index, _, _ in entries:
                part = self._parts[index]
                mine = np.flatnonzero(part.seats == seat)
                out[part.rows.start + mine] = part.sim.actions[mine, seat, :]
        return out

    # -- internals ---------------------------------------------------------

    def _learner_observations(self) -> np.ndarray:
        return np.concatenate([part.sim.observations[part.local, part.seats, :] for part in self._parts]).astype(
            np.float32, copy=False
        )

    def _write_opponent_actions(self) -> None:
        for seat in range(max(part.sim.seats for part in self._parts)):
            # One pass per seat over every ruleset, for the scripted bot and
            # for the networks alike: a call per ruleset would pay a fixed
            # cost on a few dozen matches each.
            scripted: list[tuple[int, float, int]] = []
            networked: list[_Part] = []
            for index, part in enumerate(self._parts):
                others = part.seats != seat
                if seat >= part.sim.seats or not others.any():
                    continue
                if part.is_rival(seat):
                    scripted.append((index, float(part.config.rival_skill), part.seed + seat))
                    continue
                assigned = self._assignment[part.rows]
                # The scripted bot fills the whole seat in C++; doing that and
                # then overwriting the network matches beats branching per match.
                if np.any((assigned == 0) & others):
                    scripted.append((index, self._opponents.scripted_skill, part.seed + seat))
                if np.any((assigned != 0) & others):
                    networked.append(part)
            if scripted:
                self._group.fill_scripted_actions(seat, scripted)
            if not networked:
                continue
            assignment = np.concatenate([self._assignment[part.rows] for part in networked])
            observations = np.concatenate([part.sim.observations[:, seat, :] for part in networked])
            actions = self._opponents.act(assignment, observations)
            offset = 0
            for part in networked:
                count = part.sim.count
                mask = (self._assignment[part.rows] != 0) & (part.seats != seat)
                part.sim.actions[mask, seat, :] = actions[offset : offset + count][mask]
                offset += count

    # -- extras ------------------------------------------------------------

    @property
    def opponents(self) -> OpponentPool:
        return self._opponents

    @property
    def configs(self) -> list[GameConfig]:
        return [part.config for part in self._parts]

    @property
    def sims(self) -> list[BatchSim]:
        return [part.sim for part in self._parts]
