"""Draw the game's sprite sheets: the player's outfits, every monster, arrows,
pickups, the blocks, ledges, and back layer for each map theme, the effects,
the logo, and the pixel font.

    python tools/gen_sprites.py                # write everything under assets/
    python tools/gen_sprites.py --only grunt   # redraw one sheet (or arrows,
                                               # pickups, tiles, fx, logo, font)
    python tools/gen_sprites.py --preview      # also write every frame of every
                                               # sheet to /tmp/keyumi_sprites/
    python tools/gen_sprites.py --check        # write nothing; fail unless what
                                               # is under assets/ is what this
                                               # draws (ctest: generated_sprites)

Everything is pixel art drawn by code, so a change of palette or proportion is
a change here and a rerun. Nothing is random but the seeded Rng, so two runs
write the same bytes. The rules (also at the top of assets/sprites.txt):

  * One palette, Endesga 32, for every figure; tiles and back layers mix
    darker steps of it for depth.
  * 14 art pixels to a world unit, for figures, tiles, arrows, and effects
    alike: TowerFall's scale, a player about 14 pixels tall in an arena
    about 340 by 220. The client draws at whole multiples of it with
    `filter = nearest` and letterboxes the rest, so every pixel stays square.
  * Side-on views. A figure faces right on its sheet and the client mirrors
    it to face left. Sheets store five aims (E NE N S SE, `facings = 8` with
    `mirror = 1`), and only the arms and what they hold turn with the aim:
    the body stays side-on. An animation in which nothing aims (a monster's
    idle, a fall, a death) stores the one row, `facings=2`.
  * Light comes from the top left: every shape is lit on that side and
    shaded on the other, in three steps of its ramp.
  * Every figure gets a one-pixel outline in the darkest colour, drawn after
    it is posed, so a figure turned or squashed keeps an unbroken edge.
  * A frame's anchor is the body's center; feet rest on the hitbox's bottom,
    so a figure stands on what the simulation stands it on.
  * The player comes in five outfits with five silhouettes (a pointed hood,
    a wide brim, a horned helm, a long scarf, a feathered cap), so seats
    differ in shape as well as colour. The cloth is light greys on the main
    sheet, which the client tints with the seat's colour; skin, wood, steel,
    and outlines are on a detail sheet drawn over it untinted, and the arrow
    on the string is a third, drawn only while the quiver holds one. A
    rival wears the same outfit with a mask over its face.
  * The player's swing puts the wind-up on its first two frames, the blow on
    the third, and the recovery on the last two (`phases=2,1,2`); a monster's
    ability has three frames of wind-up that build, the blow, and three of
    recovery that settle (`phases=3,1,3`). Since every hit kills, a wind-up
    has to read at a glance.
  * Every monster that fights also has `hurt`, rocked back and white with
    the hit, and `dead`, six frames of going down its own way (toppling,
    tumbling out of the air, rolling over, splashing, crumbling), quick
    enough to finish in about half a second. Walkers have a pose for the air.
  * Blocks are solid with a lit top edge wherever open to the sky (grass,
    snow, embers, worn stone), sides, an underside, and corners where they
    meet the air, and inside a few variants the client picks by position;
    ledges are thin planks or slabs; and each theme has a back layer, a wall
    or a sky with its own details, wider than any arena.

Needs Pillow.
"""

from __future__ import annotations

import argparse
import math
import pathlib
from dataclasses import dataclass

import tomllib
from PIL import Image, ImageDraw, ImageFont

ROOT = pathlib.Path(__file__).resolve().parents[1]

# ---- Palette: Endesga 32 ---------------------------------------------------


def hex_color(text: str, alpha: int = 255) -> tuple[int, int, int, int]:
    return int(text[0:2], 16), int(text[2:4], 16), int(text[4:6], 16), alpha


P = {name: hex_color(code) for name, code in {
    "rust": "be4a2f", "orange_brown": "d77643", "sand": "ead4aa", "tan": "e4a672", "clay": "b86f50",
    "brown": "733e39", "umber": "3e2731", "wine": "a22633", "red": "e43b44", "orange": "f77622",
    "amber": "feae34", "yellow": "fee761", "lime": "63c74d", "green": "3e8948", "pine": "265c42",
    "teal_dark": "193c3e", "navy": "124e89", "sky": "0099db", "cyan": "2ce8f5", "white": "ffffff",
    "silver": "c0cbdc", "steel": "8b9bb4", "slate": "5a6988", "dusk": "3a4466", "night": "262b44",
    "ink": "181425", "magenta": "ff0044", "plum": "68386c", "orchid": "b55088", "coral": "f6757a",
    "peach": "e8b796", "skin_shade": "c28569",
}.items()}
OUTLINE = P["ink"]
CLEAR = (0, 0, 0, 0)

# Ramps from lit to shaded.
CLOAK = (P["white"], P["silver"], P["steel"])          # tinted per seat
SKIN = (P["peach"], P["peach"], P["skin_shade"])
WOOD = (P["tan"], P["clay"], P["brown"])
LEATHER = (P["clay"], P["brown"], P["umber"])
STEEL = (P["white"], P["silver"], P["steel"])
BOOT = (P["brown"], P["umber"], P["umber"])
HAIR = (P["brown"], P["umber"], P["umber"])
BONE = (P["white"], P["sand"], P["tan"])
MASK = (P["night"], P["night"], P["ink"])              # a rival's face

STORED = [0, 1, 2, 6, 7]  # what a mirrored sheet keeps


def facing_vector(index: int) -> tuple[float, float]:
    """Screen-space unit vector; screen y points down."""
    angle = math.radians(index * 45.0)
    return math.cos(angle), -math.sin(angle)


# ---- Drawing helpers --------------------------------------------------------


def shade_pick(ramp, dx: float, dy: float) -> tuple[int, int, int, int]:
    """Which step of a ramp a point gets, from its offset in the shape's
    unit circle: lit toward the top left, shaded toward the bottom right."""
    light = -(dx * 0.6 + dy * 0.8)
    if light > 0.35:
        return ramp[0]
    if light < -0.3:
        return ramp[2]
    return ramp[1]


def blob(layer: Image.Image, cx: float, cy: float, rx: float, ry: float, ramp, flat: bool = False) -> None:
    """A shaded ellipse, set pixel by pixel so it stays crisp."""
    pixels = layer.load()
    for y in range(int(math.floor(cy - ry)), int(math.ceil(cy + ry)) + 1):
        for x in range(int(math.floor(cx - rx)), int(math.ceil(cx + rx)) + 1):
            if not (0 <= x < layer.width and 0 <= y < layer.height):
                continue
            dx = (x + 0.5 - cx) / max(rx, 0.5)
            dy = (y + 0.5 - cy) / max(ry, 0.5)
            if dx * dx + dy * dy > 1.0:
                continue
            pixels[x, y] = ramp[1] if flat else shade_pick(ramp, dx, dy)


def box(layer: Image.Image, x0: float, y0: float, x1: float, y1: float, ramp) -> None:
    """A shaded rectangle: lit along the top and left edges."""
    pixels = layer.load()
    left, top, right, bottom = int(round(x0)), int(round(y0)), int(round(x1)), int(round(y1))
    for y in range(top, bottom + 1):
        for x in range(left, right + 1):
            if not (0 <= x < layer.width and 0 <= y < layer.height):
                continue
            if y == top or x == left:
                pixels[x, y] = ramp[0]
            elif y == bottom or x == right:
                pixels[x, y] = ramp[2]
            else:
                pixels[x, y] = ramp[1]


def poly(layer: Image.Image, points, ramp) -> None:
    """A filled polygon, shaded by where each pixel sits in its bounds."""
    mask = Image.new("L", layer.size, 0)
    ImageDraw.Draw(mask).polygon([(round(x), round(y)) for x, y in points], fill=255)
    xs = [p[0] for p in points]
    ys = [p[1] for p in points]
    cx, cy = (min(xs) + max(xs)) / 2, (min(ys) + max(ys)) / 2
    rx, ry = max((max(xs) - min(xs)) / 2, 1), max((max(ys) - min(ys)) / 2, 1)
    pixels = layer.load()
    alpha = mask.load()
    left, right = max(0, int(min(xs)) - 1), min(layer.width, int(max(xs)) + 2)
    top, bottom = max(0, int(min(ys)) - 1), min(layer.height, int(max(ys)) + 2)
    for y in range(top, bottom):
        for x in range(left, right):
            if alpha[x, y]:
                pixels[x, y] = shade_pick(ramp, (x + 0.5 - cx) / rx, (y + 0.5 - cy) / ry)


def line(layer: Image.Image, a, b, color, width: int = 1) -> None:
    ImageDraw.Draw(layer).line([(round(a[0]), round(a[1])), (round(b[0]), round(b[1]))], fill=color, width=width)


def dot(layer: Image.Image, x: float, y: float, color) -> None:
    x, y = int(round(x)), int(round(y))
    if 0 <= x < layer.width and 0 <= y < layer.height:
        layer.putpixel((x, y), color)


def bezier(a, control, b, t: float) -> tuple[float, float]:
    return ((1 - t) ** 2 * a[0] + 2 * (1 - t) * t * control[0] + t * t * b[0],
            (1 - t) ** 2 * a[1] + 2 * (1 - t) * t * control[1] + t * t * b[1])


def curve(layer: Image.Image, a, control, b, color, steps: int = 24) -> None:
    """A quadratic curve, one pixel wide."""
    last = None
    for step in range(steps + 1):
        x, y = bezier(a, control, b, step / steps)
        point = (round(x), round(y))
        if last is not None and point != last:
            line(layer, last, point, color)
        last = point


def tapered(layer: Image.Image, a, control, b, ramp, base: float = 2.6, tip: float = 0.6, steps: int = 20) -> None:
    """A curve that thins from `base` pixels across at `a` to `tip` at `b`:
    a horn, a tail, a feather. Lit on its first half, shaded on its tip."""
    for step in range(steps + 1):
        t = step / steps
        x, y = bezier(a, control, b, t)
        radius = (base + (tip - base) * t) / 2
        color = ramp[1] if t < 0.75 else ramp[0]
        if radius <= 0.55:
            dot(layer, x, y, color)
        else:
            blob(layer, x, y, radius, radius, (ramp[0], ramp[1], ramp[2]) if t < 0.75 else (ramp[0],) * 3)


def outline(*layers: Image.Image) -> Image.Image:
    """The one-pixel outline around everything opaque in `layers`."""
    width, height = layers[0].size
    solid = [[False] * height for _ in range(width)]
    for layer in layers:
        alpha = layer.getchannel("A").load()
        for y in range(height):
            for x in range(width):
                if alpha[x, y] > 128:
                    solid[x][y] = True
    result = Image.new("RGBA", (width, height), CLEAR)
    pixels = result.load()
    for y in range(height):
        for x in range(width):
            if solid[x][y]:
                continue
            for nx, ny in ((x - 1, y), (x + 1, y), (x, y - 1), (x, y + 1)):
                if 0 <= nx < width and 0 <= ny < height and solid[nx][ny]:
                    pixels[x, y] = OUTLINE
                    break
    return result


def outlined(*layers: Image.Image) -> Image.Image:
    """`layers` flattened, with their outline under them."""
    result = Image.new("RGBA", layers[0].size, CLEAR)
    result.alpha_composite(outline(*layers))
    for layer in layers:
        result.alpha_composite(layer)
    return result


def where_clear(layer: Image.Image, *covers: Image.Image) -> Image.Image:
    """`layer` only where none of `covers` is opaque: what is behind a body
    showing round it."""
    result = layer.copy()
    pixels = result.load()
    masks = [cover.getchannel("A").load() for cover in covers]
    for y in range(result.height):
        for x in range(result.width):
            if any(mask[x, y] > 128 for mask in masks):
                pixels[x, y] = CLEAR
    return result


def despeckle(layer: Image.Image) -> Image.Image:
    """Drops lone pixels a turn left with no neighbour, before the outline
    would ring them."""
    result = layer.copy()
    source = layer.load()
    pixels = result.load()
    for y in range(layer.height):
        for x in range(layer.width):
            if source[x, y][3] == 0:
                continue
            if not any(0 <= nx < layer.width and 0 <= ny < layer.height and source[nx, ny][3]
                       for nx, ny in ((x - 1, y), (x + 1, y), (x, y - 1), (x, y + 1))):
                pixels[x, y] = CLEAR
    return result


def turned(layer: Image.Image, degrees: float, pivot) -> Image.Image:
    """`layer` turned counter-clockwise on screen about `pivot`, sampled to
    the nearest pixel so its colours stay the palette's."""
    if degrees % 360 == 0:
        return layer.copy()
    return layer.rotate(degrees, resample=Image.NEAREST, center=pivot)


def moved(layer: Image.Image, dx: float, dy: float) -> Image.Image:
    result = Image.new("RGBA", layer.size, CLEAR)
    result.paste(layer, (int(round(dx)), int(round(dy))), layer)
    return result


def squashed(layer: Image.Image, sx: float, sy: float, floor: float, cx: float) -> Image.Image:
    """`layer` scaled about the point on its floor under `cx`, so a figure
    flattens or stretches onto the feet it stands on."""
    box_ = layer.getbbox()
    if box_ is None:
        return layer.copy()
    left, top, _, _ = box_
    crop = layer.crop(box_)
    width = max(1, int(round(crop.width * sx)))
    height = max(1, int(round(crop.height * sy)))
    crop = crop.resize((width, height), Image.NEAREST)
    result = Image.new("RGBA", layer.size, CLEAR)
    x = int(round(cx + (left - cx) * sx))
    y = int(round(floor + (top - floor) * sy))
    result.paste(crop, (x, y), crop)
    return result


def whiten(image: Image.Image, amount: float) -> Image.Image:
    """Every coloured pixel pushed `amount` of the way to white."""
    out = image.copy()
    pixels = out.load()
    for y in range(out.height):
        for x in range(out.width):
            r, g, b, a = pixels[x, y]
            if a:
                pixels[x, y] = (int(r + (255 - r) * amount), int(g + (255 - g) * amount), int(b + (255 - b) * amount), a)
    return out


def darken(image: Image.Image, amount: float) -> Image.Image:
    """Greyed and dimmed by `amount`, for a body going still."""
    out = image.copy()
    pixels = out.load()
    for y in range(out.height):
        for x in range(out.width):
            r, g, b, a = pixels[x, y]
            if a:
                grey = (r + g + b) // 3
                pixels[x, y] = tuple(int((c + (grey - c) * amount * 0.6) * (1 - amount * 0.35)) for c in (r, g, b)) + (a,)
    return out


def swoosh(layer: Image.Image, cx: float, cy: float, radius: float, start: float, end: float, color) -> None:
    """A thin arc of a blow's trail, in screen degrees (0 east, clockwise)."""
    steps = max(int(abs(end - start) / 4), 2)
    for step in range(steps + 1):
        angle = math.radians(start + (end - start) * step / steps)
        for r in (radius, radius - 1):
            dot(layer, cx + math.cos(angle) * r, cy + math.sin(angle) * r, color)


def screen_degrees(fx: float, fy: float) -> float:
    return math.degrees(math.atan2(fy, fx))


def turn_vector(f, degrees: float) -> tuple[float, float]:
    """`f` turned by screen degrees (clockwise, as screen y points down)."""
    angle = math.radians(screen_degrees(*f) + degrees)
    return math.cos(angle), math.sin(angle)


# ---- Sheets ----------------------------------------------------------------


@dataclass(frozen=True)
class Anim:
    """One animation of a sheet, as its line in sprites.txt describes it."""

    name: str
    frames: int
    fps: float | None = None
    phases: tuple[int, int, int] | None = None
    single: bool = False   # nothing in it aims: one row, mirrored to face left
    stride: float | None = None  # world units travelled per frame, instead of the clock
    loop: bool = True


def number(value: float) -> str:
    return f"{value:.3f}".rstrip("0").rstrip(".")


class Sheet:
    """Frames laid out the way sprites.txt describes them: one row per stored
    facing for each animation (one in all for a `single` one), frames left
    to right, on as many layers as the sheet has (base, detail, ...)."""

    def __init__(self, name: str, frame: int, anims: list[Anim], layers=("base",)) -> None:
        self.name = name
        self.frame = frame
        self.anims = anims
        self.rows: dict[str, int] = {}
        row = 0
        for anim in anims:
            self.rows[anim.name] = row
            row += len(self.facings_of(anim))
        widest = max(anim.frames for anim in anims)
        self.images = {layer: Image.new("RGBA", (frame * widest, frame * row), CLEAR) for layer in layers}

    @staticmethod
    def facings_of(anim: Anim) -> list[int]:
        return [0] if anim.single else STORED

    def fill(self, draw_frame) -> None:
        """`draw_frame(anim, frame, facing)` gives each layer's image, or
        None for one it leaves empty."""
        for anim in self.anims:
            for stored, facing in enumerate(self.facings_of(anim)):
                for frame in range(anim.frames):
                    layers = draw_frame(anim, frame, facing)
                    origin = (frame * self.frame, (self.rows[anim.name] + stored) * self.frame)
                    for layer, image in layers.items():
                        if image is not None and layer in self.images:
                            self.images[layer].alpha_composite(image, origin)

    def cell(self, layer: str, anim: Anim, stored: int, frame: int) -> Image.Image:
        row = self.rows[anim.name] + stored
        return self.images[layer].crop((frame * self.frame, row * self.frame, (frame + 1) * self.frame,
                                        (row + 1) * self.frame))

    def section(self, name: str, files: dict[str, str], size: float, tint: bool) -> str:
        lines = [f"[{name}]"]
        for key in ("sheet", "detail", "nocked"):
            if key in files:
                lines.append(f"{key} = sprites/{files[key]}")
        lines += [f"frame = {self.frame} {self.frame}", f"size = {number(size)}", "facings = 8", "mirror = 1",
                  f"tint = {1 if tint else 0}"]
        for anim in self.anims:
            entry = f"anim = {anim.name} row={self.rows[anim.name]} frames={anim.frames}"
            if anim.fps is not None:
                entry += f" fps={number(anim.fps)}"
            if not anim.loop:
                entry += " loop=0"
            if anim.phases is not None:
                entry += " phases=" + ",".join(str(p) for p in anim.phases)
            if anim.single:
                entry += " facings=2"
            if anim.stride is not None:
                entry += f" stride={number(anim.stride)}"
            lines.append(entry)
        return "\n".join(lines) + "\n"


# ---- The player -------------------------------------------------------------
#
# Side-on, facing right, at PLAYER_PIXELS_PER_UNIT. The frame's center is the
# body's center; the hitbox (radius 0.45) puts the feet on row 22 and the
# head's top near row 9, so the archer stands about 14 pixels tall.

PLAYER_PIXELS_PER_UNIT = 14
PLAYER_FRAME = 32
FEET = 22

# The outfits, in the order client/src/looks.cpp names them. Each is its own
# sheet; a rival's shares its outfit's cloth and wears a mask on its detail.
KITS = ("hood", "brim", "horns", "scarf", "feather")

PLAYER_ANIMS = [
    Anim("idle", 4, fps=5),
    Anim("run", 6, fps=14, stride=0.55),
    Anim("jump", 2, fps=8),
    Anim("fall", 3, fps=10),
    Anim("slide", 2, fps=6, single=True),
    Anim("swing", 5, phases=(2, 1, 2)),
    Anim("dash", 3),
    Anim("shoot", 4),
    Anim("shoot_air", 4),
    Anim("dead", 6, loop=False, single=True),
]


@dataclass
class Body:
    """How the body moves in one frame."""

    bob: float = 0.0           # pixels down (up when negative)
    lean: float = 0.0          # pixels the body leans forward
    feet: tuple = ((-1.5, 0.0), (1.5, 0.0))  # back foot, front foot: (across from the hip, up off the ground)
    tail: tuple = (0.0, 0.0)   # how far back, and how far down, loose cloth streams
    flutter: int = 0           # which step of a ripple loose cloth is on
    arm: str = "aim"           # aim, shoot, wall, swing, flung, none
    stage: int = 0             # a shot's step: 0 release, 1 recoil, 2 reach, 3 nock; a swing's frame
    blink: bool = False


def player_body(anim: str, frame: int) -> Body:
    if anim == "idle":
        # A slow breath: down a pixel and back, the hem and loose ends
        # swaying through four different steps, and a blink.
        return Body(bob=(0, 0, 1, 1)[frame], tail=((0, 0), (1, 0), (1, 1), (0, 1))[frame], flutter=frame,
                    blink=frame == 2)
    if anim == "run":
        # Leaning in, a pixel up as the legs pass and down as they land, and
        # the hem swinging against the stride.
        phase = frame / 6 * math.tau
        stride = math.sin(phase) * 3.0
        feet = ((stride, max(0.0, math.cos(phase)) * 2.0), (-stride, max(0.0, -math.cos(phase)) * 2.0))
        return Body(bob=(-1, 0, 1, -1, 0, 1)[frame] * 0.75, lean=1.5, feet=feet,
                    tail=(2.0 + math.sin(phase * 2) * 1.2, -0.5 - math.cos(phase * 2) * 1.2), flutter=frame)
    if anim == "jump":
        # Rising: tucked and trailing on the way up, opening out toward the top.
        return (Body(bob=-1, feet=((-1.5, 3.5), (1.5, 2.5)), tail=(0.5, 2.0), flutter=0),
                Body(bob=-0.5, feet=((-1.5, 2.5), (2.0, 1.5)), tail=(0.5, 0.5), flutter=1))[frame]
    if anim == "fall":
        # The apex, then falling with the cloth whipping up in two steps.
        return (Body(feet=((-2.0, 1.5), (2.0, 1.0)), tail=(0.5, -1.5), flutter=1),
                Body(bob=0.5, feet=((-2.5, 0.0), (2.0, -0.5)), tail=(1.5, -3.0), flutter=2),
                Body(bob=0.5, feet=((-2.0, -0.5), (2.5, 0.0)), tail=(0.0, -4.0), flutter=3))[frame]
    if anim == "slide":
        # Down a wall on its right, a hand on the wall, the cloth streaming up.
        return Body(lean=0.5, feet=((-1.0, 1.0), (1.5, 2.5)), tail=(-0.5, -3.0 - frame), flutter=frame * 2,
                    arm="wall")
    if anim == "swing":
        return Body(lean=(-0.5, -1.0, 1.5, 1.0, 0.5)[frame], feet=((-2.0, 0.0), (2.0, 0.0)),
                    tail=((0, 0), (0.5, 0), (2, -1), (1.5, -0.5), (1, 0))[frame], flutter=frame, arm="swing",
                    stage=frame)
    if anim == "dash":
        return (Body(lean=1.5, bob=1, feet=((-3.0, 1.0), (1.5, 0.5)), tail=(2.5, 0.5), flutter=0),
                Body(lean=2.5, feet=((-4.0, 2.0), (1.0, 1.5)), tail=(4.0, -0.5), flutter=1),
                Body(lean=1.5, feet=((-3.0, 1.5), (1.5, 1.0)), tail=(3.0, 0.0), flutter=2))[frame]
    if anim in ("shoot", "shoot_air"):
        # Braced on the ground, or tucked in the air; the shot itself is the
        # arms: the release, the bow kicking up, a hand back to the quiver,
        # and the next arrow on the string.
        lean = (0.0, -1.0, -0.5, 0.0)[frame]
        feet = ((-2.5, 0.0), (2.0, 0.0)) if anim == "shoot" else ((-1.5, 2.5), (2.0, 1.5))
        tails = ((0.5, 0), (1.5, -1), (1, 0), (0.5, 0)) if anim == "shoot" else ((0.5, 0.5), (1.5, -0.5), (1, 0), (0.5, 0))
        tail = tails[frame]
        return Body(lean=lean, feet=feet, tail=tail, flutter=frame, arm="shoot", stage=frame)
    return Body()


def side_bow(layer: Image.Image, hand, f, pull: float, nocked: bool, arrow_layer=None) -> tuple[float, float]:
    """A short bow held at `hand`, square to the aim `f`, bulging along it,
    its string drawn back by `pull` pixels. Returns where the string is."""
    fx, fy = f
    sx, sy = -fy, fx
    tip_a = (hand[0] + sx * 4.5 - fx * 1.5, hand[1] + sy * 4.5 - fy * 1.5)
    tip_b = (hand[0] - sx * 4.5 - fx * 1.5, hand[1] - sy * 4.5 - fy * 1.5)
    curve(layer, tip_a, (hand[0] + fx * 3, hand[1] + fy * 3), tip_b, WOOD[1])
    dot(layer, *tip_a, WOOD[0])
    dot(layer, *tip_b, WOOD[2])
    nock = (hand[0] - fx * (1.5 + pull), hand[1] - fy * (1.5 + pull))
    line(layer, tip_a, nock, P["sand"])
    line(layer, nock, tip_b, P["sand"])
    if nocked:
        target = arrow_layer if arrow_layer is not None else layer
        head = (nock[0] + fx * 8, nock[1] + fy * 8)
        line(target, nock, head, P["sand"])
        dot(target, *head, P["white"])
        dot(target, nock[0] - fx * 0.8, nock[1] - fy * 0.8, P["red"])
    return nock


class Layers:
    """What one frame of the archer is painted on: the cloth (tinted), what
    the body hides, the details over it, the face and a rival's mask over
    it, each kit of weapons, and the arrow on the string."""

    NAMES = ("base", "behind", "behind_bow", "behind_blade", "detail", "face", "mask", "bow", "blade", "arrow")

    def __init__(self, size: int) -> None:
        for name in self.NAMES:
            setattr(self, name, Image.new("RGBA", (size, size), CLEAR))


def stack(*layers: Image.Image) -> Image.Image:
    result = Image.new("RGBA", layers[0].size, CLEAR)
    for layer in layers:
        result.alpha_composite(layer)
    return result


def paint_legs(L: Layers, cx: float, cy: float, b: Body) -> None:
    """Legs and boots, the back one darker and behind the cloth."""
    for index, (across, up) in enumerate(b.feet):
        px, py = cx - b.lean * 0.6 + across, FEET - up
        target = L.behind if index == 0 else L.detail
        ramp = (P["umber"], P["umber"], P["ink"]) if index == 0 else BOOT
        line(target, (cx - b.lean * 0.4 + across * 0.4, cy + 3), (px, py - 1), LEATHER[2 if index == 0 else 1])
        box(target, px - 1, py - 1, px + 1, py, ramp)


def cloak(L: Layers, cx: float, cy: float, b: Body, hem: float = 4.5, flare: float = 0.0) -> None:
    """The cloth from the shoulders to the hem, streaming back from the body."""
    hem_back = (cx - 4.5 - b.tail[0] - flare, cy + hem + b.tail[1])
    poly(L.base, [(cx - 2, cy - 4), (cx + 3, cy - 4), (cx + 3.5, cy + hem - 1.5), (cx + 1, cy + hem), hem_back,
                  (cx - 3.5, cy - 1)], CLOAK)
    line(L.base, (cx + 1, cy - 2), (cx + 1.5, cy + hem - 1.5), CLOAK[2])


def face(L: Layers, x: float, y: float, rx: float, ry: float, eye, b: Body) -> None:
    """The face and its eye, and a rival's mask in the same place: dark, with
    a red glint for an eye."""
    blob(L.face, x, y, rx, ry, SKIN, flat=True)
    blob(L.mask, x, y, rx, ry, MASK, flat=True)
    if b.blink:
        dot(L.face, eye[0] - 0.5, eye[1], SKIN[2])
        dot(L.face, eye[0] + 0.4, eye[1], SKIN[2])
    else:
        dot(L.face, *eye, P["ink"])
    dot(L.mask, *eye, P["red"])
    dot(L.mask, eye[0] - 1.5, eye[1], P["wine"])


def paint_kit(kit: str, L: Layers, cx: float, cy: float, b: Body, look: int) -> None:
    """The outfit: its cloth on the tinted layer, its leather, steel, bone,
    and hair on the detail, and the face it leaves showing."""
    sway = (0.0, 0.6, 1.0, 0.4)[b.flutter % 4]
    if kit == "hood":
        # The pointed hood, its point trailing behind, the face in its opening.
        cloak(L, cx, cy, b)
        blob(L.base, cx + 0.5, cy - 6.5, 3.4, 3.2, CLOAK)
        poly(L.base, [(cx - 2, cy - 8), (cx - 5.5 - b.tail[0] * 0.4, cy - 7 + b.tail[1] * 0.3 + sway * 0.6),
                      (cx - 2, cy - 5)], CLOAK)
        blob(L.base, cx + 2.4, cy - 6.0, 2.2, 2.5, (CLOAK[2],) * 3)
        face(L, cx + 2.8, cy - 5.8, 1.5, 1.8, (cx + 3.4, cy - 6.3 + look), b)
        dot(L.face, cx + 3.8, cy - 4.6, SKIN[2])  # the jaw, in shadow
    elif kit == "brim":
        # A wide flat brim over a short crown, a capelet over the shoulders,
        # and a shorter cloak: the widest head of the five.
        cloak(L, cx, cy, b, hem=3.5)
        poly(L.base, [(cx - 3.5, cy - 4.5), (cx + 3.5, cy - 4.5), (cx + 4.5, cy - 1.5),
                      (cx - 4.5 - b.tail[0] * 0.5, cy - 0.5 + b.tail[1] * 0.3)], CLOAK)
        blob(L.detail, cx - 0.8, cy - 5.8, 1.8, 2.0, HAIR)
        face(L, cx + 1.4, cy - 5.6, 2.3, 2.4, (cx + 2.8, cy - 5.6 + look), b)
        box(L.base, cx - 1.8, cy - 10, cx + 2.8, cy - 7.6, CLOAK)
        blob(L.base, cx + 0.6, cy - 7.0, 6.2, 1.25, CLOAK)
        dot(L.base, cx - 5.2, cy - 6.5 + sway * 0.5, CLOAK[2])  # the brim's back edge, lifting in the wind
        line(L.detail, (cx - 1.8, cy - 7.9), (cx + 2.8, cy - 7.9), LEATHER[2])
        dot(L.detail, cx + 2, cy - 7.9, P["sand"])
    elif kit == "horns":
        # A round steel helm with horns curving up off it, a fur collar, and
        # a tabard.
        cloak(L, cx, cy, b, hem=3.5, flare=-0.5)
        tapered(L.detail, (cx - 1.0, cy - 8.4), (cx - 4.2, cy - 9.2), (cx - 3.6, cy - 12.6),
                (P["sand"], P["tan"], P["clay"]))
        face(L, cx + 1.8, cy - 4.8, 1.9, 1.7, (cx + 2.8, cy - 5.0 + look * 0.5), b)
        blob(L.detail, cx + 0.8, cy - 7.2, 3.1, 2.7, STEEL)
        line(L.detail, (cx - 2.2, cy - 5.3), (cx + 3.6, cy - 5.3), STEEL[2])
        line(L.detail, (cx + 3.4, cy - 6.4), (cx + 3.4, cy - 4.4), STEEL[1])  # nose guard
        tapered(L.detail, (cx + 2.4, cy - 8.6), (cx + 5.2, cy - 9.0), (cx + 4.8, cy - 12.6), BONE)
        blob(L.detail, cx - 0.2, cy - 3.6, 3.8, 1.5, (P["tan"], P["clay"], P["brown"]))  # fur collar
        for dx in (-3, -1, 1, 3):
            dot(L.detail, cx + dx, cy - 2.4, P["brown"])
    elif kit == "scarf":
        # Bare hair under a headband tied at the back, and a long scarf
        # streaming from the neck, over a cloak nearly to the ankles.
        cloak(L, cx, cy, b, hem=5.5, flare=0.5)
        face(L, cx + 1.4, cy - 5.4, 2.3, 2.4, (cx + 2.8, cy - 5.6 + look), b)
        blob(L.detail, cx + 0.5, cy - 8.4, 3.0, 1.6, HAIR)
        blob(L.detail, cx - 1.6, cy - 6.6, 1.4, 1.8, HAIR)
        line(L.base, (cx - 2.4, cy - 7.4), (cx + 3.4, cy - 7.4), CLOAK[1], width=2)
        for k, length in ((0, 3.0), (1, 2.0)):
            end = (cx - 2.6 - length - b.tail[0] * 0.4, cy - 7.0 + k * 1.5 + b.tail[1] * 0.3 + sway * 0.5)
            line(L.base, (cx - 2.4, cy - 7.0 + k * 0.5), end, CLOAK[2 if k else 1])
        length = 7.0 + max(b.tail[0], 0.0) * 1.3
        droop = max(0.0, 2.0 - b.tail[0])
        points = []
        for k in range(int(length) + 1):
            t = k / length
            points.append((cx - 1.5 - k * (1.0 - droop * 0.12),
                           cy - 3.6 + droop * t * t * 4.0 + b.tail[1] * t * 0.9
                           + math.sin(k * 0.9 + b.flutter * 1.6) * 0.9 * t))
        for k in range(len(points) - 1):
            line(L.base, points[k], points[k + 1], CLOAK[1], width=2 if k < len(points) * 0.6 else 1)
        for k in range(min(3, len(points))):
            dot(L.base, points[k][0], points[k][1] - 0.5, CLOAK[0])
    else:
        # A small pointed cap with a tall white feather swept back off it,
        # over a short belted tunic.
        cloak(L, cx, cy, b, hem=3.0)
        blob(L.detail, cx - 0.8, cy - 5.8, 1.7, 2.0, HAIR)
        face(L, cx + 1.4, cy - 5.6, 2.3, 2.4, (cx + 2.8, cy - 5.8 + look), b)
        poly(L.base, [(cx - 2.8, cy - 7.0), (cx + 3.6, cy - 7.6), (cx + 2.0, cy - 9.8), (cx - 1.0, cy - 10.0),
                      (cx - 4.6 - b.tail[0] * 0.3, cy - 8.0 + b.tail[1] * 0.2)], CLOAK)
        line(L.base, (cx - 2.5, cy - 7.2), (cx + 3.4, cy - 7.5), CLOAK[2])
        tip = (cx - 4.6 - sway - b.tail[0] * 0.5, cy - 15.2 + max(b.tail[1], -2.0) * -0.2)
        tapered(L.detail, (cx - 0.6, cy - 9.2), (cx - 1.8, cy - 13.8), tip, (P["white"], P["silver"], P["steel"]),
                base=2.0, tip=0.8)
        dot(L.detail, cx - 0.4, cy - 9.0, P["red"])  # the quill, through the band


def paint_arms(L: Layers, cx: float, cy: float, b: Body, fx: float, fy: float) -> None:
    """The arms and what they hold, once with the bow and once with only the
    sword, for a seat that carries no bow."""
    shoulder = (cx + 1.0, cy - 1.0)
    # The quiver on the back, pale fletching over the shoulder; the sword
    # sheathed at the hip.
    line(L.behind_bow, (cx - 3, cy - 2), (cx - 1, cy + 3), LEATHER[1], width=2)
    for k, color in enumerate((P["sand"], P["tan"], P["sand"])):
        dot(L.behind_bow, cx - 4.2 + k * 0.8, cy - 3.5 + (k % 2) * 0.6, color)
    line(L.behind_bow, (cx - 1, cy + 2), (cx - 5, cy + 5), STEEL[2])
    dot(L.behind_bow, cx, cy + 1, LEATHER[0])
    slung = lambda layer: curve(layer, (cx - 4, cy - 5), (cx - 6, cy), (cx - 4, cy + 5), WOOD[1])

    if b.arm == "swing":
        # The blade sweeps through the aim from above to below it.
        offsets = (-110, -70, 0, 60, 95)
        angle = math.radians(screen_degrees(fx, fy) + offsets[min(b.stage, 4)])
        hand = (shoulder[0] + math.cos(angle) * 3, shoulder[1] + math.sin(angle) * 3)
        tip = (hand[0] + math.cos(angle) * 10, hand[1] + math.sin(angle) * 10)
        for layer in (L.bow, L.blade):
            line(layer, shoulder, hand, SKIN[2])
            line(layer, hand, tip, STEEL[1])
            dot(layer, (hand[0] + tip[0]) / 2, (hand[1] + tip[1]) / 2, STEEL[0])
            dot(layer, *hand, LEATHER[1])
        slung(L.behind_bow)
        return
    if b.arm == "wall":
        for layer in (L.bow, L.blade):
            line(layer, shoulder, (cx + 5, cy - 5), SKIN[2])
            dot(layer, cx + 5, cy - 5, SKIN[0])
        slung(L.behind_bow)
        line(L.behind_blade, (cx - 1, cy + 2), (cx - 5, cy + 5), STEEL[2])
        return
    if b.arm == "none":
        return

    # No bow: the sword held ready along the aim.
    hand = (shoulder[0] + fx * 3.5, shoulder[1] + fy * 3.5 + 1)
    tip = (hand[0] + fx * 8 - fy * 2, hand[1] + fy * 8 - 3)
    line(L.blade, shoulder, hand, SKIN[2])
    line(L.blade, hand, tip, STEEL[1])
    dot(L.blade, (hand[0] + tip[0]) / 2, (hand[1] + tip[1]) / 2, STEEL[0])
    dot(L.blade, *hand, LEATHER[1])

    if b.arm == "flung":
        # Knocked loose: the bow arm thrown up and back, the bow still in hand.
        hand = (shoulder[0] - 1.5, shoulder[1] - 5.0)
        line(L.bow, shoulder, hand, SKIN[2])
        side_bow(L.bow, hand, (0.3, -0.95), 0, False)
        return
    f = (fx, fy)
    if b.arm == "shoot":
        if b.stage == 0:
            # Let go: the arm all the way out, the string slapped past rest,
            # and the drawing hand flung back past the ear.
            hand = (shoulder[0] + fx * 6.5, shoulder[1] + fy * 6.5)
            line(L.bow, shoulder, hand, SKIN[2])
            side_bow(L.bow, hand, f, -1.0, False)
            line(L.bow, shoulder, (shoulder[0] - fx * 3.5, shoulder[1] - fy * 3.5 - 1), SKIN[2])
        elif b.stage == 1:
            # The bow kicks up and back off the shot.
            kick = turn_vector(f, -22)
            hand = (shoulder[0] + kick[0] * 4.5, shoulder[1] + kick[1] * 4.5)
            line(L.bow, shoulder, hand, SKIN[2])
            side_bow(L.bow, hand, kick, 0, False)
        elif b.stage == 2:
            # A hand back to the quiver for the next one.
            hand = (shoulder[0] + fx * 5.5, shoulder[1] + fy * 5.5)
            line(L.bow, shoulder, hand, SKIN[2])
            side_bow(L.bow, hand, f, 0, False)
            line(L.bow, shoulder, (cx - 3, cy - 4), SKIN[2])
            dot(L.bow, cx - 3.5, cy - 4.5, SKIN[0])
        else:
            # On the string and drawn a little.
            hand = (shoulder[0] + fx * 5.5, shoulder[1] + fy * 5.5)
            line(L.bow, shoulder, hand, SKIN[2])
            side_bow(L.bow, hand, f, 1.5, True, L.arrow)
        dot(L.bow, *hand, SKIN[0])
        return
    # The bow arm points along the aim, an arrow on the string while there
    # is one to shoot.
    hand = (shoulder[0] + fx * 5.5, shoulder[1] + fy * 5.5)
    line(L.bow, shoulder, hand, SKIN[2])
    side_bow(L.bow, hand, f, 0.5, True, L.arrow)
    dot(L.bow, *hand, SKIN[0])


def paint_archer(kit: str, b: Body, fx: float, fy: float, size: int = PLAYER_FRAME) -> Layers:
    L = Layers(size)
    cx = size / 2 + b.lean
    cy = size / 2 + b.bob
    look = 1 if fy > 0.5 else (-1 if fy < -0.5 else 0)
    paint_legs(L, cx, cy, b)
    paint_kit(kit, L, cx, cy, b, look)
    # A belt across the front, under the cloth's edge.
    line(L.detail, (cx - 1, cy + 2), (cx + 3, cy + 2), LEATHER[1])
    dot(L.detail, cx + 2, cy + 2, P["amber"])
    paint_arms(L, cx, cy, b, fx, fy)
    return L


def variants(L: Layers) -> dict[str, tuple[Image.Image, Image.Image]]:
    """The detail layer before its outline, for the archer, a rival, and a
    seat with no bow: what the body hides shows only round it."""
    return {
        "detail": (stack(L.behind, L.behind_bow), stack(L.detail, L.face, L.bow)),
        "rival": (stack(L.behind, L.behind_bow), stack(L.detail, L.mask, L.bow)),
        "blade": (stack(L.behind, L.behind_blade), stack(L.detail, L.face, L.blade)),
    }


def nocked_layer(arrow: Image.Image, *body: Image.Image) -> Image.Image:
    """The arrow on the string, a single pixel line like the string it sits
    on, with no outline of its own: ringed in ink it would read as a bolt."""
    return arrow.copy()


def draw_player_frame(kit: str, anim: Anim, frame: int, facing: int) -> dict[str, Image.Image]:
    if anim.name == "dead":
        return player_dead_frame(kit, frame)
    fx, fy = facing_vector(facing)
    L = paint_archer(kit, player_body(anim.name, frame), fx, fy)
    out = {"base": L.base}
    for name, (behind, front) in variants(L).items():
        detail = stack(where_clear(behind, L.base), front)
        detail.alpha_composite(outline(L.base, detail))
        out[name] = detail
    out["nocked"] = nocked_layer(L.arrow, L.base, out["detail"])
    return out


# Going down: knocked back, thrown, flat in the air, the ground, a bounce,
# and still. (degrees turned onto its back, pixels off the ground, a pixel
# of squash on landing, and where the bow is)
PLAYER_FALL = ((0, 0, 0, "held"), (32, 1.5, 0, "held"), (68, 3, 0, "flying"), (90, 0, 1, "ground"),
               (90, 1, 0, "ground"), (90, 0, 0, "ground"))


def player_dead_frame(kit: str, frame: int) -> dict[str, Image.Image]:
    size = PLAYER_FRAME
    degrees, lift, squash, bow = PLAYER_FALL[frame]
    b = Body(lean=-1.5, feet=((-2.5, 0.0), (1.5, 1.0)), tail=(-1.0, -1.5), flutter=1,
             arm="flung" if bow == "held" else "none", blink=frame >= 2)
    L = paint_archer(kit, b, 1.0, 0.0)
    pivot = (size / 2 - 1.5, FEET)
    layers = {"base": L.base}
    for name, (behind, front) in variants(L).items():
        layers[name] = stack(where_clear(behind, L.base), front)
    # Turned about the feet onto its back, then set down: centred a little
    # behind where it stood, its lowest pixel `lift` off the ground.
    turned_layers = {name: despeckle(turned(image, degrees, pivot)) for name, image in layers.items()}
    union = stack(*turned_layers.values())
    left, _, right, bottom = union.getbbox()
    dx = size / 2 - 2.0 * math.sin(math.radians(degrees)) - (left + right) / 2
    dy = FEET + 1 - lift - bottom
    out = {}
    for name, image in turned_layers.items():
        image = moved(image, dx, dy)
        if squash:
            image = squashed(image, 1.0 + 0.08 * squash, 1.0 - 0.18 * squash, FEET + 1, size / 2)
        out[name] = image
    # The bow, flying off spinning, then on the ground beside the body; a
    # seat with no bow drops its sword.
    loose = Image.new("RGBA", (size, size), CLEAR)
    loose_blade = Image.new("RGBA", (size, size), CLEAR)
    if bow == "flying":
        side_bow(loose, (size / 2 + 6, FEET - 9), turn_vector((1.0, 0.0), -120), 0, False)
        line(loose_blade, (size / 2 + 3, FEET - 10), (size / 2 + 9, FEET - 13), STEEL[1])
    elif bow == "ground":
        curve(loose, (size / 2 + 4, FEET), (size / 2 + 8.5, FEET - 2), (size / 2 + 13, FEET), WOOD[1])
        line(loose, (size / 2 + 4, FEET), (size / 2 + 13, FEET), P["sand"])
        line(loose_blade, (size / 2 + 4, FEET), (size / 2 + 12, FEET), STEEL[1])
        dot(loose_blade, size / 2 + 4, FEET, LEATHER[1])
    result = {"base": out["base"]}
    for name in ("detail", "rival", "blade"):
        detail = stack(out[name], loose_blade if name == "blade" else loose)
        detail.alpha_composite(outline(out["base"], detail))
        result[name] = detail
    result["nocked"] = None
    return result


def player_sheets(kit: str) -> Sheet:
    sheet = Sheet(f"player kit={KITS.index(kit)}", PLAYER_FRAME, PLAYER_ANIMS,
                  layers=("base", "detail", "rival", "blade", "nocked"))
    sheet.fill(lambda anim, frame, facing: draw_player_frame(kit, anim, frame, facing))
    return sheet


def kit_files(index: int) -> dict[str, str]:
    stem = "player" if index == 0 else f"player_kit{index}"
    rival = "rival" if index == 0 else f"rival_kit{index}"
    return {"base": f"{stem}.png", "detail": f"{stem}_detail.png", "nocked": f"{stem}_nocked.png",
            "blade": f"{stem}_blade_detail.png", "rival": f"{rival}_detail.png"}


def player_sections(sheet: Sheet, index: int) -> list[str]:
    """Three sections share each outfit's cloth: the archer, a rival in it,
    and a seat with no bow."""
    files = kit_files(index)
    suffix = "" if index == 0 else f" kit={index}"
    size = PLAYER_FRAME / PLAYER_PIXELS_PER_UNIT
    return [
        sheet.section("player" + suffix, {"sheet": files["base"], "detail": files["detail"], "nocked": files["nocked"]},
                      size, tint=True),
        sheet.section("rival" + suffix, {"sheet": files["base"], "detail": files["rival"], "nocked": files["nocked"]},
                      size, tint=True),
        sheet.section("player_blade" + suffix, {"sheet": files["base"], "detail": files["blade"]}, size, tint=True),
    ]


def shield_bubble() -> Image.Image:
    """The bubble around a shielded player: a thin bright rim, a faint fill,
    and a glint at the top left where the light comes from."""
    size = 24
    image = Image.new("RGBA", (size, size), CLEAR)
    c = size / 2 - 0.5
    pixels = image.load()
    for y in range(size):
        for x in range(size):
            d = math.hypot(x - c, y - c)
            if d <= 11.2:
                pixels[x, y] = (156, 220, 255, 40) if d < 10.0 else (190, 236, 255, 210)
    for x, y in ((6, 5), (5, 6), (7, 5), (5, 7), (8, 4), (4, 8)):
        pixels[x, y] = (255, 255, 255, 230)
    return image


# ---- Monsters ---------------------------------------------------------------
#
# Each kind keeps colours no seat wears: earthy, dark, or muted, where the
# seats' cloaks are clean and bright.

GRUNT = (P["green"], P["pine"], P["teal_dark"])
GOBLIN = (P["lime"], P["green"], P["pine"])
PURPLE = (P["orchid"], P["plum"], P["umber"])
OGRE = (P["steel"], P["slate"], P["dusk"])
IMP = (P["orange_brown"], P["rust"], P["brown"])
SLIME = (P["yellow"], P["lime"], P["green"])
WOLF = (P["steel"], P["slate"], P["dusk"])
RUFF = (P["white"], P["silver"], P["steel"])
TOTEM_WOOD = (P["orange_brown"], P["clay"], P["brown"])
FIRE = (P["yellow"], P["amber"], P["orange"])
IRON = (P["silver"], P["steel"], P["slate"])
HIDE = (P["tan"], P["clay"], P["brown"])

# Frame size in art pixels for each kind, at MONSTER_PIXELS_PER_UNIT. Each
# frame's center is the body's center, so a walker's feet rest on its
# hitbox's bottom.
MONSTER_PIXELS_PER_UNIT = 14
MONSTER_FRAMES = {"grunt": 32, "archer": 32, "bat": 24, "brute": 48, "imp": 32, "slime": 32, "wolf": 32,
                  "totem": 40, "shaman": 32, "warlord": 56, "target": 24}

# A monster's loops and its ability frames: three of wind-up, one blow, three
# of recovery, so the anticipation builds and the follow-through settles.
MONSTER_LOOPS = {"idle": (4, 6), "move": (6, 10), "land": (2, 10), "jump": (2, 8), "fall": (2, 8), "hurt": (2, 12)}
MONSTER_PHASES = (3, 1, 3)
DEAD_FRAMES = 6


def phase_of(frame: int, phases) -> int | None:
    if phases is None:
        return None
    if frame < phases[0]:
        return 0
    return 1 if frame < phases[0] + phases[1] else 2


def phase_t(frame: int, phases) -> float:
    """How far through its phase a frame is, 0 to 1: a wind-up's last frame
    is wound all the way, and a recovery's first is still at the blow."""
    if phases is None:
        return 0.0
    start = 0
    for index, count in enumerate(phases):
        if frame < start + count:
            within = frame - start
            if index == 0:
                return (within + 1) / max(count, 1)
            if index == 2:
                return within / max(count, 1)
            return 1.0
        start += count
    return 1.0


def beat(frame: int, phases) -> int:
    """The frame of the five-beat cycle (two of wind-up, the blow, two of
    recovery) this frame stands for, for poses drawn as five steps."""
    phase = phase_of(frame, phases)
    if phase is None:
        return min(frame, 4)
    t = phase_t(frame, phases)
    if phase == 0:
        return 0 if t < 0.75 else 1
    if phase == 1:
        return 2
    return 3 if t < 0.5 else 4


def loop_t(anim: str, frame: int) -> float:
    """How far round its loop a frame of idle, move, or another loop is."""
    frames = MONSTER_LOOPS.get(anim, (1, 0))[0]
    return (frame % frames) / frames


def wave(anim: str, frame: int, amplitude: float, shift: float = 0.0) -> float:
    """A smooth swing through a loop, for wingbeats and bobs."""
    return amplitude * math.sin(loop_t(anim, frame) * math.tau + shift)


def finish(body: Image.Image, effects: Image.Image) -> Image.Image:
    result = outlined(body)
    result.alpha_composite(effects)
    return result


def canvas(size: int) -> tuple[Image.Image, Image.Image]:
    return Image.new("RGBA", (size, size), CLEAR), Image.new("RGBA", (size, size), CLEAR)


def rim(body, points, color):
    """Top-left rim light: a broken line of lit pixels along a silhouette."""
    for x, y in points:
        dot(body, x, y, color)


def claw_swipe(effects, cx, cy, fx, fy, radius, color=(255, 255, 255, 220)):
    facing = screen_degrees(fx, fy)
    swoosh(effects, cx, cy, radius, facing - 55, facing + 55, color)
    swoosh(effects, cx, cy, radius - 2, facing - 35, facing + 35, (255, 255, 255, 120))


def air_of(anim: str) -> str | None:
    return anim if anim in ("jump", "fall") else None


def gait(anim: str, frame: int) -> tuple[float, float]:
    """A walker's bob and stride phase: a step down on each footfall, a slow
    breath standing still, and up a pixel leaving the ground."""
    if anim == "move":
        return (0, -1)[frame % 2], loop_t(anim, frame) * math.tau
    if anim == "idle":
        return (0, 0, 1, 1)[frame % 4], 0.0
    if anim == "jump":
        return -1, 0.0
    return 0, 0.0


def legs(body, cx, hip_y, feet_y, spread, stride, ramp, moving, width=1, air=None, frame=0):
    """Two legs from the hip to the ground, swinging with the stride; tucked
    up leaving the ground, and hanging apart coming down."""
    for side in (-1, 1):
        if air == "jump":
            foot = (cx + side * spread * 0.7 + 0.5 * frame, feet_y - 3.0 + (0.0 if side > 0 else 1.0))
        elif air == "fall":
            foot = (cx + side * (spread + 1.0 + 0.5 * frame), feet_y + 0.5 - (0.5 * frame if side < 0 else 0.0))
        else:
            swing = math.sin(stride + (0 if side > 0 else math.pi)) * 2.0 if moving else 0.0
            lift = max(0.0, math.cos(stride + (0 if side > 0 else math.pi))) * 1.2 if moving else 0.0
            foot = (cx + side * spread + swing, feet_y - lift)
        line(body, (cx + side * spread * 0.5, hip_y), foot, ramp[2 if side < 0 else 1], width=width)
        box(body, foot[0] - 1, foot[1] - 1, foot[0] + 1, foot[1], ramp)


def windup_pose(phase, fx, fy, back=1.5, reach=2.0, t=1.0):
    """How far a body leans through an ability: back and down through the
    wind-up as it builds (`t`, 0 to 1), forward on the blow, and settling
    back from it over the recovery."""
    if phase == 0:
        eased = t * t * (3 - 2 * t)
        return -back * eased, 0.8 * eased
    if phase == 1:
        return fx * reach, fy * reach * 0.5
    if phase == 2:
        settle = 1.0 - t
        return fx * reach * 0.6 * settle, fy * reach * 0.3 * settle
    return 0.0, 0.0


def toward(a, b, amount):
    return a[0] + (b[0] - a[0]) * amount, a[1] + (b[1] - a[1]) * amount


def eye(body, x, y, color, limp, shut=None):
    """An eye, or a dark slit for one closed."""
    dot(body, x, y, (shut or P["ink"]) if limp else color)


def draw_grunt(anim, frame, phases, facing, size, ability):
    fx, fy = facing_vector(facing)
    body, effects = canvas(size)
    bob, stride = gait(anim, frame)
    phase = phase_of(frame, phases)
    t = phase_t(frame, phases)
    limp = anim == "limp"
    ox, oy = windup_pose(phase, fx, fy, t=t)
    cx, cy = size / 2 + ox, size / 2 + bob + oy
    feet = size / 2 + 7
    legs(body, cx, cy + 3, feet, 2.5, stride, (P["pine"], P["teal_dark"], P["teal_dark"]), anim == "move", width=2,
         air=air_of(anim), frame=frame)
    # A squat dark-green body with a pale belly and a belt, and the head
    # pushed forward on its shoulders.
    blob(body, cx, cy + 1, 6, 5, GRUNT)
    blob(body, cx + 0.5, cy + 1.2, 2.6, 1.9, (P["tan"], P["tan"], P["clay"]), flat=True)
    line(body, (cx - 5, cy + 3), (cx + 5, cy + 3), LEATHER[1])
    dot(body, cx + 1, cy + 3, P["amber"])
    dot(body, cx + 1, cy + 2, P["yellow"])
    for dx, dy in ((-4, -3), (-2, -4), (0, -4)):
        dot(body, cx + dx, cy + dy - 1, P["green"])
    hx, hy = cx + 2.5, cy - 4
    flap = -1.5 if anim == "jump" else (1.0 if anim == "fall" else 0.0)
    line(body, (hx - 2, hy - 1), (hx - 6, hy - 4 + flap), GRUNT[1], width=2)  # the ear, swept back
    blob(body, hx, hy, 4.4, 3.9, GRUNT)
    blob(body, hx + 1.5, hy + 2.2, 2.6, 1.4, GRUNT, flat=True)  # jutting jaw
    line(body, (hx + 0.5, hy - 2), (hx + 3.5, hy - 1.6), P["teal_dark"])  # a heavy brow
    eye(body, hx + 2, hy - 0.5, P["amber"], limp)
    if not limp:
        dot(body, hx + 2.6, hy - 1.1, P["white"])
    dot(body, hx + 2.8, hy + 2, P["white"])  # a tusk
    rim(body, [(cx - 4, cy - 2), (cx - 3, cy - 3), (hx - 2, hy - 3)], P["lime"])
    # The clawed arm: drawn back and up over the head as the wind-up builds,
    # thrown out on the blow, and brought back down after it.
    rest = (cx + 5, cy + 2)
    if phase == 0:
        hand = (rest[0] + (-8) * t, rest[1] + (-10) * t)
    elif phase == 1:
        hand = (cx + fx * 9, cy + fy * 6)
    elif phase == 2:
        hand = toward((cx + fx * 9, cy + fy * 6), rest, t)
    elif anim in ("jump", "fall"):
        hand = (cx + 5, cy - 3 + frame)
    else:
        hand = (cx + 4, cy + 4) if limp else rest
    line(body, (cx + 1, cy - 1), hand, GRUNT[1], width=2)
    for k in (-1, 0, 1):
        dot(body, hand[0] + 1, hand[1] + k, P["sand"])
        dot(body, hand[0] + 2, hand[1] + k, P["white"] if k == 0 else P["sand"])
    if phase == 1:
        claw_swipe(effects, cx, cy, fx, fy, 11)
    return body, effects


def draw_archer(anim, frame, phases, facing, size, ability):
    """A lanky goblin hunched over its bow: a leather jerkin, a bald head
    pushed forward with long ears swept up behind it and a hooked nose, and
    a leather cap. Nothing like a hood, so it never reads as a player."""
    fx, fy = facing_vector(facing)
    body, effects = canvas(size)
    bob, stride = gait(anim, frame)
    phase = phase_of(frame, phases)
    limp = anim == "limp"
    cx, cy = size / 2, size / 2 + bob
    if ability == "bite":
        ox, oy = windup_pose(phase, fx, fy, 1.0, 2.5, phase_t(frame, phases))
        cx += ox
        cy += oy
    feet = size / 2 + 9
    legs(body, cx, cy + 4, feet, 1.5, stride, LEATHER, anim == "move", air=air_of(anim), frame=frame)
    line(body, (cx - 3.5, cy - 1), (cx - 2, cy + 4), LEATHER[2], width=2)  # the quiver
    for k, col in enumerate((P["red"], P["sand"], P["amber"])):
        dot(body, cx - 4.5 + k * 0.7, cy - 2.5 - (k % 2), col)
    poly(body, [(cx - 2.5, cy - 2.5), (cx + 2.0, cy - 3.0), (cx + 3.0, cy + 4), (cx - 3.0, cy + 5)], LEATHER)
    line(body, (cx - 3, cy + 2), (cx + 3, cy + 1.5), P["umber"])
    dot(body, cx + 1, cy + 1.6, P["amber"])
    hx, hy = cx + 2.4, cy - 5.6
    droop = 2.0 if limp else 0.0
    poly(body, [(hx - 1.5, hy - 1.2), (hx - 7.5, hy - 3.5 + droop), (hx - 2.0, hy + 1.4)], GOBLIN)  # the ear
    dot(body, hx - 5.0, hy - 2.6 + droop, P["coral"])
    blob(body, hx, hy, 3.2, 3.0, GOBLIN)
    poly(body, [(hx + 2.2, hy - 0.8), (hx + 5.2, hy + 1.6), (hx + 2.2, hy + 1.8)], GOBLIN)  # the nose
    blob(body, hx - 0.6, hy - 2.2, 2.8, 1.3, LEATHER)  # the cap
    dot(body, hx - 0.6, hy - 3.6, LEATHER[0])  # its knot
    eye(body, hx + 1.4, hy - 0.4, P["yellow"], limp, P["pine"])
    dot(body, hx + 2.2, hy + 2.2, P["pine"])  # the mouth
    shoulder = (cx + 1, cy)
    if ability == "bite":
        if phase == 1:
            claw_swipe(effects, cx + 2, cy - 4, fx, fy, 8, (255, 230, 160, 220))
        line(body, shoulder, (cx + 4, cy + 1), GOBLIN[1])
    elif limp:
        line(body, shoulder, (cx + 3, cy + 3), GOBLIN[1])
    else:
        pull = (2 + 2 * phase_t(frame, phases) if phase == 0 else 0) if ability == "arrow" else 0
        aim = (fx, fy) if ability else (0.9, 0.45)
        hand = (shoulder[0] + aim[0] * 5, shoulder[1] + aim[1] * 5)
        line(body, shoulder, hand, GOBLIN[1])
        nock = side_bow(body, hand, aim, pull, ability == "arrow" and phase == 0)
        if ability == "arrow" and phase == 0:
            line(body, (cx, cy - 1), nock, GOBLIN[1])
        if ability == "arrow" and phase == 1:
            for k in range(3):
                dot(effects, hand[0] + fx * (4 + k * 2), hand[1] + fy * (4 + k * 2), (255, 255, 255, 200 - k * 50))
    return body, effects


# How high the wings are on each frame, -1 up and 1 down: every frame a
# different silhouette.
BAT_FLAPS = {"idle": (-0.8, -0.1, 0.7, 0.0), "move": (-1.0, -0.55, 0.15, 0.85, 0.45, -0.4)}
BAT_STRIKE = (-0.9, -1.0, -1.0, 0.9, 0.5, 0.0, -0.4)


def bat_wing(body, cx, cy, lift, reach, rise, membrane, bone):
    """A wing off the shoulder: its tip up behind the body, straight back,
    or down below it, a scalloped trailing edge, and finger bones."""
    shoulder = (cx - 0.5, cy - 1.0)
    tip = (shoulder[0] - reach + abs(lift) * 2.5, shoulder[1] + lift * 8.0 - rise)
    elbow = (shoulder[0] - reach * 0.45, shoulder[1] + lift * 4.0 - 1.5 - rise * 0.5)
    rear = (cx - 2.5, cy + 1.5)
    inward = lambda p: (p[0] + (shoulder[0] - p[0]) * 0.18, p[1] + (shoulder[1] - p[1]) * 0.18)
    mid = toward(tip, rear, 0.5)
    poly(body, [shoulder, elbow, tip, inward(toward(tip, rear, 0.28)), mid, inward(toward(tip, rear, 0.72)), rear],
         membrane)
    for end in (tip, mid, rear):
        line(body, elbow, end, bone)
    line(body, shoulder, elbow, bone)


def draw_bat(anim, frame, phases, facing, size, ability):
    """Two wings, a dark far one behind the body and a light near one in
    front, beating through a different shape every frame."""
    fx, fy = facing_vector(facing)
    body, effects = canvas(size)
    phase = phase_of(frame, phases)
    ox, oy = windup_pose(phase, fx, fy, 1.5, 3.0, phase_t(frame, phases))
    limp = anim == "limp"
    if anim in BAT_FLAPS:
        lift = BAT_FLAPS[anim][frame % len(BAT_FLAPS[anim])]
    else:
        lift = BAT_STRIKE[frame % len(BAT_STRIKE)]
    cx, cy = size / 2 + ox, size / 2 + oy - lift * 0.8
    if limp:
        # Folded: both wings down along the body.
        poly(body, [(cx - 0.5, cy - 1), (cx - 5, cy + 1), (cx - 3, cy + 4), (cx, cy + 2)],
             (P["plum"], P["umber"], P["ink"]))
    else:
        bat_wing(body, cx, cy, lift * 0.85, 7.0, 1.0, (P["plum"], P["umber"], P["ink"]), P["ink"])
    blob(body, cx, cy, 3.4, 2.8, PURPLE)
    blob(body, cx + 0.5, cy + 0.8, 1.8, 1.4, (P["orchid"], P["orchid"], P["plum"]), flat=True)  # the pale belly
    hx, hy = cx + 2.8, cy - 1.3
    blob(body, hx, hy, 2.0, 1.8, PURPLE)
    line(body, (hx - 0.8, hy - 1.5), (hx - 1.2, hy - 4), P["orchid"])
    line(body, (hx + 0.8, hy - 1.5), (hx + 1.4, hy - 3.8), P["orchid"])
    dot(body, hx - 1.2, hy - 4, P["ink"])
    dot(body, hx + 1.4, hy - 3.8, P["ink"])
    eye(body, hx + 1.0, hy - 0.3, P["yellow"], limp)
    if phase in (0, 1):
        dot(body, hx + 1.6, hy + 1.2, P["white"])  # fangs bared
    dot(body, cx - 0.5, cy + 3, P["umber"])
    dot(body, cx + 1.0, cy + 3, P["umber"])
    if limp:
        poly(body, [(cx - 0.5, cy - 0.5), (cx - 4, cy + 2), (cx - 1, cy + 3)], (P["orchid"], P["orchid"], P["plum"]))
    else:
        bat_wing(body, cx, cy, lift, 9.0, 0.0, (P["orchid"], P["orchid"], P["plum"]), P["plum"])
    if phase == 1:
        claw_swipe(effects, cx, cy, fx, fy, 7, (255, 255, 255, 200))
    return body, effects


def draw_brute(anim, frame, phases, facing, size, ability):
    """A bare hulking ogre: a big jawed head on a humped body, a tan belly
    under a ragged loincloth, a bull's horns curving up off the skull, and a
    knuckled fist. No iron, so it never reads as the warlord."""
    fx, fy = facing_vector(facing)
    body, effects = canvas(size)
    bob, stride = gait(anim, frame)
    phase = phase_of(frame, phases)
    limp = anim == "limp"
    cx, cy = size / 2, size / 2 + bob
    feet = size / 2 + 12
    slam = ability == "ground_slam"
    t = phase_t(frame, phases)
    if ability == "cleave":
        ox, oy = windup_pose(phase, fx, fy, 2.0, 3.0, t)
        cx += ox
        cy += oy
    if slam and phase == 0:
        cy -= round(2 * t)
    legs(body, cx, cy + 7, feet, 4, stride, (P["clay"], P["brown"], P["umber"]), anim == "move", width=3,
         air=air_of(anim), frame=frame)
    if not air_of(anim):
        for side in (-1, 1):  # broad flat feet
            box(body, cx + side * 4 - 2, feet - 1, cx + side * 4 + 2, feet, (P["brown"], P["umber"], P["ink"]))
    shoulder = (cx + 2, cy - 4)
    rest = (cx + 8, cy + 5)
    if slam and phase == 0:
        fist = toward(rest, (cx + 1, cy - 17), t)
    elif slam and phase == 1:
        fist = (cx + 9, feet - 2)
    elif slam and phase == 2:
        fist = toward((cx + 9, feet - 2), rest, t)
    elif ability == "cleave" and phase == 0:
        fist = toward(rest, (cx - 9, cy - 10), t)
    elif ability == "cleave" and phase == 1:
        fist = (cx + fx * 15, cy + fy * 10)
    elif ability == "cleave" and phase == 2:
        fist = toward((cx + fx * 15, cy + fy * 10), rest, t)
    elif anim in ("jump", "fall"):
        fist = (cx + 9, cy - 2 + frame * 2)
    else:
        fist = rest
    # Far arm, behind the body, hanging to a fist by the knee.
    line(body, (cx - 3, cy - 2), (cx - 8, cy + 6), HIDE[2], width=3)
    blob(body, cx - 8, cy + 7, 2.4, 2.4, HIDE)
    blob(body, cx - 1, cy + 1, 10.5, 9.5, HIDE)
    blob(body, cx - 6, cy - 4, 6, 5, HIDE)  # shoulder hump
    blob(body, cx + 3, cy + 4, 5, 4.6, (P["peach"], P["sand"], P["tan"]))
    line(body, (cx + 1, cy + 2), (cx + 4, cy + 5), P["clay"])  # a scar
    box(body, cx - 7, cy + 6, cx + 7, cy + 8, LEATHER)
    for dx in (-5, -1, 3, 6):
        dot(body, cx + dx, cy + 9, LEATHER[2])  # ragged hem
    dot(body, cx + 1, cy + 7, P["amber"])
    dot(body, cx + 1, cy + 6, P["yellow"])
    hx, hy = cx + 6, cy - 7
    # The far horn behind the skull, then the head, then the near horn: two
    # crescents curving out and up, thick at the root and pale at the tip.
    tapered(body, (hx - 2.5, hy - 4.0), (hx - 7.5, hy - 4.5), (hx - 6.5, hy - 10.5), (P["sand"], P["tan"], P["clay"]),
            base=3.0, tip=0.8)
    blob(body, hx, hy, 6.2, 5.2, HIDE)
    blob(body, hx + 2, hy + 3, 4, 2.2, (P["sand"], P["tan"], P["clay"]), flat=True)  # jaw, paler than the skull
    line(body, (hx - 1, hy - 2.5), (hx + 5, hy - 2), P["dusk"])  # brow ridge
    line(body, (hx + 2, hy + 4.5), (hx + 5, hy + 4.5), P["dusk"])  # mouth
    eye(body, hx + 3, hy - 1, P["amber"], limp, P["dusk"])
    if not limp:
        dot(body, hx + 3.6, hy - 1.6, P["white"])
    dot(body, hx + 5, hy + 1, P["dusk"])  # nostril
    for tx in (hx + 3.5, hx + 5):  # tusks up from the jaw
        dot(body, tx, hy + 3, P["white"])
        dot(body, tx, hy + 2, P["sand"])
    poly(body, [(hx - 4, hy - 1), (hx - 7, hy - 3), (hx - 4, hy + 2)], HIDE)  # ear
    tapered(body, (hx + 1.0, hy - 4.0), (hx + 6.5, hy - 5.0), (hx + 5.5, hy - 11.0), BONE, base=3.2, tip=0.8)
    for root in ((hx + 1.6, hy - 4.6), (hx - 3.0, hy - 4.6)):
        dot(body, *root, P["clay"])  # a dark band at each root
    rim(body, [(hx - 3, hy - 4), (cx - 8, cy - 6), (cx - 5, cy - 7)], P["sand"])
    # Near arm: thick, with a leather wristband and a knuckled fist.
    line(body, shoulder, fist, HIDE[1], width=5)
    mx, my = toward(shoulder, fist, 0.62)
    dot(body, mx, my, LEATHER[1])
    dot(body, mx + 1, my, P["amber"])
    blob(body, fist[0], fist[1], 3.8, 3.8, HIDE)
    for kx in (-2, 0, 2):
        dot(body, fist[0] + kx, fist[1] - 3, P["sand"])
    dot(body, fist[0] - 2, fist[1] - 2, P["sand"])
    if slam and phase == 1:
        for k in range(12):
            angle = k / 12 * math.tau
            dot(effects, cx + math.cos(angle) * 16, feet - 1 + math.sin(angle) * 4, (255, 230, 160, 230))
        for k in (-14, -8, 8, 14):
            line(effects, (cx + k, feet), (cx + k * 1.2, feet - 5), (255, 240, 200, 200))
    if ability == "cleave" and phase == 1:
        claw_swipe(effects, cx, cy, fx, fy, 18)
    return body, effects


def draw_imp(anim, frame, phases, facing, size, ability):
    """A fire imp the colour of embers: bat wings, a spaded tail, horns, and
    a belly glowing like coals."""
    fx, fy = facing_vector(facing)
    body, effects = canvas(size)
    phase = phase_of(frame, phases)
    t = phase_t(frame, phases)
    limp = anim == "limp"
    hover = round(wave(anim, frame, 1.0)) if anim in ("idle", "move") else 0
    cx, cy = size / 2, size / 2 + hover
    if ability == "claw":
        ox, oy = windup_pose(phase, fx, fy, 1.0, 2.5, t)
        cx += ox
        cy += oy
    flap = round(wave(anim, frame, 2.5, math.pi / 2)) if anim in ("idle", "move") else (-2, 0, 2, 0)[frame % 4]
    if limp:
        flap = 4
    for k, ramp in ((0, (P["brown"], P["umber"], P["umber"])), (2, (P["rust"], P["brown"], P["umber"]))):
        poly(body, [(cx - 1, cy - 2), (cx - 10 + k, cy - 7 + flap), (cx - 8 + k, cy + 1 + flap), (cx - 2, cy + 1)], ramp)
    curve(body, (cx - 2, cy + 4), (cx - 6, cy + 7), (cx - 7, cy + 3), P["brown"])
    blob(body, cx, cy + 1, 3.5, 4, IMP)
    blob(body, cx + 1.5, cy - 4, 3, 2.8, IMP)
    line(body, (cx + 0.5, cy - 6), (cx - 1, cy - 9), P["sand"])
    line(body, (cx + 2.5, cy - 6), (cx + 3, cy - 9), P["sand"])
    dot(body, cx - 0.5, cy - 7.5, P["brown"])
    dot(body, cx + 3, cy - 7.5, P["brown"])
    eye(body, cx + 3.2, cy - 4.5, P["yellow"], limp, P["umber"])
    if not limp:
        dot(body, cx + 3.6, cy - 4.9, P["white"])
    for k in (0.4, 0.7):
        dot(body, cx - 1 - 6 * k, cy - 2 + (-4 + flap) * k, P["orange_brown"])
    blob(body, cx + 0.5, cy + 1.8, 1.9, 2.2, FIRE if not limp else (P["clay"],) * 3, flat=True)  # the coal belly
    dot(body, cx - 7, cy + 3, P["amber"])
    dot(body, cx - 7, cy + 2, P["yellow"])
    hand = (cx + fx * 4, cy + fy * 3) if ability else ((cx + 3, cy + 4) if limp else (cx + 4, cy + 1))
    line(body, (cx + 1, cy), hand, P["rust"])
    # Fire grows in its hands through the wind-up and is thrown on the blow.
    if ability == "firebolt":
        if phase == 0:
            blob(effects, hand[0], hand[1], 1.0 + 2.5 * t, 1.0 + 2.5 * t, FIRE)
        elif phase == 1:
            blob(effects, hand[0] + fx * 4, hand[1] + fy * 4, 2.5, 2.5, FIRE)
            line(effects, hand, (hand[0] - fx * 4, hand[1] - fy * 4), (255, 200, 80, 180))
        elif t < 0.5:
            dot(effects, hand[0] + fx * 2, hand[1] + fy * 2 - 2, (255, 180, 80, 160))  # a wisp of smoke
    if ability == "claw" and phase == 1:
        claw_swipe(effects, cx, cy, fx, fy, 9)
    return body, effects


def slime_dome(body, cx, floor, half, height, limp=False, look=1):
    """A dome sitting on its floor, widest where it meets it, with a face on
    the side it faces: two eyes and a small mouth, and a glint top left."""
    top = floor - height
    pixels = body.load()
    for y in range(int(math.floor(top)), int(math.ceil(floor))):
        t = (y + 0.5 - top) / height
        if not 0.0 <= t <= 1.0:
            continue
        across = half * math.sqrt(max(0.0, 1.0 - (1.0 - t) ** 2))
        if t > 0.8:
            across += (t - 0.8) * 2.5  # the foot spreading over the floor
        for x in range(int(cx - across - 1), int(cx + across + 2)):
            if abs(x + 0.5 - cx) <= across and 0 <= x < body.width and 0 <= y < body.height:
                pixels[x, y] = shade_pick(SLIME, (x + 0.5 - cx) / max(half, 1.0), (t - 0.5) * 1.8)
    if height >= 5:
        blob(body, cx + half * 0.1, floor - height * 0.3, half * 0.45, height * 0.16, (P["lime"], P["green"], P["green"]),
             flat=True)
        dot(body, cx - half * 0.2, floor - height * 0.25, P["yellow"])
        dot(body, cx + half * 0.35, floor - height * 0.42, P["yellow"])
    blob(body, cx - half * 0.42, top + height * 0.3, max(half * 0.18, 0.8), max(height * 0.1, 0.6),
         (P["white"],) * 3, flat=True)
    eye_y = floor - height * 0.58
    for k, ex in enumerate((cx + half * 0.15 * look, cx + half * 0.55 * look)):
        if limp:
            for d in (-1, 1):
                dot(body, ex + d * 0.5, eye_y + d * 0.5, P["pine"])
                dot(body, ex - d * 0.5, eye_y + d * 0.5, P["pine"])
            continue
        dot(body, ex, eye_y, P["white"])
        dot(body, ex, eye_y - 1, P["white"])
        dot(body, ex + 0.6 * look, eye_y, P["ink"])
    if height >= 5 and not limp:
        mouth = floor - height * 0.3
        line(body, (cx + half * 0.25 * look, mouth), (cx + half * 0.45 * look, mouth), P["pine"])


def draw_slime(anim, frame, phases, facing, size, ability):
    """A dome of jelly with a face, squashed and stretched by its hops: it
    breathes standing still, gathers itself to hop, and splats."""
    body, effects = canvas(size)
    phase = phase_of(frame, phases)
    floor = size / 2 + 6
    lift = 0
    if anim == "move":
        half, height = ((10, 6), (9, 8), (8, 10), (7, 11), (8, 9), (11, 5.5))[frame % 6]
        lift = (0, 1, 3, 4, 2, 0)[frame % 6]
    elif anim == "land":
        half, height = ((12, 5), (11, 6.5))[frame % 2]
    elif anim == "jump":
        half, height = ((7, 11), (7.5, 10.5))[frame % 2]
    elif anim == "fall":
        half, height = ((8, 9.5), (8.5, 9))[frame % 2]
    elif ability == "splat":
        # Gathering itself up, tallest just before it drops.
        half, height = ((9, 8), (8, 10), (6.5, 12.5), (14, 4.5), (12, 5.5), (11, 6.5), (10, 7.5))[frame % 7]
        lift = (0, 2, 4, 0, 0, 0, 0)[frame % 7]
    elif anim == "limp":
        half, height = 11, 6
    else:
        half, height = ((9.0, 9.0), (9.4, 8.5), (9.8, 8.0), (9.4, 8.5))[frame % 4]
    slime_dome(body, size / 2, floor - lift, half, height, limp=anim == "limp")
    if anim == "fall":
        dot(body, size / 2 - half * 0.6, floor + 1, P["lime"])  # a drip trailing
    if ability == "splat" and phase == 1:
        for k in range(10):
            angle = math.pi + k / 9 * math.pi
            dot(effects, size / 2 + math.cos(angle) * 13, floor - 1 + math.sin(angle) * 5, (190, 240, 120, 220))
    return body, effects


def draw_wolf(anim, frame, phases, facing, size, ability):
    """A grey wolf, darker than any seat's cloak: a pale ruff, a dark back,
    and four legs that gallop on the ground and reach in the air."""
    fx, fy = facing_vector(facing)
    body, effects = canvas(size)
    bob, stride = gait(anim, frame)
    phase = phase_of(frame, phases)
    limp = anim == "limp"
    cx, cy = size / 2, size / 2 + bob
    feet = size / 2 + 5
    crouch = 0.0
    stretch = 0.0
    t = phase_t(frame, phases)
    if ability == "pounce":
        # Down on its haunches as it gathers, stretched out in the leap, and
        # pulling itself together after.
        crouch = 3.0 * t if phase == 0 else 0.0
        stretch = 4.0 if phase == 1 else (3.0 * (1 - t) if phase == 2 else 0.0)
        cy += crouch - (2 if phase == 1 else 0)
    if ability == "bite":
        ox, _ = windup_pose(phase, fx, fy, 1.0, 2.0, t)
        cx += ox
    if anim == "jump":
        stretch = 2.0
    moving = anim == "move" or (ability == "pounce" and phase == 1)
    for k, (offset, shift) in enumerate(((-4.5, 0.0), (4.0, math.pi / 2))):
        for side in (-1, 1):
            swing = math.sin(stride + shift + (0 if side > 0 else math.pi)) * 2 if moving else 0
            if (ability == "pounce" and phase == 1) or anim == "jump":
                swing = 3 * (1 if offset > 0 else -1)
            drop = 0.0
            if anim == "fall":
                swing = (1.5 if offset > 0 else -1.0) + side * 0.5 * frame
                drop = 0.5
            if limp:
                swing = side * 0.5
            far = side < 0
            ramp = (P["dusk"], P["night"], P["night"]) if far else WOLF
            line(body, (cx + offset + (0.5 if far else 0), cy + 1), (cx + offset + swing, feet - crouch * 0.4 + drop),
                 ramp[1 if not far else 2])
    blob(body, cx - stretch * 0.3, cy, 7.5 + stretch * 0.5, 3.9, WOLF)
    tail_up = -2 if anim == "jump" else (1 if limp else 0)
    curve(body, (cx - 7, cy - 1), (cx - 10, cy - 4 - tail_up), (cx - 11, cy - 1 + tail_up), P["slate"])
    line(body, (cx - 8, cy - 2), (cx - 11, cy - 3 + tail_up), P["steel"])
    hx, hy = cx + 7 + stretch * 0.6, cy - 2 + (1 if phase == 0 else 0) + (1 if limp else 0)
    blob(body, hx, hy, 3.6, 3.1, WOLF)
    poly(body, [(hx + 1, hy - 1), (hx + 6.5, hy + 0.5), (hx + 1, hy + 2.2)], WOLF)  # the snout
    line(body, (hx - 1, hy - 2), (hx - 2, hy - 5), P["slate"])  # an ear
    poly(body, [(hx - 3, hy - 2), (hx - 1, hy + 1), (hx - 3, hy + 2), (hx - 4, hy)], RUFF)
    for dx in range(-6, 5):
        dot(body, cx + dx, cy - 3, P["dusk"] if dx % 2 == 0 else P["slate"])
    eye(body, hx + 1.4, hy - 1.4, P["amber"], limp)
    dot(body, hx + 6, hy + 0.5, P["ink"])
    line(body, (hx + 2, hy + 1.8), (hx + 5.5, hy + 1.8), P["dusk"])
    dot(body, hx + 4, hy + 2.4, P["white"])
    dot(body, hx + 5, hy + 0.2, P["white"])
    dot(body, cx - 10, cy - 2, P["ink"])
    if (ability == "bite" and phase == 1) or (ability == "pounce" and phase == 1):
        claw_swipe(effects, hx, hy, fx, fy, 6, (255, 255, 255, 210))
    return body, effects


def draw_totem(anim, frame, phases, facing, size, ability):
    """A carved post: tapered segments on a stone plinth, feathered side
    wings, and faces with inset sockets, a nose, and a toothed mouth. Its
    eyes pulse while it waits and flare as it shoots."""
    fx, fy = facing_vector(facing)
    body, effects = canvas(size)
    phase = phase_of(frame, phases)
    cx, cy = size / 2, size / 2
    box(body, cx - 9, cy + 11, cx + 9, cy + 13, (P["steel"], P["slate"], P["dusk"]))
    dot(body, cx - 6, cy + 11, P["silver"])
    box(body, cx - 6, cy - 12, cx + 7, cy - 1, TOTEM_WOOD)   # upper segment
    box(body, cx - 7, cy, cx + 7, cy + 11, TOTEM_WOOD)       # lower segment
    line(body, (cx - 7, cy - 0.5), (cx + 7, cy - 0.5), P["umber"])  # segment seam
    for wing in (-1, 1):
        ramp = (P["orange_brown"], P["rust"], P["brown"])
        poly(body, [(cx + wing * 6, cy - 10), (cx + wing * 14, cy - 13), (cx + wing * 13, cy - 8),
                    (cx + wing * 10, cy - 9), (cx + wing * 11, cy - 5), (cx + wing * 6, cy - 4)], ramp)
        poly(body, [(cx + wing * 7, cy + 2), (cx + wing * 12, cy), (cx + wing * 11, cy + 5), (cx + wing * 7, cy + 6)], ramp)
        dot(body, cx + wing * 12, cy - 9, P["amber"])
        dot(body, cx + wing * 10, cy + 3, P["sand"])
    box(body, cx - 1, cy - 15, cx + 1, cy - 12, TOTEM_WOOD)  # carved finial
    dot(body, cx, cy - 14, P["yellow"])
    if anim == "limp":
        glow = P["umber"]
    elif ability:
        glow = (P["amber"], P["yellow"], P["white"], P["amber"], P["orange"])[beat(frame, phases)]
    else:
        glow = (P["orange"], P["amber"], P["yellow"], P["amber"])[frame % 4]
    line(body, (cx - 5, cy + 7), (cx - 5, cy + 9), P["brown"])
    line(body, (cx + 5, cy - 9), (cx + 5, cy - 7), P["brown"])
    line(body, (cx - 2, cy + 8), (cx - 1, cy + 10), P["umber"])
    for face_y, big in ((cy - 7, True), (cy + 4, False)):
        box(body, cx - 4, face_y - 2, cx + 4, face_y, (P["umber"], P["umber"], P["ink"]))
        dot(body, cx - 2.5, face_y - 1, glow)
        dot(body, cx + 2.5, face_y - 1, glow)
        if big and glow == P["yellow"] or (big and ability and phase == 1):
            dot(body, cx - 2.5, face_y - 2, P["white"])
        box(body, cx - 0.5, face_y, cx + 0.5, face_y + 1.5, (P["tan"], P["clay"], P["brown"]))
        mouth = 2 if ability and phase in (0, 1) else 1
        box(body, cx - 3, face_y + 2, cx + 3, face_y + 2 + mouth, (P["umber"], P["umber"], P["ink"]))
        for tx in (-2, 0, 2):
            dot(body, cx + tx, face_y + 2, P["sand"])
    if not ability and anim != "limp" and frame % 4 == 2:
        for dx in (-2.5, 2.5):  # the glow at its brightest, haloed
            dot(effects, cx + dx, cy - 9, (255, 220, 120, 120))
    if ability and phase == 1:
        for spread in (-1, 0, 1):
            angle = math.radians(screen_degrees(fx, fy) + spread * 14)
            for k in range(3):
                dot(effects, cx + math.cos(angle) * (10 + k * 3), cy - 7 + math.sin(angle) * (10 + k * 3),
                    (255, 220, 120, 230 - k * 60))
    return body, effects


def draw_shaman(anim, frame, phases, facing, size, ability):
    fx, fy = facing_vector(facing)
    body, effects = canvas(size)
    bob, stride = gait(anim, frame)
    phase = phase_of(frame, phases)
    limp = anim == "limp"
    cx, cy = size / 2, size / 2 + bob
    feet = size / 2 + 6.3
    legs(body, cx, cy + 3, feet, 1.5, stride, LEATHER, anim == "move", air=air_of(anim), frame=frame)
    # A ragged robe with bone toggles, a skull for a face, feathers, and a staff.
    poly(body, [(cx - 2, cy - 3), (cx + 3, cy - 3), (cx + 4, cy + 5), (cx - 5, cy + 5)], (P["clay"], P["brown"], P["umber"]))
    for k in (-4, -1, 2):
        dot(body, cx + k, cy + 5, P["umber"])
    for ty in (cy, cy + 2.5):
        dot(body, cx + 1, ty, P["sand"])
        dot(body, cx + 2, ty, P["sand"])
    blob(body, cx + 1, cy - 5.5, 3, 3, BONE)
    eye(body, cx + 2.5, cy - 6, P["amber"], limp)
    dot(body, cx + 1.2, cy - 6.2, P["ink"])
    line(body, (cx + 1, cy - 3.5), (cx + 3.5, cy - 3.5), P["umber"])
    dot(body, cx + 2, cy - 3.5, P["white"])  # a tooth
    rim(body, [(cx - 2, cy - 7), (cx - 3, cy - 6)], P["sand"])
    for k, color in enumerate((P["red"], P["amber"], P["red"])):
        line(body, (cx - 1 - k, cy - 8), (cx - 3 - k - (1 if anim == "fall" else 0), cy - 12 + k), color)
    # The staff: raised high to call, thrust out to throw fire.
    if phase == 0:
        top = (cx + 3, cy - 14)
    elif phase == 1:
        top = (cx + fx * 11, cy - 3 + fy * 8)
    elif limp:
        top = (cx + 7, cy - 4)
    else:
        top = (cx + 6, cy - 9 - (1 if anim == "jump" else 0))
    bottom = (top[0] - (top[0] - cx) * 0.2 - 1, feet - (2 if anim == "jump" else 0))
    line(body, bottom, top, WOOD[1])
    calling = ability == "call_bats"
    dot(body, *top, P["orchid"] if calling else P["amber"])
    dot(body, top[0], top[1] - 1, P["white"])
    dot(body, top[0] + 1, top[1], P["white"] if calling else P["yellow"])
    line(body, (top[0] - 2, top[1] + 2), (top[0] + 2, top[1] + 2), WOOD[2])  # binding under the stone
    step = beat(frame, phases)
    if calling and phase in (0, 1):
        for k in range(5):
            angle = k / 5 * math.tau + frame
            dot(effects, top[0] + math.cos(angle) * (3 + step), top[1] + math.sin(angle) * (3 + step), (220, 120, 255, 220))
    if ability == "firebolt":
        t = phase_t(frame, phases)
        if phase == 0:
            blob(effects, top[0], top[1], 1.0 + 2.5 * t, 1.0 + 2.5 * t, FIRE)
        elif phase == 1:
            blob(effects, top[0] + fx * 4, top[1] + fy * 4, 2.5, 2.5, FIRE)
    return body, effects


def warlord_crown(layer, hx, hy):
    """A band, three spikes, and a red centre stone."""
    line(layer, (hx - 4, hy - 5), (hx + 4, hy - 5), P["amber"], width=2)
    for k, sx in enumerate((-3, 0, 3)):
        line(layer, (hx + sx, hy - 6), (hx + sx, hy - 8 - (1 if k == 1 else 0)), P["amber"])
        dot(layer, hx + sx, hy - 9 - (1 if k == 1 else 0), P["yellow"])
    dot(layer, hx, hy - 5, P["red"])


def draw_warlord(anim, frame, phases, facing, size, ability):
    """The armoured chieftain to the brute's bare ogre: a wine cape, a
    riveted breastplate with a gold-trimmed pauldron, iron tassets, a
    bearded jaw, a crown, and a great axe."""
    fx, fy = facing_vector(facing)
    body, effects = canvas(size)
    bob, stride = gait(anim, frame)
    phase = phase_of(frame, phases)
    limp = anim == "limp"
    cx, cy = size / 2, size / 2 + bob
    feet = size / 2 + 14
    if ability in ("cleave", "charge"):
        ox, oy = windup_pose(phase, fx, fy, 2.5, 3.5, phase_t(frame, phases))
        cx += ox
        cy += oy
    legs(body, cx, cy + 8, feet, 4.5, stride, IRON, anim == "move" or (ability == "charge" and phase == 1), width=3,
         air=air_of(anim), frame=frame)
    sway = 1 if anim == "move" and frame % 2 else 0
    lift = -3 if anim == "fall" else 0
    poly(body, [(cx - 4, cy - 7), (cx + 4, cy - 7), (cx - 2, cy + 10), (cx - 11 - sway, cy + 11 + lift),
                (cx - 10 - sway, cy - 2)], (P["wine"], P["wine"], P["umber"]))
    blob(body, cx - 1, cy + 1, 11, 10, OGRE)
    poly(body, [(cx - 6, cy - 7), (cx + 7, cy - 7), (cx + 9, cy + 3), (cx + 2, cy + 8), (cx - 6, cy + 5)], IRON)
    line(body, (cx - 4, cy - 6), (cx + 1, cy - 6), P["silver"])  # plate highlight, kept short
    line(body, (cx - 6, cy + 5), (cx + 2, cy + 8), P["amber"])  # gold lower trim
    line(body, (cx - 6, cy + 5), (cx + 8, cy - 4), P["red"], width=2)  # sash
    dot(body, cx + 1, cy, P["amber"])
    dot(body, cx + 1, cy - 1, P["yellow"])
    for rx, ry in ((-3, -3), (5, -2), (-2, 3)):
        dot(body, cx + rx, cy + ry, P["dusk"])
    for tx in (-5, 0, 5):
        box(body, cx + tx - 1.5, cy + 7, cx + tx + 1.5, cy + 10, IRON)
        dot(body, cx + tx, cy + 10, P["dusk"])
    hx, hy = cx + 6, cy - 9
    if ability == "war_cry" and phase in (0, 1):
        hy -= 2
    for dx in (-5, -2, 1, 4):
        dot(body, cx + dx, cy - 8, P["umber"])
    blob(body, hx, hy, 5.8, 5.0, OGRE)
    poly(body, [(hx - 1, hy + 3), (hx + 5, hy + 3), (hx + 3, hy + 7), (hx + 1, hy + 7)], (P["brown"], P["umber"], P["ink"]))
    line(body, (hx - 1, hy - 2), (hx + 4, hy - 1.5), P["dusk"])
    eye(body, hx + 3, hy - 1, P["red"], limp)
    if not limp:
        dot(body, hx + 3.5, hy - 1.5, P["white"])
    dot(body, hx + 4, hy + 2, P["white"])  # tusk, through the beard
    for root, tip in (((hx - 3, hy - 3), (hx - 6, hy - 8)), ((hx + 2, hy - 4), (hx + 4, hy - 9))):
        line(body, root, tip, P["sand"], width=2)
    if not limp:
        warlord_crown(body, hx, hy)
    if ability == "war_cry" and phase in (0, 1):
        for k in range(3):
            swoosh(effects, hx + 3, hy, 6 + k * 3, -40, 40, (255, 230, 160, 200 - k * 50))
    shoulder = (cx + 3, cy - 4)
    blob(body, shoulder[0], shoulder[1], 4.5, 4, IRON)
    dot(body, shoulder[0] - 1, shoulder[1] - 3, P["amber"])
    rest = (cx + 9, cy + 6)
    t = phase_t(frame, phases)
    raised = {"ground_slam": (cx + 1, cy - 20), "cleave": (cx - 12, cy - 12), "war_cry": (cx + 4, cy - 18),
              "charge": (cx + 13, cy + 2)}
    struck = {"ground_slam": (cx + 12, feet - 4), "cleave": (cx + fx * 18, cy + fy * 12), "war_cry": (cx + 4, cy - 18),
              "charge": (cx + 13, cy + 2)}
    if ability in raised and phase == 0:
        grip = toward(rest, raised[ability], t)
    elif ability in struck and phase == 1:
        grip = struck[ability]
    elif ability in struck and phase == 2:
        grip = toward(struck[ability], rest, t)
    elif anim in ("jump", "fall"):
        grip = (cx + 10, cy - 4 + frame * 2)
    elif limp:
        grip = (cx + 8, cy + 9)
    else:
        grip = rest
    line(body, shoulder, grip, OGRE[1], width=4)
    blob(body, grip[0], grip[1], 2.5, 2.5, OGRE)
    haft = (grip[0] - shoulder[0], grip[1] - shoulder[1])
    length = math.hypot(*haft) or 1.0
    ux, uy = haft[0] / length, haft[1] / length
    head = (grip[0] + ux * 7, grip[1] + uy * 7)
    line(body, grip, head, WOOD[2], width=2)
    poly(body, [(head[0] - uy * 6, head[1] + ux * 6), (head[0] + ux * 5, head[1] + uy * 5),
                (head[0] + uy * 6, head[1] - ux * 6), (head[0] + ux * 1, head[1] + uy * 1)], STEEL)
    dot(body, head[0] + ux * 4, head[1] + uy * 4, P["white"])
    dot(body, head[0] - ux * 3, head[1] - uy * 3, P["slate"])  # back spike base
    if ability == "ground_slam" and phase == 1:
        for k in range(14):
            angle = k / 14 * math.tau
            dot(effects, cx + math.cos(angle) * 20, feet - 1 + math.sin(angle) * 5, (255, 230, 160, 230))
    if ability == "cleave" and phase == 1:
        claw_swipe(effects, cx, cy, fx, fy, 22)
    if ability == "charge" and phase == 1:
        for k in (-6, 0, 6):
            line(effects, (cx - 12, cy + k), (cx - 20, cy + k), (255, 255, 255, 160))
    return body, effects


def draw_target(anim, frame, phases, facing, size, ability):
    """A bullseye of painted straw on a short stake, bobbing a little."""
    body, effects = canvas(size)
    cx, cy = size / 2, size / 2 + (0.5 if frame % 2 else 0)
    line(body, (cx, cy + 4), (cx, cy + 10), WOOD[2], width=2)
    blob(body, cx, cy, 6, 6, (P["sand"], P["tan"], P["clay"]))
    blob(body, cx, cy, 4.2, 4.2, (P["coral"], P["red"], P["wine"]), flat=True)
    blob(body, cx, cy, 2.6, 2.6, (P["white"], P["silver"], P["sand"]), flat=True)
    blob(body, cx, cy, 1.2, 1.2, (P["red"], P["red"], P["wine"]), flat=True)
    dot(body, cx - 2.5, cy - 3.5, P["white"])
    for dx, dy in ((-4, 2), (3, 4), (-2, 5), (5, -2)):
        dot(body, cx + dx, cy + dy, P["tan"])
    dot(body, cx, cy, P["white"])
    return body, effects


MONSTER_ARTISTS = {
    "grunt": draw_grunt, "archer": draw_archer, "bat": draw_bat, "brute": draw_brute, "imp": draw_imp, "slime": draw_slime,
    "wolf": draw_wolf, "totem": draw_totem, "shaman": draw_shaman, "warlord": draw_warlord, "target": draw_target,
}


def raw_monster(name: str, anim: str, frame: int = 0, facing: int = 0, phases=None, ability=None):
    return MONSTER_ARTISTS[name](anim, frame, phases, facing, MONSTER_FRAMES[name], ability)


def hurt_frame(name: str, frame: int, size: int) -> Image.Image:
    """Rocked back from a blow: the standing pose thrown back and squashed a
    pixel, white with the hit on the first frame, and pain marks over it."""
    standing, _ = raw_monster(name, "idle")
    left, top, right, bottom = standing.getbbox() or (0, 0, size, size)
    recoil = (-2, -1)[frame % 2]
    body = squashed(moved(standing, recoil, 0), 1.04, 0.93, bottom, (left + right) / 2 + recoil)
    if frame % 2 == 0:
        body = whiten(body, 0.45)
    out = outlined(body)
    cx = (left + right) / 2 + recoil
    for k, (dx, dy) in enumerate(((-3, -2), (0, -3), (3, -2))):
        line(out, (cx + dx * 1.5, top - 1 + dy), (cx + dx * 2.0, top - 3 + dy * 1.5), (255, 240, 170, 230 - k * 30))
    return out


# How each kind goes down after the blow, frame by frame: degrees turned
# counter-clockwise (onto its back, for a figure facing right) and pixels
# off the ground. "heavy" kinds drop to their knees first; flyers tumble
# about their middle; the wolf rolls over.
DEATHS = {"grunt": "topple", "archer": "topple", "shaman": "topple", "imp": "tumble", "bat": "tumble",
          "brute": "heavy", "warlord": "heavy", "wolf": "roll", "slime": "splat", "totem": "crumble", "target": "burst"}
FALLS = {
    "topple": ((24, 1.5), (60, 2), (90, 0), (90, 1), (90, 0)),
    "heavy": (("kneel", 0), (35, 0), (72, 0), (90, 0), (90, 0)),
    "tumble": ((55, -1), (120, -2), (180, -1), (180, 0), (180, 0)),
    "roll": ((50, 2), (120, 2), (180, 0), (180, 1), (180, 0)),
}


def settle(layer: Image.Image, size: int, floor: float, lift: float, centre: float) -> Image.Image:
    """`layer` set down with its lowest pixel `lift` above `floor`, centred
    on `centre`."""
    box_ = layer.getbbox()
    if box_ is None:
        return layer
    left, _, right, bottom = box_
    return moved(layer, centre - (left + right) / 2, floor - lift - bottom)


def dead_frame(name: str, frame: int, size: int) -> Image.Image:
    """Going down over DEAD_FRAMES frames, each kind its own way, posed
    first and outlined after so the edge stays whole."""
    standing, _ = raw_monster(name, "idle")
    left, top, right, bottom = standing.getbbox() or (0, 0, size, size)
    cx = (left + right) / 2
    style = DEATHS.get(name, "topple")
    if frame == 0:
        # The blow: rocked back a pixel, flattened a little, white with it.
        return outlined(whiten(squashed(moved(standing, -1, 0), 1.06, 0.92, bottom, cx - 1), 0.55))
    if style == "splat":
        return slime_splat(frame, size)
    if style == "crumble":
        return totem_crumble(frame, size)
    if style == "burst":
        return target_burst(frame, size)
    limp, _ = raw_monster(name, "limp")
    turn, lift = FALLS[style][frame - 1]
    flyer = style == "tumble"
    if turn == "kneel":
        # Down on its knees, sagging, the weapon slipping.
        body = squashed(limp, 1.08, 0.84, bottom, cx)
    else:
        pivot = (cx, (top + bottom) / 2) if flyer or style == "roll" else (cx, bottom)
        body = despeckle(turned(limp, turn, pivot))
        if flyer:
            # Falling as it turns, a few pixels lower each frame.
            body = settle(body, size, min(bottom + 2, size - 1), 2 - frame * 0.5 if frame < 4 else 0, size / 2)
        else:
            behind = 0.18 * (bottom - top) * math.sin(math.radians(turn))
            body = settle(body, size, bottom, lift, size / 2 - behind * 0.5)
            if frame == 3 and turn == 90:
                body = squashed(body, 1.05, 0.88, bottom, size / 2)
    out = outlined(body)
    if name == "warlord" and frame >= 2:
        # The crown comes off and rolls away.
        crown = Image.new("RGBA", (size, size), CLEAR)
        spot = ((size / 2 + 12, bottom - 10), (size / 2 + 16, bottom - 4), (size / 2 + 18, bottom),
                (size / 2 + 19, bottom), (size / 2 + 19, bottom))[frame - 1]
        warlord_crown(crown, spot[0], spot[1] + 9)
        out.alpha_composite(outlined(crown))
    return darken(out, 0.12 * max(0, frame - 2)) if frame >= 3 else out


def slime_splat(frame: int, size: int) -> Image.Image:
    """Bursting flat: wider and lower each frame with its eyes crossed out,
    droplets thrown up and coming down, and a puddle left."""
    body = Image.new("RGBA", (size, size), CLEAR)
    floor = size / 2 + 6
    half, height = ((12.5, 5.0), (14.0, 3.4), (14.8, 2.6), (15.2, 2.2), (15.2, 2.0))[frame - 1]
    slime_dome(body, size / 2, floor, half, height, limp=True)
    out = outlined(body)
    drops = ((-9, -6), (-3, -9), (4, -8), (10, -5))
    rise = (0.0, 1.0, 1.4, 0.7, 0.0)[frame - 1]
    for dx, dy in drops:
        if frame <= 3:
            dot(out, size / 2 + dx * (0.6 + 0.2 * frame), floor + dy * rise * 0.6 - 2, P["lime"])
            dot(out, size / 2 + dx * (0.6 + 0.2 * frame), floor + dy * rise * 0.6 - 1, P["green"])
        elif frame == 4:
            dot(out, size / 2 + dx * 1.4, floor - 1, P["lime"])
    return darken(out, 0.1 * max(0, frame - 3))


def only_on(marks: Image.Image, layer: Image.Image) -> Image.Image:
    """`marks` only where `layer` is opaque: cracks in a surface."""
    result = Image.new("RGBA", marks.size, CLEAR)
    source = marks.load()
    alpha = layer.getchannel("A").load()
    pixels = result.load()
    for y in range(marks.height):
        for x in range(marks.width):
            if alpha[x, y] and source[x, y][3]:
                pixels[x, y] = source[x, y]
    return result


def totem_crumble(frame: int, size: int) -> Image.Image:
    """Cracking through, the upper post breaking into chunks that fall to
    the ground round the stump, and the stump sinking into its plinth."""
    post, _ = raw_monster("totem", "limp")
    cx, cy = size / 2, size / 2
    seam, plinth_top, split = int(cy), int(cy + 11), int(cy - 6)

    def part(x0, y0, x1, y1):
        layer = Image.new("RGBA", (size, size), CLEAR)
        piece = post.crop((x0, y0, x1, y1))
        layer.paste(piece, (x0, y0), piece)
        return layer

    cracks = Image.new("RGBA", (size, size), CLEAR)
    line(cracks, (cx + 1, cy - 12), (cx - 1, cy - 6), P["umber"])
    line(cracks, (cx - 1, cy - 6), (cx + 2, cy - 1), P["umber"])
    line(cracks, (cx - 2, cy + 1), (cx + 1, cy + 6), P["umber"])
    line(cracks, (cx - 6, cy - 6), (cx + 6, cy - 6), P["umber"])
    lower = part(0, seam, size, plinth_top)
    plinth = part(0, plinth_top, size, size)
    sink = (0, 0, 1, 2, 3)[frame - 1]
    lower = moved(stack(lower, only_on(cracks, lower)), 0, sink)
    pixels = lower.load()
    for y in range(plinth_top, size):
        for x in range(size):
            pixels[x, y] = CLEAR
    pieces = []
    for k, (rect, side) in enumerate((((0, 0, int(cx), split), -1), ((int(cx), 0, size, split), 1),
                                      ((0, split, int(cx), seam), -1), ((int(cx), split, size, seam), 1))):
        piece = part(*rect)
        piece = stack(piece, only_on(cracks, piece))
        centre = ((rect[0] + rect[2]) / 2, (rect[1] + rect[3]) / 2)
        if frame == 2:
            piece = moved(despeckle(turned(piece, -side * 8, centre)), side * 1.5, -1)
        elif frame == 3:
            piece = moved(despeckle(turned(piece, -side * 35, centre)), side * 4, (plinth_top - rect[3]) * 0.5)
        elif frame >= 4:
            piece = settle(despeckle(turned(piece, -side * (75 if k < 2 else 25), centre)), size, plinth_top + 2, 0,
                           cx + side * (13 if k < 2 else 9))
        pieces.append(piece)
    # The stump stands in front of the rubble.
    out = outlined(stack(*pieces, lower, plinth))
    return darken(out, 0.1 * max(0, frame - 3))


def target_burst(frame: int, size: int) -> Image.Image:
    """Split by the shot: the two halves of the boss falling apart off the
    stake, straw flying, and the halves on the ground."""
    face, _ = raw_monster("target", "limp")
    cx, cy = size / 2, size / 2
    left_half = Image.new("RGBA", (size, size), CLEAR)
    right_half = Image.new("RGBA", (size, size), CLEAR)
    disc = face.crop((0, 0, size, int(cy + 6)))
    left_half.paste(disc.crop((0, 0, int(cx), disc.height)), (0, 0))
    right_half.paste(disc.crop((int(cx), 0, size, disc.height)), (int(cx), 0))
    stake = Image.new("RGBA", (size, size), CLEAR)
    line(stake, (cx, cy + 4), (cx, cy + 10), WOOD[2], width=2)
    turn, apart, drop = ((14, 2, 0), (40, 4, 2), (80, 5, 5), (90, 5, 6), (90, 5, 6))[frame - 1]
    halves = []
    for sign, half in ((-1, left_half), (1, right_half)):
        piece = despeckle(turned(half, -sign * turn, (cx, cy + 6)))
        if frame >= 3:
            # Down on the ground either side of the stake.
            halves.append(settle(piece, size, cy + 10, 1 if frame == 4 else 0, cx + sign * 6.5))
        else:
            halves.append(moved(piece, sign * apart, drop))
    out = outlined(stack(stake, *halves))
    if frame <= 3:
        for k, (dx, dy) in enumerate(((-6, -5), (5, -6), (-3, -8), (7, -2), (0, -7))):
            spread = 0.5 + 0.35 * frame
            dot(out, cx + dx * spread, cy + dy * spread + frame * 1.5, P["tan"] if k % 2 else P["sand"])
    return darken(out, 0.1 * max(0, frame - 3))


def monster_frame(name: str, anim: Anim, frame: int, facing: int) -> dict[str, Image.Image]:
    size = MONSTER_FRAMES[name]
    if anim.name == "hurt":
        return {"base": hurt_frame(name, frame, size)}
    if anim.name == "dead":
        return {"base": dead_frame(name, frame, size)}
    ability = anim.name if anim.name not in MONSTER_LOOPS else None
    body, effects = MONSTER_ARTISTS[name](anim.name, frame, anim.phases, facing, size, ability)
    return {"base": finish(body, effects)}


def read_bestiary(path: pathlib.Path) -> dict[str, dict]:
    with path.open("rb") as file:
        return tomllib.load(file).get("monster", {})


def monster_anims(rules: dict) -> list[Anim]:
    """Idle, how it moves, a pose for the air if it falls, each ability, and
    hurt and dead. Only the abilities aim; everything else is one row."""
    locomotion = rules.get("locomotion", "walk")
    anims = [Anim("idle", *MONSTER_LOOPS["idle"], single=True)]
    if locomotion != "still":
        # A walker's legs keep pace with the ground it covers.
        stride = rules.get("move_speed", 0) / MONSTER_LOOPS["move"][1] if locomotion == "walk" else None
        anims.append(Anim("move", *MONSTER_LOOPS["move"], single=True, stride=stride))
    if locomotion in ("walk", "hop"):
        anims.append(Anim("jump", *MONSTER_LOOPS["jump"], single=True))
        anims.append(Anim("fall", *MONSTER_LOOPS["fall"], single=True))
    if locomotion == "hop":
        anims.append(Anim("land", *MONSTER_LOOPS["land"], single=True))
    for ability in rules.get("abilities", []):
        anims.append(Anim(ability, sum(MONSTER_PHASES), phases=MONSTER_PHASES))
    if rules.get("abilities"):
        anims.append(Anim("hurt", *MONSTER_LOOPS["hurt"], single=True))
    anims.append(Anim("dead", DEAD_FRAMES, loop=False, single=True))
    return anims


def monster_sheet(name: str, rules: dict, draw: bool = True) -> Sheet:
    sheet = Sheet(name, MONSTER_FRAMES[name], monster_anims(rules))
    if draw:
        sheet.fill(lambda anim, frame, facing: monster_frame(name, anim, frame, facing))
    return sheet


# ---- Arrows and pickups -----------------------------------------------------
#
# An arrow is 16 pixels long, drawn at 14 a unit like everything else: the
# shaft and fletching light, on the sheet the client tints with the
# shooter's colour, and the head on its detail, untinted, so its kind reads
# whoever shot it.

ARROW_SIZE = (16, 7)


def arrow(kind: str) -> tuple[Image.Image, Image.Image]:
    shaft = Image.new("RGBA", ARROW_SIZE, CLEAR)
    head = Image.new("RGBA", ARROW_SIZE, CLEAR)
    line(shaft, (2, 3), (12, 3), P["sand"])
    for x in (0, 1, 2):
        dot(shaft, x, 2, P["white"])
        dot(shaft, x, 4, P["silver"])
    dot(shaft, 3, 2, P["silver"])
    if kind == "explosive":
        # A round bomb with a lit fuse, and a red band behind it.
        blob(head, 13.0, 3.5, 2.5, 2.5, (P["slate"], P["dusk"], P["night"]))
        dot(head, 12, 2, P["steel"])
        dot(head, 14, 0, P["amber"])
        dot(head, 15, 0, P["yellow"])
        line(head, (9, 3), (10, 3), P["red"])
    elif kind == "ricochet":
        # A blunt rubber knob that bounces, and two cyan bands on the shaft.
        blob(head, 13.5, 3.5, 2.0, 2.2, (P["cyan"], P["sky"], P["navy"]))
        dot(head, 13, 2, P["white"])
        for x in (5, 8):
            line(head, (x, 2), (x, 4), P["cyan"])
    else:
        # A steel broadhead.
        poly(head, [(12, 1), (15, 3), (12, 5)], STEEL)
        dot(head, 15, 3, P["white"])
        dot(head, 12, 3, P["steel"])
    head.alpha_composite(outline(shaft, head))
    return shaft, head


def pickup(kind: str) -> Image.Image:
    """The icon for what a chest held, 18 pixels square, shown as it opens."""
    image = Image.new("RGBA", (18, 18), CLEAR)
    if kind == "ricochet":
        poly(image, [(9, 1), (16, 9), (9, 16), (2, 9)], (P["cyan"], P["sky"], P["navy"]))
        line(image, (5, 11), (7, 6), P["white"])
        line(image, (7, 6), (9, 11), P["white"])
        line(image, (9, 11), (11, 6), P["white"])
        line(image, (11, 6), (13, 11), P["white"])
    elif kind == "explosive":
        blob(image, 8.5, 10.5, 6, 6, (P["slate"], P["dusk"], P["night"]))
        blob(image, 6.5, 8.5, 1.5, 1.5, (P["steel"],) * 3, flat=True)
        line(image, (12, 5), (14, 2), P["sand"])
        dot(image, 15, 1, P["yellow"])
        dot(image, 14, 1, P["amber"])
        dot(image, 16, 2, P["amber"])
        dot(image, 15, 0, P["orange"])
    elif kind == "normal":
        # A bundle of three arrows.
        for k, (y0, y1) in enumerate(((14, 3), (15, 5), (13, 2))):
            x0 = 3 + k * 4
            line(image, (x0, 15), (x0 + 3, 4), P["sand"])
            poly(image, [(x0 + 1.5, 4), (x0 + 3.5, 1), (x0 + 5, 4)], STEEL)
            dot(image, x0, 16, P["red"])
            dot(image, x0 - 1, 15, P["red"])
        line(image, (3, 11), (14, 11), LEATHER[1])
    elif kind == "shield":
        poly(image, [(3, 2), (15, 2), (15, 9), (9, 16), (3, 9)], (P["cyan"], P["sky"], P["navy"]))
        poly(image, [(5, 4), (13, 4), (13, 9), (9, 13.5), (5, 9)], (P["white"], P["silver"], P["steel"]))
        line(image, (9, 4), (9, 13), P["sky"])
        line(image, (5, 8), (13, 8), P["sky"])
    elif kind == "quiver":
        poly(image, [(5, 6), (12, 4), (14, 15), (7, 17)], LEATHER)
        line(image, (6, 10), (13, 8), P["amber"])
        for k in range(3):
            line(image, (6 + k * 2.5, 6 - k * 0.5), (5 + k * 2.5, 1), P["sand"])
            dot(image, 5 + k * 2.5, 1, P["red"])
            dot(image, 4 + k * 2.5, 2, P["red"])
    else:
        # Wings: a pair of white wings spread.
        for side in (-1, 1):
            poly(image, [(9, 9), (9 + side * 8, 3), (9 + side * 8, 8), (9 + side * 5, 12)],
                 (P["white"], P["silver"], P["steel"]))
            for k in range(3):
                dot(image, 9 + side * (4 + k * 1.5), 7 + k * 1.2, P["steel"])
        blob(image, 9, 10, 1.5, 2.5, (P["amber"], P["amber"], P["orange_brown"]))
    image.alpha_composite(outline(image))
    return image


PICKUPS = ("normal", "ricochet", "explosive", "shield", "quiver", "wings")


def chest() -> Image.Image:
    """A treasure chest, 14 pixels wide so it fills one world unit."""
    image = Image.new("RGBA", (14, 12), CLEAR)
    gold = (P["yellow"], P["amber"], P["orange_brown"])
    box(image, 1, 5, 12, 11, WOOD)
    poly(image, [(1, 5), (2, 2), (4, 1), (9, 1), (11, 2), (12, 5)], (P["tan"], P["clay"], P["brown"]))
    line(image, (1, 5), (12, 5), P["umber"])
    for x in (3, 10):
        line(image, (x, 1), (x, 11), gold[1])
    line(image, (1, 11), (12, 11), gold[2])
    box(image, 6, 4, 7, 7, gold)
    dot(image, 6, 6, P["umber"])
    dot(image, 4, 2, P["sand"])
    image.alpha_composite(outline(image))
    return image


# ---- Theme tiles -------------------------------------------------------------
#
# Each theme is a row of THEMES: its colours, and a painter for each piece.
# Every piece is at 14 pixels a unit and wraps where it repeats:
#   wall.png    the inside of a block: WALL_VARIANTS tiles of 14 side by side,
#               the same pattern with different wear, which the client picks
#               by a hash of each tile's position so no grid shows
#   top.png     a block's lit top edge where it is open to the sky, drawn from
#               two pixels above the block (14 x 6)
#   side.png    the left face (columns 0-3) and the right (4-7) where a block
#               meets the air, the outer column just outside it (8 x 14)
#   bottom.png  a block's underside, two rows inside and two hanging below
#               (14 x 4)
#   corner.png  where those meet: top left, top right, bottom left, bottom
#               right, 6 x 6 each, the outer two pixels outside the block
#   ledge.png   a one-way ledge (14 x 5)
#   back.png    the layer behind the arena, BACK_SIZE across, wider and taller
#               than any arena, so it never shows a repeat

WALL_VARIANTS = 4
BACK_SIZE = (448, 336)


class Rng:
    """A small deterministic generator, so tiles are the same every run."""

    def __init__(self, seed: int) -> None:
        self.state = seed & 0xFFFFFFFF or 1

    def next(self) -> int:
        self.state ^= (self.state << 13) & 0xFFFFFFFF
        self.state ^= self.state >> 17
        self.state ^= (self.state << 5) & 0xFFFFFFFF
        return self.state

    def below(self, n: int) -> int:
        return self.next() % n


def H(text: str) -> tuple[int, int, int, int]:
    return hex_color(text)


def speckle(image: Image.Image, rng: Rng, count: int, colors) -> None:
    for _ in range(count):
        image.putpixel((rng.below(image.width), rng.below(image.height)), colors[rng.below(len(colors))])


def fill(image: Image.Image, color) -> None:
    image.paste(color, (0, 0, image.width, image.height))


def band(image: Image.Image, row: int, colors) -> None:
    for x in range(image.width):
        image.putpixel((x, row), colors[x % len(colors)])


def wrap_dot(image: Image.Image, x: float, y: float, color) -> None:
    """A pixel that wraps round the left and right edges."""
    if 0 <= int(y) < image.height:
        image.putpixel((int(x) % image.width, int(y)), color)


def tile_bricks(width: int, height: int, ramp, mortar, rows: int) -> Image.Image:
    """Bricks in courses, every other course offset by half, tiling both ways."""
    image = Image.new("RGBA", (width, height), mortar)
    course = height // rows
    for row in range(rows):
        offset = 0 if row % 2 == 0 else width // 2
        for start in (-width, -width // 2, 0, width // 2, width):
            x0 = start + offset
            box(image, x0 + 1, row * course + 1, x0 + width // 2 - 1, (row + 1) * course - 1, ramp)
    return image


def slab_ledge(ledge: Image.Image, rows, seam, notch=None) -> None:
    """A ledge as one long slab rather than a row of boxes: a lit lip, then
    each row's colour down to a dark underside, a faint seam where one tile
    meets the next, and a notch now and then along the bottom."""
    for y, color in enumerate(rows):
        for x in range(ledge.width):
            ledge.putpixel((x, y), color)
    for y in range(1, len(rows) - 1):
        ledge.putpixel((ledge.width - 1, y), seam)
    if notch is not None:
        for x in (3, 10):
            ledge.putpixel((x, len(rows) - 1), notch)


def ground_band(back: Image.Image, top: int, colors) -> None:
    """The floor of the scene from `top` down, darkening with depth."""
    pixels = back.load()
    for y in range(top, back.height):
        color = colors[min(len(colors) - 1, (y - top) * len(colors) // max(back.height - top, 1))]
        for x in range(back.width):
            pixels[x, y] = color


def glow(back: Image.Image, cx: float, cy: float, reach: int, warm: int) -> None:
    """Warm light thrown round a torch or a fire onto what is behind it."""
    pixels = back.load()
    for y in range(int(cy - reach), int(cy + reach) + 1):
        for x in range(int(cx - reach), int(cx + reach) + 1):
            if not (0 <= y < back.height):
                continue
            d = math.hypot(x - cx, y - cy)
            if d > reach:
                continue
            r, g, b, a = pixels[x % back.width, y]
            lift = int((1 - d / reach) ** 1.5 * warm)
            pixels[x % back.width, y] = (min(255, r + lift), min(255, g + lift // 2), b, a)


# ---- Forest ----


def forest_wall(rng: Rng, variant: int) -> Image.Image:
    wall = Image.new("RGBA", (14, 14), H("3a2a22"))
    for y, col in ((3, "46332a"), (7, "33251e"), (11, "4a3628")):
        for x in range(14):
            wall.putpixel((x, y + (1 if (x + y) % 5 == 0 else 0)), H(col))
    speckle(wall, rng, 16, [H("4a3628"), H("2e2019"), H("5a4636"), H("6b4a2e")])
    if variant == 0:
        curve(wall, (1, 10), (5, 12), (10, 9), H("6b4a2e"))
        curve(wall, (13, 2), (10, 5), (12, 8), H("54382a"))
        blob(wall, 4, 4, 1.6, 1.2, (P["steel"], P["slate"], P["dusk"]), flat=True)
    elif variant == 1:
        blob(wall, 7, 7, 3.0, 2.2, (P["steel"], P["slate"], P["dusk"]))  # a buried stone
        dot(wall, 6, 6, P["silver"])
    elif variant == 2:
        curve(wall, (0, 5), (6, 3), (13, 6), H("6b4a2e"))  # a root across
        curve(wall, (6, 4), (8, 8), (5, 11), H("54382a"))
        dot(wall, 10, 11, P["slate"])
        dot(wall, 3, 9, P["slate"])
    else:
        for x, y in ((2, 2), (3, 2), (2, 3), (9, 9), (10, 9), (10, 10), (11, 10)):
            dot(wall, x, y, P["pine"])  # moss
        dot(wall, 3, 1, P["green"])
        blob(wall, 7, 6.5, 1.6, 1.0, (H("5a4636"), H("4a3628"), H("33251e")), flat=True)  # a pebble
        dot(wall, 6, 6, H("6b5a48"))
    return wall


def forest_top() -> Image.Image:
    top = Image.new("RGBA", (14, 6), CLEAR)
    for x in range(14):
        tuft = (2, 3, 1, 2, 0, 2, 1)[x % 7]
        for y in range(3 - tuft, 3):
            top.putpixel((x, y), P["lime"] if y < 2 else P["green"])
        top.putpixel((x, 3), P["green"])
        top.putpixel((x, 4), P["pine"])
        if x % 7 == 3:
            top.putpixel((x, 5), P["pine"])
    for x, col in ((2, P["white"]), (6, P["yellow"]), (9, P["coral"]), (12, P["white"])):
        top.putpixel((x, 0), col)
    return top


def forest_ledge() -> Image.Image:
    ledge = Image.new("RGBA", (14, 5), CLEAR)
    slab_ledge(ledge, [P["tan"], P["clay"], P["clay"], P["brown"], P["umber"]], P["brown"])
    line(ledge, (3, 2), (10, 2), H("a05a3c"))
    line(ledge, (1, 3), (6, 3), P["brown"])
    dot(ledge, 2, 1, P["ink"])
    dot(ledge, 11, 1, P["ink"])
    dot(ledge, 7, 4, P["green"])
    dot(ledge, 7, 3, P["lime"])
    return ledge


def forest_back(rng: Rng) -> Image.Image:
    W, B = BACK_SIZE
    back = Image.new("RGBA", BACK_SIZE, H("0f1a13"))
    bp = back.load()
    for _ in range(92):  # far canopy
        blob(back, rng.below(W), rng.below(64), 9, 6, (H("1e3324"), H("1a2c20"), H("16241a")))
    for x0, w, shade in ((18, 5, "1a2c20"), (78, 4, "17261b"), (138, 5, "1a2c20"), (196, 4, "17261b"),
                         (250, 5, "1a2c20"), (306, 4, "17261b"), (362, 5, "1a2c20"), (420, 4, "17261b")):
        for y in range(B):
            for x in range(x0, x0 + w):
                bp[x % W, y] = H(shade)
    for sx in (30, 104, 178, 262, 340, 410):  # pale light shafts, diagonal
        for k in range(90):
            x, y = sx + k // 3, 18 + k
            if y < 150:
                bp[x % W, y] = H("2c4a30")
    for x0, w, shade, lit in ((6, 9, "14231a", "22362a"), (52, 7, "122017", "1f3325"), (96, 11, "15261b", "243a2b"),
                              (152, 7, "122017", "1f3325"), (186, 12, "14231a", "22362a"), (236, 8, "122017", "1f3325"),
                              (284, 10, "15261b", "243a2b"), (334, 7, "122017", "1f3325"), (382, 11, "14231a", "22362a"),
                              (428, 7, "122017", "1f3325")):
        for y in range(B):
            for x in range(x0, x0 + w):
                bp[x % W, y] = H(shade) if x != x0 else H(lit)
        line(back, (x0 + 2, 30), (x0 + 2, 90), H(lit))
    for vx in (34, 88, 130, 204, 258, 318, 366, 440):  # hanging vines
        for y in range(26, 26 + 34 + (vx % 3) * 8, 4):
            wrap_dot(back, vx + (1 if (y // 4) % 2 else -1), y, P["green"])
            wrap_dot(back, vx, y + 2, H("2c5230"))
    ground_band(back, 192, [H("0c1710"), H("0a140e"), H("08110c"), H("070e0a")])
    for fx0 in range(6, W, 18):  # fern silhouettes along the floor
        for k in (-3, -1, 1, 3):
            line(back, (fx0, 198), (fx0 + k * 2, 190 - abs(k)), H("1d3320"))
    for _ in range(40):  # roots and stones in the earth below
        x, y = rng.below(W), 210 + rng.below(B - 214)
        curve(back, (x, y), (x + 4, y + 3), (x + 9, y + 1), H("10190f"))
        if rng.below(3) == 0:
            blob(back, x + 12, y + 2, 2, 1.4, (H("141f15"),) * 3, flat=True)
    for _ in range(52):
        bp[rng.below(W), rng.below(190)] = H("a8c86a") if rng.below(3) else H("8aa860")
    return back


# ---- Dungeon ----


def dungeon_wall(rng: Rng, variant: int) -> Image.Image:
    wall = tile_bricks(14, 14, (H("6a5f72"), H("4a4250"), H("3a3340")), H("2a2430"), 2)
    if variant == 0:
        wall.putpixel((3, 3), H("7d7086"))
        line(wall, (6, 7), (7, 9), H("241e2a"))
        line(wall, (7, 9), (6, 11), H("241e2a"))
        dot(wall, 1, 6, P["green"])
        dot(wall, 12, 0, P["green"])
    elif variant == 1:
        box(wall, 1, 8, 6, 12, (H("5a5062"), H("3e3646"), H("2e2836")))  # a darker brick, set later
        dot(wall, 9, 2, H("241e2a"))
        dot(wall, 10, 3, H("241e2a"))
    elif variant == 2:
        for x, y in ((0, 7), (1, 7), (2, 7), (2, 6), (8, 0), (9, 0), (10, 0), (13, 7)):
            dot(wall, x, y, P["green"])  # moss in the mortar
        dot(wall, 1, 8, P["pine"])
        dot(wall, 9, 1, P["pine"])
    else:
        line(wall, (2, 2), (5, 5), H("241e2a"))  # a crack through two bricks
        line(wall, (5, 5), (5, 9), H("241e2a"))
        line(wall, (5, 9), (8, 12), H("241e2a"))
        box(wall, 8, 1, 12, 5, (H("7d7086"), H("5a5062"), H("4a4250")))  # a worn, paler brick
    return wall


def dungeon_top() -> Image.Image:
    top = Image.new("RGBA", (14, 6), CLEAR)
    band(top, 0, [CLEAR, P["green"], CLEAR, CLEAR, P["green"], P["green"], CLEAR])
    band(top, 1, [H("9a8fa2"), H("8a7f92"), P["green"], H("8a7f92")])
    band(top, 2, [H("8a7f92")])
    band(top, 3, [H("6a5f72")])
    band(top, 4, [H("4a4250"), H("3a3340")])
    top.putpixel((4, 4), P["pine"])
    top.putpixel((4, 5), P["green"])
    top.putpixel((10, 3), H("241e2a"))
    return top


def dungeon_ledge() -> Image.Image:
    ledge = Image.new("RGBA", (14, 5), CLEAR)
    slab_ledge(ledge, [H("a8a0b2"), H("6a5f72"), H("5a5062"), H("4a4250"), H("2a2430")], H("4a4250"), H("1a1620"))
    ledge.putpixel((5, 0), P["green"])
    ledge.putpixel((6, 0), P["green"])
    ledge.putpixel((9, 2), H("332b3a"))
    return ledge


def dungeon_back(rng: Rng) -> Image.Image:
    W, B = BACK_SIZE
    back = tile_bricks(W, B, (H("2e2836"), H("272230"), H("211c28")), H("1a1620"), 42)
    bp = back.load()
    for wx0 in (56, 168, 280, 392):  # cold arched windows
        for y in range(28, 96):
            for x in range(wx0, wx0 + 22):
                if y >= 42 or (x - (wx0 + 11)) ** 2 + (y - 42) ** 2 <= 121:
                    bp[x % W, y] = H("2e3a52") if y < 60 else H("263248")
        line(back, (wx0 + 11, 34), (wx0 + 11, 95), H("1c2638"))
        line(back, (wx0, 62), (wx0 + 21, 62), H("1c2638"))
    for bx0 in (100, 324):  # torn wine banners with an amber mark
        for y in range(20, 78):
            for x in range(bx0, bx0 + 18):
                bp[x, y] = H("4a2430") if x not in (bx0, bx0 + 17) else H("5d2d3a")
        for k in range(5):
            bp[bx0 + 4 + k, 74 - k] = H("3a1e28") if k % 2 else H("4a2430")
        blob(back, bx0 + 9, 44, 3, 4, (P["amber"], P["orange_brown"], P["rust"]), flat=True)
    for cx0 in (22, 128, 206, 246, 352, 430):  # hanging chains
        for y in range(0, 44 + (cx0 % 5) * 6, 3):
            wrap_dot(back, cx0, y, P["steel"])
        wrap_dot(back, cx0, 46 + (cx0 % 5) * 6, P["slate"])
    ground_band(back, 198, [H("141118"), H("110e15"), H("0e0c12"), H("0b0a0f")])
    for y in range(206, B, 10):  # the floor's flagstones, receding
        for x in range((y // 10 % 2) * 14, W, 28):
            line(back, (x, y), (x + 20, y), H("17131c"))
    for tx, ty in ((40, 70), (152, 70), (264, 70), (376, 70), (96, 150), (208, 150), (320, 150), (432, 150)):
        box(back, tx - 1, ty + 4, tx + 1, ty + 14, (P["brown"], P["umber"], P["umber"]))
        glow(back, tx, ty, 20, 60)
        blob(back, tx, ty, 2.5, 4, FIRE)
        dot(back, tx, ty - 3, P["yellow"])
    return back


# ---- Ice ----


def ice_wall(rng: Rng, variant: int) -> Image.Image:
    wall = Image.new("RGBA", (14, 14), H("5c7f9c"))
    box(wall, 0, 0, 13, 13, (H("9cc4e0"), H("6e94b2"), H("4a6a86")))
    if variant == 0:
        line(wall, (2, 4), (5, 2), P["white"])
        line(wall, (8, 10), (11, 8), H("c8e4f4"))
        line(wall, (9, 3), (7, 6), H("c8e4f4"))
        line(wall, (7, 6), (9, 8), H("a8d0ea"))
        for x, y in ((3, 9), (5, 11), (11, 4)):
            dot(wall, x, y, P["white"])
    elif variant == 1:
        line(wall, (2, 3), (4, 2), P["white"])
        for x, y in ((5, 7), (6, 9), (8, 6), (9, 9), (7, 11), (10, 5)):
            dot(wall, x, y, H("c8e4f4"))  # bubbles
        dot(wall, 9, 9, P["white"])
    elif variant == 2:
        for a, b_ in (((7, 7), (3, 4)), ((7, 7), (11, 3)), ((7, 7), (10, 11)), ((7, 7), (4, 11))):
            line(wall, a, b_, H("a8d0ea"))  # a frozen star of cracks
        dot(wall, 7, 7, P["white"])
        line(wall, (2, 3), (3, 2), P["white"])
    else:
        blob(wall, 8, 8, 2.2, 1.8, (H("3c5c76"), H("2e4a62"), H("223a50")))  # a pebble frozen in
        dot(wall, 7, 7, H("6e94b2"))
        line(wall, (2, 4), (5, 2), P["white"])
    dot(wall, 12, 12, H("3c5c76"))
    return wall


def ice_top() -> Image.Image:
    top = Image.new("RGBA", (14, 6), CLEAR)
    for x in range(14):
        bump = 1 if x % 7 in (1, 2, 5) else 0
        for y in range(1 - bump, 3):
            top.putpixel((x, y), P["white"])
        top.putpixel((x, 3), H("c8e4f4"))
        if x % 7 == 3:
            top.putpixel((x, 4), H("c8e4f4"))
            top.putpixel((x, 5), H("9cc4e0"))
    dot(top, 4, 1, P["cyan"])
    dot(top, 11, 0, P["white"])
    return top


def ice_ledge() -> Image.Image:
    ledge = Image.new("RGBA", (14, 5), CLEAR)
    slab_ledge(ledge, [P["white"], H("c8e4f4"), H("9cc4e0"), CLEAR, CLEAR], H("9cc4e0"))
    for x in range(14):
        ledge.putpixel((x, 3), CLEAR)
    for x, length in ((2, 2), (6, 1), (9, 2), (12, 1)):
        ledge.putpixel((x, 3), H("9cc4e0"))
        if length == 2:
            ledge.putpixel((x, 4), H("7ea6c4"))
    dot(ledge, 4, 0, P["cyan"])
    return ledge


def ice_back(rng: Rng) -> Image.Image:
    W, B = BACK_SIZE
    back = Image.new("RGBA", BACK_SIZE, H("0c1626"))
    bp = back.load()
    for i, col in enumerate(("16324a", "1a4a52", "1e5c4a")):  # aurora ribbons, one wave round the width
        for x in range(W):
            y = 14 + i * 9 + int(7 * math.sin(x / W * math.tau * 2 + i))
            bp[x, y] = H(col)
            bp[x, y + 1] = H(col)
    for mx, my in ((188, 34), (60, 22), (124, 44), (300, 28), (372, 40), (430, 18)):
        dot(back, mx, my, P["white"])
        dot(back, mx - 1, my, P["cyan"])
        dot(back, mx, my - 1, P["cyan"])
    for _ in range(160):
        x, y = rng.below(W), rng.below(150)
        bp[x, y] = P["white"] if rng.below(3) else H("9cc4e0")
        if rng.below(6) == 0:
            bp[(x + 1) % W, y] = P["white"]
    for peak, height, cols in ((34, 62, ("223650", "1a2a40")), (86, 92, ("2a4260", "20344e")),
                               (150, 70, ("223650", "1a2a40")), (206, 100, ("2e4a68", "243a54")),
                               (262, 80, ("223650", "1a2a40")), (318, 110, ("2a4260", "20344e")),
                               (380, 66, ("223650", "1a2a40")), (424, 88, ("2e4a68", "243a54"))):
        for y in range(224 - height, B):
            half = (y - (224 - height)) * 0.5
            for x in range(int(peak - half), int(peak + half) + 1):
                bp[x % W, y] = H(cols[0] if x < peak else cols[1])
    ground_band(back, 200, [H("16263a"), H("132134"), H("101c2e"), H("0e1828")])
    for _ in range(60):
        bp[rng.below(W), 196 + rng.below(B - 197)] = H("c8e4f4") if rng.below(2) else H("6e94b2")
    return back


# ---- Lava ----


def lava_wall(rng: Rng, variant: int) -> Image.Image:
    wall = Image.new("RGBA", (14, 14), H("2a1c18"))
    for x0, y0 in ((1, 1), (8, 1), (1, 8), (8, 8)):
        box(wall, x0, y0, x0 + 4, y0 + 4, (H("5c463e"), H("3c2a26"), H("2a1c18")))
    if variant == 0:
        line(wall, (6, 5), (7, 7), H("c8502a"))
        dot(wall, 7, 8, P["orange"])
        dot(wall, 6, 5, P["amber"])
        line(wall, (2, 12), (4, 11), H("1c110e"))
    elif variant == 1:
        dot(wall, 9, 2, H("1c110e"))
        dot(wall, 10, 3, H("1c110e"))
        line(wall, (2, 9), (4, 11), H("1c110e"))
        dot(wall, 11, 3, H("6e564e"))
    elif variant == 2:
        line(wall, (0, 7), (13, 7), H("8a3420"))  # a vein of heat along the seam
        for x in (3, 4, 10):
            dot(wall, x, 7, P["orange"])
        dot(wall, 4, 7, P["amber"])
    else:
        box(wall, 8, 8, 12, 12, (H("7a6058"), H("5c463e"), H("3c2a26")))  # a cooled, paler plate
        dot(wall, 2, 3, P["rust"])
    return wall


def lava_top() -> Image.Image:
    top = Image.new("RGBA", (14, 6), CLEAR)
    band(top, 0, [CLEAR, P["amber"], CLEAR, CLEAR, CLEAR, P["orange"], CLEAR])
    band(top, 1, [H("54403a"), P["orange"], H("54403a"), H("54403a"), P["amber"]])
    band(top, 2, [H("6a5048")])
    band(top, 3, [H("54403a"), H("c8502a"), H("54403a"), H("54403a")])
    band(top, 4, [H("3c2a26")])
    dot(top, 5, 2, P["yellow"])
    dot(top, 11, 1, P["yellow"])
    return top


def lava_ledge() -> Image.Image:
    ledge = Image.new("RGBA", (14, 5), CLEAR)
    box(ledge, 0, 0, 13, 1, (P["steel"], P["slate"], P["dusk"]))
    for x in range(0, 14, 3):
        line(ledge, (x, 2), (x, 4), P["dusk"])
    for x in (1, 6, 11):
        dot(ledge, x, 3, P["orange"])
    dot(ledge, 3, 0, P["white"])
    dot(ledge, 10, 0, P["silver"])
    return ledge


def lava_back(rng: Rng) -> Image.Image:
    W, B = BACK_SIZE
    back = Image.new("RGBA", BACK_SIZE, H("180d0a"))
    bp = back.load()
    for _ in range(120):
        blob(back, rng.below(W), rng.below(170), 9, 7, (H("26140f"), H("20110d"), H("1c0f0b")))
    for x0 in range(2, W, 24):  # stalactites
        length = 10 + rng.below(20)
        for y in range(length):
            half = max(0, (length - y) // 5)
            for x in range(x0 - half, x0 + half + 1):
                bp[x % W, y] = H("2e1a14")
    for px0 in (28, 176, 252, 400):  # far rock pillars
        for y in range(60, 200):
            for x in range(px0, px0 + 12):
                bp[x % W, y] = H("22120d")
    for fall in (111, 335):  # lava falls
        for y in range(52, 176):
            bp[fall, y] = P["orange"]
            bp[fall + 1, y] = P["yellow"] if y % 3 else P["amber"]
            bp[fall + 2, y] = P["orange"]
            if y % 6 == 0:
                bp[fall - 1, y] = H("8a3420")
        blob(back, fall + 1, 178, 8, 3.5, (P["amber"], P["orange"], P["rust"]), flat=True)
        dot(back, fall - 3, 176, P["yellow"])
        dot(back, fall + 5, 176, P["yellow"])
    ground_band(back, 182, [H("180d0a"), H("1a0e0a"), H("1c0f0b")])
    for x in range(W):  # the river's glow rising from the floor, then the dark rock under it
        for y in range(182, B):
            c = bp[x, y]
            heat = (y - 182) * 2 if y < 224 else max(0, 84 - (y - 224) * 2)
            bp[x, y] = (min(255, c[0] + heat + 18), min(255, c[1] + heat // 3), c[2], 255)
    for x in range(0, W, 9):
        dot(back, x + rng.below(4), 186 + rng.below(8), P["amber"] if rng.below(2) else P["orange"])
    for _ in range(60):
        bp[rng.below(W), rng.below(224)] = P["orange"] if rng.below(2) else P["amber"]
    return back


# ---- Standard ----


def standard_wall(rng: Rng, variant: int) -> Image.Image:
    wall = tile_bricks(14, 14, (H("4f5872"), H("3a4052"), H("2c3140")), H("262a36"), 2)
    if variant == 0:
        wall.putpixel((4, 4), H("5d6884"))
        line(wall, (8, 1), (9, 3), H("20242f"))
        dot(wall, 12, 5, H("6a7690"))
    elif variant == 1:
        for x, y in ((1, 1), (2, 1), (1, 2)):
            dot(wall, x, y, H("262a36"))  # a chipped corner
        dot(wall, 10, 9, H("5d6884"))
    elif variant == 2:
        line(wall, (3, 8), (5, 10), H("20242f"))  # a hairline crack
        line(wall, (5, 10), (5, 12), H("20242f"))
        dot(wall, 11, 2, H("6a7690"))
    else:
        box(wall, 1, 8, 6, 12, (H("6a7690"), H("4f5872"), H("3a4052")))  # a newer, paler stone
        dot(wall, 9, 4, H("39415a"))
    return wall


def standard_top() -> Image.Image:
    top = Image.new("RGBA", (14, 6), CLEAR)
    band(top, 0, [CLEAR, H("c2cadd"), H("c2cadd"), H("c2cadd"), CLEAR, H("c2cadd"), H("c2cadd")])
    band(top, 1, [H("c2cadd")])
    band(top, 2, [H("8a93a8")])
    band(top, 3, [H("6a7388")])
    band(top, 4, [H("4a5168"), H("3a4052")])
    top.putpixel((6, 2), H("2f3646"))
    top.putpixel((11, 4), H("8a93a8"))
    return top


def standard_ledge() -> Image.Image:
    ledge = Image.new("RGBA", (14, 5), CLEAR)
    slab_ledge(ledge, [H("c2cadd"), H("8a93a8"), H("6a7388"), H("4a5168"), H("2c3140")], H("5a6378"), H("1c202a"))
    dot(ledge, 5, 2, H("39415a"))
    return ledge


def standard_back(rng: Rng) -> Image.Image:
    W, B = BACK_SIZE
    back = Image.new("RGBA", BACK_SIZE, H("1a1e29"))
    bp = back.load()
    for y in range(0, B, 28):
        for x in range(W):
            bp[x, y] = H("171a23")
    for wx0 in (22, 70, 134, 182, 246, 294, 358, 406):  # tall windows with cold light
        for y in range(30, 150):
            for x in range(wx0, wx0 + 26):
                if y >= 48 or (x - (wx0 + 13)) ** 2 + (y - 48) ** 2 <= 169:
                    bp[x % W, y] = H("33405c") if y < 84 else H("2a364e")
        line(back, (wx0 + 13, 36), (wx0 + 13, 149), H("202a3e"))
        line(back, (wx0, 84), (wx0 + 25, 84), H("202a3e"))
        for k in range(46):  # light shaft spilling down-right
            x, y = wx0 + 8 + k // 2, 92 + k
            bp[x % W, y] = H("242e44")
    for bx0 in (52, 164, 276, 388):  # dusk banners between the windows
        for y in range(24, 92):
            for x in range(bx0, bx0 + 14):
                bp[x, y] = H("33304e") if x not in (bx0, bx0 + 13) else H("403a5e")
        dot(back, bx0 + 7, 50, P["amber"])
        dot(back, bx0 + 7, 62, P["silver"])
    for x0 in (0, 112, 224, 336):  # pillars with capitals
        for y in range(B):
            for x in range(x0, x0 + 16):
                bp[x % W, y] = H("282e3d") if x in (x0 + 1, x0 + 14) else H("212635")
        for x in range(x0 - 2, x0 + 18):
            for y in (22, 23, 168, 169):
                bp[x % W, y] = H("303848")
    ground_band(back, 196, [H("12151d"), H("10131a"), H("0e1117"), H("0c0e14")])
    for y in range(204, B, 12):  # the hall's floor tiles, receding
        for x in range((y // 12 % 2) * 16, W, 32):
            line(back, (x, y), (x + 24, y), H("161a24"))
    for _ in range(32):
        bp[rng.below(W), 188 + rng.below(30)] = H("39435c")
    return back


@dataclass(frozen=True)
class ThemeArt:
    """One theme: its painters, and the colours its edges are drawn in."""

    wall: object
    top: object
    ledge: object
    back: object
    rim: str        # a block's lit left face
    face: str       # the face just inside it
    shade: str      # its shaded right face and underside
    ink: str        # the darkest edge, where it meets the air
    under: str      # the underside's first row
    cap: tuple      # the top's colours, lit to shaded, rounding its corners
    fringe: tuple   # what hangs under a block and pokes out of its sides
    hang: str       # how it hangs: roots, moss, icicles, drips, chips


THEMES = {
    "standard": ThemeArt(standard_wall, standard_top, standard_ledge, standard_back, "6a7690", "4f5872", "20242f",
                         "12151d", "2c3140", ("c2cadd", "8a93a8", "6a7388"), ("39415a", "4a5168"), "chips"),
    "forest": ThemeArt(forest_wall, forest_top, forest_ledge, forest_back, "5a4636", "46332a", "241812", "140c0a",
                       "2a1d17", ("63c74d", "3e8948", "265c42"), ("6b4a2e", "54382a", "3e8948"), "roots"),
    "dungeon": ThemeArt(dungeon_wall, dungeon_top, dungeon_ledge, dungeon_back, "7d7086", "5a5062", "2a2430", "141018",
                        "241e2a", ("9a8fa2", "8a7f92", "6a5f72"), ("3e8948", "265c42", "8a7f92"), "moss"),
    "ice": ThemeArt(ice_wall, ice_top, ice_ledge, ice_back, "c8e4f4", "9cc4e0", "3c5c76", "1c2c3c", "4a6a86",
                    ("ffffff", "c8e4f4", "9cc4e0"), ("c8e4f4", "9cc4e0", "7ea6c4"), "icicles"),
    "lava": ThemeArt(lava_wall, lava_top, lava_ledge, lava_back, "6e564e", "54403a", "1c110e", "0e0806", "2a1c18",
                     ("6a5048", "54403a", "3c2a26"), ("f77622", "feae34", "c8502a"), "drips"),
}


def theme_side(art: ThemeArt) -> Image.Image:
    """The left face in columns 0-3 and the right in 4-7: the outer column
    dark where the block meets the air, then a lit rim on the left or a
    shaded one on the right, and now and then something poking out."""
    side = Image.new("RGBA", (8, 14), CLEAR)
    for y in range(14):
        side.putpixel((0, y), H(art.ink))
        side.putpixel((1, y), H(art.rim))
        if y % 5 != 2:
            side.putpixel((2, y), H(art.face))
        side.putpixel((7, y), H(art.ink))
        side.putpixel((6, y), H(art.shade))
        if y % 4 == 1:
            side.putpixel((5, y), H(art.shade))
    fringe = [H(c) for c in art.fringe]
    if art.hang == "roots":
        for y, c in ((4, 0), (5, 1), (10, 0)):
            side.putpixel((0, y), fringe[c])
        side.putpixel((7, 8), fringe[1])
        side.putpixel((1, 11), fringe[2])
    elif art.hang == "moss":
        for y in (3, 4, 9):
            side.putpixel((1, y), fringe[0])
        side.putpixel((2, 4), fringe[1])
        side.putpixel((6, 11), fringe[1])
    elif art.hang == "icicles":
        side.putpixel((2, 5), P["white"])
        side.putpixel((2, 6), P["white"])
        side.putpixel((5, 9), fringe[2])
    elif art.hang == "drips":
        side.putpixel((6, 4), fringe[2])
        side.putpixel((6, 5), fringe[0])
        side.putpixel((5, 5), fringe[2])
        side.putpixel((1, 10), fringe[2])
    else:
        side.putpixel((1, 6), H(art.face))
        side.putpixel((6, 10), fringe[1])
    return side


def theme_bottom(art: ThemeArt) -> Image.Image:
    """Two rows of underside inside the block, the dark edge under it, and
    what hangs off it: roots, moss, icicles, molten drips, or grit."""
    bottom = Image.new("RGBA", (14, 4), CLEAR)
    for x in range(14):
        bottom.putpixel((x, 0), H(art.under))
        bottom.putpixel((x, 1), H(art.shade))
        bottom.putpixel((x, 2), H(art.ink))
    fringe = [H(c) for c in art.fringe]
    if art.hang == "roots":
        for x, length in ((3, 2), (9, 1), (12, 2)):
            for y in range(2, 2 + length):
                bottom.putpixel((x, y), fringe[0] if y == 2 else fringe[1])
        bottom.putpixel((6, 2), fringe[2])
    elif art.hang == "moss":
        for x in (2, 3, 8, 11):
            bottom.putpixel((x, 2), fringe[0])
        bottom.putpixel((3, 3), fringe[1])
        bottom.putpixel((11, 3), fringe[1])
    elif art.hang == "icicles":
        for x, length in ((2, 2), (5, 1), (8, 2), (12, 1)):
            bottom.putpixel((x, 2), fringe[0])
            if length == 2:
                bottom.putpixel((x, 3), fringe[2])
    elif art.hang == "drips":
        for x in (4, 10):
            bottom.putpixel((x, 2), fringe[2])
            bottom.putpixel((x, 3), fringe[0])
        bottom.putpixel((7, 1), fringe[2])
    else:
        bottom.putpixel((5, 3), fringe[0])
        bottom.putpixel((11, 2), fringe[1])
    return bottom


def theme_corner(art: ThemeArt) -> Image.Image:
    """Four 6 x 6 corners: the top's cap rounding over the top left and top
    right, its edge carrying on down the side a pixel or two, and the
    bottom corners rounded off in the dark edge."""
    corner = Image.new("RGBA", (24, 6), CLEAR)
    cap = [H(c) for c in art.cap]
    ink, rim, shade, under = H(art.ink), H(art.rim), H(art.shade), H(art.under)
    # Top left: cap over columns 1-5, rounded at the outer corner.
    for x in range(1, 6):
        corner.putpixel((x, 1), cap[0])
        corner.putpixel((x, 2), cap[1])
    corner.putpixel((2, 0), cap[0])
    corner.putpixel((4, 0), cap[0])
    corner.putpixel((0, 2), ink)
    corner.putpixel((1, 3), cap[1])
    corner.putpixel((1, 4), cap[2])
    corner.putpixel((2, 3), cap[2])
    corner.putpixel((0, 3), ink)
    corner.putpixel((0, 4), ink)
    corner.putpixel((0, 5), ink)
    corner.putpixel((1, 5), rim)
    # Top right: the same in shade.
    for x in range(18 - 12, 23 - 12):
        corner.putpixel((x, 1), cap[0] if x < 9 else cap[1])
        corner.putpixel((x, 2), cap[1] if x < 9 else cap[2])
    corner.putpixel((9, 0), cap[0])
    corner.putpixel((11, 2), ink)
    corner.putpixel((10, 3), cap[2])
    corner.putpixel((10, 4), cap[2])
    corner.putpixel((9, 3), cap[2])
    for y in (3, 4, 5):
        corner.putpixel((11, y), ink)
    corner.putpixel((10, 5), shade)
    # Bottom left and bottom right: the edge rounded under the block.
    for x, y in ((13, 0), (13, 1), (13, 2), (14, 3), (15, 4), (16, 4), (17, 4)):
        corner.putpixel((x, y), ink)
    corner.putpixel((14, 2), under)
    corner.putpixel((15, 3), under)
    for x, y in ((22, 0), (22, 1), (22, 2), (21, 3), (20, 4), (19, 4), (18, 4)):
        corner.putpixel((x, y), ink)
    corner.putpixel((21, 2), shade)
    corner.putpixel((20, 3), shade)
    return corner


def theme_tiles(theme: str) -> dict[str, Image.Image]:
    """One theme's pieces, from its row of THEMES."""
    art = THEMES[theme]
    rng = Rng(sum(ord(c) for c in theme) * 7919 + 137)
    wall = Image.new("RGBA", (14 * WALL_VARIANTS, 14), CLEAR)
    for variant in range(WALL_VARIANTS):
        wall.alpha_composite(art.wall(rng, variant), (14 * variant, 0))
    return {"wall": wall, "top": art.top(), "ledge": art.ledge(), "side": theme_side(art), "bottom": theme_bottom(art),
            "corner": theme_corner(art), "back": art.back(rng)}


# ---- Effects ------------------------------------------------------------------
#
# Short animations the client plays where something happens: a strip of
# square frames, left to right, drawn untinted over everything.

FX_FRAME = 24


def fx_strip(frames: int, draw) -> Image.Image:
    strip = Image.new("RGBA", (FX_FRAME * frames, FX_FRAME), CLEAR)
    for frame in range(frames):
        cell = Image.new("RGBA", (FX_FRAME, FX_FRAME), CLEAR)
        draw(cell, frame, frames)
        strip.alpha_composite(cell, (frame * FX_FRAME, 0))
    return strip


def fx_hit(cell, frame, frames):
    c = FX_FRAME / 2
    if frame == 0:
        blob(cell, c, c, 3, 3, (P["white"], P["white"], P["yellow"]), flat=True)
        return
    reach = 3 + frame * 2.2
    for k in range(8):
        angle = k / 8 * math.tau + (0.2 if frame % 2 else 0)
        inner = reach * 0.45
        start = (c + math.cos(angle) * inner, c + math.sin(angle) * inner)
        end = (c + math.cos(angle) * reach, c + math.sin(angle) * reach)
        color = P["white"] if frame < 3 else (P["yellow"] if frame < 4 else P["amber"])
        line(cell, start, end, color)
    if frame < 3:
        blob(cell, c, c, 3 - frame, 3 - frame, (P["white"], P["yellow"], P["amber"]), flat=True)


def fx_puff(cell, frame, frames):
    c = FX_FRAME / 2
    rng = Rng(77)
    grow = 3 + frame * 1.6
    ramp = (P["silver"], P["steel"], P["slate"]) if frame < 3 else (P["steel"], P["slate"], P["dusk"])
    for k in range(6):
        angle = k / 6 * math.tau + rng.below(10) / 10
        r = grow * 0.6
        size = max(1.0, grow * 0.45 - frame * 0.3)
        blob(cell, c + math.cos(angle) * r, c + math.sin(angle) * r, size, size, ramp)
    if frame < 2:
        blob(cell, c, c, grow * 0.6, grow * 0.6, (P["white"], P["silver"], P["steel"]))


def fx_spawn(cell, frame, frames):
    c = FX_FRAME / 2
    radius = (2, 5, 8, 10, 10, 9)[min(frame, 5)]
    for k in range(16):
        angle = k / 16 * math.tau + frame * 0.4
        r = radius - (k % 2)
        dot(cell, c + math.cos(angle) * r, c + math.sin(angle) * r * 0.55, P["orchid"] if k % 3 else P["coral"])
    if 2 <= frame <= 4:
        height = (8, 11, 6)[frame - 2]
        box(cell, c - 1, c - height, c + 1, c, (P["white"], P["orchid"], P["plum"]))
    if frame >= 4:
        for k in range(4):
            dot(cell, c + (k - 1.5) * 4, c - 6 - frame + k % 2 * 2, P["orchid"])


def fx_sparkle(cell, frame, frames):
    c = FX_FRAME / 2
    arm = (2, 5, 8, 6, 3)[min(frame, 4)]
    color = P["white"] if frame < 3 else P["cyan"]
    line(cell, (c - arm, c), (c + arm, c), color)
    line(cell, (c, c - arm), (c, c + arm), color)
    if frame in (1, 2, 3):
        for dx, dy in ((-1, -1), (1, -1), (-1, 1), (1, 1)):
            dot(cell, c + dx * arm * 0.5, c + dy * arm * 0.5, P["cyan"])
    if frame >= 2:
        for dx, dy in ((-7, -5), (6, 6), (5, -7)):
            dot(cell, c + dx, c + dy, P["white"] if frame == 2 else P["sky"])


def fx_dust(cell, frame, frames):
    c = FX_FRAME / 2
    for side in (-1, 1):
        x = c + side * (2 + frame * 2.5)
        size = max(1.0, 3 - frame * 0.6)
        blob(cell, x, c + 2 - frame * 0.5, size, size * 0.8, (P["sand"], P["tan"], P["clay"]) if frame < 2
             else (P["tan"], P["clay"], P["brown"]))


def fx_chest(cell, frame, frames):
    """A chest bursting open where it stood: the lid thrown up on a flash of
    light, then the box falling apart into planks that drop and fade. Its
    bottom sits on the cell's row 19, as the chest's sits on the floor."""
    c = FX_FRAME / 2
    floor = 19
    gold = (P["yellow"], P["amber"], P["orange_brown"])
    body = Image.new("RGBA", (FX_FRAME, FX_FRAME), CLEAR)
    if frame <= 2:
        box(body, c - 6, floor - 6, c + 5, floor, WOOD)
        for x in (c - 4, c + 3):
            line(body, (x, floor - 6), (x, floor), gold[1])
        lid_up = (2, 4, 6)[frame]
        tilt = (10, 35, 70)[frame]
        lid = Image.new("RGBA", (FX_FRAME, FX_FRAME), CLEAR)
        poly(lid, [(c - 6, floor - 6), (c - 5, floor - 9), (c + 4, floor - 9), (c + 5, floor - 6)], WOOD)
        line(lid, (c - 6, floor - 6), (c + 5, floor - 6), gold[1])
        lid = moved(turned(lid, tilt, (c - 6, floor - 6)), -1, -lid_up)
        body.alpha_composite(lid)
    else:
        for k, (dx, dy, turn) in enumerate(((-7, 0, 60), (6, 0, -60), (-2, 0, 90), (3, -1, 0))):
            plank = Image.new("RGBA", (FX_FRAME, FX_FRAME), CLEAR)
            box(plank, c - 1, floor - 6, c, floor, WOOD)
            spread = frame - 2
            plank = moved(turned(plank, turn * min(spread, 2) / 2, (c, floor)), dx * spread * 0.5, dy + spread)
            body.alpha_composite(plank)
    cell.alpha_composite(outlined(body))
    if frame in (1, 2, 3):
        for k in range(7):
            angle = math.radians(-160 + k * 23)
            reach = (4, 8, 10)[frame - 1]
            line(cell, (c + math.cos(angle) * 3, floor - 7 + math.sin(angle) * 3),
                 (c + math.cos(angle) * reach, floor - 7 + math.sin(angle) * reach),
                 (255, 240, 170, 220 - (frame - 1) * 60))
    if frame >= 4:
        alpha = 255 - (frame - 4) * 110
        pixels = cell.load()
        for y in range(FX_FRAME):
            for x in range(FX_FRAME):
                r, g, b, a = pixels[x, y]
                pixels[x, y] = (r, g, b, min(a, alpha))


EFFECTS = {"hit": (5, fx_hit), "puff": (6, fx_puff), "spawn": (6, fx_spawn), "sparkle": (5, fx_sparkle),
           "dust": (4, fx_dust), "chest": (6, fx_chest)}


# ---- The logo ------------------------------------------------------------------

GLYPHS = {
    "K": ["X...X", "X..X.", "X.X..", "XX...", "X.X..", "X..X.", "X...X"],
    "E": ["XXXXX", "X....", "X....", "XXXX.", "X....", "X....", "XXXXX"],
    "Y": ["X...X", "X...X", ".X.X.", "..X..", "..X..", "..X..", "..X.."],
    "U": ["X...X", "X...X", "X...X", "X...X", "X...X", "X...X", ".XXX."],
    "M": ["X...X", "XX.XX", "X.X.X", "X.X.X", "X...X", "X...X", "X...X"],
    "I": ["XXXXX", "..X..", "..X..", "..X..", "..X..", "..X..", "XXXXX"],
}


def logo(text: str = "KEYUMI") -> Image.Image:
    """The title in chunky shaded blocks, warm at the top and hot at the
    bottom, outlined, with an arrow flying under it."""
    block = 3
    gap = 2
    width = len(text) * (5 * block + gap * block) + 8
    height = 7 * block + 18
    letters = Image.new("RGBA", (width, height), CLEAR)
    rows = [P["yellow"], P["yellow"], P["amber"], P["amber"], P["orange"], P["orange"], P["rust"]]
    for index, char in enumerate(text):
        x0 = 4 + index * (5 + gap) * block
        for row, pattern in enumerate(GLYPHS[char]):
            for column, cell in enumerate(pattern):
                if cell != "X":
                    continue
                color = rows[row]
                for dy in range(block):
                    for dx in range(block):
                        shade = color
                        if dy == 0 and row > 0 and GLYPHS[char][row - 1][column] != "X":
                            shade = P["white"] if row < 3 else P["yellow"]
                        elif dy == block - 1 and (row == 6 or GLYPHS[char][row + 1][column] != "X"):
                            shade = P["wine"]
                        letters.putpixel((x0 + column * block + dx, 3 + row * block + dy), shade)
    # The arrow, nocked at the left and flying off to the right under the word.
    y = 3 + 7 * block + 6
    line(letters, (6, y), (width - 10, y), P["sand"])
    for k in range(3):
        dot(letters, 4 + k, y - 1 - (k % 2), P["red"])
        dot(letters, 4 + k, y + 1 + (k % 2), P["red"])
    poly(letters, [(width - 10, y - 3), (width - 4, y), (width - 10, y + 3)], STEEL)
    result = Image.new("RGBA", (width, height), CLEAR)
    shadow = Image.new("RGBA", (width, height), CLEAR)
    shadow_pixels = shadow.load()
    for yy in range(height):
        for xx in range(width):
            if letters.getpixel((xx, yy))[3] and xx + 2 < width and yy + 2 < height:
                shadow_pixels[xx + 2, yy + 2] = (0, 0, 0, 140)
    result.alpha_composite(shadow)
    result.alpha_composite(outline(letters))
    result.alpha_composite(letters)
    return result


# ---- The pixel font ------------------------------------------------------------
#
# Characters 32 to 126 in the logo's hand: capitals and figures seven pixels
# tall, lower case five with ascenders to seven and descenders two below,
# nine rows a cell. font.png is laid out the way raylib's
# LoadFontFromImage(image, MAGENTA, 32) reads one: every glyph's cell
# transparent, white where it is inked, the glyphs in order along rows,
# with a column of pure magenta between neighbours, a row of it between
# rows and round the top and left, and magenta filling the rest.

FONT_HEIGHT = 9
FONT_PER_ROW = 16
FONT_KEY = (255, 0, 255, 255)

FONT = {
    " ": ["...", "...", "...", "...", "...", "...", "...", "...", "..."],
    "!": ["#", "#", "#", "#", "#", ".", "#"],
    '"': ["#.#", "#.#"],
    "#": [".#.#.", ".#.#.", "#####", ".#.#.", "#####", ".#.#.", ".#.#."],
    "$": ["..#..", ".####", "#.#..", ".###.", "..#.#", "####.", "..#.."],
    "%": ["##..#", "##.#.", "...#.", "..#..", ".#...", ".#.##", "#..##"],
    "&": [".##..", "#..#.", "#.#..", ".#...", "#.#.#", "#..#.", ".##.#"],
    "'": ["#", "#"],
    "(": [".#", "#.", "#.", "#.", "#.", "#.", ".#"],
    ")": ["#.", ".#", ".#", ".#", ".#", ".#", "#."],
    "*": [".....", "#.#.#", ".###.", "#####", ".###.", "#.#.#", "....."],
    "+": [".....", "..#..", "..#..", "#####", "..#..", "..#..", "....."],
    ",": ["..", "..", "..", "..", "..", "..", ".#", "#."],
    "-": ["....", "....", "....", "####"],
    ".": [".", ".", ".", ".", ".", ".", "#"],
    "/": ["....#", "...#.", "...#.", "..#..", ".#...", ".#...", "#...."],
    "0": [".###.", "#...#", "#..##", "#.#.#", "##..#", "#...#", ".###."],
    "1": ["..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###."],
    "2": [".###.", "#...#", "....#", "...#.", "..#..", ".#...", "#####"],
    "3": [".###.", "#...#", "....#", "..##.", "....#", "#...#", ".###."],
    "4": ["...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#."],
    "5": ["#####", "#....", "####.", "....#", "....#", "#...#", ".###."],
    "6": [".###.", "#....", "#....", "####.", "#...#", "#...#", ".###."],
    "7": ["#####", "....#", "...#.", "..#..", "..#..", "..#..", "..#.."],
    "8": [".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###."],
    "9": [".###.", "#...#", "#...#", ".####", "....#", "....#", ".###."],
    ":": [".", ".", "#", ".", ".", "#"],
    ";": ["..", "..", ".#", "..", "..", ".#", "#."],
    "<": ["...#", "..#.", ".#..", "#...", ".#..", "..#.", "...#"],
    "=": ["....", "....", "####", "....", "####"],
    ">": ["#...", ".#..", "..#.", "...#", "..#.", ".#..", "#..."],
    "?": [".###.", "#...#", "....#", "..##.", "..#..", ".....", "..#.."],
    "@": [".###.", "#...#", "#.###", "#.#.#", "#.###", "#....", ".###."],
    "A": [".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
    "B": ["####.", "#...#", "#...#", "####.", "#...#", "#...#", "####."],
    "C": [".###.", "#...#", "#....", "#....", "#....", "#...#", ".###."],
    "D": ["####.", "#...#", "#...#", "#...#", "#...#", "#...#", "####."],
    "E": ["#####", "#....", "#....", "####.", "#....", "#....", "#####"],
    "F": ["#####", "#....", "#....", "####.", "#....", "#....", "#...."],
    "G": [".###.", "#...#", "#....", "#.###", "#...#", "#...#", ".###."],
    "H": ["#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"],
    "I": ["###", ".#.", ".#.", ".#.", ".#.", ".#.", "###"],
    "J": ["..###", "...#.", "...#.", "...#.", "#..#.", "#..#.", ".##.."],
    "K": ["#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#"],
    "L": ["#....", "#....", "#....", "#....", "#....", "#....", "#####"],
    "M": ["#...#", "##.##", "#.#.#", "#.#.#", "#...#", "#...#", "#...#"],
    "N": ["#...#", "##..#", "#.#.#", "#.#.#", "#..##", "#...#", "#...#"],
    "O": [".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
    "P": ["####.", "#...#", "#...#", "####.", "#....", "#....", "#...."],
    "Q": [".###.", "#...#", "#...#", "#...#", "#.#.#", "#..#.", ".##.#"],
    "R": ["####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#"],
    "S": [".###.", "#...#", "#....", ".###.", "....#", "#...#", ".###."],
    "T": ["#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.."],
    "U": ["#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".###."],
    "V": ["#...#", "#...#", "#...#", "#...#", ".#.#.", ".#.#.", "..#.."],
    "W": ["#...#", "#...#", "#...#", "#.#.#", "#.#.#", "##.##", "#...#"],
    "X": ["#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#"],
    "Y": ["#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.."],
    "Z": ["#####", "....#", "...#.", "..#..", ".#...", "#....", "#####"],
    "[": ["##", "#.", "#.", "#.", "#.", "#.", "##"],
    "\\": ["#....", ".#...", ".#...", "..#..", "...#.", "...#.", "....#"],
    "]": ["##", ".#", ".#", ".#", ".#", ".#", "##"],
    "^": ["..#..", ".#.#.", "#...#"],
    "_": [".....", ".....", ".....", ".....", ".....", ".....", ".....", "#####"],
    "`": ["#.", ".#"],
    "a": ["....", "....", ".##.", "...#", ".###", "#..#", ".###"],
    "b": ["#...", "#...", "###.", "#..#", "#..#", "#..#", "###."],
    "c": ["....", "....", ".###", "#...", "#...", "#...", ".###"],
    "d": ["...#", "...#", ".###", "#..#", "#..#", "#..#", ".###"],
    "e": ["....", "....", ".##.", "#..#", "####", "#...", ".###"],
    "f": [".##", "#..", "###", "#..", "#..", "#..", "#.."],
    "g": ["....", "....", ".###", "#..#", "#..#", "#..#", ".###", "...#", ".##."],
    "h": ["#...", "#...", "###.", "#..#", "#..#", "#..#", "#..#"],
    "i": ["#", ".", "#", "#", "#", "#", "#"],
    "j": [".#", "..", ".#", ".#", ".#", ".#", ".#", ".#", "#."],
    "k": ["#...", "#...", "#..#", "#.#.", "##..", "#.#.", "#..#"],
    "l": ["#.", "#.", "#.", "#.", "#.", "#.", ".#"],
    "m": [".....", ".....", "####.", "#.#.#", "#.#.#", "#.#.#", "#.#.#"],
    "n": ["....", "....", "###.", "#..#", "#..#", "#..#", "#..#"],
    "o": ["....", "....", ".##.", "#..#", "#..#", "#..#", ".##."],
    "p": ["....", "....", "###.", "#..#", "#..#", "#..#", "###.", "#...", "#..."],
    "q": ["....", "....", ".###", "#..#", "#..#", "#..#", ".###", "...#", "...#"],
    "r": ["...", "...", "#.#", "##.", "#..", "#..", "#.."],
    "s": ["....", "....", ".###", "#...", ".##.", "...#", "###."],
    "t": [".#.", ".#.", "###", ".#.", ".#.", ".#.", "..#"],
    "u": ["....", "....", "#..#", "#..#", "#..#", "#..#", ".###"],
    "v": [".....", ".....", "#...#", "#...#", ".#.#.", ".#.#.", "..#.."],
    "w": [".....", ".....", "#...#", "#...#", "#.#.#", "#.#.#", ".#.#."],
    "x": [".....", ".....", "#...#", ".#.#.", "..#..", ".#.#.", "#...#"],
    "y": ["....", "....", "#..#", "#..#", "#..#", "#..#", ".###", "...#", ".##."],
    "z": ["....", "....", "####", "...#", ".##.", "#...", "####"],
    "{": [".##", ".#.", ".#.", "#..", ".#.", ".#.", ".##"],
    "|": ["#", "#", "#", "#", "#", "#", "#", "#"],
    "}": ["##.", ".#.", ".#.", "..#", ".#.", ".#.", "##."],
    "~": [".....", ".....", ".#...", "#.#.#", "...#."],
}


def font_image() -> Image.Image:
    chars = [chr(code) for code in range(32, 127)]
    missing = [c for c in chars if c not in FONT]
    if missing:
        raise SystemExit(f"the pixel font has no glyph for {missing!r}")
    widths = [len(FONT[c][0]) for c in chars]
    rows = [chars[i:i + FONT_PER_ROW] for i in range(0, len(chars), FONT_PER_ROW)]
    width = max(1 + sum(len(FONT[c][0]) + 1 for c in row) for row in rows)
    height = 1 + len(rows) * (FONT_HEIGHT + 1)
    image = Image.new("RGBA", (width, height), FONT_KEY)
    pixels = image.load()
    for r, row in enumerate(rows):
        x = 1
        y = 1 + r * (FONT_HEIGHT + 1)
        for char in row:
            glyph = FONT[char]
            w = len(glyph[0])
            assert all(len(g) == w for g in glyph), char
            for gy in range(FONT_HEIGHT):
                for gx in range(w):
                    inked = gy < len(glyph) and glyph[gy][gx] == "#"
                    pixels[x + gx, y + gy] = P["white"] if inked else CLEAR
            x += w + 1
    assert len(widths) == 95
    return image


# ---- Writing ---------------------------------------------------------------

HEADER = """\
# Sprite sheets for the client, written by tools/gen_sprites.py; rerun it
# rather than editing a sheet by hand, so the art keeps one style. The client
# watches this file and every sheet it names, so a change shows up in a
# running game or in the sprite viewer (keyumi_client --viewer) when saved.
#
# Art direction (side-on):
#   * One palette, Endesga 32, for every figure; tiles mix darker steps of it.
#   * 14 art pixels to a world unit for figures, tiles, arrows, and effects,
#     TowerFall's scale: a player about 14 pixels tall. The client draws at
#     whole multiples of it, letterboxed, without smoothing.
#   * Side-on views: a figure faces right on its sheet and is mirrored to
#     face left. Sheets store five aims (E NE N S SE) and only the arms and
#     what they hold turn with the aim; the body stays side-on. An animation
#     in which nothing aims stores one row (facings=2).
#   * Lit from the top left: every shape lit on that side and shaded on the
#     other, in three steps of its colour ramp.
#   * A one-pixel outline in the darkest colour around every figure, drawn
#     after it is posed, so a figure turned or squashed keeps its edge.
#   * The anchor is the body's center, and feet rest on the hitbox's bottom.
#   * The player has five outfits, each its own silhouette (a pointed hood,
#     a wide brim, a horned helm, a long scarf, a feathered cap). The cloth
#     is light greys, tinted with the seat's colour; skin, wood, steel, and
#     outlines are on a detail sheet drawn over it untinted; and the arrow on
#     the string is on a third, drawn only while the quiver holds one. A
#     rival wears the same outfit, masked.
#   * Monsters keep their own colours, earthy or dark where the seats are
#     bright, with silhouettes that differ at a glance, and every ability
#     builds its wind-up over frames 0 to 2, lands the blow on frame 3, and
#     settles over 4 to 6 (phases=3,1,3); every hit kills, so a wind-up has
#     to read. Each also has hurt (rocked back, white with the hit) and dead
#     (six frames of going down its own way), and walkers a pose for the air.
#   * Blocks are solid with a lit top edge where open to the sky, sides, an
#     underside, and corners where they meet the air, and inside a few
#     variants picked by position; ledges are thin; and each theme has a back
#     layer wider than any arena.
#
# Each section is one sheet:
#   [player]            the first outfit, for every seat that wears it
#   [player kit=N]      outfit N (1 to 4); a seat wears the outfit its look
#                       picks (client/src/looks.hpp)
#   [rival], [rival kit=N]
#                       a rival in that outfit
#   [player_blade], [player_blade kit=N]
#                       that outfit with no bow, for rules without one
#   [player N]          seat N's own sheet, whatever its outfit
#   [NAME]              the monster kind NAME from config/monsters.toml
#
#   sheet = sprites/NAME.png     where it is, under assets/
#   detail = sprites/NAME_detail.png
#                                the same layout, drawn over the sheet and
#                                never tinted
#   nocked = sprites/NAME_nocked.png
#                                the same again: the arrow on the string,
#                                drawn over the rest while the archer has an
#                                arrow to shoot
#   frame = W H                  pixels per frame
#   size = S                     world units one frame's width covers
#   anchor = X Y                 where the body's center sits in a frame,
#                                as fractions from the top left
#   facings = 8                  1, 2, 4, or 8 directions, from east turning
#                                counter-clockwise: E NE N NW W SW S SE
#   mirror = 1                   leave out the directions that face left; they
#                                are the right-facing rows flipped. 8 facings
#                                then store E NE N S SE, 4 store E N S, 2 store E
#   tint = 1                     multiply by the seat's or kind's color, for art
#                                drawn in light neutral tones
#   anim = NAME row=R frames=N [fps=F] [loop=0] [phases=S,A,R] [facings=F]
#          [stride=D]
#       An animation starts at row R and has one row per stored facing, in
#       the order above, with its frames running left to right. facings=F
#       gives it fewer directions than the sheet, for one in which nothing
#       aims: facings=2 is one row, mirrored to face left. stride=D steps a
#       frame for every D world units the body covers instead of by the
#       clock, so feet keep pace with the ground.
#
# The game asks for animations by name, and falls back when one is missing:
#   players   idle, run, jump, fall, slide (down a wall), swing, dash, shoot
#             and shoot_air (the bow's release, recoil, and the next arrow
#             nocked, over its cooldown), dead; slide falls back to fall,
#             shoot_air to shoot, and shoot to what the body is doing
#   monsters  idle, move, jump and fall (walkers and hoppers under gravity),
#             land (a hopper's first moments down), hurt (staggered or
#             dazed), dead (its body after it falls, which the client draws
#             from the death effect), and one per ability, named after it:
#             claw, firebolt, ... An ability without its own falls back to
#             its type (melee, projectile, lunge, slam, summon), then to
#             `attack`; hurt and land fall back to idle, dead to hurt.
#
# idle, run, move, land, and hurt loop at their fps, each figure a little
# out of step with the next. jump and fall follow the body: jump's frames go
# from the take-off to the top as it slows, fall's first frame is the top
# and the rest flutter on the clock. A swing or an ability with
# phases=S,A,R puts S frames over its startup, A over the ticks it can hit,
# and R over its recovery, however long the ruleset makes each, so the frame
# that shows the blow is always the frame it can land; without phases the
# frames spread evenly over the whole thing. dash follows the dash's
# progress, shoot the bow's cooldown, and dead plays over half a second from
# the fall and rests on its last frame.
#
# Everything else is one image each:
#   sprites/arrow_normal.png, arrow_ricochet.png, arrow_explosive.png:
#     pointing right, head at the right edge, at 14 pixels a unit like the
#     rest; the shaft and fletching are tinted with the shooter's colour,
#     and the head, on arrow_KIND_detail.png, is not, so its kind always reads
#   sprites/pickup_normal.png, pickup_ricochet.png, pickup_explosive.png,
#     pickup_shield.png, pickup_quiver.png, pickup_wings.png: square icons for
#     what a chest held
#   sprites/chest.png: a treasure chest, drawn pickup_size units wide and
#     standing on the bottom of its body
#   sprites/floor.png, sprites/wall.png: the standard look's back layer and
#     block, repeated every floor_tile and wall_tile world units
#   sprites/themes/NAME/: back.png, the theme's back layer behind the arena;
#     wall.png, the inside of a block, a row of variants; top.png, a block's
#     lit top edge; side.png, bottom.png, and corner.png, its faces where it
#     meets the air; and ledge.png, a one-way ledge (see themes.toml and
#     tools/gen_sprites.py)
#   sprites/shield.png: the bubble around a shielded player
#   sprites/fx/hit.png, puff.png, spawn.png, sparkle.png, dust.png, chest.png:
#     effects, strips of square frames played once where something happens
#   sprites/logo.png: the title on the main menu
#   sprites/font.png: the pixel font, characters 32 to 126, for
#     LoadFontFromImage(image, MAGENTA, 32)

pickup_size = 1.0
floor_tile = 32.0
wall_tile = 1.0
filter = nearest
"""


# Under --check, the files that differ from what would be written, instead
# of writing them.
CHECKING: list[str] | None = None


def write(image: Image.Image, path: pathlib.Path) -> None:
    if CHECKING is not None:
        # Pixels, not bytes: two builds of Pillow or zlib can encode one image
        # differently, and only what it shows matters.
        same = path.exists()
        if same:
            with Image.open(path) as there:
                same = there.size == image.size and there.convert("RGBA").tobytes() == image.convert("RGBA").tobytes()
        if not same:
            CHECKING.append(str(path))
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    image.save(path)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=pathlib.Path, default=ROOT / "assets")
    parser.add_argument("--bestiary", type=pathlib.Path, default=ROOT / "config" / "monsters.toml")
    parser.add_argument("--only", action="append", metavar="NAME",
                        help="redraw only this: player, a monster kind, arrows, pickups, chest, shield, tiles, a "
                             "theme, fx, logo, or font (sprites.txt is always rewritten); may be given more than once")
    parser.add_argument("--preview", action="store_true",
                        help="also write every frame of every sheet drawn to /tmp/keyumi_sprites/")
    parser.add_argument("--check", action="store_true",
                        help="write nothing, and fail unless what is under --out is what this draws")
    args = parser.parse_args()
    global CHECKING
    if args.check:
        CHECKING = []
    sprites = args.out / "sprites"
    only = set(args.only or [])
    wanted = lambda name: not only or name in only
    bestiary = read_bestiary(args.bestiary)
    known = {"player", "arrows", "pickups", "chest", "shield", "tiles", "fx", "logo", "font", *THEMES, *bestiary}
    if only - known:
        parser.error(f"nothing called {', '.join(sorted(only - known))}; try one of {', '.join(sorted(known))}")

    sections = []
    drawn: list[tuple[str, Sheet]] = []
    for index, kit in enumerate(KITS):
        if wanted("player"):
            sheet = player_sheets(kit)
            for layer, name in kit_files(index).items():
                write(sheet.images[layer], sprites / name)
            drawn.append((f"player_{kit}", sheet))
        else:
            sheet = Sheet(f"player kit={index}", PLAYER_FRAME, PLAYER_ANIMS)
        sections += player_sections(sheet, index)
    if wanted("shield"):
        write(shield_bubble(), sprites / "shield.png")

    for name, rules in bestiary.items():
        if name not in MONSTER_ARTISTS:
            print(f"no art for monster '{name}': add it to MONSTER_ARTISTS")
            continue
        sheet = monster_sheet(name, rules, draw=wanted(name))
        if wanted(name):
            write(sheet.images["base"], sprites / f"{name}.png")
            drawn.append((name, sheet))
        sections.append(sheet.section(name, {"sheet": f"{name}.png"}, MONSTER_FRAMES[name] / MONSTER_PIXELS_PER_UNIT,
                                      tint=False))

    if wanted("arrows"):
        for kind in ("normal", "ricochet", "explosive"):
            shaft, head = arrow(kind)
            write(shaft, sprites / f"arrow_{kind}.png")
            write(head, sprites / f"arrow_{kind}_detail.png")
    if wanted("pickups"):
        for kind in PICKUPS:
            write(pickup(kind), sprites / f"pickup_{kind}.png")
    if wanted("chest"):
        write(chest(), sprites / "chest.png")
    for theme in THEMES:
        if not (wanted("tiles") or wanted(theme)):
            continue
        tiles = theme_tiles(theme)
        for part, image in tiles.items():
            write(image, sprites / "themes" / theme / f"{part}.png")
        if theme == "standard":
            # The standard look's back and block, for anything drawn without
            # a theme, such as the sprite viewer's floor.
            write(tiles["back"], sprites / "floor.png")
            write(tiles["wall"].crop((0, 0, 14, 14)), sprites / "wall.png")
    if wanted("logo"):
        write(logo(), sprites / "logo.png")
    if wanted("font"):
        write(font_image(), sprites / "font.png")
    if wanted("fx"):
        for name, (frames, draw) in EFFECTS.items():
            write(fx_strip(frames, draw), sprites / "fx" / f"{name}.png")

    layout = HEADER + "".join("\n" + section for section in sections)
    if CHECKING is not None:
        listing = args.out / "sprites.txt"
        if not listing.exists() or listing.read_text() != layout:
            CHECKING.append(str(listing))
        for path in CHECKING:
            print(f"{path} is not what this draws")
        print(f"checked {len(drawn)} sheets under {args.out}: "
              f"{'all as drawn' if not CHECKING else str(len(CHECKING)) + ' differ; regenerate them'}")
        return 1 if CHECKING else 0
    (args.out / "sprites.txt").write_text(layout)

    if args.preview:
        preview(drawn, pathlib.Path("/tmp/keyumi_sprites"))
    print(f"wrote {len(drawn)} sheets{' (only ' + ', '.join(sorted(only)) + ')' if only else ''} under {args.out}")
    return 0


# A seat's colour for the preview, and a rival's.
PREVIEW_TINT = (100, 184, 250)
PREVIEW_RIVAL = (52, 48, 92)


def tinted(image: Image.Image, tint) -> Image.Image:
    out = image.copy()
    pixels = out.load()
    for y in range(out.height):
        for x in range(out.width):
            r, g, b, a = pixels[x, y]
            if a:
                pixels[x, y] = (r * tint[0] // 255, g * tint[1] // 255, b * tint[2] // 255, a)
    return out


def preview(sheets: list[tuple[str, Sheet]], directory: pathlib.Path) -> None:
    """Every frame of every sheet at 3x, a row per animation and facing,
    labelled; a player's sheet is tinted, with its detail and arrow over it,
    and shown again as a rival and without a bow."""
    font = ImageFont.load_default()
    directory.mkdir(parents=True, exist_ok=True)
    scale, label = 3, 70
    for name, sheet in sheets:
        looks = [("", None)]
        if "detail" in sheet.images:
            looks = [("", "detail"), ("rival", "rival"), ("no bow", "blade")]
        rows = []
        for title, detail in looks:
            for anim in sheet.anims:
                for stored, facing in enumerate(sheet.facings_of(anim)):
                    cells = []
                    for frame in range(anim.frames):
                        cell = sheet.cell("base", anim, stored, frame)
                        if detail is not None:
                            cell = tinted(cell, PREVIEW_RIVAL if detail == "rival" else PREVIEW_TINT)
                            cell.alpha_composite(sheet.cell(detail, anim, stored, frame))
                            if detail != "blade":
                                cell.alpha_composite(sheet.cell("nocked", anim, stored, frame))
                        cells.append(cell)
                    rows.append((f"{title} {anim.name} {('E', 'NE', 'N', 'S', 'SE')[stored]}".strip(), cells))
        widest = max(len(cells) for _, cells in rows)
        step = sheet.frame * scale + 4
        image = Image.new("RGBA", (label + widest * step, len(rows) * step), (40, 46, 60, 255))
        draw = ImageDraw.Draw(image)
        for r, (title, cells) in enumerate(rows):
            draw.text((4, r * step + 4), title, fill=(200, 205, 220, 255), font=font)
            for c, cell in enumerate(cells):
                back = Image.new("RGBA", cell.size, (52, 60, 78, 255))
                back.alpha_composite(cell)
                image.paste(back.resize((cell.width * scale, cell.height * scale), Image.NEAREST),
                            (label + c * step, r * step))
        image.save(directory / f"{name.replace(' ', '_')}.png")


if __name__ == "__main__":
    raise SystemExit(main())
