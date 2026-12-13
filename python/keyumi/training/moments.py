"""Find the moments in replays worth watching: falls, kills, stomps, catches,
parries, dash-jumps, near misses, monsters stuck or whiffing, and waves.

    python -m keyumi.training.moments bots/best-runs                     # count every kind, by replay folder
    python -m keyumi.training.moments runs/x/evolution --kind stomp catch --watch
    python -m keyumi.training.moments DIR --kind death --seat 2 --by archer --list
    python -m keyumi.training.moments DIR --kind stuck whiff --by monster --watch

Every .kreplay under the paths given is re-simulated by the same scanner the
client's replay timeline uses (keyumi._core.scan_replay), and its moments are
kept if they pass the filters:

    --kind   death, hit, kill, stomp, catch, parry, dashjump, wave, stage,
             stuck, whiff, nearmiss (any of them; all by default)
    --seat   the player the moment is about, P1 to P8, counted from 1
    --by     a monster kind: the one that felled or hurt the player, was
             stomped, was killed, or was stuck or whiffed; "monster" for any

It prints how many of each kind there were in each folder, and with --list
every moment. It writes them to moments.toml and a playlist of them to
playlist.toml in --out (the checkout's runs/moments/ by default, so the
replay folders stay as they were), which `keyumi_client --playlist` plays
one after another; --watch opens it. --limit keeps at most that many clips,
spread evenly over what was found.
"""

from __future__ import annotations

import argparse
import os
import pathlib
import subprocess
import sys
from collections import Counter
from collections.abc import Iterable, Sequence
from dataclasses import dataclass

from keyumi import paths
from keyumi._core import TICK_RATE, scan_replay
from keyumi.training._common import seat_arg, spread, toml_string

KINDS = ("death", "hit", "kill", "stomp", "catch", "parry", "dashjump", "wave", "stage", "stuck", "whiff", "nearmiss")
# What a bot did well, and what went wrong, for the summaries.
SKILLS = ("stomp", "catch", "parry", "dashjump", "nearmiss")


@dataclass(frozen=True)
class Moment:
    replay: pathlib.Path
    round: int  # from 0
    tick: int
    kind: str
    seat: int   # from 0, or -1
    other: int  # a combatant id, or -1
    monster: str | None
    x: float
    y: float

    def label(self) -> str:
        seconds = self.tick / TICK_RATE
        parts = [self.kind, f"{int(seconds) // 60}:{seconds % 60:05.2f}"]
        if self.seat >= 0:
            parts.append(f"seat {self.seat + 1}")
        if self.kind == "wave":
            parts.append(f"wave {self.other + 1}")
        elif self.kind == "stage":
            parts.append(f"stage {self.other + 1}")
        elif self.kind in ("kill", "stuck", "whiff"):
            parts.append(self.monster or "?")
        elif self.kind == "stomp" and self.other >= 0:
            parts.append("on " + (self.monster or f"seat {self.other + 1}"))
        elif self.other >= 0:
            parts.append("by " + (self.monster or f"seat {self.other + 1}"))
        return "  ".join(parts)


def find_replays(paths: Iterable[pathlib.Path]) -> list[pathlib.Path]:
    """Every replay named or under a folder named, in a stable order."""
    found: list[pathlib.Path] = []
    for path in paths:
        if path.is_dir():
            found += sorted(path.rglob("*.kreplay"))
        elif path.suffix == ".kreplay" and path.exists():
            found.append(path)
    return found


def scan(replay: pathlib.Path) -> tuple[list[Moment], dict]:
    """The replay's moments and how its monster kinds fought; nothing for one that will not play."""
    try:
        result = scan_replay(str(replay))
    except ValueError as reason:
        print(f"  skipping {replay}: {reason}", file=sys.stderr)
        return [], {}
    moments = [Moment(replay, m["round"], m["tick"], m["kind"], m["seat"], m["other"], m["monster"], m["x"], m["y"])
               for m in result["moments"]]
    return moments, result["kinds"]


def keep(moment: Moment, kinds: Sequence[str] | None, seat: int | None, by: str | None) -> bool:
    """Whether a moment passes the filters: one of ``kinds``, about ``seat`` (from 0), by monster kind ``by``."""
    if kinds and moment.kind not in kinds:
        return False
    if seat is not None and moment.seat != seat:
        return False
    if by == "monster":
        return moment.monster is not None
    return by is None or moment.monster == by


def path_from(folder: pathlib.Path, file: pathlib.Path) -> str:
    """``file`` relative to ``folder`` when it is beside or under it, absolute otherwise."""
    relative = pathlib.Path(os.path.relpath(file.resolve(), folder.resolve()))
    return (relative if not relative.parts or relative.parts[0] != ".." else file.resolve()).as_posix()


def write_playlist(path: pathlib.Path, clips: Sequence[tuple[pathlib.Path, int, int, str]]) -> None:
    """Clips (replay, round from 0, tick, label) as a playlist the client plays, paths taken from its folder."""
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = ["# Moments to watch one after another: keyumi_client --playlist " + path.name,
             "# Written by python -m keyumi.training.moments or keyumi.training.evolution."]
    for replay, round_, tick, label in clips:
        shown = path_from(path.parent, replay)
        lines += ["", "[[clip]]", f"replay = {toml_string(shown)}", f"round = {round_ + 1}", f"tick = {tick}",
                  f"label = {toml_string(label)}"]
    path.write_text("\n".join(lines) + "\n")


def write_moments(path: pathlib.Path, moments: Sequence[Moment]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = ["# Every moment found, as python -m keyumi.training.moments kept them."]
    for moment in moments:
        shown = path_from(path.parent, moment.replay)
        lines += ["", "[[moment]]", f"replay = {toml_string(shown)}", f"round = {moment.round + 1}",
                  f"tick = {moment.tick}", f"kind = {toml_string(moment.kind)}", f"seat = {moment.seat + 1}",
                  f"other = {moment.other}", f"monster = {toml_string(moment.monster or '')}",
                  f"x = {moment.x:.2f}", f"y = {moment.y:.2f}"]
    path.write_text("\n".join(lines) + "\n")


def watch(playlist: pathlib.Path, client: pathlib.Path | None = None) -> int:
    """Plays a playlist in the client (the checkout's build's by default), closing it a moment after its last clip."""
    client = client if client is not None else paths.client()
    if not client.exists():
        print(f"no client at {client}; build it, or pass --client", file=sys.stderr)
        return 1
    try:
        return subprocess.run([str(client), "--playlist", str(playlist.resolve()), "--quit-at-end", "1"],
                              cwd=paths.root(), check=False).returncode
    except KeyboardInterrupt:
        return 130


def summarize(groups: dict[str, list[Moment]], kinds: Sequence[str]) -> None:
    """A table of how many of each kind each group has."""
    shown = [kind for kind in kinds if any(m.kind == kind for group in groups.values() for m in group)]
    if not shown:
        print("no moments")
        return
    width = max(10, *(len(name) for name in groups)) + 2
    print(f"{'':<{width}}" + "".join(f"{kind:>9}" for kind in shown))
    for name, group in groups.items():
        counts = Counter(m.kind for m in group)
        print(f"{name:<{width}}" + "".join(f"{counts.get(kind, 0):>9}" for kind in shown))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("paths", nargs="+", type=pathlib.Path, help="replays, or folders to search for them")
    parser.add_argument("--kind", nargs="+", choices=KINDS, default=None)
    parser.add_argument("--seat", type=seat_arg, default=None, help="the player it is about, P1 to P8 counted from 1")
    parser.add_argument("--by", default=None, help='a monster kind, or "monster" for any')
    parser.add_argument("--list", action="store_true", help="print every moment kept")
    parser.add_argument("--limit", type=int, default=None, help="at most this many clips in the playlist")
    parser.add_argument("--out", type=pathlib.Path, default=None,
                        help="where moments.toml and playlist.toml go; the checkout's runs/moments/ by default")
    parser.add_argument("--watch", action="store_true", help="play the moments in the client")
    parser.add_argument("--client", type=pathlib.Path, default=None, help="the client; the checkout's build's")
    args = parser.parse_args(argv)

    replays = find_replays(args.paths)
    if not replays:
        print(f"no replays under {', '.join(map(str, args.paths))}", file=sys.stderr)
        return 1
    kept: list[Moment] = []
    groups: dict[str, list[Moment]] = {}
    for replay in replays:
        moments, _ = scan(replay)
        moments = [m for m in moments if keep(m, args.kind, args.seat, args.by)]
        kept += moments
        groups.setdefault(replay.parent.name, []).extend(moments)
    summarize(groups, args.kind or KINDS)
    if args.list:
        for moment in kept:
            print(f"  {moment.replay}  round {moment.round + 1}  {moment.label()}")

    out = args.out if args.out is not None else paths.runs_dir() / "moments"
    write_moments(out / "moments.toml", kept)
    clips = [(m.replay, m.round, m.tick, m.label()) for m in spread(kept, args.limit)]
    if not clips:
        print("nothing to watch")
        return 0
    playlist = out / "playlist.toml"
    write_playlist(playlist, clips)
    print(f"\n{len(kept)} moments in {len(replays)} replays; wrote {out / 'moments.toml'} and {playlist}"
          f"\nwatch them with  build/keyumi_client --playlist {playlist}")
    return watch(playlist, args.client) if args.watch else 0


if __name__ == "__main__":
    raise SystemExit(main())
