"""Shared fixtures, plus a readable failure when the extension is missing."""

from __future__ import annotations

import pytest

try:
    import keyumi._core  # noqa: F401
except ImportError as error:  # pragma: no cover - environment problem, not a test failure
    pytest.exit(
        "keyumi._core is not built. Set the project up first (docs/reference.md, Build & test):\n"
        "    uv sync --extra dev --extra train\n"
        "    uv run pytest\n"
        f"(import failed with: {error})",
        returncode=1,
    )
