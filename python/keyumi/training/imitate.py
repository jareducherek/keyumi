"""Teach a policy to play like the scripted bot, for PPO to carry on from.

    python -m keyumi.training.imitate --config coop --seat 2 --name partner-bc
    python -m keyumi.training.train_selfplay --resume runs/partner-bc/final.pt --config coop --learner-seat 2 \
        --name partner

Self-play is slow to discover what the scripted bot already knows about
monsters: a partner trained that way from a versus policy cleared a third as
often as the bot it was meant to replace. This copies the bot instead, by
DAgger. The network plays its seat (--seat, P1 to P8 counted from 1), the
scripted bot labels every state the network reaches with what it would have
done there, and the network is trained to agree. Because the network is the
one playing, the states are the ones it will actually meet, so its own
mistakes are what it learns to correct.
Early on the bot plays some of the moves itself (--teacher-share, falling to
zero by --teacher-until, halfway by default) so that the network sees states
worth learning from before it can reach them.

Every other seat is the scripted bot at --partner-skill, and a ruleset's
rivals play at its own rival skill. The result is a checkpoint
train_selfplay can --resume, and a .kmlp for the client. --resume here only
starts from a checkpoint's weights; an imitation run is not carried on.
"""

from __future__ import annotations

import argparse
import collections
import copy
import time

import numpy as np
import torch

from keyumi import load_configs
from keyumi._core import ACTION_COMPONENTS, OBSERVATION_SIZE
from keyumi.export import export_policy
from keyumi.opponents import OpponentPool
from keyumi.policy import ActorCritic, greedy, log_prob, log_softmax_parts
from keyumi.ppo import default_device
from keyumi.rulesets import CONFIG
from keyumi.training._common import seat_arg, seat_name
from keyumi.training.train_selfplay import add_run_arguments, run_directory
from keyumi.vec_env import KeyumiVecEnv


class Replay:
    """The most recent labelled states, sampled uniformly.

    Kept on the training device: each new state crosses to it once, and a
    minibatch is gathered there, where a gather from host memory would copy
    every sampled row again for every step.
    """

    def __init__(self, capacity: int, device: torch.device | str = "cpu") -> None:
        self.observations = torch.zeros((capacity, OBSERVATION_SIZE), dtype=torch.float32, device=device)
        self.labels = torch.zeros((capacity, ACTION_COMPONENTS), dtype=torch.int64, device=device)
        self.device = device
        self.capacity = capacity
        self.size = 0
        self._next = 0

    def add(self, observations: np.ndarray, labels: np.ndarray) -> None:
        for start in range(0, len(observations), self.capacity):
            chunk = slice(start, min(start + self.capacity, len(observations)))
            count = chunk.stop - chunk.start
            rows = torch.as_tensor((self._next + np.arange(count)) % self.capacity, device=self.device)
            self.observations[rows] = torch.as_tensor(observations[chunk], device=self.device)
            self.labels[rows] = torch.as_tensor(labels[chunk], device=self.device)
            self._next = int((self._next + count) % self.capacity)
            self.size = min(self.size + count, self.capacity)

    def sample(self, count: int, rng: np.random.Generator) -> tuple[torch.Tensor, torch.Tensor]:
        rows = torch.as_tensor(rng.integers(0, self.size, size=count), device=self.device)
        return self.observations[rows], self.labels[rows]


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    add_run_arguments(parser, steps=20_000_000)
    parser.add_argument("--seat", type=seat_arg, default="1",
                        help="the seat the network learns to play, P1 to P8 counted from 1")
    parser.add_argument("--teacher-skill", type=float, default=1.0, help="skill of the bot whose moves are copied")
    parser.add_argument("--partner-skill", type=float, default=0.9, help="skill of the scripted bots alongside")
    parser.add_argument("--teacher-share", type=float, default=0.5,
                        help="share of moves the bot plays itself at the start")
    parser.add_argument("--teacher-until", type=float, default=0.5,
                        help="fraction of the run by which that share has fallen to zero; above 1 it never does")
    parser.add_argument("--replay", type=int, default=1_000_000, help="labelled states kept for training")
    parser.add_argument("--collect", type=int, default=32, help="ticks played between updates")
    parser.add_argument("--updates", type=int, default=8, help="gradient steps per update")
    parser.add_argument("--batch-size", type=int, default=4096)
    parser.add_argument("--learning-rate", type=float, default=3e-4)
    parser.add_argument("--report-every", type=int, default=1_000_000, help="states between progress lines")
    parser.add_argument("--save-every", type=int, default=0, help="states between checkpoints; 0 saves only the end")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    configs = load_configs(args.config)
    try:
        env = KeyumiVecEnv(num_envs=args.envs, config=configs,
                           opponents=OpponentPool(scripted_skill=args.partner_skill), seed=args.seed,
                           sim_threads=args.sim_threads, learner_seat=args.seat)
    except ValueError as error:
        build_parser().error(str(error))
    save_dir = run_directory(args)
    torch.manual_seed(args.seed)
    device = torch.device(args.device or default_device())
    policy = (ActorCritic.load(args.resume)[0] if args.resume is not None else ActorCritic(args.hidden)).to(device)
    # Plays the matches on the CPU, where small batches are fastest.
    actor = copy.deepcopy(policy).to("cpu")
    optimizer = torch.optim.Adam(policy.parameters(), lr=args.learning_rate)
    replay = Replay(args.replay, device)
    rng = np.random.default_rng(args.seed)

    print(f"imitating the scripted bot at {args.teacher_skill} in {seat_name(args.seat)} over {len(configs)} "
          f"rulesets from {CONFIG}")
    print(f"updates on {device}, writing to {save_dir}")

    collected = 0
    next_report = args.report_every
    next_save = args.save_every if args.save_every > 0 else None
    outcomes: collections.deque[bool] = collections.deque(maxlen=400)
    # Summed on the device and read only when reported: reading a number
    # back each step would make the CPU wait for the GPU every time.
    loss_sum = torch.zeros((), device=device)
    agree_sum = torch.zeros((), device=device)
    summed = 0
    started = time.time()
    observations = env.reset()
    while collected < args.steps:
        share = args.teacher_share * max(0.0, 1.0 - collected / (args.teacher_until * args.steps))
        batch_obs, batch_labels = [], []
        for _ in range(args.collect):
            labels = env.scripted_actions(args.teacher_skill, args.seed * 31)
            with torch.no_grad():
                played = actor.sampler(actor.logits(torch.as_tensor(observations))).numpy()
            teacher_plays = rng.random(len(played)) < share
            played[teacher_plays] = labels[teacher_plays]
            batch_obs.append(observations)
            batch_labels.append(labels)
            observations, _rewards, _dones, ended = env.step(played)
            outcomes.extend(episode["outcome"] == "win" for episode in ended)
            collected += env.num_envs
        replay.add(np.concatenate(batch_obs), np.concatenate(batch_labels).astype(np.int64))

        policy.train()
        for _ in range(args.updates):
            obs, target = replay.sample(args.batch_size, rng)
            parts = log_softmax_parts(policy.logits(obs))
            loss = -log_prob(parts, target).mean()
            optimizer.zero_grad()
            loss.backward()
            torch.nn.utils.clip_grad_norm_(policy.parameters(), 1.0)
            optimizer.step()
            with torch.no_grad():
                loss_sum += loss.detach()
                agree_sum += (greedy(parts) == target).float().mean()
            summed += 1
        actor.load_state_dict(policy.state_dict())

        if next_save is not None and collected >= next_save:
            next_save += args.save_every
            policy.save(save_dir / f"checkpoint-{collected}.pt")
            export_policy(policy, save_dir / f"policy-{collected}.kmlp")

        if collected >= next_report:
            next_report += args.report_every
            rate = sum(outcomes) / len(outcomes) if outcomes else float("nan")
            loss_mean, agree_mean = loss_sum.item() / summed, agree_sum.item() / summed
            loss_sum.zero_()
            agree_sum.zero_()
            summed = 0
            print(
                f"[{collected:>11,}] loss {loss_mean:.3f}, agrees on {agree_mean:.1%} of choices, "
                f"bot plays {share:.0%}, recent wins {rate:.1%}, {collected / (time.time() - started):,.0f} states/s",
                flush=True,
            )

    policy.save(save_dir / "final.pt")
    export_policy(policy, save_dir / "policy-latest.kmlp")
    print(f"done: {save_dir / 'final.pt'} and {save_dir / 'policy-latest.kmlp'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
