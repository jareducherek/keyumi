"""Train a policy by self-play.

    python -m keyumi.training.train_selfplay --steps 5000000 --envs 512
    python -m keyumi.training.train_selfplay --config duel --resume runs/duel-bc/final.pt --name duel
    python -m keyumi.training.train_selfplay --resume runs/duel/checkpoint-20000000.pt

The learner plays P1, or --learner-seat (P1 to P8, counted from 1; a
rival's is the last seat). Every other seat is drawn each episode from a
pool holding the scripted bot plus frozen snapshots of the learner from
earlier in training, so progress is measured against a widening set of
opponents rather than against whatever the policy happened to become five
minutes ago.

The ruleset decides the game being learned: --config takes mode files and
suites (keyumi.rulesets), and several spread the matches over them all.

Checkpoints are written as .pt files for resuming and as .kmlp files for the
C++ client, so any snapshot can be played against immediately:

    build/keyumi_client --p1 human --p2 mlp:runs/<name>/policy-latest.kmlp

A run has a folder of its own, runs/NAME in the checkout (or under
--save-dir), and a folder that already holds files is refused unless --force,
so a new run never mixes its policy-STEPS.kmlp files with another's.
--resume takes a checkpoint up in one of two ways:

    into its own run (no --name, or that run's): the run carries on where
    the checkpoint left it, with its step count, opponent pool, and random
    state, until it has played --steps in all

    under another --name: a new run starts from the checkpoint's weights
    (and settings, which any flag given overrides) at step 0, against a fresh
    pool. That is how one bot is trained from another, as the recipes do.

--evolution-every N plays every Nth snapshot on fixed games (keyumi.training.evolution,
--evolution-modes, trials by default) and logs its wins, how long it lasted, and its
stomps, catches, parries, dash-jumps, and near misses under evolution/ in TensorBoard.
The modes have to seat the learner (the trials seat only P1), which is checked before
training starts; an evolution pass that fails later is reported and training goes on.

--eval-every N and --probe-at measure the policy alone on every course, as the solo
lab does (keyumi.training.metrics): an eval plays --eval-games of each from fixed seeds
every N steps, and a probe, at each milestone given (100k, 300k, 1M, 3M... up to --steps
when none are), plays --probe-games recorded games of each, kept under probes/STEPS/ with
a playlist per course across the milestones. Both go into metrics.jsonl and TensorBoard,
and the run's dashboard.html is drawn again after each; one that fails is reported and
training goes on.
"""

from __future__ import annotations

import argparse
import collections
import dataclasses
import math
import pathlib
import sys
import time

import torch

from keyumi import load_configs, paths
from keyumi.export import export_policy
from keyumi.opponents import OpponentPool
from keyumi.policy import ActorCritic
from keyumi.ppo import PPO, PPOConfig
from keyumi.rewards import RewardConfig
from keyumi.rulesets import CONFIG, PARTIES, config_keys
from keyumi.training._common import SpecError, seat_arg, seat_name
from keyumi.vec_env import PARTY, KeyumiVecEnv


class SelfPlay:
    """After each update: logs how matches went and snapshots the policy into the pool.

    ``state`` is a carried-on run's own (``state()`` as its checkpoint saved it).
    """

    def __init__(self, pool: OpponentPool, snapshot_every: int, save_dir: pathlib.Path,
                 evolution: Evolution | None = None, steps: int = 0, state: dict | None = None,
                 solo: Solo | None = None) -> None:
        from torch.utils.tensorboard import SummaryWriter

        self.pool = pool
        self.snapshot_every = snapshot_every
        self.save_dir = save_dir
        self.evolution = evolution
        self.solo = solo
        # A run carried on from an earlier checkpoint drops what it logged past it.
        self.writer = SummaryWriter(str(save_dir / "tb"), purge_step=steps if steps > 0 else None)
        state = state or {}
        self._next_snapshot = int(state.get("next_snapshot", (steps // snapshot_every + 1) * snapshot_every))
        self._snapshots = int(state.get("snapshots", 0))
        every = solo.eval_every if solo is not None else 0
        self._next_eval = int(state.get("next_eval", (steps // every + 1) * every if every else 0))
        self._probes = [at for at in (solo.probe_at if solo is not None else []) if at > steps]
        self._measured: dict[str, int] = {}
        # Rolling window, so the reported rate reflects current strength
        # rather than being dragged down by the first thousand episodes.
        self._outcomes: collections.deque[str] = collections.deque(state.get("outcomes", []), maxlen=400)
        self._started = time.time()
        self._first_step = steps

    def state(self) -> dict:
        """What carrying the run on needs of this, kept in each checkpoint."""
        return {"next_snapshot": self._next_snapshot, "snapshots": self._snapshots, "outcomes": list(self._outcomes),
                "next_eval": self._next_eval}

    def close(self) -> None:
        self.writer.close()

    def __call__(self, ppo: PPO, episodes: list[dict]) -> None:
        self._outcomes.extend(episode["outcome"] for episode in episodes)
        log = {f"train/{name}": value for name, value in ppo.stats.items()}
        if self._outcomes:
            for outcome in ("win", "draw", "loss"):
                log[f"selfplay/{outcome}_rate"] = self._outcomes.count(outcome) / len(self._outcomes)
        if episodes:
            log["selfplay/episode_return"] = sum(episode["return"] for episode in episodes) / len(episodes)
            log["selfplay/episode_length"] = sum(episode["length"] for episode in episodes) / len(episodes)
        log["selfplay/pool_size"] = self.pool.size
        log["selfplay/steps_per_second"] = (ppo.steps - self._first_step) / max(time.time() - self._started, 1e-6)
        for name, value in log.items():
            self.writer.add_scalar(name, value, ppo.steps)
        if ppo.steps >= self._next_snapshot:
            self._next_snapshot += self.snapshot_every
            self.snapshot(ppo)
        if self.solo is None:
            return
        if self.solo.eval_every and ppo.steps >= self._next_eval:
            self._next_eval = (ppo.steps // self.solo.eval_every + 1) * self.solo.eval_every
            self.measure(ppo, "eval")
        if self._probes and ppo.steps >= self._probes[0]:
            # Milestones passed in one update are one probe, and with evals on, a milestone is evaluated too,
            # so its clear shares come from the eval's games rather than the probe's few.
            self._probes = [at for at in self._probes if at > ppo.steps]
            if self.solo.eval_every and self._measured.get("eval") != ppo.steps:
                self.measure(ppo, "eval")
            self.measure(ppo, "probe")

    def finish(self, ppo: PPO) -> None:
        """The final policy measured as any other, when the last eval or probe was not of it."""
        if self.solo is None:
            return
        if self.solo.eval_every and self._measured.get("eval") != ppo.steps:
            self.measure(ppo, "eval")
        if self.solo.probe_at and self._measured.get("probe") != ppo.steps:
            self.measure(ppo, "probe")

    def measure(self, ppo: PPO, kind: str) -> None:
        """The policy now, alone on every course from the fixed seeds (keyumi.training.metrics): its rows into
        metrics.jsonl, the headline into TensorBoard, and the run's dashboard drawn again. A failure here is
        reported, never allowed to end hours of training."""
        from keyumi.training import dashboard, metrics

        solo = self.solo
        assert solo is not None
        steps = ppo.steps
        self._measured[kind] = steps
        started = time.time()
        try:
            policy = self.save_dir / f"policy-{steps}.kmlp"
            if not policy.exists():
                export_policy(ppo.policy, policy)
            if not (self.save_dir / f"checkpoint-{steps}.pt").exists():
                ppo.save(self.save_dir / f"checkpoint-{steps}.pt", selfplay=self.state())
            probe = kind == "probe"
            rows = metrics.measure(str(policy), kind, metrics.PROBE_SEED if probe else metrics.EVAL_SEED,
                                   solo.probe_games if probe else solo.eval_games, steps,
                                   keep=self.save_dir / "probes" / str(steps) if probe else None,
                                   policy=policy.name)
            metrics.append_rows(self.save_dir / "metrics.jsonl", rows)
            if probe:
                metrics.write_playlists(self.save_dir)
            headline = metrics.score_of({row["course"]: row for row in rows}, report_pars())
            for name in ("score", "clear", "speed", "survival_s"):
                if math.isfinite(headline[name]):
                    self.writer.add_scalar(f"solo_{kind}/{name}", headline[name], steps)
            for row in rows:
                self.writer.add_scalar(f"solo_{kind}_clear/{row['course']}", row["clear_rate"], steps)
            dashboard.render_run(self.save_dir)
        except Exception as error:  # noqa: BLE001 - logged, and training goes on
            print(f"[{steps:>10,}] solo {kind} failed, training goes on: {type(error).__name__}: {error}",
                  file=sys.stderr, flush=True)
            return
        print(f"[{steps:>10,}] solo {kind}: score {headline['score']:.1f}, clear {headline['clear']:.0%}, "
              f"speed {headline['speed']:.2f}, survival {headline['survival_s']:.0f} s "
              f"({time.time() - started:.0f} s)", flush=True)

    def snapshot(self, ppo: PPO) -> None:
        self.pool.snapshot(ppo.policy, step=ppo.steps)
        self._snapshots += 1
        checkpoint = self.save_dir / f"checkpoint-{ppo.steps}.pt"
        ppo.save(checkpoint, selfplay=self.state())
        export_policy(ppo.policy, self.save_dir / f"policy-{ppo.steps}.kmlp")
        export_policy(ppo.policy, self.save_dir / "policy-latest.kmlp")
        rate = self._outcomes.count("win") / len(self._outcomes) if self._outcomes else float("nan")
        print(f"[{ppo.steps:>10,}] snapshot taken, pool now {self.pool.size}, "
              f"recent win rate {rate:.2%} -> {checkpoint.name}", flush=True)
        if self.evolution is not None and self._snapshots % self.evolution.every == 0:
            self.evolve(ppo.steps)

    def evolve(self, steps: int) -> None:
        """The snapshot just taken, on the evolution games, logged beside the training curves.

        A failure here is reported, never allowed to end hours of training.
        """
        from keyumi.training.evolution import measure

        evolution = self.evolution
        assert evolution is not None
        try:
            tally, _ = measure(self.save_dir / f"policy-{steps}.kmlp", evolution.modes, evolution.seat,
                               evolution.others, evolution.games, self.save_dir / "evolution" / str(steps))
        except Exception as error:  # noqa: BLE001 - logged, and training goes on
            print(f"[{steps:>10,}] evolution failed, training goes on: {type(error).__name__}: {error}",
                  file=sys.stderr, flush=True)
            return
        row = tally.row()
        for name, value in row.items():
            if name != "games":
                self.writer.add_scalar(f"evolution/{name}", value, steps)
        print(f"[{steps:>10,}] evolution: won {row['won']:.0%}, lasted {row['lasted']:.1f} s, "
              + ", ".join(f"{kind} {row[kind]:.2f}" for kind in ("stomp", "catch", "parry", "dashjump", "nearmiss")),
              flush=True)


@dataclasses.dataclass
class Evolution:
    """Every ``every``th snapshot plays ``games`` of each of ``modes`` from fixed seeds, as
    keyumi.training.evolution does, and logs what it did."""

    every: int
    modes: list
    seat: int
    others: object
    games: int


@dataclasses.dataclass
class Solo:
    """The policy measured alone on every course (keyumi.training.metrics): an eval every ``eval_every``
    steps, and a recorded probe at each of ``probe_at``."""

    eval_every: int
    eval_games: int
    probe_at: list[int]
    probe_games: int


def report_pars() -> dict[str, float]:
    from keyumi.training import report

    return report.read_pars()


def milestones(total: int, start: int = 100_000) -> list[int]:
    """1, 3, 10, 30... times ``start`` up to ``total``, and ``total`` itself."""
    out, scale = [], start
    while scale < total:
        out += [at for at in (scale, 3 * scale) if at < total]
        scale *= 10
    return [*out, total]


def add_run_arguments(parser: argparse.ArgumentParser, steps: int) -> None:
    """The arguments every trainer shares."""
    parser.add_argument("--config", type=str, nargs="+", default=None, help="mode files or suites")
    parser.add_argument("--steps", type=int, default=steps, help="total environment steps")
    parser.add_argument("--envs", type=int, default=512, help="matches simulated in parallel")
    parser.add_argument("--name", type=str, default=None, help="run name; defaults to a timestamp")
    parser.add_argument("--save-dir", type=pathlib.Path, default=None,
                        help="where runs go; the checkout's runs/ by default")
    parser.add_argument("--resume", type=pathlib.Path, default=None, help="checkpoint to start from")
    parser.add_argument("--force", action="store_true", help="write into a run folder that already holds files")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--device", type=str, default=None, help="device for the update; mps when available")
    parser.add_argument("--sim-threads", type=int, default=None, help="threads stepping the matches")
    parser.add_argument("--hidden", type=int, nargs="+", default=[256, 256])


def run_path(args: argparse.Namespace) -> pathlib.Path:
    """The folder the arguments name for the run, made or not."""
    base = args.save_dir if args.save_dir is not None else paths.runs_dir()
    return base / (args.name or time.strftime("%Y%m%d-%H%M%S"))


def run_directory(args: argparse.Namespace, save_dir: pathlib.Path | None = None, carrying_on: bool = False
                  ) -> pathlib.Path:
    """The run's folder, made. One that already holds files is another run's, and is refused unless
    --force, or unless this run is that one carried on."""
    save_dir = save_dir if save_dir is not None else run_path(args)
    if not carrying_on and save_dir.is_dir() and any(save_dir.iterdir()):
        if not args.force:
            raise SystemExit(f"{save_dir} already holds a run. Name another with --name, carry that one on with "
                             f"--resume {save_dir}/checkpoint-STEPS.pt, or pass --force to write over it.")
        print(f"--force: writing into {save_dir}, which already holds files; any of them not written again "
              "stay, so its policy-STEPS.kmlp files may be from two runs", flush=True)
    save_dir.mkdir(parents=True, exist_ok=True)
    return save_dir


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    add_run_arguments(parser, steps=5_000_000)
    parser.add_argument("--snapshot-every", type=int, default=250_000, help="steps between opponent snapshots")
    parser.add_argument("--rollout-device", type=str, default="cpu",
                        help="device that plays rollouts; small batches favor the CPU")
    parser.add_argument("--rollout-threads", type=int, default=None,
                        help="threads playing the rollouts and the pool on the CPU; the performance cores by default")
    # Left unset these take PPOConfig's defaults, or a resumed checkpoint's own.
    for field in dataclasses.fields(PPOConfig):
        flag = f"--{field.name.replace('_', '-')}"
        if isinstance(field.default, bool):
            parser.add_argument(flag, action=argparse.BooleanOptionalAction, default=None,
                                help=f"default {field.default}")
        else:
            parser.add_argument(flag, type=type(field.default), default=None, help=f"default {field.default}")
    parser.add_argument("--learner-seat", type=learner_seat_arg, default="1",
                        help="the seat the learner plays, P1 to P8 counted from 1 (a rival's is the last), or "
                             "party: every seat of a PvM party, a match at a time")
    parser.add_argument("--stage-starts", action="store_true",
                        help="start PvM matches at each of their stages in turn, so the last stages are practised "
                             "as often as the first")
    parser.add_argument("--focus", type=str, default=None, metavar="LABEL",
                        help="spread the matches by how often LABEL fails each ruleset in the latest "
                             "keyumi.training.report missions run (the bot in every seat), more where it fails")
    parser.add_argument("--scripted-skill", type=float, default=0.6)
    parser.add_argument("--scripted-weight", type=float, default=0.25,
                        help="how often the scripted bot is drawn, against one snapshot's 1/(pool size)")
    parser.add_argument("--pool-size", type=int, default=12)
    parser.add_argument("--reward", type=str, action="append", default=[], metavar="NAME=VALUE",
                        help="override one RewardConfig weight, such as kill=0.3; may be repeated")
    parser.add_argument("--evolution-every", type=int, default=0,
                        help="every Nth snapshot, play the evolution games (keyumi.training.evolution) and log them")
    parser.add_argument("--evolution-modes", nargs="+", default=["trials"],
                        help="the modes those games are in; each has to seat the learner")
    parser.add_argument("--evolution-games", type=int, default=2, help="games of each of those modes")
    parser.add_argument("--eval-every", type=int, default=0,
                        help="every N steps, play the policy alone on every course (keyumi.training.metrics) into "
                             "metrics.jsonl and the run's dashboard")
    parser.add_argument("--eval-games", type=int, default=32, help="games of each course in an eval")
    parser.add_argument("--probe-at", type=parse_steps_arg, nargs="*", default=None, metavar="STEPS",
                        help="milestones (100k 1M 10M) at which to play recorded probe games alone, kept as replays "
                             "with what the bot did; given no counts, 100k, 300k, 1M, 3M... up to --steps")
    parser.add_argument("--probe-games", type=int, default=4, help="games of each course in a probe")
    parser.add_argument("--widen", type=int, nargs="+", default=None, metavar="WIDTH",
                        help="start a new run from --resume's network widened to these hidden sizes, playing as "
                             "it did, with a fresh optimizer")
    return parser


def parse_steps_arg(text: str) -> int:
    from keyumi.training.evolution import parse_steps

    return parse_steps(text)


def learner_seat_arg(text: str) -> int | str:
    """A seat as seat_arg reads it, or party."""
    return PARTY if text.strip().lower() == PARTY else seat_arg(text)


def focus(label: str, specs: list[str] | None) -> list[float]:
    """--focus as weights for the rulesets ``specs`` name: from the latest missions report on ``label``, or,
    when ``label`` is a bot (a .kmlp, say) no report has measured, from one played now."""
    from keyumi.training import report
    from keyumi.training.evaluate import parse_agent

    keys = config_keys(specs)
    # A suite played by a smaller party (solo) goes by the report on that party, whatever else trains beside it.
    parties = {PARTIES[spec] for spec in specs or [] if spec in PARTIES}
    party = parties.pop() if len(parties) == 1 else 0
    try:
        return report.focus_weights(label, keys, party=party)
    except SpecError:
        if not (label.endswith(".kmlp") or ":" in label):
            raise
    print(f"--focus: no report on {label} yet; measuring it", flush=True)
    report.main(["missions", label, "--games", "32", *(["--party", str(party)] if party else [])])
    return report.focus_weights(parse_agent(label).label, keys, party=party)


def reward_weights(items: list[str], parser: argparse.ArgumentParser) -> dict[str, float]:
    """--reward NAME=VALUE flags as RewardConfig's keyword arguments."""
    known = [field.name for field in dataclasses.fields(RewardConfig)]
    weights = {}
    for item in items:
        name, equals, value = (part.strip() for part in item.partition("="))
        if not equals:
            parser.error(f"--reward takes NAME=VALUE, such as kill=0.3, not {item!r}")
        if name not in known:
            parser.error(f"no reward weight named {name!r}; the weights are {', '.join(known)}")
        try:
            weights[name] = float(value)
        except ValueError:
            parser.error(f"--reward {item}: {value!r} is not a number")
    return weights


def evolution_setup(args: argparse.Namespace, parser: argparse.ArgumentParser) -> Evolution | None:
    """The evolution passes asked for, checked against the learner's seat before any training."""
    if args.evolution_every <= 0:
        return None
    from keyumi.training.evaluate import ScriptedAgent
    from keyumi.training.evolution import SEED, resolve_modes, seats_of

    try:
        modes = resolve_modes(args.evolution_modes)
    except SpecError as error:
        parser.error(f"--evolution-modes: {error}")
    # A learner in every party seat is watched in P1, which every party has.
    seat = 0 if args.learner_seat == PARTY else args.learner_seat
    unseated = [mode.name for mode in modes if seat >= seats_of(mode)]
    if unseated:
        parser.error(f"--evolution-modes: {', '.join(unseated)} {'has' if len(unseated) == 1 else 'have'} no "
                     f"{seat_name(seat)}, the learner's seat (the trials seat only P1); name modes the "
                     "learner plays in, such as the --config it trains on")
    return Evolution(args.evolution_every, modes, seat, ScriptedAgent(0.9, SEED + 1), args.evolution_games)


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    weights = reward_weights(args.reward, parser)
    evolution = evolution_setup(args, parser)

    # A checkpoint taken up into its own run carries that run on; anywhere else it starts a new one.
    policy, saved, carrying_on = None, {}, False
    save_dir = run_path(args)
    if args.resume is not None:
        policy, saved = ActorCritic.load(args.resume)
        own = args.resume.resolve().parent
        if "ppo" in saved and args.name is None and args.save_dir is None:
            save_dir = own
        carrying_on = "ppo" in saved and save_dir.resolve() == own
        if carrying_on and "steps" not in saved:
            raise SystemExit(f"{args.resume} is from before checkpoints kept their step count and pool, so its "
                             "run cannot be carried on; start a new run from it with --name")
    torch.manual_seed(args.seed)
    if args.widen is not None:
        if policy is None or carrying_on:
            parser.error("--widen starts a new run from --resume's weights, under another --name")
        if list(args.widen) != policy.hidden:
            try:
                widened = policy.widened(args.widen)
            except ValueError as error:
                parser.error(f"--widen: {error}")
            print(f"widened {policy.hidden} to {widened.hidden}; the optimizer starts afresh", flush=True)
            policy = widened
            saved.pop("optimizer", None)

    pool = OpponentPool(scripted_skill=args.scripted_skill, scripted_weight=args.scripted_weight,
                        max_snapshots=args.pool_size, seed=args.seed, threads=args.rollout_threads)
    configs = load_configs(args.config)
    spread = None
    if args.focus is not None:
        try:
            spread = focus(args.focus, args.config)
        except SpecError as error:
            parser.error(f"--focus: {error}")
        shares = sorted(zip(spread, config_keys(args.config)), reverse=True)
        print("matches spread by failure: " + ", ".join(f"{key} {weight / sum(spread):.0%}"
                                                       for weight, key in shares), flush=True)
    try:
        env = KeyumiVecEnv(num_envs=args.envs, config=configs, opponents=pool,
                           reward_config=RewardConfig(**weights), seed=args.seed, sim_threads=args.sim_threads,
                           learner_seat=args.learner_seat, weights=spread, stage_starts=args.stage_starts)
    except ValueError as error:
        parser.error(str(error))
    # Only once everything asked for makes sense is the folder made.
    save_dir = run_directory(args, save_dir, carrying_on)
    overrides = {field.name: getattr(args, field.name) for field in dataclasses.fields(PPOConfig)
                 if getattr(args, field.name) is not None}
    if policy is not None:
        ppo = PPO.from_checkpoint(policy, saved, env, overrides, args.device, args.rollout_device, args.seed,
                                  carrying_on, args.rollout_threads)
        changed = f", with {overrides}" if overrides else ""
        if carrying_on:
            print(f"carrying {save_dir.name} on from {args.resume.name} at step {ppo.steps:,}, pool of "
                  f"{pool.size}{changed}")
        else:
            print(f"starting from the weights in {args.resume}{changed}")
    else:
        ppo = PPO(env, ActorCritic(args.hidden), PPOConfig(**overrides), args.device, args.rollout_device, args.seed,
                  args.rollout_threads)
    print(f"run {save_dir.name}: {args.envs} parallel matches over {len(configs)} rulesets from {CONFIG}, "
          f"the first's hash {configs[0].hash():#x}, learner in "
          f"{'every party seat' if args.learner_seat == PARTY else seat_name(args.learner_seat)}"
          f"{', starting at every stage' if args.stage_starts else ''}")
    print(f"updates on {ppo.device}, rollouts on {next(ppo.actor.parameters()).device}, writing to {save_dir}")

    remaining = args.steps - ppo.steps
    if remaining <= 0:
        print(f"the run has played {ppo.steps:,} steps already, --steps {args.steps:,}; nothing to do")
        return 0
    solo = None
    if args.eval_every > 0 or args.probe_at is not None:
        if args.probe_at is None:
            probe_at = []
        elif args.probe_at:
            probe_at = sorted(set(args.probe_at))
        else:
            probe_at = milestones(args.steps)
        solo = Solo(args.eval_every, args.eval_games, probe_at, args.probe_games)
    selfplay = SelfPlay(pool, args.snapshot_every, save_dir, evolution, ppo.steps,
                        ppo.checkpoint.get("selfplay") if carrying_on else None, solo)
    try:
        ppo.learn(remaining, selfplay)
        ppo.save(save_dir / "final.pt", selfplay=selfplay.state())
        export_policy(ppo.policy, save_dir / "policy-latest.kmlp")
        selfplay.finish(ppo)
    finally:
        selfplay.close()
    print(f"done. play it with:\n  build/keyumi_client --p1 human --p2 mlp:{save_dir / 'policy-latest.kmlp'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
