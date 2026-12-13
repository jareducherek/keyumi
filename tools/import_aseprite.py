"""Turn an Aseprite export into a sheet and a section of assets/sprites.txt.

    python tools/import_aseprite.py art/grunt.json --name grunt
    python tools/import_aseprite.py art/grunt.aseprite --name grunt --watch

Draw each animation as a tag. A tag named after an animation (`idle`, `run`,
`claw`) is that animation facing east, or every way for a sheet with one
facing; `idle_N`, `idle_SW` and so on give the other facings. Which suffixes
appear decides the facings: only E and W makes two, the four compass points
make four, anything diagonal makes eight, and if no left-facing direction
(W, NW, SW) appears the sheet is mirrored and those are drawn flipped.
Every facing of an animation needs the same number of frames.

Frame timing comes from the frames' durations, for the animations that loop
on a clock. Options the game reads that Aseprite has no field for go in the
tag's user data, as `phases=2,1,2 loop=0 fps=10`; options set by hand in
sprites.txt survive a re-import when the tag does not set them.

Given a .json, it reads Aseprite's export (any sheet layout; trimmed frames are
put back in place):

    aseprite -b grunt.aseprite --sheet grunt.png --data grunt.json --format json-array --list-tags

Given a .aseprite, it runs that export itself, with the aseprite command on
PATH or named by $ASEPRITE. --watch then exports and imports again every time
the file is saved, and the running client picks the new sheet up a moment
later.

The sheet is written to assets/sprites/NAME.png, and NAME's section in
assets/sprites.txt is replaced, or added at the end. Keys this tool does not
manage (size, anchor, tint) are kept from the old section.

Needs Pillow.
"""

from __future__ import annotations

import argparse
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass, field

from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parents[1]
FACINGS = ["E", "NE", "N", "NW", "W", "SW", "S", "SE"]
LEFT = {"NW", "W", "SW"}
MANAGED = {"sheet", "frame", "facings", "mirror", "anim"}


class ImportError_(Exception):
    """A problem with the export that the artist has to fix."""


@dataclass
class Frame:
    image: Image.Image
    duration: int  # milliseconds


@dataclass
class Anim:
    name: str
    facings: dict[str, list[Frame]] = field(default_factory=dict)
    options: dict[str, str] = field(default_factory=dict)


def split_tag(tag: str) -> tuple[str, str | None]:
    """`run_NE` -> ("run", "NE"); `run` -> ("run", None)."""
    match = re.fullmatch(r"(.+?)[ _\-]([A-Za-z]{1,2})", tag.strip())
    if match and match.group(2).upper() in FACINGS:
        return match.group(1), match.group(2).upper()
    return tag.strip(), None


def parse_options(text: str) -> dict[str, str]:
    options = {}
    for token in (text or "").split():
        if "=" in token:
            key, value = token.split("=", 1)
            if key in ("phases", "loop", "fps"):
                options[key] = value
    return options


def load_export(json_path: pathlib.Path) -> list[Anim]:
    data = json.loads(json_path.read_text())
    meta = data.get("meta", {})
    image_name = meta.get("image")
    if not image_name:
        raise ImportError_(f"{json_path} has no meta.image; export it with --sheet")
    sheet = Image.open(json_path.parent / image_name).convert("RGBA")

    entries = data.get("frames", [])
    if isinstance(entries, dict):
        entries = list(entries.values())
    frames = []
    for entry in entries:
        rect = entry["frame"]
        size = entry.get("sourceSize", {"w": rect["w"], "h": rect["h"]})
        offset = entry.get("spriteSourceSize", {"x": 0, "y": 0})
        cell = Image.new("RGBA", (size["w"], size["h"]), (0, 0, 0, 0))
        region = sheet.crop((rect["x"], rect["y"], rect["x"] + rect["w"], rect["y"] + rect["h"]))
        if entry.get("rotated"):
            region = region.transpose(Image.Transpose.ROTATE_90)
        cell.paste(region, (offset["x"], offset["y"]))
        frames.append(Frame(cell, int(entry.get("duration", 100))))

    tags = meta.get("frameTags", [])
    if not tags:
        raise ImportError_(f"{json_path} has no tags; tag each animation in Aseprite and export with --list-tags")

    anims: dict[str, Anim] = {}
    for tag in tags:
        name, facing = split_tag(tag["name"])
        run = frames[tag["from"] : tag["to"] + 1]
        direction = tag.get("direction", "forward")
        if direction == "reverse":
            run = run[::-1]
        elif direction == "pingpong" and len(run) > 2:
            run = run + run[-2:0:-1]
        anim = anims.setdefault(name, Anim(name))
        key = facing or "E"
        if key in anim.facings:
            raise ImportError_(f"tag {tag['name']}: {name} facing {key} is tagged twice")
        anim.facings[key] = run
        anim.options.update(parse_options(tag.get("data", "")))
    return list(anims.values())


def layout_of(anims: list[Anim], facings: int | None, mirror: bool | None) -> tuple[int, bool, list[str]]:
    """How many facings, whether mirrored, and the stored facings in row order."""
    used = {facing for anim in anims for facing in anim.facings}
    if facings is None:
        if used <= {"E"}:
            facings = 1
        elif used <= {"E", "W"}:
            facings = 2
        elif used <= {"E", "N", "W", "S"}:
            facings = 4
        else:
            facings = 8
    if mirror is None:
        mirror = facings > 1 and not (used & LEFT)
    step = 8 // facings
    directions = [FACINGS[i * step] for i in range(facings)]
    stored = [d for d in directions if not (mirror and d in LEFT)]
    for anim in anims:
        missing = [d for d in stored if d not in anim.facings]
        if missing and not (facings == 1 and "E" in anim.facings):
            raise ImportError_(f"{anim.name} has no frames facing {', '.join(missing)}")
        extra = sorted(set(anim.facings) - set(stored))
        if extra:
            raise ImportError_(f"{anim.name} is tagged facing {', '.join(extra)}, which a {facings}-facing"
                               f"{' mirrored' if mirror else ''} sheet does not store")
        counts = {len(anim.facings[d]) for d in stored}
        if len(counts) > 1:
            raise ImportError_(f"{anim.name}'s facings have different frame counts: {sorted(counts)}")
    return facings, mirror, stored


def read_sections(text: str) -> list[tuple[str | None, list[str]]]:
    """sprites.txt as (section name, lines) blocks, the header block first."""
    blocks: list[tuple[str | None, list[str]]] = [(None, [])]
    for line in text.splitlines():
        match = re.fullmatch(r"\s*\[([^\]]+)\]\s*(#.*)?", line)
        if match:
            blocks.append((match.group(1).strip(), [line]))
        else:
            blocks[-1][1].append(line)
    return blocks


def old_options(lines: list[str]) -> tuple[list[str], dict[str, dict[str, str]]]:
    """The unmanaged lines of a section, and each anim's options."""
    kept, anims = [], {}
    for line in lines[1:]:
        content = line.split("#", 1)[0].strip()
        key = content.split("=", 1)[0].strip() if "=" in content else ""
        if key == "anim":
            words = content.split("=", 1)[1].split()
            if words:
                anims[words[0]] = {k: v for k, v in (w.split("=", 1) for w in words[1:] if "=" in w)
                                   if k in ("phases", "loop", "fps")}
        elif key not in MANAGED:
            kept.append(line)
    while kept and not kept[-1].strip():
        kept.pop()
    return kept, anims


def import_export(json_path: pathlib.Path, name: str, assets: pathlib.Path, facings: int | None = None,
                  mirror: bool | None = None, extra: dict[str, str] | None = None) -> str:
    anims = load_export(json_path)
    facings, mirror, stored = layout_of(anims, facings, mirror)

    width = max(frame.image.width for anim in anims for run in anim.facings.values() for frame in run)
    height = max(frame.image.height for anim in anims for run in anim.facings.values() for frame in run)
    columns = max(len(anim.facings[stored[0]]) for anim in anims)
    rows = len(anims) * len(stored)
    sheet = Image.new("RGBA", (columns * width, rows * height), (0, 0, 0, 0))

    manifest = assets / "sprites.txt"
    blocks = read_sections(manifest.read_text()) if manifest.exists() else [(None, [])]
    previous = next((lines for section, lines in blocks if section == name), None)
    kept, previous_anims = old_options(previous) if previous else ([], {})
    for key, value in (extra or {}).items():
        kept = [line for line in kept if line.split("=", 1)[0].strip() != key] + [f"{key} = {value}"]

    anim_lines = []
    for index, anim in enumerate(anims):
        row = index * len(stored)
        for offset, facing in enumerate(stored):
            for column, frame in enumerate(anim.facings[facing]):
                # Each frame sits centered in its cell, as Aseprite's canvas does.
                x = column * width + (width - frame.image.width) // 2
                y = (row + offset) * height + (height - frame.image.height) // 2
                sheet.paste(frame.image, (x, y))
        run = anim.facings[stored[0]]
        options = dict(previous_anims.get(anim.name, {}))
        mean = sum(frame.duration for frame in run) / len(run)
        options.setdefault("fps", f"{1000.0 / max(mean, 1.0):.4g}")
        options.update(anim.options)
        line = f"anim = {anim.name} row={row} frames={len(run)}"
        for key in ("fps", "loop", "phases"):
            if key in options:
                line += f" {key}={options[key]}"
        anim_lines.append(line)

    sheet_relative = f"sprites/{name.replace(' ', '_')}.png"
    (assets / "sprites").mkdir(parents=True, exist_ok=True)
    sheet.save(assets / sheet_relative)

    section = [f"[{name}]", f"sheet = {sheet_relative}", f"frame = {width} {height}", f"facings = {facings}"]
    if mirror:
        section.append("mirror = 1")
    section += [line for line in kept if line.strip()] + anim_lines

    replaced = False
    out: list[str] = []
    for section_name, lines in blocks:
        if section_name == name:
            out += section + [""]
            replaced = True
        else:
            out += lines
    if not replaced:
        while out and not out[-1].strip():
            out.pop()
        out += [""] + section + [""]
    manifest.write_text("\n".join(out).rstrip("\n") + "\n")

    summary = f"[{name}] {len(anims)} animations, {facings} facings{' mirrored' if mirror else ''}, " \
              f"{width}x{height} frames -> {sheet_relative}"
    return summary


def export_aseprite(source: pathlib.Path, workdir: pathlib.Path) -> pathlib.Path:
    command = os.environ.get("ASEPRITE") or shutil.which("aseprite")
    if not command:
        raise ImportError_("no aseprite command: put it on PATH or set $ASEPRITE, or export a .json yourself")
    sheet = workdir / f"{source.stem}.png"
    data = workdir / f"{source.stem}.json"
    subprocess.run([command, "-b", str(source), "--sheet", str(sheet), "--data", str(data), "--format", "json-array",
                    "--list-tags"], check=True, capture_output=True)
    return data


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("source", type=pathlib.Path, help="an Aseprite .json export, or a .aseprite file")
    parser.add_argument("--name", required=True, help="the section: player, player 2, or a monster kind")
    parser.add_argument("--assets", type=pathlib.Path, default=ROOT / "assets")
    parser.add_argument("--facings", type=int, choices=[1, 2, 4, 8], help="instead of guessing from the tags")
    parser.add_argument("--mirror", type=int, choices=[0, 1], help="instead of guessing from the tags")
    parser.add_argument("--size", help="world units a frame's width covers")
    parser.add_argument("--anchor", nargs=2, metavar=("X", "Y"), help="the body's center in a frame, 0 to 1")
    parser.add_argument("--tint", type=int, choices=[0, 1])
    parser.add_argument("--watch", action="store_true", help="import again whenever the source is saved")
    args = parser.parse_args()

    extra = {}
    if args.size:
        extra["size"] = args.size
    if args.anchor:
        extra["anchor"] = " ".join(args.anchor)
    if args.tint is not None:
        extra["tint"] = str(args.tint)
    mirror = None if args.mirror is None else bool(args.mirror)

    def run_once() -> None:
        if args.source.suffix == ".aseprite":
            with tempfile.TemporaryDirectory() as workdir:
                data = export_aseprite(args.source, pathlib.Path(workdir))
                print(import_export(data, args.name, args.assets, args.facings, mirror, extra), flush=True)
        else:
            print(import_export(args.source, args.name, args.assets, args.facings, mirror, extra), flush=True)

    if not args.watch:
        try:
            run_once()
        except (ImportError_, subprocess.CalledProcessError) as error:
            print(f"error: {error}", file=sys.stderr)
            return 1
        return 0

    print(f"watching {args.source}; Ctrl-C to stop", flush=True)
    seen = None
    while True:
        try:
            stamp = args.source.stat().st_mtime_ns
            if stamp != seen:
                seen = stamp
                run_once()
        except (ImportError_, subprocess.CalledProcessError, OSError) as error:
            print(f"error: {error}", file=sys.stderr, flush=True)
        except KeyboardInterrupt:
            return 0
        try:
            time.sleep(0.5)
        except KeyboardInterrupt:
            return 0


if __name__ == "__main__":
    raise SystemExit(main())
