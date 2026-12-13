"""What the training tools share: naming seats, picking a run's checkpoints,
writing TOML strings, and the error for a name that names nothing.

Seats on every command line are the game's own P1 to P8, counted from 1;
inside Python a seat is its index, from 0.
"""

from __future__ import annotations

import argparse
import pathlib
import re
from collections.abc import Sequence
from typing import TypeVar

from keyumi._core import MAX_PLAYERS

T = TypeVar("T")

# A run's exported snapshots, policy-STEPS.kmlp.
CHECKPOINT = re.compile(r"policy-(\d+)\.kmlp$")


class SpecError(ValueError):
    """Something named on a command line, a bot or a mode, that is not there.

    Library code raises it; the tools' main() turns it into an error message.
    """


class BotSpecError(SpecError):
    """A bot named (scripted:SKILL, PATH.kmlp, ladder:TIER[:ROLE]) that cannot be played."""


def seat_arg(text: str) -> int:
    """A seat as a command line names it, P1 to P8 ("2" or "P2"), as its index from 0."""
    digits = text.strip().removeprefix("P").removeprefix("p")
    try:
        number = int(digits)
    except ValueError:
        raise argparse.ArgumentTypeError(f"not a seat: {text!r}; seats are P1 to P{MAX_PLAYERS}, given as 1 to "
                                         f"{MAX_PLAYERS}") from None
    if number == 0:
        raise argparse.ArgumentTypeError(f"seats are counted from 1, as P1 to P{MAX_PLAYERS}: there is no seat 0")
    if not 1 <= number <= MAX_PLAYERS:
        raise argparse.ArgumentTypeError(f"no seat {number}: seats are P1 to P{MAX_PLAYERS}")
    return number - 1


def seat_name(index: int) -> str:
    """The seat at ``index`` as the game names it: P1 for 0."""
    return f"P{index + 1}"


def checkpoint_step(path: pathlib.Path) -> int | None:
    """The step count in a policy-STEPS.kmlp name, or None for any other file."""
    match = CHECKPOINT.fullmatch(path.name)
    return int(match.group(1)) if match else None


def checkpoints(run: pathlib.Path) -> list[tuple[int, pathlib.Path]]:
    """A run's exported snapshots, by step count."""
    found = [(step, path) for path in run.glob("policy-*.kmlp") if (step := checkpoint_step(path)) is not None]
    return sorted(found)


def evenly_spaced(count: int, picks: int) -> list[int]:
    """``picks`` indices into ``count`` items, evenly spaced from the first to the last, repeating when too few."""
    if count == 0 or picks <= 0:
        return []
    if picks == 1:
        return [count - 1]
    return [round(i * (count - 1) / (picks - 1)) for i in range(picks)]


def spread(items: Sequence[T], limit: int | None) -> list[T]:
    """At most ``limit`` of ``items``, evenly spaced from the first to the last."""
    if limit is None or len(items) <= limit:
        return list(items)
    return [items[index] for index in evenly_spaced(len(items), limit)]


_ESCAPES = {'"': '\\"', "\\": "\\\\", "\b": "\\b", "\t": "\\t", "\n": "\\n", "\f": "\\f", "\r": "\\r"}


def toml_string(text: str) -> str:
    """``text`` as a TOML basic string, quotes and backslashes (a Windows path) and control characters escaped."""
    out = []
    for char in text:
        if char in _ESCAPES:
            out.append(_ESCAPES[char])
        elif ord(char) < 0x20 or ord(char) == 0x7F:
            out.append(f"\\u{ord(char):04x}")
        else:
            out.append(char)
    return '"' + "".join(out) + '"'
