"""Watch a bot's trial runs back to back, one map after another.

    python tools/watch_trials.py                          # the shipped speedrunner's best runs
    python tools/watch_trials.py scripted-bot steady-bot   # several bots, each map in turn
    python tools/watch_trials.py NAME --dir /tmp/runs      # runs kept by keyumi.training.trials --replays

Plays DIR/<map>/<name>.kreplay for every map that has one, in the client,
each to the end of its run and --linger seconds past it. Close a window to
skip ahead; Ctrl-C stops.
"""

from __future__ import annotations

import argparse
import pathlib
import subprocess
import sys

from keyumi import paths
from keyumi._core import TICK_RATE, replay_outcome


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("names", nargs="*", default=["speedrunner"],
                        help="replay names, as trials --replays saves them")
    parser.add_argument("--dir", type=pathlib.Path, default=None, help="the runs; the checkout's bots/best-runs")
    parser.add_argument("--maps", nargs="+", default=None, help="only these maps, in this order")
    parser.add_argument("--linger", type=float, default=0.5, help="seconds to stay on a run once it ends")
    parser.add_argument("--client", type=pathlib.Path, default=None, help="the client; the checkout's build's")
    args = parser.parse_args()
    args.dir = args.dir if args.dir is not None else paths.bots_dir() / "best-runs"
    args.client = args.client if args.client is not None else paths.client()

    maps = args.maps or sorted(path.name for path in args.dir.iterdir() if path.is_dir())
    plays = [(name, args.dir / stage / f"{name}.kreplay") for stage in maps for name in args.names]
    plays = [(name, path) for name, path in plays if path.exists()]
    if not plays:
        print(f"no replays named {', '.join(args.names)} under {args.dir}", file=sys.stderr)
        return 1

    for index, (name, path) in enumerate(plays, 1):
        outcome = replay_outcome(str(path))
        result = f"{outcome['ticks'] / TICK_RATE:.2f}s" if outcome["cleared"] else "missed"
        print(f"[{index}/{len(plays)}] {path.parent.name:12s} {name:14s} {result}", flush=True)
        try:
            subprocess.run([str(args.client), "--replay", str(path.resolve()), "--quit-at-end", str(args.linger)],
                           cwd=paths.root(), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
        except KeyboardInterrupt:
            return 130
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
