"""Proximal Policy Optimization, written out for this environment.

Each iteration plays ``n_steps`` ticks of every match, scores each decision by
generalized advantage estimation (GAE), and takes ``n_epochs`` passes over the
batch in minibatches of ``batch_size``, each a clipped policy-gradient step
with a value loss and an entropy bonus:

    ratio   = exp(log_prob(action) - log_prob_when_played(action))
    policy  = -mean(min(ratio * advantage, clip(ratio, 1 - clip_range, 1 + clip_range) * advantage))
    loss    = policy + vf_coef * mean((value - return)^2) - ent_coef * mean(entropy)

Advantages are normalized within each minibatch and gradients clipped to
``max_grad_norm``, as in the usual implementations. Every round ends when the
match does (the clock is in the observation, so a timeout is a state the
policy can see coming), so no episode is ever bootstrapped past its end.

A rollout is hundreds of small forward passes and an update a few dozen large
ones. A GPU wins the second and loses the first to per-call latency, so a copy
of the policy on ``rollout_device`` (the CPU) plays the rollout, the update
runs on ``device``, and the copy takes the new weights after each update. On
the CPU the copy plays through ``RolloutNets``, the C++ forward pass and
sampler, drawing its uniforms from torch's generator as the torch sampler would.

A checkpoint holds everything a run needs to carry on as if it had never
stopped, short of the matches in progress, which start afresh: the weights,
the settings and optimizer, the step count, the opponent pool, and the random
state of numpy, torch, and the pool.
"""

from __future__ import annotations

import copy
import dataclasses
import pathlib
from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor

import numpy as np
import torch

from keyumi._core import ACTION_COMPONENTS, DEFAULT_THREADS, RolloutNets
from keyumi.policy import ActorCritic, layer_arrays
from keyumi.vec_env import KeyumiVecEnv

_ACTOR_SLOT, _CRITIC_SLOT = 0, 1


@dataclasses.dataclass
class PPOConfig:
    learning_rate: float = 3e-4
    n_steps: int = 128
    batch_size: int = 8192
    n_epochs: int = 4
    gamma: float = 0.995
    gae_lambda: float = 0.95
    clip_range: float = 0.2
    ent_coef: float = 0.005
    vf_coef: float = 0.5
    max_grad_norm: float = 0.5
    # Play the next rollout on the CPU while the device trains on the last,
    # nearly halving the time an iteration takes. Each update then learns
    # from a rollout played by the weights from before the previous update;
    # the clipped ratio is taken against the policy that played it, as always.
    overlap: bool = False
    # Take the learning rate down in a straight line to nothing by the end of each learn() call, so the
    # policy settles rather than ending wherever its last few updates happened to throw it.
    anneal: bool = False


def default_device() -> str:
    """Apple's GPU when there is one: it runs the update over twice as fast as the CPU."""
    if torch.backends.mps.is_available():
        return "mps"
    return "cuda" if torch.cuda.is_available() else "cpu"


def advantages(rewards: np.ndarray, values: np.ndarray, starts: np.ndarray, last_values: np.ndarray,
               last_starts: np.ndarray, gamma: float, lam: float) -> np.ndarray:
    """GAE over (steps, envs) arrays; ``starts[t]`` marks the first step of an episode."""
    out = np.zeros_like(rewards)
    running = np.zeros(rewards.shape[1], dtype=np.float32)
    for step in reversed(range(rewards.shape[0])):
        if step == rewards.shape[0] - 1:
            going_on, next_values = 1.0 - last_starts, last_values
        else:
            going_on, next_values = 1.0 - starts[step + 1], values[step + 1]
        delta = rewards[step] + gamma * next_values * going_on - values[step]
        running = delta + gamma * lam * going_on * running
        out[step] = running
    return out


class PPO:
    def __init__(self, env: KeyumiVecEnv, policy: ActorCritic, config: PPOConfig | None = None,
                 device: str | None = None, rollout_device: str = "cpu", seed: int = 1,
                 rollout_threads: int | None = None) -> None:
        self.env = env
        self.config = config or PPOConfig()
        self.device = torch.device(device or default_device())
        self.policy = policy.to(self.device)
        # Fused Adam steps every parameter in one kernel, where the default
        # launches several per parameter, which on Apple's GPU is a tenth of
        # an update.
        self.optimizer = torch.optim.Adam(self.policy.parameters(), lr=self.config.learning_rate, eps=1e-5,
                                          fused=True)
        rollout = torch.device(rollout_device)
        # Overlapped, the rollout needs weights of its own even on the same device.
        shared = rollout == self.device and not self.config.overlap
        self.actor = self.policy if shared else copy.deepcopy(self.policy).to(rollout)
        self.steps = 0
        self._schedule = (0, 1)  # the steps learn() runs from and to, for annealing
        self.stats: dict[str, float] = {}
        # What PPO.load read beyond the network, for a trainer's own state.
        self.checkpoint: dict = {}
        self._rng = np.random.default_rng(seed)
        # Nothing else runs during a rollout's forward pass, so it takes every
        # performance core: past those it gets no faster (DEFAULT_THREADS).
        self._nets = RolloutNets(rollout_threads or DEFAULT_THREADS) if rollout.type == "cpu" else None
        self._learner_slots = np.full(env.num_envs, _ACTOR_SLOT, dtype=np.int64)
        self._sync_rollout()

    def learn(self, total_steps: int, callback: Callable[[PPO, list[dict]], None] | None = None) -> None:
        """Trains for ``total_steps`` more steps; ``callback`` sees each iteration's finished episodes."""
        target = self.steps + total_steps
        self._schedule = (self.steps, target)
        observations = self.env.reset()
        starts = np.ones(self.env.num_envs, dtype=np.float32)
        if not self.config.overlap:
            while self.steps < target:
                batch, episodes, observations, starts = self.collect(observations, starts)
                self.update(batch)
                if callback is not None:
                    callback(self, episodes)
            return

        rollout = self.collect(observations, starts)
        with ThreadPoolExecutor(1) as trainer:
            while True:
                batch, episodes, observations, starts = rollout
                training = trainer.submit(self._train, batch)
                last = self.steps + len(batch["log_probs"]) >= target
                if not last:
                    rollout = self.collect(observations, starts)
                training.result()
                self._publish(batch)
                if callback is not None:
                    callback(self, episodes)
                if last:
                    return

    def collect(self, observations: np.ndarray, starts: np.ndarray):
        """Plays one rollout from ``observations``; the batch, the episodes that ended, and where it stopped."""
        steps, envs = self.config.n_steps, self.env.num_envs
        obs = np.zeros((steps, envs, observations.shape[1]), dtype=np.float32)
        actions = np.zeros((steps, envs, ACTION_COMPONENTS), dtype=np.int64)
        rewards, values, log_probs, episode_starts = (np.zeros((steps, envs), dtype=np.float32) for _ in range(4))
        episodes: list[dict] = []
        device = next(self.actor.parameters()).device
        with torch.no_grad():
            for step in range(steps):
                obs[step], episode_starts[step] = observations, starts
                if self._nets is not None:
                    draws = torch.rand((envs, ACTION_COMPONENTS)).numpy()
                    actions[step], log_probs[step], values[step] = self._nets.act(
                        self._learner_slots, observations, draws, _CRITIC_SLOT)
                else:
                    chosen, chosen_log_prob, value = self.actor.act(torch.as_tensor(observations, device=device))
                    actions[step] = chosen.cpu().numpy()
                    log_probs[step], values[step] = chosen_log_prob.cpu().numpy(), value.cpu().numpy()
                observations, rewards[step], dones, ended = self.env.step(actions[step])
                starts = dones.astype(np.float32)
                episodes += ended
            last_values = self.actor.value(torch.as_tensor(observations, device=device)).cpu().numpy()
        advantage = advantages(rewards, values, episode_starts, last_values, starts,
                               self.config.gamma, self.config.gae_lambda)
        batch = {
            "obs": obs.reshape(steps * envs, -1),
            "actions": actions.reshape(steps * envs, -1),
            "log_probs": log_probs.reshape(-1),
            "advantages": advantage.reshape(-1),
            "returns": (advantage + values).reshape(-1),
            "values": values.reshape(-1),
        }
        return batch, episodes, observations, starts

    def update(self, batch: dict[str, np.ndarray]) -> None:
        """``n_epochs`` passes of minibatch steps over one rollout, then the rollout plays the new weights."""
        self._train(batch)
        self._publish(batch)

    def _publish(self, batch: dict[str, np.ndarray]) -> None:
        """Counts a trained rollout and hands its weights to the next."""
        self.steps += len(batch["log_probs"])
        if self.actor is not self.policy:
            self.actor.load_state_dict(self.policy.state_dict())
        self._sync_rollout()

    def _train(self, batch: dict[str, np.ndarray]) -> None:
        """The update itself, which touches only the device's policy, so a rollout may play meanwhile."""
        config = self.config
        if config.anneal:
            first, last = self._schedule
            left = 1.0 - (self.steps - first) / max(last - first, 1)
            for group in self.optimizer.param_groups:
                group["lr"] = config.learning_rate * min(max(left, 0.0), 1.0)
        data = {name: torch.as_tensor(array, device=self.device) for name, array in batch.items()}
        total = len(batch["log_probs"])
        # Summed on the device and read once at the end: reading a number
        # back each step would make the CPU wait for the GPU every time.
        sums = torch.zeros(5, device=self.device)
        count = 0
        for _ in range(config.n_epochs):
            order = torch.as_tensor(self._rng.permutation(total), device=self.device)
            for start in range(0, total, config.batch_size):
                rows = order[start : start + config.batch_size]
                log_prob, entropy, value = self.policy.evaluate(data["obs"][rows], data["actions"][rows])
                advantage = data["advantages"][rows]
                if len(rows) > 1:
                    advantage = (advantage - advantage.mean()) / (advantage.std() + 1e-8)
                log_ratio = log_prob - data["log_probs"][rows]
                ratio = log_ratio.exp()
                clipped = ratio.clamp(1.0 - config.clip_range, 1.0 + config.clip_range)
                policy_loss = -torch.min(advantage * ratio, advantage * clipped).mean()
                value_loss = (data["returns"][rows] - value).pow(2).mean()
                entropy_loss = -entropy.mean()
                loss = policy_loss + config.ent_coef * entropy_loss + config.vf_coef * value_loss
                self.optimizer.zero_grad()
                loss.backward()
                torch.nn.utils.clip_grad_norm_(self.policy.parameters(), config.max_grad_norm)
                self.optimizer.step()
                with torch.no_grad():
                    sums += torch.stack([
                        policy_loss.detach(), value_loss.detach(), -entropy_loss.detach(),
                        ((ratio - 1.0) - log_ratio).mean(), ((ratio - 1.0).abs() > config.clip_range).float().mean(),
                    ])
                count += 1
        means = (sums / max(count, 1)).tolist()
        returns, values = batch["returns"], batch["values"]
        spread = np.var(returns)
        self.stats = {
            "policy_loss": means[0], "value_loss": means[1], "entropy": means[2], "approx_kl": means[3],
            "clip_fraction": means[4],
            "explained_variance": float(1.0 - np.var(returns - values) / spread) if spread > 0 else float("nan"),
        }

    def _sync_rollout(self) -> None:
        """Gives the C++ rollout the rollout copy's current weights."""
        if self._nets is not None:
            self._nets.set(_ACTOR_SLOT, layer_arrays(self.actor.actor_layers()))
            self._nets.set(_CRITIC_SLOT, layer_arrays(self.actor.critic_layers()))

    def save(self, path: str | pathlib.Path, **extra) -> None:
        """The weights, settings and optimizer, and what carrying the run on needs (see ``restore``),
        with ``extra`` beside them."""
        self.policy.save(path, ppo=dataclasses.asdict(self.config), optimizer=self.optimizer.state_dict(),
                         steps=self.steps, numpy_rng=self._rng.bit_generator.state, torch_rng=torch.get_rng_state(),
                         pool=self.env.opponents.state_dict(), **extra)

    def restore(self, saved: dict) -> None:
        """Carries on from a checkpoint's rest (``ActorCritic.load``'s second value): its step count,
        opponent pool, and random state. A checkpoint from before those were saved restores what it has."""
        self.steps = int(saved.get("steps", 0))
        if "pool" in saved:
            self.env.opponents.load_state_dict(saved["pool"])
        if "numpy_rng" in saved:
            self._rng.bit_generator.state = saved["numpy_rng"]
        # Last: rebuilding the pool's networks draws from torch's generator.
        if "torch_rng" in saved:
            torch.set_rng_state(saved["torch_rng"])

    @classmethod
    def load(cls, path: str | pathlib.Path, env: KeyumiVecEnv, overrides: dict | None = None,
             device: str | None = None, rollout_device: str = "cpu", seed: int = 1, carry_on: bool = False,
             rollout_threads: int | None = None) -> PPO:
        """A checkpoint's network, settings but for ``overrides``, and optimizer; an imitation checkpoint starts
        fresh settings. With ``carry_on`` the run itself goes on (``restore``); otherwise a new one starts from
        the weights at step 0. The rest of the checkpoint is left in ``checkpoint``."""
        policy, saved = ActorCritic.load(path)
        return cls.from_checkpoint(policy, saved, env, overrides, device, rollout_device, seed, carry_on,
                                   rollout_threads)

    @classmethod
    def from_checkpoint(cls, policy: ActorCritic, saved: dict, env: KeyumiVecEnv, overrides: dict | None = None,
                        device: str | None = None, rollout_device: str = "cpu", seed: int = 1,
                        carry_on: bool = False, rollout_threads: int | None = None) -> PPO:
        """``load`` from what ``ActorCritic.load`` read, for a caller that looked at the checkpoint first."""
        config = PPOConfig(**{**saved.get("ppo", {}), **(overrides or {})})
        ppo = cls(env, policy, config, device, rollout_device, seed, rollout_threads)
        ppo.checkpoint = saved
        if "optimizer" in saved:
            # Checkpoints from before the optimizer was fused carry on fused;
            # the flag decides where loading puts Adam's step counts.
            state = saved["optimizer"]
            state["param_groups"] = [{**group, "fused": True} for group in state["param_groups"]]
            ppo.optimizer.load_state_dict(state)
            for group in ppo.optimizer.param_groups:
                group["lr"] = config.learning_rate
        if carry_on:
            ppo.restore(saved)
        return ppo
