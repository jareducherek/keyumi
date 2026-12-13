"""Synthesize placeholder sound effects for the client.

    python tools/gen_placeholder_sfx.py [--out assets]
    python tools/gen_placeholder_sfx.py --measure assets/sfx

Each effect is a few lines of additive synthesis and shaped noise: enough to
tell a parry from a hit, or a bat from a brute, by ear while the timing and
mix are being worked out, and meant to be replaced file by file. Standard
library only, so it runs anywhere the game builds.

Every file comes out at the same loudness rather than the same peak: the
K-weighted level of its loudest tenth of a second, a rough short-term LUFS,
held under a ceiling of -1 dBFS. A sharp click and a long low roar then
sound about as loud as each other, and how loud each one plays in the game is
set in assets/sounds.toml, which also says which file each event plays. A
replacement should be leveled the same way; --measure prints the level of
every file in a folder.

The file names match what assets/sounds.toml names; a file that is missing is
simply silent.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import math
import pathlib
import random
import struct
import wave

RATE = 44100
# Every effect's level, in LUFS over its loudest 100 ms, and the peak it may
# not pass to get there.
TARGET_LUFS = -16.0
CEILING = 10 ** (-1.0 / 20)


# ---- Measuring -------------------------------------------------------------

def biquad(samples: list[float], b: tuple[float, float, float], a: tuple[float, float]) -> list[float]:
    out = []
    x1 = x2 = y1 = y2 = 0.0
    b0, b1, b2 = b
    a1, a2 = a
    for x in samples:
        y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2
        x2, x1, y2, y1 = x1, x, y1, y
        out.append(y)
    return out


def k_weighted(samples: list[float], rate: int) -> list[float]:
    """ITU-R BS.1770's pre-filter, a high shelf then a high pass, at any rate."""
    k = math.tan(math.pi * 1681.974450955533 / rate)
    q = 0.7071752369554196
    vh = 10 ** (3.999843853973347 / 20)
    vb = vh ** 0.4996667741545416
    a0 = 1 + k / q + k * k
    shelf = biquad(samples, ((vh + vb * k / q + k * k) / a0, 2 * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0),
                   (2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0))
    k = math.tan(math.pi * 38.13547087602444 / rate)
    q = 0.5003270373238773
    a0 = 1 + k / q + k * k
    return biquad(shelf, (1.0, -2.0, 1.0), (2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0))


def loudness(samples: list[float], rate: int = RATE, window: float = 0.1) -> float:
    """LUFS-like level of the loudest `window` seconds, or of the whole of a shorter sound."""
    squares = [s * s for s in k_weighted(samples, rate)]
    span = max(1, min(len(squares), int(window * rate)))
    total = sum(squares[:span])
    best = total
    for i in range(span, len(squares)):
        total += squares[i] - squares[i - span]
        best = max(best, total)
    return -0.691 + 10 * math.log10(max(best / span, 1e-12))


def soft_limited(samples: list[float], ceiling: float) -> list[float]:
    """Peaks rounded off under `ceiling`, leaving everything below 60% of it alone."""
    knee = ceiling * 0.6
    room = ceiling - knee
    return [s if abs(s) <= knee else math.copysign(knee + room * math.tanh((abs(s) - knee) / room), s)
            for s in samples]


def leveled(samples: list[float], target: float = TARGET_LUFS) -> tuple[list[float], float]:
    """The samples brought to `target`, and the level reached.

    A sound whose peaks would pass the ceiling first has them rounded off, by
    at most 6 dB, which costs a click or a crackle nothing audible; past that
    it stays quieter than the target."""
    peak = max(1e-9, max(abs(s) for s in samples))
    scale = 10 ** ((target - loudness(samples)) / 20)
    if scale * peak <= CEILING:
        out = [s * scale for s in samples]
        return out, loudness(out)
    scale = min(scale, 2 * CEILING / peak)
    for _ in range(4):
        out = soft_limited([s * scale for s in samples], CEILING)
        level = loudness(out)
        if abs(level - target) < 0.2:
            break
        scale = min(scale * 10 ** ((target - level) / 20), 2 * CEILING / peak)
    return out, level


def encode(samples: list[float]) -> bytes:
    """The samples as a mono 16-bit WAV file."""
    buffer = io.BytesIO()
    with wave.open(buffer, "wb") as handle:
        handle.setnchannels(1)
        handle.setsampwidth(2)
        handle.setframerate(RATE)
        handle.writeframes(b"".join(struct.pack("<h", int(round(max(-1.0, min(1.0, s)) * 32767))) for s in samples))
    return buffer.getvalue()


# ---- Keeping real sounds -------------------------------------------------------
# Every file here is a placeholder, meant to be replaced by a real one of the
# same name. The generator remembers what it wrote (a hash per file, in
# .placeholders beside them) and never writes over a file that has changed
# since: a sound dropped in by hand stays, unless --force says otherwise.

MANIFEST = ".placeholders"


def written_before(folder: pathlib.Path) -> dict[str, str]:
    try:
        lines = (folder / MANIFEST).read_text().splitlines()
    except FileNotFoundError:
        return {}
    return dict(line.split(" ", 1)[::-1] for line in lines if " " in line)


def keep_or_write(folder: pathlib.Path, name: str, data: bytes, known: dict[str, str], force: bool) -> bool:
    """Writes `data` as folder/name unless a file someone replaced is there; True when written."""
    path = folder / name
    if path.exists() and not force:
        current = hashlib.sha256(path.read_bytes()).hexdigest()
        if known.get(name) != current and current != hashlib.sha256(data).hexdigest():
            return False
    path.write_bytes(data)
    known[name] = hashlib.sha256(data).hexdigest()
    return True


def remember(folder: pathlib.Path, known: dict[str, str]) -> None:
    (folder / MANIFEST).write_text("".join(f"{digest} {name}\n" for name, digest in sorted(known.items())))


def read(path: pathlib.Path) -> tuple[list[float], int]:
    with wave.open(str(path), "rb") as handle:
        if handle.getsampwidth() != 2:
            raise ValueError(f"{path.name}: only 16-bit files can be measured")
        frames = handle.readframes(handle.getnframes())
        channels = handle.getnchannels()
        rate = handle.getframerate()
    values = struct.unpack(f"<{len(frames) // 2}h", frames)
    return [sum(values[i:i + channels]) / (channels * 32768) for i in range(0, len(values), channels)], rate


# ---- Building blocks -------------------------------------------------------

def envelope(t: float, attack: float, decay: float) -> float:
    if t < attack:
        return t / attack
    return math.exp(-(t - attack) / decay)


def render(duration: float, voice) -> list[float]:
    return [voice(i / RATE) for i in range(int(duration * RATE))]


def noise_source(seed: int, smoothing: float):
    """White noise through a one-pole low-pass; smoothing near 1 is darker."""
    rng = random.Random(seed)
    state = 0.0

    def sample() -> float:
        nonlocal state
        state = state * smoothing + rng.uniform(-1.0, 1.0) * (1.0 - smoothing)
        return state

    return sample


def band_source(seed: int, center: float, width: float):
    """White noise through a two-pole resonator at `center` Hz, about `width` Hz wide."""
    rng = random.Random(seed)
    radius = math.exp(-math.pi * width / RATE)
    a1 = -2 * radius * math.cos(math.tau * center / RATE)
    a2 = radius * radius
    gain = 1 - radius
    y1 = y2 = 0.0

    def sample() -> float:
        nonlocal y1, y2
        y = gain * rng.uniform(-1.0, 1.0) - a1 * y1 - a2 * y2
        y2, y1 = y1, y
        return y * 4

    return sample


def whoosh(duration: float, seed: int, smoothing: float, attack: float, decay: float) -> list[float]:
    noise = noise_source(seed, smoothing)
    return render(duration, lambda t: noise() * envelope(t, attack, decay))


def band_burst(duration: float, seed: int, center: float, width: float, attack: float, decay: float) -> list[float]:
    noise = band_source(seed, center, width)
    return render(duration, lambda t: noise() * envelope(t, attack, decay))


def crackles(duration: float, seed: int, chance: float, decay: float) -> list[float]:
    """Sparse clicks, as fire or splintering straw makes, dying away."""
    noise = noise_source(seed, 0.45)
    rng = random.Random(seed + 1)
    return render(duration, lambda t: (noise() * 4 if rng.random() < chance else 0.0) * math.exp(-t / decay))


def tone(duration: float, partials: list[tuple[float, float]], attack: float, decay: float,
         sweep: float = 0.0) -> list[float]:
    def voice(t: float) -> float:
        bend = 1.0 + sweep * t
        return sum(amp * math.sin(math.tau * freq * bend * t) for freq, amp in partials) * envelope(t, attack, decay)

    return render(duration, voice)


def glide(duration: float, start: float, end: float, harmonics: list[float], attack: float, decay: float,
          vibrato: float = 0.0, rate: float = 6.0) -> list[float]:
    """A tone whose pitch slides from `start` to `end` Hz, its harmonics weighted as given."""
    out = []
    phase = 0.0
    count = int(duration * RATE)
    for i in range(count):
        t = i / RATE
        freq = start * (end / start) ** (i / max(count - 1, 1)) * (1.0 + vibrato * math.sin(math.tau * rate * t))
        phase += freq / RATE
        value = sum(amp * math.sin(math.tau * (n + 1) * phase) for n, amp in enumerate(harmonics) if amp)
        out.append(value * envelope(t, attack, decay))
    return out


def growl(duration: float, start: float, end: float, seed: int, formant: float = 600.0, rough: float = 30.0,
          rasp: float = 0.3, attack: float = 0.04, release: float = 0.15) -> list[float]:
    """A throat: a buzz shaped by one formant, shaken `rough` times a second, with breath in it."""
    rng = random.Random(seed)
    breath = band_source(seed + 100, formant, formant * 0.8)
    middle = (start + end) / 2
    weights = [(1.0 / n) * (0.3 + 2.0 * math.exp(-((n * middle - formant) / (formant * 0.6)) ** 2))
               for n in range(1, max(4, min(24, int(3000 / max(start, end)))) + 1)]
    out = []
    phase = 0.0
    wobble = 0.0
    count = int(duration * RATE)
    for i in range(count):
        t = i / RATE
        if i % 256 == 0:
            wobble = wobble * 0.7 + rng.uniform(-1.0, 1.0) * 0.3
        phase += start * (end / start) ** (i / max(count - 1, 1)) * (1.0 + 0.04 * wobble) / RATE
        voiced = sum(w * math.sin(math.tau * (n + 1) * phase) for n, w in enumerate(weights))
        shake = 0.65 + 0.35 * math.sin(math.tau * rough * t)
        level = min(1.0, t / attack) * min(1.0, (duration - t) / release)
        out.append((voiced + rasp * breath()) * shake * level)
    return out


def at(seconds: float, samples: list[float]) -> list[float]:
    return [0.0] * int(seconds * RATE) + samples


def mix(*layers: list[float]) -> list[float]:
    length = max(len(layer) for layer in layers)
    return [sum(layer[i] for layer in layers if i < len(layer)) for i in range(length)]


def looped(samples: list[float], fade: float) -> list[float]:
    """The samples made to loop: their last `fade` seconds blended into their first."""
    span = int(fade * RATE)
    body = samples[:len(samples) - span]
    tail = samples[len(samples) - span:]
    for i in range(span):
        w = i / span * math.pi / 2
        body[i] = body[i] * math.sin(w) + tail[i] * math.cos(w)
    return body


# ---- The sounds --------------------------------------------------------------

def effects() -> dict[str, list[float]]:
    sounds: dict[str, list[float]] = {}

    # ---- A player's bow, sword, and feet ----
    sounds["arrow_fire"] = mix(whoosh(0.22, 1, 0.55, 0.005, 0.06), tone(0.12, [(180, 0.5)], 0.002, 0.03))
    sounds["arrow_hit"] = mix(tone(0.25, [(110, 1.0), (165, 0.4)], 0.002, 0.06, sweep=-1.5),
                              whoosh(0.1, 2, 0.4, 0.001, 0.02))
    sounds["arrow_break"] = whoosh(0.12, 3, 0.2, 0.001, 0.025)
    sounds["bounce"] = tone(0.3, [(1250, 0.8), (1870, 0.3)], 0.001, 0.07)
    sounds["swing"] = whoosh(0.2, 4, 0.75, 0.03, 0.05)
    # Steel on flesh: a ring over a thump and a crunch, dense enough to stand
    # up beside everything else at the same level.
    sounds["sword_hit"] = mix(tone(0.45, [(523, 0.6), (1187, 0.4), (2311, 0.25)], 0.001, 0.09),
                              tone(0.16, [(140, 0.9), (95, 0.5)], 0.001, 0.045, sweep=-1.2),
                              band_burst(0.12, 5, 1800, 1400, 0.001, 0.03))
    sounds["parry"] = tone(0.5, [(1760, 0.6), (2637, 0.45), (3520, 0.2)], 0.001, 0.12)
    sounds["dash"] = whoosh(0.25, 6, 0.85, 0.02, 0.07)
    sounds["explosion"] = mix(whoosh(1.1, 7, 0.93, 0.004, 0.28),
                              tone(0.9, [(55, 1.2), (82, 0.6)], 0.004, 0.25, sweep=-0.6))
    sounds["pickup_spawn"] = mix(tone(0.25, [(880, 0.5)], 0.005, 0.08), at(0.09, tone(0.3, [(1320, 0.5)], 0.005, 0.1)))
    arpeggio = [0.0]
    for index, freq in enumerate((660, 880, 1100, 1320)):
        arpeggio = mix(arpeggio, at(index * 0.05, tone(0.25, [(freq, 0.5)], 0.003, 0.07)))
    sounds["pickup"] = arpeggio
    sounds["death"] = tone(0.9, [(330, 0.6), (247, 0.4)], 0.01, 0.35, sweep=-0.5)
    # An arrow going into wood or stone, and one going back in the quiver.
    sounds["arrow_stick"] = mix(tone(0.14, [(150, 0.9), (230, 0.35)], 0.001, 0.03, sweep=-0.8),
                                whoosh(0.05, 9, 0.25, 0.001, 0.01))
    sounds["arrow_catch"] = mix(tone(0.22, [(1320, 0.5), (1980, 0.3)], 0.001, 0.06),
                                whoosh(0.06, 10, 0.5, 0.001, 0.015))
    # A boot coming down on a head: a dull thump and a springy rise.
    sounds["stomp"] = mix(tone(0.18, [(90, 1.0), (140, 0.5)], 0.001, 0.05, sweep=-1.0),
                          at(0.03, tone(0.16, [(440, 0.35)], 0.003, 0.05, sweep=1.2)))
    # A bubble bursting: a bright pop falling away.
    sounds["shield_pop"] = mix(tone(0.3, [(1800, 0.5), (2700, 0.25)], 0.001, 0.08, sweep=-1.2),
                               whoosh(0.12, 11, 0.6, 0.001, 0.03))
    sounds["arrow_collect"] = mix(tone(0.1, [(990, 0.45)], 0.002, 0.03),
                                  at(0.04, tone(0.12, [(1480, 0.4)], 0.002, 0.04)))
    # A hop: a quick rise and a breath of air. Landing: a soft thud and dust.
    sounds["jump"] = mix(glide(0.12, 320, 640, [0.6, 0.15], 0.004, 0.04), whoosh(0.1, 12, 0.8, 0.01, 0.03))
    sounds["land"] = mix(glide(0.12, 130, 70, [0.9, 0.3], 0.001, 0.035), whoosh(0.1, 13, 0.9, 0.002, 0.03))
    # Out of a dash and up: the dash's rush with a rising lift on top.
    sounds["dash_jump"] = mix(whoosh(0.22, 14, 0.85, 0.01, 0.06), glide(0.18, 380, 950, [0.5, 0.2], 0.005, 0.06))
    # Two arrows meeting: a pair of bright clinks a moment apart.
    sounds["arrow_clash"] = mix(tone(0.2, [(2400, 0.5), (3600, 0.25)], 0.001, 0.04),
                                at(0.025, tone(0.2, [(3100, 0.45), (4650, 0.2)], 0.001, 0.045)),
                                whoosh(0.04, 15, 0.3, 0.001, 0.008))
    # A player coming back: a rising shimmer.
    shimmer = [0.0]
    for index, freq in enumerate((523, 659, 784, 1047)):
        shimmer = mix(shimmer, at(index * 0.06, tone(0.4, [(freq, 0.4), (freq * 1.006, 0.3)], 0.01, 0.12)))
    sounds["respawn"] = shimmer
    # Sliding down a wall: a gritty scrape, made to loop for as long as the
    # slide lasts.
    grit = band_source(16, 1400, 1800)
    drag = random.Random(17)
    pressure = 0.75
    slide = []
    for _ in range(int(0.9 * RATE)):
        pressure = pressure * 0.999 + drag.uniform(0.5, 1.0) * 0.001
        slide.append(grit() * (0.4 + pressure))
    sounds["wall_slide"] = looped(slide, 0.15)
    # The bow loosed with nothing in the quiver: the string's dry click.
    sounds["dry_fire"] = mix(band_burst(0.03, 18, 2600, 2000, 0.0005, 0.006),
                             tone(0.08, [(1900, 0.25), (110, 0.4)], 0.001, 0.02))

    # ---- The level ----
    # A horn calling the next stage in.
    sounds["stage_start"] = mix(glide(0.8, 220, 220, [0.5, 0.35, 0.25, 0.15, 0.1], 0.06, 0.3, vibrato=0.004),
                                at(0.18, glide(0.62, 330, 330, [0.4, 0.3, 0.2, 0.1], 0.05, 0.25, vibrato=0.004)))
    # The level moving: a deep rumble that swells and settles.
    rumble = noise_source(19, 0.985)
    sounds["world_shift"] = mix(
        render(1.4, lambda t: rumble() * 3 * min(1.0, t / 0.25) * math.exp(-max(0.0, t - 0.4) / 0.35)),
        glide(1.3, 50, 38, [1.0, 0.4], 0.2, 0.45, vibrato=0.03, rate=3.0))

    # ---- Any monster, where its kind has nothing of its own ----
    # Coming out of a portal: a warble that rises.
    sounds["monster_spawn"] = mix(glide(0.45, 240, 520, [0.5, 0.2], 0.03, 0.15, vibrato=0.06, rate=13.0),
                                  whoosh(0.4, 20, 0.9, 0.05, 0.12))
    # The wind-up before a blow: a low creak tightening.
    creak = noise_source(8, 0.97)
    sounds["monster_windup"] = render(
        0.45, lambda t: (0.6 * math.sin(math.tau * (90 + 60 * t) * t) + 0.4 * creak())
        * (0.7 + 0.3 * math.sin(math.tau * 6 * t)) * min(1.0, t / 0.05) * min(1.0, (0.45 - t) / 0.08))
    sounds["monster_strike"] = mix(glide(0.16, 210, 90, [0.9, 0.3], 0.001, 0.04), whoosh(0.08, 21, 0.4, 0.001, 0.02))
    sounds["monster_hurt"] = growl(0.16, 190, 160, 22, formant=700, rough=40, rasp=0.25, attack=0.01, release=0.08)
    sounds["monster_death"] = mix(glide(0.4, 420, 120, [0.6, 0.3, 0.1], 0.005, 0.14),
                                  whoosh(0.2, 23, 0.7, 0.002, 0.05))
    # Running into a wall: a wooden bonk, then stars.
    stars = [0.0]
    for index in range(6):
        stars = mix(stars, at(0.12 + index * 0.09, tone(0.12, [(2200 if index % 2 else 2900, 0.25)], 0.003, 0.04)))
    sounds["monster_dazed"] = mix(tone(0.15, [(620, 0.7), (930, 0.3)], 0.001, 0.035), stars)

    # ---- Each kind's own ----
    sounds["grunt_growl"] = growl(0.45, 115, 95, 30, formant=600, rough=28, rasp=0.3)
    # An archer's bowstring being drawn: a rising creak with the wood's ticks.
    ticks = random.Random(31)
    tick_noise = noise_source(32, 0.6)
    sounds["archer_draw"] = render(
        0.45, lambda t: (0.5 * math.sin(math.tau * (170 + 90 * t) * t)
                         + (tick_noise() * 3 if ticks.random() < 0.004 + 0.02 * t else 0.0))
        * min(1.0, t / 0.04) * min(1.0, (0.45 - t) / 0.05))
    screech = [0.0]
    for index in range(3):
        screech = mix(screech, at(index * 0.075, glide(0.055, 2500, 3900, [0.6, 0.2], 0.003, 0.02)))
    sounds["bat_screech"] = screech
    sounds["bat_death"] = glide(0.22, 3100, 1200, [0.5, 0.15], 0.002, 0.07)
    flaps = band_source(33, 900, 900)
    sounds["bat_flutter"] = render(0.32, lambda t: flaps() * max(0.0, math.sin(math.tau * 18 * t)) ** 3
                                   * min(1.0, (0.32 - t) / 0.1))
    sounds["brute_roar"] = growl(0.9, 72, 60, 34, formant=500, rough=34, rasp=0.35, attack=0.08, release=0.3)
    sounds["heavy_slam"] = mix(glide(0.5, 75, 32, [1.0, 0.45], 0.001, 0.14), whoosh(0.3, 36, 0.92, 0.002, 0.08),
                               whoosh(0.05, 35, 0.2, 0.0005, 0.01))
    sounds["brute_death"] = mix(growl(1.0, 95, 42, 37, formant=450, rough=26, rasp=0.3, attack=0.03, release=0.5),
                                at(0.55, glide(0.4, 70, 35, [0.8, 0.3], 0.001, 0.12)))
    sounds["brute_hurt"] = growl(0.25, 125, 100, 38, formant=550, rough=30, rasp=0.3, attack=0.01, release=0.12)
    cackle = [0.0]
    for index in range(4):
        start = 680 + index * 40
        cackle = mix(cackle, at(index * 0.095, growl(0.07, start, start * 0.9, 40 + index, formant=1500, rough=0.0,
                                                      rasp=0.2, attack=0.005, release=0.03)))
    sounds["imp_cackle"] = cackle
    # Fire thrown: a rising rush with crackles riding on it.
    rush = band_source(43, 1200, 1500)
    sounds["firebolt"] = mix(render(0.38, lambda t: rush() * 0.8 * envelope(t, 0.04, 0.12)), crackles(0.38, 41, 0.006, 0.15))
    sounds["imp_pop"] = mix(glide(0.09, 900, 200, [0.6, 0.2], 0.001, 0.03), whoosh(0.1, 44, 0.5, 0.001, 0.025),
                            at(0.05, crackles(0.25, 45, 0.004, 0.08)))
    # A slime: wet, bubbling, and springy.
    bubbles = random.Random(51)
    bubble_noise = noise_source(52, 0.95)
    gurgle = []
    pitch = 250.0
    phase = 0.0
    for i in range(int(0.5 * RATE)):
        t = i / RATE
        if i % 1100 == 0:
            pitch = bubbles.uniform(180, 420)
        phase += pitch * (1 + 0.6 * ((i % 1100) / 1100)) / RATE
        gurgle.append((0.5 * math.sin(math.tau * phase) * math.exp(-(i % 1100) / 400) + bubble_noise() * 0.6)
                      * min(1.0, t / 0.05) * min(1.0, (0.5 - t) / 0.1))
    sounds["slime_gurgle"] = gurgle
    sounds["slime_hop"] = mix(glide(0.14, 170, 430, [0.7, 0.2], 0.004, 0.05, vibrato=0.08, rate=30.0),
                              whoosh(0.08, 53, 0.92, 0.002, 0.02))
    sounds["slime_squish"] = mix(glide(0.16, 320, 120, [0.7, 0.25], 0.002, 0.05, vibrato=0.1, rate=25.0),
                                 whoosh(0.14, 54, 0.95, 0.002, 0.04))
    splat = mix(glide(0.3, 280, 90, [0.8, 0.3], 0.002, 0.09, vibrato=0.12, rate=22.0), whoosh(0.3, 55, 0.95, 0.002, 0.08))
    for index in range(4):
        splat = mix(splat, at(0.12 + index * 0.06, glide(0.05, 500 + index * 150, 900 + index * 200, [0.3], 0.002, 0.015)))
    sounds["slime_splat"] = splat
    sounds["wolf_snarl"] = growl(0.5, 165, 150, 61, formant=900, rough=45, rasp=0.45, attack=0.03, release=0.15)
    sounds["wolf_yelp"] = mix(glide(0.1, 700, 1150, [0.6, 0.3, 0.1], 0.004, 0.08),
                              at(0.09, glide(0.18, 1150, 480, [0.6, 0.3, 0.1], 0.001, 0.06)))
    sounds["wolf_bite"] = mix(band_burst(0.04, 62, 3000, 2000, 0.0005, 0.008),
                              at(0.045, band_burst(0.05, 63, 2400, 2000, 0.0005, 0.01)),
                              glide(0.1, 240, 140, [0.4], 0.001, 0.03))
    # A totem: stone, humming as it gathers a volley and knocking as it
    # looses it.
    hum_phase = [0.0]

    def hum(t: float) -> float:
        hum_phase[0] += (55 + 25 * t) / RATE
        tremolo = 0.6 + 0.4 * math.sin(math.tau * (4 + 16 * t) * t)
        body = sum(a * math.sin(math.tau * n * hum_phase[0]) for n, a in ((1, 0.8), (2, 0.5), (3, 0.35), (5, 0.15)))
        return body * tremolo * min(1.0, t / 0.08) * min(1.0, (0.6 - t) / 0.06)

    sounds["totem_hum"] = render(0.6, hum)
    volley = [0.0]
    for index in range(3):
        volley = mix(volley, at(index * 0.045, mix(tone(0.12, [(250 + index * 30, 0.6), (610, 0.2)], 0.001, 0.03),
                                                   whoosh(0.03, 70 + index, 0.3, 0.0005, 0.006))))
    sounds["totem_volley"] = volley
    rubble = random.Random(71)
    crumble = whoosh(0.7, 72, 0.97, 0.01, 0.25)
    for index in range(9):
        crumble = mix(crumble, at(index * 0.05 + rubble.uniform(0.0, 0.04),
                                  mix(tone(0.08, [(rubble.uniform(150, 420), 0.5)], 0.001, 0.02),
                                      whoosh(0.05, 73 + index, 0.35, 0.0005, 0.01))))
    sounds["stone_crumble"] = crumble
    sounds["stone_hit"] = mix(tone(0.16, [(410, 0.6), (960, 0.35), (1730, 0.15)], 0.001, 0.035),
                              band_burst(0.08, 84, 2500, 2500, 0.0005, 0.015))
    # A shaman: a two-voiced chant under a rising shimmer.
    chant = mix(glide(0.8, 220, 230, [0.5, 0.3, 0.35, 0.15, 0.1], 0.08, 0.35, vibrato=0.012, rate=6.0),
                glide(0.8, 330, 345, [0.4, 0.25, 0.2, 0.1], 0.1, 0.35, vibrato=0.012, rate=5.5))
    for index, freq in enumerate((1320, 1760, 2217, 2637)):
        chant = mix(chant, at(0.2 + index * 0.1, tone(0.3, [(freq, 0.12)], 0.02, 0.1)))
    sounds["shaman_cast"] = chant
    sounds["shaman_death"] = growl(0.7, 430, 170, 81, formant=900, rough=7, rasp=0.15, attack=0.02, release=0.3)
    sounds["warlord_roar"] = mix(growl(1.3, 56, 47, 91, formant=450, rough=30, rasp=0.4, attack=0.12, release=0.4),
                                 glide(1.2, 41, 38, [0.6], 0.15, 0.5))
    death_rumble = noise_source(93, 0.985)
    sounds["warlord_death"] = mix(growl(1.6, 72, 30, 92, formant=420, rough=24, rasp=0.35, attack=0.03, release=0.8),
                                  render(1.6, lambda t: death_rumble() * 2.5 * math.exp(-t / 0.6)))
    # A straw target: a knock on the stake and the straw bursting.
    sounds["target_break"] = mix(tone(0.12, [(350, 0.6), (720, 0.2)], 0.001, 0.03), whoosh(0.2, 94, 0.5, 0.001, 0.05),
                                 crackles(0.25, 95, 0.02, 0.07))

    # ---- The interface: a soft tick to move, a rising pair to pick, a
    # falling pair to go back, and a bright chord when a mission unlocks ----
    sounds["ui_move"] = tone(0.06, [(1400, 0.5), (2800, 0.15)], 0.001, 0.015)
    sounds["ui_confirm"] = mix(tone(0.12, [(784, 0.5)], 0.002, 0.04), at(0.05, tone(0.16, [(1175, 0.5)], 0.002, 0.05)))
    sounds["ui_back"] = mix(tone(0.12, [(988, 0.45)], 0.002, 0.04), at(0.05, tone(0.16, [(659, 0.45)], 0.002, 0.05)))
    chord = [0.0]
    for index, freq in enumerate((523, 659, 784, 1047, 1319)):
        chord = mix(chord, at(index * 0.07, tone(0.9, [(freq, 0.4), (freq * 2, 0.1)], 0.004, 0.3)))
    sounds["unlock"] = chord
    return sounds


def measure(folder: pathlib.Path) -> None:
    for path in sorted(folder.glob("*.wav")):
        samples, rate = read(path)
        peak = max(1e-9, max(abs(s) for s in samples))
        print(f"{path.name:24s} {loudness(samples, rate):6.1f} LUFS over the loudest 100 ms, "
              f"peak {20 * math.log10(peak):5.1f} dBFS")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parents[1] / "assets")
    parser.add_argument("--measure", type=pathlib.Path, metavar="DIR", help="print every .wav file's level and stop")
    parser.add_argument("--force", action="store_true", help="write over sounds that were replaced by hand too")
    args = parser.parse_args()
    if args.measure:
        measure(args.measure)
        return 0

    folder = args.out / "sfx"
    folder.mkdir(parents=True, exist_ok=True)
    held = []
    kept = []
    known = written_before(folder)
    sounds = effects()
    for name, samples in sounds.items():
        out, level = leveled(samples)
        if not keep_or_write(folder, f"{name}.wav", encode(out), known, args.force):
            kept.append(f"{name}.wav")
        elif level < TARGET_LUFS - 0.5:
            held.append(f"{name} {level:.1f}")
    remember(folder, known)
    print(f"wrote {len(sounds) - len(kept)} placeholder sounds to {folder} at {TARGET_LUFS:g} LUFS")
    if kept:
        print("kept, since they were replaced by hand (--force writes over them): " + ", ".join(kept))
    if held:
        print("held under that by the peak ceiling: " + ", ".join(held))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
