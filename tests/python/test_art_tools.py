"""The Aseprite importer."""

from __future__ import annotations

import importlib.util
import json
import pathlib
import sys

import pytest

PIL = pytest.importorskip("PIL")
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parents[2]


def load_tool(name: str):
    spec = importlib.util.spec_from_file_location(name, ROOT / "tools" / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module  # dataclasses look their module up here
    spec.loader.exec_module(module)
    return module


importer = load_tool("import_aseprite")

CELL = 16


def color_of(index: int) -> tuple[int, int, int, int]:
    return (index * 7 % 256, index * 13 % 256, 200, 255)


def write_export(directory: pathlib.Path, tags: list[tuple[str, int, str]], trim: bool = False) -> pathlib.Path:
    """An Aseprite json-array export with one solid-colored frame per index."""
    total = sum(count for _, count, _ in tags)
    strip = Image.new("RGBA", (CELL * total, CELL), (0, 0, 0, 0))
    frames, meta_tags, index = [], [], 0
    for name, count, data in tags:
        meta_tags.append({"name": name, "from": index, "to": index + count - 1, "direction": "forward", "data": data})
        for _ in range(count):
            strip.paste(Image.new("RGBA", (CELL, CELL), color_of(index)), (index * CELL, 0))
            entry = {"frame": {"x": index * CELL, "y": 0, "w": CELL, "h": CELL}, "duration": 125}
            if trim:
                # Trimmed to the top-left 8x8, which belongs 4 pixels in.
                entry = {"frame": {"x": index * CELL, "y": 0, "w": 8, "h": 8}, "duration": 125,
                         "spriteSourceSize": {"x": 4, "y": 4, "w": 8, "h": 8}, "sourceSize": {"w": CELL, "h": CELL}}
            frames.append(entry)
            index += 1
    strip.save(directory / "art.png")
    path = directory / "art.json"
    path.write_text(json.dumps({"frames": frames, "meta": {"image": "art.png", "frameTags": meta_tags}}))
    return path


def test_a_mirrored_eight_facing_export(tmp_path):
    tags = [(f"idle_{facing}", 2, "") for facing in ("E", "NE", "N", "S", "SE")]
    tags += [(f"claw {facing}", 3, "phases=1,1,1") for facing in ("E", "NE", "N", "S", "SE")]
    export = write_export(tmp_path, tags)
    assets = tmp_path / "assets"
    assets.mkdir()
    (assets / "sprites.txt").write_text("arrow_length = 1.0\n\n[grunt]\nsize = 1.7\ntint = 1\n"
                                        "anim = old row=0 frames=1\n\n[bat]\nsize = 1.0\n")

    summary = importer.import_export(export, "grunt", assets)
    assert "8 facings mirrored" in summary

    text = (assets / "sprites.txt").read_text()
    grunt = text.split("[grunt]")[1].split("[bat]")[0]
    assert "facings = 8" in grunt and "mirror = 1" in grunt
    assert "size = 1.7" in grunt and "tint = 1" in grunt  # kept from the old section
    assert "anim = idle row=0 frames=2 fps=8" in grunt
    assert "anim = claw row=5 frames=3 fps=8 phases=1,1,1" in grunt
    assert "old" not in grunt
    assert "[bat]\nsize = 1.0" in text  # other sections untouched
    assert text.startswith("arrow_length = 1.0")

    sheet = Image.open(assets / "sprites" / "grunt.png")
    assert sheet.size == (3 * CELL, 10 * CELL)
    # claw facing N (third stored row of claw), second frame: tag 7, frame 1.
    index = 2 * 5 + 2 * 3 + 1
    assert sheet.getpixel((1 * CELL + 5, (5 + 2) * CELL + 5)) == color_of(index)


def test_hand_set_options_survive_a_reimport(tmp_path):
    export = write_export(tmp_path, [("swing", 4, ""), ("idle", 2, "")])
    assets = tmp_path / "assets"
    assets.mkdir()
    (assets / "sprites.txt").write_text("[player]\nanchor = 0.5 0.7\nanim = swing row=0 frames=4 phases=1,2,1\n")
    importer.import_export(export, "player", assets)
    text = (assets / "sprites.txt").read_text()
    assert "facings = 1" in text
    assert "anchor = 0.5 0.7" in text
    assert "anim = swing row=0 frames=4 fps=8 phases=1,2,1" in text
    assert "anim = idle row=1 frames=2" in text


def test_trimmed_frames_go_back_in_place(tmp_path):
    export = write_export(tmp_path, [("idle", 1, "")], trim=True)
    assets = tmp_path / "assets"
    assets.mkdir()
    importer.import_export(export, "bat", assets)
    sheet = Image.open(assets / "sprites" / "bat.png")
    assert sheet.size == (CELL, CELL)
    assert sheet.getpixel((5, 5)) == color_of(0)
    assert sheet.getpixel((1, 1))[3] == 0


def test_problems_are_reported_not_guessed(tmp_path):
    uneven = write_export(tmp_path, [("run_E", 4, ""), ("run_W", 3, "")])
    with pytest.raises(importer.ImportError_, match="different frame counts"):
        importer.import_export(uneven, "wolf", tmp_path)
    missing = write_export(tmp_path, [("run_E", 2, ""), ("run_N", 2, ""), ("run_S", 2, ""), ("idle_E", 1, "")])
    with pytest.raises(importer.ImportError_, match="idle has no frames facing"):
        importer.import_export(missing, "wolf", tmp_path)

