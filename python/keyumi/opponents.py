"""The pool of opponents a learning policy trains against.

Self-play against only the newest policy tends to cycle: a counter-strategy
beats the current opponent, the opponent learns the counter, and the pair
chase each other without getting better in general. Sampling each episode's
opponent from a pool of past snapshots, plus the hand-written bot as a floor,
keeps the learner honest against strategies it has already beaten.
"""

from __future__ import annotations

import copy
from dataclasses import dataclass, field

import numpy as np

from keyumi._core import ACTION_COMPONENTS, DEFAULT_THREADS, RolloutNets


@dataclass
class ScriptedOpponent:
    """Marker for the hand-written bot, which the simulation drives itself."""

    skill: float = 0.6
    label: str = "scripted"


@dataclass
class SnapshotOpponent:
    """A frozen copy of a policy network from earlier in training.

    ``layers`` is the actor path as (weight, bias, activation) triples sharing
    storage with ``policy``; the pool plays a copy of them held in C++, in
    ``slot`` of its ``RolloutNets``.
    """

    policy: object
    label: str
    step: int = 0
    layers: list = field(default_factory=list, repr=False)
    slot: int = -1


@dataclass
class OpponentPool:
    """Opponents for every seat but the learner's, with sampling weights.

    The scripted bot always occupies slot 0 so there is a fixed reference
    point in the pool even before the first snapshot is taken. ``threads``
    play the snapshots, the performance cores by default.
    """

    scripted_skill: float = 0.6
    max_snapshots: int = 12
    scripted_weight: float = 0.25
    latest_weight: float = 0.5
    seed: int = 0
    threads: int | None = None

    entries: list = field(default_factory=list)
    _rng: np.random.Generator = field(init=False, repr=False)
    _generator: object = field(init=False, repr=False, default=None)
    _nets: RolloutNets = field(init=False, repr=False)
    _free_slots: list = field(init=False, repr=False, default_factory=list)
    _next_slot: int = field(init=False, repr=False, default=0)

    def __post_init__(self) -> None:
        self._rng = np.random.default_rng(self.seed)
        self.entries = [ScriptedOpponent(skill=self.scripted_skill)]
        self._nets = RolloutNets(self.threads or DEFAULT_THREADS)

    # -- population --------------------------------------------------------

    def snapshot(self, policy, step: int = 0) -> None:
        """Freeze the current policy and add it to the pool.

        Snapshots live on the CPU whatever the learner trains on: each step
        runs a dozen small forward passes, which a GPU serves slower.
        """
        frozen = copy.deepcopy(policy).to("cpu").eval()
        if self._free_slots:
            slot = self._free_slots.pop()
        else:
            slot, self._next_slot = self._next_slot, self._next_slot + 1
        self._add(frozen, f"step-{step}", step, slot)

        # Evict the oldest snapshot, never the scripted bot in slot 0.
        snapshots = [entry for entry in self.entries if isinstance(entry, SnapshotOpponent)]
        if len(snapshots) > self.max_snapshots:
            self.entries.remove(snapshots[0])
            self._nets.clear(snapshots[0].slot)
            self._free_slots.append(snapshots[0].slot)

    def _add(self, frozen, label: str, step: int, slot: int) -> None:
        import torch

        from keyumi.policy import layer_arrays

        for parameter in frozen.parameters():
            parameter.requires_grad_(False)
        functions = {"tanh": torch.tanh, "relu": torch.relu, None: None}
        layers = [(linear.weight, linear.bias, functions[name]) for linear, name in frozen.actor_layers()]
        self._nets.set(slot, layer_arrays(frozen.actor_layers()))
        self.entries.append(SnapshotOpponent(policy=frozen, label=label, step=step, layers=layers, slot=slot))

    # -- carrying a run on -------------------------------------------------

    def state_dict(self) -> dict:
        """Everything a resumed run needs to draw and play the same opponents: each snapshot's
        actor (the critic is never played), its label, step and slot, and the random state."""
        snapshots = []
        for entry in self.entries:
            if isinstance(entry, SnapshotOpponent):
                actor = {name: value.clone() for name, value in entry.policy.state_dict().items()
                         if not name.startswith(("critic.", "value_head."))}
                snapshots.append({"label": entry.label, "step": entry.step, "slot": entry.slot,
                                  "hidden": list(entry.policy.hidden), "activation": entry.policy.activation,
                                  "actor": actor})
        return {
            "snapshots": snapshots,
            "free_slots": list(self._free_slots),
            "next_slot": self._next_slot,
            "rng": self._rng.bit_generator.state,
            "generator": None if self._generator is None else self._generator.get_state(),
        }

    def load_state_dict(self, state: dict) -> None:
        """Puts back a pool ``state_dict`` saved, replacing every snapshot this one holds."""
        import torch

        from keyumi.policy import ActorCritic

        for entry in self.entries:
            if isinstance(entry, SnapshotOpponent):
                self._nets.clear(entry.slot)
        self.entries = [ScriptedOpponent(skill=self.scripted_skill)]
        for saved in state["snapshots"]:
            frozen = ActorCritic(saved["hidden"], saved["activation"])
            frozen.load_state_dict(saved["actor"], strict=False)
            self._add(frozen.eval(), saved["label"], int(saved["step"]), int(saved["slot"]))
        self._free_slots = list(state["free_slots"])
        self._next_slot = int(state["next_slot"])
        self._rng.bit_generator.state = state["rng"]
        if state.get("generator") is None:
            self._generator = None
        else:
            self._generator = torch.Generator()
            self._generator.set_state(state["generator"])

    @property
    def size(self) -> int:
        return len(self.entries)

    def labels(self) -> list[str]:
        return [entry.label for entry in self.entries]

    # -- sampling ----------------------------------------------------------

    def _weights(self) -> np.ndarray:
        weights = np.ones(len(self.entries), dtype=np.float64)
        weights[0] = self.scripted_weight * max(len(self.entries) - 1, 1)
        if len(self.entries) > 1:
            # Bias toward the most recent snapshot so the learner keeps facing
            # something near its own strength, while still revisiting older
            # opponents often enough not to forget them.
            weights[-1] = self.latest_weight * max(len(self.entries) - 1, 1)
        return weights / weights.sum()

    def assign(self, count: int) -> np.ndarray:
        """Pick an opponent index for each of ``count`` matches."""
        if len(self.entries) == 1:
            return np.zeros(count, dtype=np.int64)
        return self._rng.choice(len(self.entries), size=count, p=self._weights())

    # -- acting ------------------------------------------------------------

    def act(self, assignment: np.ndarray, observations: np.ndarray) -> np.ndarray:
        """Actions for the network-backed opponents.

        ``observations`` is one seat's observation for every match. Matches
        assigned to the scripted bot are left as zeros; the caller fills those
        from the simulation. Every snapshot plays its matches in one C++
        call, sampling as keyumi.policy.CategoricalSampler does from one draw
        over all of them.
        """
        import torch

        actions = np.zeros((len(assignment), ACTION_COMPONENTS), dtype=np.int32)
        if self._generator is None:
            self._generator = torch.Generator().manual_seed(self.seed)

        assignment = np.asarray(assignment, dtype=np.int64)
        slot_of = np.array([entry.slot if isinstance(entry, SnapshotOpponent) else -1 for entry in self.entries])
        slots = slot_of[assignment]
        rows = np.flatnonzero(slots >= 0)
        if rows.size:
            # Grouped by entry, as the draws have always been laid out.
            rows = rows[np.argsort(assignment[rows], kind="stable")]
            draws = torch.rand((rows.size, ACTION_COMPONENTS, 1), generator=self._generator).numpy()
            chosen, _, _ = self._nets.act(slots[rows], np.asarray(observations, dtype=np.float32)[rows],
                                          draws.reshape(rows.size, ACTION_COMPONENTS))
            actions[rows] = chosen
        return actions
