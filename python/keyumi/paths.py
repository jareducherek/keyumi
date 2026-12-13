"""Where the repository's files are, found one way for every tool.

The rulesets (config/), the shipped bots (bots/), training runs (runs/) and
the built client (build/) all sit under the repository root, which is, in
order:

1. ``KEYUMI_ROOT``, when it is set;
2. the checkout this package was imported from, as an editable install or
   ``PYTHONPATH=python`` gives;
3. the working directory, or the nearest folder above it, holding a
   ``config/ruleset.toml``, for a package installed somewhere else.

So a tool started from any directory reads and writes the same files. A path
given on a command line is still taken from the working directory, as usual.
"""

from __future__ import annotations

import functools
import os
import pathlib

ENV = "KEYUMI_ROOT"
_MARKER = pathlib.Path("config") / "ruleset.toml"


class RootNotFound(FileNotFoundError):
    """No Keyumi checkout to read from."""


def _is_root(path: pathlib.Path) -> bool:
    return (path / _MARKER).is_file()


@functools.cache
def find_root() -> pathlib.Path | None:
    """The repository root, or None when there is no checkout to be found.

    A ``KEYUMI_ROOT`` that names no checkout is an error rather than a reason
    to look elsewhere.
    """
    override = os.environ.get(ENV)
    if override:
        path = pathlib.Path(override).expanduser().resolve()
        if not _is_root(path):
            raise RootNotFound(f"{ENV}={override} is not a Keyumi checkout: it has no {_MARKER}")
        return path
    package_checkout = pathlib.Path(__file__).resolve().parents[2]
    if _is_root(package_checkout):
        return package_checkout
    here = pathlib.Path.cwd().resolve()
    return next((folder for folder in (here, *here.parents) if _is_root(folder)), None)


def root() -> pathlib.Path:
    """The repository root; raises RootNotFound when there is none."""
    found = find_root()
    if found is None:
        raise RootNotFound(f"no Keyumi checkout here or above, and this package is not in one; set {ENV} to one")
    return found


def config_dir() -> pathlib.Path:
    return root() / "config"


def bots_dir() -> pathlib.Path:
    return root() / "bots"


def runs_dir() -> pathlib.Path:
    return root() / "runs"


def client() -> pathlib.Path:
    """The client a default build makes, for the tools that play replays in it."""
    return root() / "build" / "keyumi_client"
