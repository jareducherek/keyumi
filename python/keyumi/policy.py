"""The actor-critic network every trainer shares, and its checkpoints.

Two separate MLPs over the observation: the actor ends in the logits of every
action component side by side, the critic in one value. Keeping them apart
leaves the actor a plain chain of layers, which is all the .kmlp format and
the C++ forward pass understand. They start the usual way for policy
gradients: orthogonal weights, gain sqrt(2) on hidden layers, 0.01 on the
action head so a new policy starts near uniform, and 1 on the value head.

A checkpoint is ``torch.save`` of a dict: the network's shape and weights,
plus whatever a trainer adds (PPO adds its settings and optimizer state).
"""

from __future__ import annotations

import math
import pathlib
from collections.abc import Sequence

import numpy as np
import torch
from torch import nn

from keyumi._core import ACTION_COMPONENTS, ACTION_SIZES, OBSERVATION_SIZE

ACTIVATIONS = {"tanh": nn.Tanh, "relu": nn.ReLU}


def log_softmax_parts(logits: torch.Tensor) -> list[torch.Tensor]:
    """Each action component's log-probabilities, from the concatenated logits."""
    return [part - part.logsumexp(dim=1, keepdim=True) for part in logits.split(list(ACTION_SIZES), dim=1)]


def log_prob(parts: list[torch.Tensor], actions: torch.Tensor) -> torch.Tensor:
    """The log-probability of each row's action, summed over its components."""
    actions = actions.long()
    return torch.stack(
        [part.gather(1, actions[:, index : index + 1]).squeeze(1) for index, part in enumerate(parts)], dim=1
    ).sum(dim=1)


def entropy(parts: list[torch.Tensor]) -> torch.Tensor:
    return -torch.stack([(part.exp() * part).sum(dim=1) for part in parts], dim=1).sum(dim=1)


def greedy(parts: list[torch.Tensor]) -> torch.Tensor:
    return torch.stack([part.argmax(dim=1) for part in parts], dim=1)


class CategoricalSampler:
    """Samples every action component from softmax(logits).

    Inverse-CDF sampling over padded components needs one uniform per
    component, where torch's multinomial and the Gumbel trick each cost about
    seven times as long at this batch size. Without a seed it draws from
    torch's global generator.
    """

    def __init__(self, seed: int | None = None) -> None:
        self._generator = None if seed is None else torch.Generator().manual_seed(seed)
        self._width = int(max(ACTION_SIZES))
        self._columns = torch.tensor(
            [component * self._width + option for component, size in enumerate(ACTION_SIZES) for option in range(size)]
        )
        self._last = torch.tensor([int(size) - 1 for size in ACTION_SIZES])

    def __call__(self, logits: torch.Tensor) -> torch.Tensor:
        """``logits`` is (n, sum(ACTION_SIZES)); returns (n, ACTION_COMPONENTS) int64 on the CPU."""
        rows = logits.shape[0]
        padded = torch.full((rows, ACTION_COMPONENTS * self._width), float("-inf"))
        padded[:, self._columns] = logits.detach().float().cpu()
        cdf = torch.softmax(padded.view(rows, ACTION_COMPONENTS, self._width), dim=-1).cumsum_(dim=-1)
        draws = torch.rand((rows, ACTION_COMPONENTS, 1), generator=self._generator)
        # Rounding can leave the last cumulative value just under a draw.
        return torch.minimum((cdf < draws).sum(dim=-1), self._last)


def layer_arrays(layers: list[tuple[nn.Linear, str | None]]) -> list[tuple[np.ndarray, np.ndarray, str | None]]:
    """``actor_layers()`` or ``critic_layers()`` as the CPU arrays ``RolloutNets.set`` takes."""
    return [(linear.weight.detach().float().cpu().numpy(), linear.bias.detach().float().cpu().numpy(), name)
            for linear, name in layers]


def _stack(hidden: Sequence[int], activation: str) -> nn.Sequential:
    layers: list[nn.Module] = []
    width = OBSERVATION_SIZE
    for size in hidden:
        layers += [nn.Linear(width, size), ACTIVATIONS[activation]()]
        width = size
    return nn.Sequential(*layers)


def _orthogonal(module: nn.Module, gain: float) -> None:
    for layer in module.modules():
        if isinstance(layer, nn.Linear):
            nn.init.orthogonal_(layer.weight, gain=gain)
            nn.init.zeros_(layer.bias)


class ActorCritic(nn.Module):
    def __init__(self, hidden: Sequence[int] = (256, 256), activation: str = "tanh") -> None:
        super().__init__()
        if activation not in ACTIVATIONS:
            raise ValueError(f"no activation {activation!r}; the C++ forward pass knows {', '.join(ACTIVATIONS)}")
        self.hidden = [int(size) for size in hidden]
        self.activation = activation
        last = self.hidden[-1] if self.hidden else OBSERVATION_SIZE
        self.actor = _stack(self.hidden, activation)
        self.action_head = nn.Linear(last, int(sum(ACTION_SIZES)))
        self.critic = _stack(self.hidden, activation)
        self.value_head = nn.Linear(last, 1)
        _orthogonal(self.actor, math.sqrt(2))
        _orthogonal(self.critic, math.sqrt(2))
        _orthogonal(self.action_head, 0.01)
        _orthogonal(self.value_head, 1.0)
        self.sampler = CategoricalSampler()

    def logits(self, obs: torch.Tensor) -> torch.Tensor:
        return self.action_head(self.actor(obs))

    def value(self, obs: torch.Tensor) -> torch.Tensor:
        return self.value_head(self.critic(obs)).squeeze(-1)

    def act(self, obs: torch.Tensor, deterministic: bool = False) -> tuple[torch.Tensor, torch.Tensor, torch.Tensor]:
        """Actions for ``obs``, with their log-probabilities and the state values."""
        logits = self.logits(obs)
        parts = log_softmax_parts(logits)
        actions = greedy(parts) if deterministic else self.sampler(logits).to(logits.device)
        return actions, log_prob(parts, actions), self.value(obs)

    def evaluate(self, obs: torch.Tensor, actions: torch.Tensor) -> tuple[torch.Tensor, torch.Tensor, torch.Tensor]:
        """Log-probabilities of ``actions``, the policy's entropy, and the state values."""
        parts = log_softmax_parts(self.logits(obs))
        return log_prob(parts, actions), entropy(parts), self.value(obs)

    def actor_layers(self) -> list[tuple[nn.Linear, str | None]]:
        """The actor as (Linear, activation name or None), action head last."""
        linears = [module for module in self.actor if isinstance(module, nn.Linear)]
        return [*((linear, self.activation) for linear in linears), (self.action_head, None)]

    def critic_layers(self) -> list[tuple[nn.Linear, str | None]]:
        """The critic as (Linear, activation name or None), value head last."""
        linears = [module for module in self.critic if isinstance(module, nn.Linear)]
        return [*((linear, self.activation) for linear in linears), (self.value_head, None)]

    def widened(self, hidden: Sequence[int]) -> ActorCritic:
        """This network with wider hidden layers, computing exactly what it did.

        The new units take their inputs as a fresh network's would, but every
        weight from a new unit to an old one or to a head starts at zero, so
        they change nothing until training gives them a use.
        """
        hidden = [int(size) for size in hidden]
        if len(hidden) != len(self.hidden) or any(new < old for new, old in zip(hidden, self.hidden)):
            raise ValueError(f"cannot widen {self.hidden} to {hidden}: the same depth, no layer narrower")
        wide = ActorCritic(hidden, self.activation).to(next(self.parameters()).device)
        with torch.no_grad():
            for old_layers, new_layers in ((self.actor_layers(), wide.actor_layers()),
                                           (self.critic_layers(), wide.critic_layers())):
                for (old, _), (new, _) in zip(old_layers, new_layers):
                    rows, columns = old.weight.shape
                    new.weight[:rows, :columns] = old.weight
                    new.weight[:rows, columns:] = 0.0
                    new.bias[:rows] = old.bias
        return wide

    def save(self, path: str | pathlib.Path, **extra) -> None:
        state = {"hidden": self.hidden, "activation": self.activation, "weights": self.state_dict(), **extra}
        torch.save(state, path)

    @classmethod
    def load(cls, path: str | pathlib.Path, device: str | torch.device = "cpu") -> tuple[ActorCritic, dict]:
        """The network in ``path``, and the rest of what was saved with it."""
        state = torch.load(path, map_location=device, weights_only=False)
        policy = cls(state.pop("hidden"), state.pop("activation"))
        policy.load_state_dict(state.pop("weights"))
        return policy.to(device), state
