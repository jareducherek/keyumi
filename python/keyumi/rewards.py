"""Reward shaping.

Kept in Python on purpose. Shaping is the part of an RL setup that gets
rewritten most often, and doing it here means a change is a config edit rather
than a recompile. The simulation hands over raw per-tick event counts and
Python decides what they are worth.
"""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from keyumi._core import EVENT_CHANNELS

_CHANNEL = {name: index for index, name in enumerate(EVENT_CHANNELS)}


@dataclass(frozen=True)
class RewardConfig:
    """Weights applied to terminal outcomes and per-tick events.

    Winning is the real objective; the shaping terms exist to give gradient
    before a policy is good enough to win on purpose. Keep them small relative
    to ``win`` so they guide early learning without becoming the target.
    """

    win: float = 1.0
    loss: float = -1.0
    draw: float = 0.0

    # Per point of health, so a full sword hit is worth 50 times this.
    damage_dealt: float = 0.004
    damage_taken: float = -0.004

    # Deflecting a shot is skilled play that damage alone does not capture.
    parry: float = 0.02

    # Mild pressure toward resolving the round rather than running the clock.
    time_penalty: float = -0.0002

    # Discourages mashing the bow with no intent behind it.
    shot_cost: float = -0.001

    # A nudge toward contesting pickups, which a sparse win signal is slow to
    # credit. Small: a pickup is only worth what it later does.
    pickup: float = 0.01

    # Finishing off an enemy, player or monster. In a duel the win already
    # says this, so it matters in lobbies and in PvM, where a round has many.
    kill: float = 0.0

    # Each PvM stage the party clears. A mission's win comes a minute or more
    # in, far past what the discount lets the learner see, and a stage is
    # the step toward it that is close enough to learn from.
    stage_clear: float = 0.0

    # Skill moves, paid on top of what they already earn (a stomp kill also
    # pays kill and its damage). The parry weight above is the precedent:
    # these are worth more than their immediate effect. A stomp spends no
    # arrow and kills outright, a caught arrow is ammunition out of the
    # air, and a dash-jump is pure mobility the outcome terms never see,
    # so without a price here the learner has no reason to find any of
    # them. Keep them small; the dash's own cooldown bounds dash_jump.
    stomp: float = 0.0
    catch: float = 0.0
    dash_jump: float = 0.0


def compute_rewards(
    events: np.ndarray,
    dones: np.ndarray,
    winners: np.ndarray,
    config: RewardConfig = RewardConfig(),
    seat: int | np.ndarray = 0,
    team: int | np.ndarray | None = None,
) -> np.ndarray:
    """Reward for ``seat`` in each match this tick.

    ``events`` is (num_envs, num_seats, num_channels) int32, ``dones`` is
    (num_envs,) uint8, and ``winners`` is (num_envs,) int8 holding the winning
    team or -1 for a draw. ``team`` is the team ``seat`` plays on; it defaults
    to the seat itself, which is right for any free-for-all, duels included.
    Either may be one per match instead.
    """
    if np.ndim(seat) == 0:
        seat_events = events[:, int(seat), :].astype(np.float32)
    else:
        seat_events = events[np.arange(events.shape[0]), np.asarray(seat), :].astype(np.float32)
    own_team = seat if team is None else team

    reward = np.full(events.shape[0], config.time_penalty, dtype=np.float32)
    reward += seat_events[:, _CHANNEL["damage_dealt"]] * config.damage_dealt
    reward += seat_events[:, _CHANNEL["damage_taken"]] * config.damage_taken
    reward += seat_events[:, _CHANNEL["arrows_parried"]] * config.parry
    reward += seat_events[:, _CHANNEL["arrows_fired"]] * config.shot_cost
    reward += seat_events[:, _CHANNEL["pickups_taken"]] * config.pickup
    reward += seat_events[:, _CHANNEL["kills"]] * config.kill
    reward += seat_events[:, _CHANNEL["stages_cleared"]] * config.stage_clear
    reward += seat_events[:, _CHANNEL["stomps"]] * config.stomp
    reward += seat_events[:, _CHANNEL["catches"]] * config.catch
    reward += seat_events[:, _CHANNEL["dash_jumps"]] * config.dash_jump

    finished = dones.astype(bool)
    if np.any(finished):
        outcome = np.where(
            winners == own_team,
            config.win,
            np.where(winners < 0, config.draw, config.loss),
        ).astype(np.float32)
        reward[finished] += outcome[finished]

    return reward
