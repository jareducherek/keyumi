"""Build the client's bot difficulty ladder from training runs.

    python -m keyumi.training.build_ladder runs/duel
    python -m keyumi.training.build_ladder runs/duel --lobby runs/lobby --teams runs/teams --partner runs/partner
    python -m keyumi.training.build_ladder --scripted-only
    python -m keyumi.training.build_ladder --solo runs/solo runs/lab/exp-06 bots/solo/champion.kmlp

Every exported checkpoint of the duel run, the scripted bot at several skills,
and optionally the final policy sampled at a few temperatures are rated
against each other on the duel suite, the ratings averaged over its arenas.
Ratings use the exact ``.kmlp`` files and the same C++ action choice the
client uses, so a tier's Elo describes the bot a player will face. The scale
is anchored with the scripted bot at ``--anchor-skill`` fixed at 1500.

Every scripted skill becomes a tier, and ``--trained`` checkpoints above them
at even steps in Elo up to the strongest. The chosen policies are copied into
``--out`` (the checkout's ``bots/`` by default) next to a ``ladder.txt`` the
client reads. The new ladder is put together in a folder of its own beside
them first, and only once all of it is there does it take the old one's
place, so a rebuild that fails leaves the last ladder whole.

A trained tier also carries a policy for each role it is given candidates
for (keyumi.training.evaluate.ROLES): lobbies, team matches, and partnering
against monsters. Each candidate, a .kmlp or a run's exports, is measured by
its wins among scripted bots at 0.9 on the role's suite, and the trained
tiers take them weakest first, evenly spread up to the best.

The solo role, the bot alone against monsters, is measured by its solo score
(docs/metrics.md) instead, and the trained tiers take its candidates at even
steps in score from the scripted bot's up to the best. --solo with no run
gives the ladder already there its solo policies, rating nothing again; the
client plays a tier's solo policy when one player faces monsters.

Each tier records the ruleset hash it was rated under, and the client marks a
tier stale when the ruleset changes, so rebuild the ladder after any change
to ``config/ruleset.toml``.
"""

from __future__ import annotations

import argparse
import datetime
import os
import pathlib
import re
import shutil
import sys
import tempfile

from keyumi import load_configs, paths
from keyumi._core import OBSERVATION_SIZE
from keyumi.training._common import checkpoints, evenly_spaced
from keyumi.training.evaluate import ROLES, Agent, KmlpAgent, ScriptedAgent, rate, read_ladder, wins

DEFAULT_NAMES = ["Novice", "Apprentice", "Adept", "Expert", "Master", "Champion", "Hero", "Legend", "Mythic"]


# ``picks`` indices into ``count`` items, evenly spaced and ending on the last, repeating when too few.
spread = evenly_spaced


def pick_checkpoints(run: pathlib.Path, limit: int) -> list[pathlib.Path]:
    """Evenly spaced exports from the run, always including the last one; a .kmlp is itself."""
    if run.suffix == ".kmlp":
        return [run]
    numbered = [path for _, path in checkpoints(run)]
    if not numbered:
        latest = run / "policy-latest.kmlp"
        return [latest] if latest.is_file() else []
    if len(numbered) <= limit:
        return numbered
    return [numbered[index] for index in sorted(set(spread(len(numbered), limit)))]


def gauntlet(scripted: list[int], policies: list[int], variants: list[int]) -> list[tuple[int, int]]:
    """A sparse but well-connected schedule.

    The scripted bots play each other and every policy, which anchors the
    whole field to one scale. Checkpoints also play their near neighbors in
    training order, where the ratings are hardest to separate, and the
    sampled variants play the policy they were made from.
    """
    pairs: set[tuple[int, int]] = set()

    def add(a: int, b: int) -> None:
        if a != b:
            pairs.add((min(a, b), max(a, b)))

    for i, a in enumerate(scripted):
        for b in scripted[i + 1 :]:
            add(a, b)
    for policy in policies + variants:
        for bot in scripted:
            add(policy, bot)
    for i, policy in enumerate(policies):
        for step in (1, 2):
            if i + step < len(policies):
                add(policy, policies[i + step])
    if policies:
        for variant in variants:
            add(variant, policies[-1])
    for i, a in enumerate(variants):
        for b in variants[i + 1 :]:
            add(a, b)
    return sorted(pairs)


def choose_tiers(ratings: list[float], scripted: list[int], trained: list[int], count: int) -> list[int]:
    """Every scripted skill, weakest first, then ``count`` trained competitors.

    The trained ones sit at even steps in Elo from the strongest scripted tier
    up to the strongest competitor, each the unused one nearest its step, so
    the ladder climbs evenly and always ends on the best there is.
    """
    tiers = sorted(scripted, key=lambda index: ratings[index])
    floor = max((ratings[index] for index in scripted), default=min(ratings))
    candidates = [index for index in trained if ratings[index] > floor]
    if not candidates or count <= 0:
        return tiers
    top = max(ratings[index] for index in candidates)
    chosen: list[int] = []
    for step in range(1, count + 1):
        target = floor + step * (top - floor) / count
        left = [index for index in candidates if index not in chosen]
        if not left:
            break
        chosen.append(min(left, key=lambda index: abs(ratings[index] - target)))
    return tiers + sorted(chosen, key=lambda index: ratings[index])


def measure_role(role: str, candidates: list[pathlib.Path], games: int, seed: int) -> list[tuple[pathlib.Path, float]]:
    """Each candidate with its share of games won on the role's suite, or for solo its solo score, weakest
    first."""
    if role == "solo":
        return sorted(((path, solo_score(str(path), games)) for path in candidates), key=lambda item: item[1])
    spec = ROLES[role]
    configs = load_configs([spec.suite])
    measured = []
    for path in candidates:
        agent = KmlpAgent(path, seed=seed)
        won = sum(wins(agent, config, games, spec.seat, seed=seed) for config in configs)
        measured.append((path, won / (games * len(configs))))
        print(f"  {role:<8} {measured[-1][1]:6.1%}  {path}", flush=True)
    return sorted(measured, key=lambda item: item[1])


def solo_score(spec: str, games: int) -> float:
    """A bot's solo score (docs/metrics.md) on ``games`` of every course from the judge's seed A."""
    from keyumi.training import metrics, report

    rows = metrics.measure(spec, "eval", metrics.JUDGE_SEEDS["A"], games)
    score = metrics.score_of({row["course"]: row for row in rows}, report.read_pars())["score"]
    print(f"  solo     {score:6.1f}  {spec}", flush=True)
    return score


def solo_picks(measured: list[tuple[pathlib.Path, float]], floor: float,
               count: int) -> list[tuple[pathlib.Path, float]]:
    """``count`` of the measured solo candidates, weakest first, at even steps in solo score from ``floor``
    (the scripted bot's) up to the best: each the unused one nearest its step, the best repeated when there
    are too few above the floor."""
    above = [item for item in measured if item[1] > floor] or measured[-1:]
    top = max(score for _, score in above)
    chosen: list[tuple[pathlib.Path, float]] = []
    for step in range(1, count + 1):
        target = floor + step * (top - floor) / count
        left = [item for item in above if item not in chosen] or above
        chosen.append(min(left, key=lambda item: abs(item[1] - target)))
    return sorted(chosen, key=lambda item: item[1])


def slug(name: str) -> str:
    return re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")


def write_ladder(
    out: pathlib.Path,
    tiers: list[tuple[str, float, Agent]],
    ruleset_hash: int,
    header: str,
    roles: dict[str, list[tuple[pathlib.Path, float]]] | None = None,
) -> pathlib.Path:
    """Writes the ladder into ``out``; ``roles`` holds each role's measured candidates, weakest first.

    Everything is copied into a staging folder inside ``out`` first, where a
    missing or unreadable source fails before anything of the old ladder is
    touched. Then the policies move into place, then the ladder.txt naming
    them, each a rename, and last the old ladder's files that the new one
    does not name go, or they would linger and look current. Any other policy
    beside them (the speedrunner, say) stays.
    """
    out.mkdir(parents=True, exist_ok=True)
    old_files = _ladder_files(out)
    with tempfile.TemporaryDirectory(prefix=".ladder-", dir=out) as staging_name:
        staging = pathlib.Path(staging_name)
        written = _stage_ladder(staging, tiers, ruleset_hash, header, roles)
        for filename in dict.fromkeys(written):
            os.replace(staging / filename, out / filename)
        os.replace(staging / "ladder.txt", out / "ladder.txt")
    for filename in old_files - set(written):
        (out / filename).unlink(missing_ok=True)
    return out / "ladder.txt"


def _ladder_files(out: pathlib.Path) -> set[str]:
    """The policy files the ladder in ``out`` names that sit in ``out`` itself, never anything elsewhere."""
    if not (out / "ladder.txt").is_file():
        return set()
    keys = ("path", *(role.key for role in ROLES.values()))
    named = {tier[key] for tier in read_ladder(out / "ladder.txt").values() for key in keys if key in tier}
    return {name for name in named if pathlib.Path(name).name == name and name not in ("", ".", "..")}


def _stage_ladder(
    staging: pathlib.Path,
    tiers: list[tuple[str, float, Agent]],
    ruleset_hash: int,
    header: str,
    roles: dict[str, list[tuple[pathlib.Path, float]]] | None,
) -> list[str]:
    """The ladder and copies of its policies, in ``staging``; the policies' file names."""
    written: list[str] = []
    lines = [f"# {line}" if line else "#" for line in header.splitlines()]
    lines += ["", f"ruleset_hash = {ruleset_hash:#018x}", f"observation_size = {OBSERVATION_SIZE}"]
    trained = [index for index, (_name, _rating, agent) in enumerate(tiers) if isinstance(agent, KmlpAgent)]
    given = {role: [candidates[i] for i in spread(len(candidates), len(trained))]
             for role, candidates in (roles or {}).items() if candidates}
    for index, (name, rating, agent) in enumerate(tiers):
        lines += ["", "[tier]", f"name = {name}", f"elo = {rating:.0f}"]
        if isinstance(agent, ScriptedAgent):
            lines += ["kind = scripted", f"skill = {agent.skill:g}"]
        elif isinstance(agent, KmlpAgent):
            filename = f"{slug(name)}.kmlp"
            shutil.copyfile(agent.path, staging / filename)
            written.append(filename)
            lines += ["kind = mlp", f"path = {filename}", f"source = {agent.path.as_posix()}"]
            if agent.temperature > 0:
                lines.append(f"temperature = {agent.temperature:g}")
            for role, picks in given.items():
                source, score = picks[trained.index(index)]
                spec = ROLES[role]
                filename = f"{slug(name)}-{spec.suffix}.kmlp"
                shutil.copyfile(source, staging / filename)
                written.append(filename)
                lines += [f"{spec.key} = {filename}", f"{spec.suffix}_source = {source.as_posix()}",
                          f"solo_score = {score:.1f}" if role == "solo" else f"{spec.suffix}_wins = {score:.3f}"]
        lines.append(f"ruleset_hash = {ruleset_hash:#018x}")

    (staging / "ladder.txt").write_text("\n".join(lines) + "\n")
    return written


SOLO_KEYS = ("solo_path", "solo_source", "solo_score")
SOLO_NOTE = "# Solo policies"


def add_solo(out: pathlib.Path, picks: list[tuple[pathlib.Path, float]], note: str) -> pathlib.Path:
    """The ladder in ``out`` with each trained tier, weakest first, given one of ``picks`` (weakest first) as
    its solo policy, and nothing else of it changed. As write_ladder does, the policies are copied in beside
    it before the ladder names them, and solo policies it no longer names go."""
    ladder = out / "ladder.txt"
    head, *sections = ladder.read_text().split("\n[tier]\n")
    old = {tier["solo_path"] for tier in read_ladder(ladder).values() if "solo_path" in tier}
    trained = sorted((index for index, section in enumerate(sections) if "\nkind = mlp\n" in f"\n{section}"),
                     key=lambda index: float(re.search(r"(?m)^elo = (\S+)$", sections[index])[1]))
    if not trained:
        raise SystemExit(f"{ladder} has no trained tiers to give solo policies to")
    written = []
    with tempfile.TemporaryDirectory(prefix=".ladder-", dir=out) as staging_name:
        staging = pathlib.Path(staging_name)
        for index, (source, score) in zip(trained, picks):
            name = re.search(r"(?m)^name = (.+)$", sections[index])[1].strip()
            filename = f"{slug(name)}-solo.kmlp"
            shutil.copyfile(source, staging / filename)
            written.append(filename)
            lines = [line for line in sections[index].rstrip("\n").split("\n")
                     if not line.startswith(SOLO_KEYS)]
            last = max(i for i, line in enumerate(lines) if line.startswith("ruleset_hash"))
            lines[last:last] = [f"solo_path = {filename}", f"solo_source = {source.as_posix()}",
                                f"solo_score = {score:.1f}"]
            sections[index] = "\n".join(lines) + ("\n" if index < len(sections) - 1 else "")
        header = head.split("\n")
        # The note an earlier --solo left, a "#" line and then its own, gives way to this one.
        if (start := next((i for i, line in enumerate(header) if line.startswith(SOLO_NOTE)), None)) is not None:
            end = next((i for i in range(start + 1, len(header)) if header[i] == "#" or not header[i].startswith("#")),
                       len(header))
            del header[start - 1 if start > 0 and header[start - 1] == "#" else start:end]
        comments = next((i for i, line in enumerate(header) if not line.startswith("#")), len(header))
        header[comments:comments] = ["#", *(f"# {line}" for line in note.splitlines())]
        (staging / "ladder.txt").write_text("\n[tier]\n".join(["\n".join(header), *sections]).rstrip("\n") + "\n")
        for filename in written:
            os.replace(staging / filename, out / filename)
        os.replace(staging / "ladder.txt", ladder)
    for filename in old - set(written):
        if pathlib.Path(filename).name == filename:
            (out / filename).unlink(missing_ok=True)
    return ladder


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("run", type=pathlib.Path, nargs="?", default=None,
                        help="duel training run directory holding policy-*.kmlp exports")
    parser.add_argument("--scripted-only", action="store_true",
                        help="rate the scripted bot's skills alone, for a ruleset no policy was trained under")
    parser.add_argument("--trained", type=int, default=4, help="trained tiers above the scripted ones")
    parser.add_argument("--names", type=str, nargs="+", default=None, help="tier names, weakest first")
    # The skill knob is far from linear in Elo, so it is sampled finely.
    parser.add_argument("--skills", type=float, nargs="+", default=[0.0, 0.3, 0.6, 0.9, 1.0])
    parser.add_argument("--anchor-skill", type=float, default=0.6, help="scripted skill pinned at 1500")
    parser.add_argument("--temperatures", type=float, nargs="*", default=[],
                        help="also rate the final policy sampled at these temperatures")
    parser.add_argument("--max-checkpoints", type=int, default=10)
    parser.add_argument("--episodes", type=int, default=60, help="matches per pairing, split across seats")
    parser.add_argument("--full", action="store_true", help="play every pairing instead of the gauntlet")
    parser.add_argument("--out", type=pathlib.Path, default=None, help="where the ladder goes; the checkout's bots/")
    parser.add_argument("--config", type=str, nargs="+", default=["duel"],
                        help="duel rulesets or suites; the ladder records the first one's hash")
    parser.add_argument("--seed", type=int, default=1)
    for role, spec in ROLES.items():
        parser.add_argument(f"--{role}", type=pathlib.Path, nargs="*", default=[],
                            help=f"runs or .kmlp files for the {role} role, measured on the {spec.suite} suite")
    parser.add_argument("--role-games", type=int, default=20, help="games per ruleset measuring a role's candidates")
    parser.add_argument("--solo-games", type=int, default=32,
                        help="games of each course measuring a solo candidate's solo score")
    args = parser.parse_args(argv)
    command = " ".join(sys.argv[1:] if argv is None else argv)

    if args.anchor_skill not in args.skills:
        args.skills = sorted({*args.skills, args.anchor_skill})
    if args.run is None and not args.scripted_only and args.solo:
        return main_solo(args, command)
    if args.run is None and not args.scripted_only:
        parser.error("name a training run, pass --scripted-only, or add solo policies to the ladder there is "
                     "with --solo")
    checkpoints = [] if args.scripted_only else pick_checkpoints(args.run, args.max_checkpoints)
    if not checkpoints and not args.scripted_only:
        parser.error(f"no policy-*.kmlp exports in {args.run}")

    agents: list[Agent] = [ScriptedAgent(skill, args.seed) for skill in args.skills]
    scripted = list(range(len(agents)))
    agents += [KmlpAgent(path, seed=args.seed) for path in checkpoints]
    policies = list(range(len(scripted), len(agents)))
    agents += [KmlpAgent(checkpoints[-1], temperature, args.seed) for temperature in args.temperatures if checkpoints]
    variants = list(range(len(scripted) + len(policies), len(agents)))

    configs = load_configs(args.config)
    schedule = None if args.full else gauntlet(scripted, policies, variants)
    total = len(schedule) if schedule is not None else len(agents) * (len(agents) - 1) // 2
    print(f"rating {len(agents)} competitors over {total} pairings, {args.episodes} games each, "
          f"on {len(configs)} rulesets")
    ratings = rate(agents, configs, args.episodes, args.seed, args.skills.index(args.anchor_skill), schedule)

    print(f"\n{'elo':<8}competitor")
    for index in sorted(range(len(agents)), key=lambda i: ratings[i]):
        print(f"{ratings[index]:<8.0f}{agents[index].label}")

    names = args.names or DEFAULT_NAMES
    picks = choose_tiers(ratings, scripted, policies + variants, args.trained)
    tiers = [(names[i] if i < len(names) else f"Tier {i + 1}", ratings[index], agents[index])
             for i, index in enumerate(picks)]

    roles = {}
    for role in ROLES:
        candidates = [path for given in getattr(args, role) for path in pick_checkpoints(given, args.max_checkpoints)]
        if candidates:
            roles[role] = measure_role(role, candidates, args.solo_games if role == "solo" else args.role_games,
                                       args.seed)
    if "solo" in roles:
        trained = sum(isinstance(agent, KmlpAgent) for _, _, agent in tiers)
        roles["solo"] = solo_picks(roles["solo"], solo_score(f"scripted:{max(args.skills):g}", args.solo_games),
                                   trained)

    header = (
        "Bot difficulty ladder for the client, generated by\n"
        f"python -m keyumi.training.build_ladder {command}\n"
        f"on {datetime.date.today().isoformat()}: {args.episodes} games per pairing, Elo anchored with\n"
        f"the scripted bot at skill {args.anchor_skill:g} fixed at 1500.\n"
        "\n"
        "Rebuild after any ruleset change; the client marks tiers rated under a\n"
        "different ruleset as stale."
    )
    path = write_ladder(args.out if args.out is not None else paths.bots_dir(), tiers, configs[0].hash(), header,
                        roles)

    print(f"\nwrote {path} with {len(tiers)} tiers:")
    for name, rating, agent in tiers:
        print(f"  {name:<12} elo {rating:<6.0f} {agent.label}")
    return 0


def main_solo(args: argparse.Namespace, command: str) -> int:
    """--solo with no run: the ladder there is, each trained tier given a solo policy, nothing re-rated."""
    out = args.out if args.out is not None else paths.bots_dir()
    if not (out / "ladder.txt").is_file():
        raise SystemExit(f"no ladder in {out} to add solo policies to; build one first")
    candidates = [path for given in args.solo for path in pick_checkpoints(given, args.max_checkpoints)]
    print(f"measuring the scripted bot at {max(args.skills):g} and {len(candidates)} solo candidates, "
          f"{args.solo_games} games of each course", flush=True)
    floor = solo_score(f"scripted:{max(args.skills):g}", args.solo_games)
    measured = measure_role("solo", candidates, args.solo_games, args.seed)
    trained = sum(tier.get("kind") == "mlp" for tier in read_ladder(out / "ladder.txt").values())
    picks = solo_picks(measured, floor, trained)
    note = (f"{SOLO_NOTE.removeprefix('# ')}, the bot alone against monsters, added by\n"
            f"python -m keyumi.training.build_ladder {command}\n"
            f"on {datetime.date.today().isoformat()}: evenly spaced in solo score from the scripted bot's "
            f"({floor:.1f}) up to the best,\n{args.solo_games} games of each course from the judge's seed A.")
    path = add_solo(out, picks, note)
    print(f"\nwrote {path}: the scripted floor {floor:.1f}, then")
    for source, score in picks:
        print(f"  {score:6.1f}  {source}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
