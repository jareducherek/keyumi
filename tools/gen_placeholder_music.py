"""Synthesize placeholder music for the client: chiptune loops and stingers.

    python tools/gen_placeholder_music.py [--out assets] [--only NAME ...]

This is placeholder music, made by this script and meant to be replaced: three
loops (the menus, a match, and a boss fight) and five short stingers (the
count-in, a round won, a match won, a stage cleared, and a defeat), written
out note by note below for two pulse channels, a triangle, and noise, the way
an old console would play them. It exists so the music, its crossfades, and
the ducking under big moments can be worked out before any real music does.
Standard library only, so it runs anywhere the game builds.

A loop is rendered with the notes that ring past its end wrapped round to its
start, and its echo and filter run round it until they settle, so it repeats
without a seam. Loops are leveled to -20 LUFS over their whole length and
stingers to -16 LUFS over their loudest 400 ms, a rough K-weighted measure
of loudness, so a stinger stands out over the music it ducks. Every file is
mono, 22050 Hz, 16-bit WAV, written to music/ under the assets, where
assets/sounds.toml names it; a file that is missing is simply silent.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import math
import pathlib
import struct
import wave

RATE = 22050
LOOP_LUFS = -20.0
LOOP_CEILING = 10 ** (-3.0 / 20)
STINGER_LUFS = -16.0
STINGER_CEILING = 10 ** (-1.0 / 20)


# ---- Measuring (as in gen_placeholder_sfx.py) ----------------------------------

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


def k_weighted(samples: list[float]) -> list[float]:
    """ITU-R BS.1770's pre-filter, a high shelf then a high pass."""
    k = math.tan(math.pi * 1681.974450955533 / RATE)
    q = 0.7071752369554196
    vh = 10 ** (3.999843853973347 / 20)
    vb = vh ** 0.4996667741545416
    a0 = 1 + k / q + k * k
    shelf = biquad(samples, ((vh + vb * k / q + k * k) / a0, 2 * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0),
                   (2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0))
    k = math.tan(math.pi * 38.13547087602444 / RATE)
    q = 0.5003270373238773
    a0 = 1 + k / q + k * k
    return biquad(shelf, (1.0, -2.0, 1.0), (2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0))


def loudness(samples: list[float], window: float | None) -> float:
    """LUFS-like level of the loudest `window` seconds, or of the whole when `window` is None."""
    squares = [s * s for s in k_weighted(samples)]
    span = len(squares) if window is None else max(1, min(len(squares), int(window * RATE)))
    total = sum(squares[:span])
    best = total
    for i in range(span, len(squares)):
        total += squares[i] - squares[i - span]
        best = max(best, total)
    return -0.691 + 10 * math.log10(max(best / span, 1e-12))


def encode(samples: list[float], target: float, ceiling: float, window: float | None) -> tuple[bytes, float]:
    """The samples as a mono 16-bit WAV, leveled to `target` or as near as `ceiling` allows, and the level reached."""
    peak = max(1e-9, max(abs(s) for s in samples))
    level = loudness(samples, window)
    scale = min(10 ** ((target - level) / 20), ceiling / peak)
    buffer = io.BytesIO()
    with wave.open(buffer, "wb") as handle:
        handle.setnchannels(1)
        handle.setsampwidth(2)
        handle.setframerate(RATE)
        handle.writeframes(b"".join(struct.pack("<h", int(round(max(-1.0, min(1.0, s * scale)) * 32767)))
                                    for s in samples))
    return buffer.getvalue(), level + 20 * math.log10(scale)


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


# ---- Notes ------------------------------------------------------------------------

STEPS = {"c": 0, "d": 2, "e": 4, "f": 5, "g": 7, "a": 9, "b": 11}
QUALITIES = {"": (0, 4, 7), "m": (0, 3, 7), "7": (0, 4, 7, 10), "dim": (0, 3, 6)}


def midi(name: str) -> int:
    """'c4' is middle C, 60; 'f#3' and 'bb2' as written."""
    shift = 0
    rest = name[1:]
    while rest and rest[0] in "#b" and not rest[0].isdigit():
        shift += 1 if rest[0] == "#" else -1
        rest = rest[1:]
    return 12 * (int(rest) + 1) + STEPS[name[0]] + shift


def hz(note: int) -> float:
    return 440.0 * 2 ** ((note - 69) / 12)


def chord(name: str, octave: int) -> list[int]:
    """The notes of 'Am', 'Bb', 'E7', or 'F#dim', rooted in `octave`."""
    root = name[0].lower()
    rest = name[1:]
    shift = 0
    while rest[:1] in ("#", "b") and rest[:1] != "":
        shift += 1 if rest[0] == "#" else -1
        rest = rest[1:]
    base = 12 * (octave + 1) + STEPS[root] + shift
    return [base + step for step in QUALITIES[rest]]


def melody(bars: list[str]) -> list[tuple[float, float, int | None]]:
    """Bars of 'a4:1 c5:.5 r:.5 ...', four beats each, as (beat, beats, note or None for a rest)."""
    notes = []
    for index, bar in enumerate(bars):
        beat = index * 4.0
        for token in bar.split():
            name, length = token.split(":")
            notes.append((beat, float(length), None if name == "r" else midi(name)))
            beat += float(length)
        if abs(beat - (index + 1) * 4.0) > 1e-6:
            raise ValueError(f"bar {index + 1} has {beat - index * 4.0:g} beats: {bar}")
    return notes


# ---- Voices -------------------------------------------------------------------------

def blep(t: float, dt: float) -> float:
    """PolyBLEP: the correction that takes the alias out of a step in a pulse wave."""
    if t < dt:
        x = t / dt
        return x + x - x * x - 1.0
    if t > 1.0 - dt:
        x = (t - 1.0) / dt
        return x * x + x + x + 1.0
    return 0.0


def shaped(gate: int, total: int, attack: float, decay: float, sustain: float, release: float):
    """A note's level, sample by sample: attack, fall to sustain, hold to the gate, then release."""
    def level_at(i: int) -> float:
        t = i / RATE
        if t < attack:
            return t / attack
        return sustain + (1.0 - sustain) * math.exp(-(t - attack) / decay)

    held = level_at(max(gate - 1, 0))
    fade = max(1, total - gate)
    return [level_at(i) if i < gate else held * (1.0 - (i - gate) / fade) for i in range(total)]


def pulse(note: int, seconds: float, duty: float = 0.25, volume: float = 1.0, vibrato: float = 0.0,
          attack: float = 0.004, decay: float = 0.15, sustain: float = 0.55, release: float = 0.05) -> list[float]:
    gate = int(seconds * RATE)
    total = gate + int(release * RATE)
    levels = shaped(gate, total, attack, decay, sustain, release)
    freq = hz(note)
    offset = 2.0 * duty - 1.0
    out = []
    phase = 0.0
    for i in range(total):
        t = i / RATE
        f = freq * (1.0 + vibrato * math.sin(math.tau * 5.5 * (t - 0.15))) if vibrato and t > 0.15 else freq
        dt = f / RATE
        value = (1.0 if phase < duty else -1.0) + blep(phase, dt) - blep((phase - duty) % 1.0, dt) - offset
        out.append(value * levels[i] * volume)
        phase += dt
        if phase >= 1.0:
            phase -= 1.0
    return out


def triangle(note: int, seconds: float, volume: float = 1.0, attack: float = 0.003, decay: float = 0.25,
             sustain: float = 0.8, release: float = 0.03) -> list[float]:
    gate = int(seconds * RATE)
    total = gate + int(release * RATE)
    levels = shaped(gate, total, attack, decay, sustain, release)
    dt = hz(note) / RATE
    out = []
    phase = 0.25
    for i in range(total):
        out.append((4.0 * abs(phase - 0.5) - 1.0) * levels[i] * volume)
        phase += dt
        if phase >= 1.0:
            phase -= 1.0
    return out


def lfsr_noise(seconds: float, clock: float, decay: float, volume: float, short: bool = False,
               bright: bool = False) -> list[float]:
    """The console's noise channel: a 15-bit shift register clocked at `clock` Hz, dying away."""
    register = 1
    count = 0.0
    low = 0.0
    out = []
    for i in range(int(seconds * RATE)):
        count += clock / RATE
        while count >= 1.0:
            count -= 1.0
            bit = (register ^ (register >> (6 if short else 1))) & 1
            register = (register >> 1) | (bit << 14)
        value = 1.0 if register & 1 else -1.0
        if bright:
            low += (value - low) * 0.35
            value -= low
        out.append(value * volume * math.exp(-(i / RATE) / decay))
    return out


def kick(volume: float) -> list[float]:
    out = []
    phase = 0.0
    for i in range(int(0.22 * RATE)):
        t = i / RATE
        phase += (48 + 110 * math.exp(-t / 0.025)) / RATE
        out.append(math.sin(math.tau * phase) * math.exp(-t / 0.09) * volume)
    return out


def snare(volume: float) -> list[float]:
    body = triangle(midi("g3"), 0.05, volume * 0.6, decay=0.03, sustain=0.0, release=0.02)
    hiss = lfsr_noise(0.16, 9000, 0.06, volume * 0.55)
    return [a + (body[i] if i < len(body) else 0.0) for i, a in enumerate(hiss)]


def hat(volume: float, open_hat: bool = False) -> list[float]:
    return lfsr_noise(0.3 if open_hat else 0.06, RATE, 0.12 if open_hat else 0.018, volume, bright=True)


def crash(volume: float) -> list[float]:
    return lfsr_noise(1.0, RATE, 0.35, volume, bright=True)


# ---- A piece of music ----------------------------------------------------------------

class Piece:
    """Buses of samples at a tempo: a loop wraps whatever runs past its end to its start."""

    def __init__(self, bpm: float, bars: float, loop: bool, tail: float = 1.5):
        self.beat = 60.0 / bpm
        self.loop = loop
        self.length = int(round(bars * 4 * self.beat * RATE))
        size = self.length if loop else self.length + int(tail * RATE)
        self.dry = [0.0] * size
        self.echoed = [0.0] * size

    def seconds(self, beats: float) -> float:
        return beats * self.beat

    def put(self, beat: float, samples: list[float], echo: bool = False) -> None:
        bus = self.echoed if echo else self.dry
        size = len(bus)
        start = int(round(beat * self.beat * RATE))
        if self.loop:
            for i, s in enumerate(samples):
                bus[(start + i) % size] += s
        else:
            for i, s in enumerate(samples[:max(0, size - start)]):
                bus[start + i] += s

    def line(self, notes: list[tuple[float, float, int | None]], voice, echo: bool = False, gate: float = 0.92,
             offset: float = 0.0) -> None:
        """Plays notes from melody() on `voice(note, seconds)`."""
        for beat, beats, note in notes:
            if note is not None:
                self.put(offset + beat, voice(note, self.seconds(beats) * gate), echo)

    def mixdown(self, echo_beats: float, feedback: float, wet: float, cutoff: float) -> list[float]:
        """Echo on the echoed bus, the two summed, and a gentle low-pass over the lot."""
        delay = int(echo_beats * self.beat * RATE)
        size = len(self.dry)
        echoed = self.echoed[:]
        laps = 4 if self.loop else 1
        for _ in range(laps):
            for i in range(size):
                if self.loop or i >= delay:
                    echoed[i] = self.echoed[i] + feedback * echoed[(i - delay) % size]
        mixed = [d + e + wet * (x - e) for d, e, x in zip(self.dry, self.echoed, echoed)]
        alpha = 1.0 - math.exp(-math.tau * cutoff / RATE)
        state = 0.0
        out = mixed[:]
        for _ in range(2 if self.loop else 1):
            for i in range(size):
                state += (mixed[i] - state) * alpha
                out[i] = state
        return out


def drums(piece: Piece, bars: range, pattern: dict[str, list[float]], volume: float = 1.0,
          fill_every: int = 0) -> None:
    """A bar's pattern (beats for kick, snare, hat, open) over `bars`; a fill closes every `fill_every`th."""
    for bar in bars:
        base = bar * 4.0
        fill = fill_every and (bar + 1) % fill_every == 0
        for beat in pattern.get("kick", []):
            piece.put(base + beat, kick(0.7 * volume))
        for beat in pattern.get("snare", []):
            if not (fill and beat >= 3.0):
                piece.put(base + beat, snare(0.42 * volume))
        for beat in pattern.get("hat", []):
            piece.put(base + beat, hat((0.16 if beat % 1.0 else 0.11) * volume))
        for beat in pattern.get("open", []):
            piece.put(base + beat, hat(0.12 * volume, open_hat=True))
        if fill:
            for step, beat in enumerate((3.0, 3.25, 3.5, 3.75)):
                piece.put(base + beat, snare((0.35 + 0.08 * step) * volume))


def arpeggio(piece: Piece, chords: list[str], bars: range, step: float, order: list[int], octave: int,
             voice) -> None:
    """Each bar's chord broken into notes `step` beats apart, in `order` (indices past the chord go up an octave)."""
    for bar in bars:
        notes = chord(chords[bar], octave)
        count = int(round(4.0 / step))
        for index in range(count):
            pick = order[index % len(order)]
            note = notes[pick % len(notes)] + 12 * (pick // len(notes))
            piece.put(bar * 4.0 + index * step, voice(note, piece.seconds(step) * 0.8))


def bass(piece: Piece, chords: list[str], bars: range, rhythm: list[tuple[float, float, int]], low: int,
         volume: float) -> None:
    """Each bar's root, kept within an octave above `low`, played to `rhythm`: (beat, beats, semitones up)."""
    for bar in bars:
        root = chord(chords[bar], 0)[0]
        while root < low:
            root += 12
        for beat, beats, step in rhythm:
            piece.put(bar * 4.0 + beat, triangle(root + step, piece.seconds(beats) * 0.9, volume))


def harmony(notes: list[tuple[float, float, int | None]], key: list[int]) -> list[tuple[float, float, int | None]]:
    """The line two steps down the key's scale (pitch classes), a third below, for a second voice."""
    out = []
    for beat, beats, note in notes:
        below = note
        steps = 0
        while below is not None and steps < 2:
            below -= 1
            steps += below % 12 in key
        out.append((beat, beats, below))
    return out


def scale(*names: str) -> list[int]:
    return [STEPS[n[0]] + (1 if n.endswith("#") else -1 if n.endswith("b") and len(n) > 1 else 0) for n in names]


# ---- The loops ------------------------------------------------------------------------

def menu_theme() -> list[float]:
    """The long road: unhurried, in A minor, an arpeggio under a soft square lead."""
    chords = ["Am", "F", "C", "G", "Am", "F", "G", "E", "F", "G", "C", "Am", "Dm", "F", "E", "E"]
    piece = Piece(100, len(chords), loop=True)
    lead = melody([
        "a4:1 c5:1 e5:1.5 d5:.5", "c5:2 a4:1 c5:1", "g4:1 c5:1 e5:1 g5:1", "f5:1.5 e5:.5 d5:2",
        "e5:1 a5:1 g5:1 e5:1", "f5:1.5 e5:.5 c5:1 a4:1", "b4:1 d5:1 g5:1 f5:1", "e5:3 g#4:1",
        "a4:1 c5:1 f5:2", "g5:1.5 f5:.5 e5:1 d5:1", "e5:1 g5:1 c6:2", "b5:1 a5:1 e5:2",
        "f5:1 e5:1 d5:1 a4:1", "c5:1 d5:1 f5:1 a5:1", "g#5:1.5 f5:.5 e5:1 d5:1", "e5:2 d5:1 b4:1",
    ])
    piece.line(lead, lambda n, s: pulse(n, s, duty=0.5, volume=0.26, vibrato=0.004, decay=0.25, sustain=0.6,
                                        release=0.08), echo=True)
    arpeggio(piece, chords, range(16), 0.5, [0, 1, 2, 3, 2, 1, 2, 1], 4,
             lambda n, s: pulse(n, s, duty=0.125, volume=0.09, decay=0.08, sustain=0.3))
    bass(piece, chords, range(16), [(0, 2, 0), (2, 1.5, 7), (3.5, 0.5, 12)], midi("e2"), 0.42)
    drums(piece, range(16), {"kick": [0, 2.5], "snare": [2], "hat": [0.5, 1.5, 2.5, 3.5]}, volume=0.55, fill_every=8)
    return piece.mixdown(echo_beats=0.75, feedback=0.3, wet=0.5, cutoff=6000)


def match_theme() -> list[float]:
    """A match: driving, in D minor, with stabs, then arpeggios, then the tune again in harmony."""
    section_a = ["Dm", "Bb", "C", "Dm", "Dm", "Bb", "C", "A"]
    section_b = ["Gm", "Dm", "Bb", "F", "Gm", "Dm", "A", "A"]
    chords = section_a + section_b + section_a
    piece = Piece(140, len(chords), loop=True)
    tune_a = [
        "d5:.5 f5:.5 a5:1 g5:.5 f5:.5 e5:.5 f5:.5", "f5:1 d5:1 bb4:1 d5:1", "e5:.5 g5:.5 c6:1 bb5:.5 a5:.5 g5:1",
        "a5:3 r:1", "d5:.5 f5:.5 a5:1 g5:.5 f5:.5 e5:.5 f5:.5", "g5:1 f5:1 d5:1 bb4:1", "c5:1 e5:1 g5:1 bb5:1",
        "a5:1.5 g5:.5 e5:1 c#5:1",
    ]
    tune_b = [
        "bb5:1.5 a5:.5 g5:1 d5:1", "f5:1.5 e5:.5 d5:2", "d5:.5 f5:.5 bb5:1 a5:.5 g5:.5 f5:1", "a5:1.5 g5:.5 f5:1 c5:1",
        "d5:1 g5:1 bb5:1 d6:1", "c6:1 a5:1 f5:1 d5:1", "e5:1 g5:.5 f5:.5 e5:1 c#5:1", "e5:2 a4:1 c#5:1",
    ]
    lead = melody(tune_a + tune_b + tune_a)
    piece.line(lead, lambda n, s: pulse(n, s, duty=0.25, volume=0.22, vibrato=0.005, decay=0.18, sustain=0.55),
               echo=True)
    second = harmony(melody(tune_a), scale("d", "e", "f", "g", "a", "bb", "c"))
    piece.line(second, lambda n, s: pulse(n, s, duty=0.5, volume=0.12, decay=0.18, sustain=0.5), offset=64.0)
    # Off-beat stabs under the first tune, arpeggios under the rest.
    for bar in range(8):
        for beat in (0.5, 1.5, 2.5, 3.5):
            for note in chord(chords[bar], 4):
                piece.put(bar * 4.0 + beat, pulse(note, piece.seconds(0.2), duty=0.25, volume=0.05, decay=0.05,
                                                  sustain=0.2))
    arpeggio(piece, chords, range(8, 24), 0.25, [0, 1, 2, 3, 2, 1, 0, 1], 4,
             lambda n, s: pulse(n, s, duty=0.125, volume=0.065, decay=0.05, sustain=0.25))
    bass(piece, chords, range(24), [(i * 0.5, 0.5, 12 if i in (2, 6) else 0) for i in range(8)], midi("a1"), 0.45)
    drums(piece, range(24), {"kick": [0, 1.5, 2], "snare": [1, 3], "hat": [i * 0.5 for i in range(8)]},
          fill_every=8)
    for bar in (0, 8, 16):
        piece.put(bar * 4.0, crash(0.12))
    return piece.mixdown(echo_beats=0.75, feedback=0.25, wet=0.4, cutoff=7000)


def boss_theme() -> list[float]:
    """A boss: E minor leaning on F, a crawling ostinato bass, and a breakdown that tightens."""
    section_a = ["Em", "Em", "C", "B", "Em", "Em", "F", "B"]
    section_b = ["Am", "Em", "C", "B", "Am", "C", "F", "B"]
    chords = section_a + section_b + section_a
    piece = Piece(150, len(chords), loop=True)
    tune = melody([
        "e5:2 f5:1 e5:1", "g5:1.5 f#5:.5 e5:1 b4:1", "c5:2 e5:1 g5:1", "f#5:3 d#5:1",
        "e5:1 b5:1 a5:.5 g5:.5 f#5:1", "g5:1 e5:1 b4:2", "a5:1 f5:1 c5:1 f5:1", "d#5:2 f#5:1 b5:1",
        "c6:2 b5:1 a5:1", "g5:2 f#5:1 e5:1", "e5:1 g5:1 c6:1 b5:1", "a5:1 f#5:1 d#5:2",
        "a5:1.5 b5:.5 c6:1 a5:1", "g5:1.5 a5:.5 g5:1 e5:1", "f5:2 a5:1 c6:1", "b5:2 a5:.5 f#5:.5 d#5:1",
    ])
    piece.line(tune, lambda n, s: pulse(n, s, duty=0.25, volume=0.22, vibrato=0.006, decay=0.2, sustain=0.6),
               echo=True)
    # The breakdown: no tune, a sixteenth-note pulse on the root, accented in threes.
    for bar in range(16, 24):
        root = chord(chords[bar], 5)[0]
        for index in range(16):
            accent = index in (0, 3, 6, 8, 11, 14)
            piece.put(bar * 4.0 + index * 0.25,
                      pulse(root, piece.seconds(0.18), duty=0.25, volume=0.15 if accent else 0.06, decay=0.04,
                            sustain=0.3))
    arpeggio(piece, chords, range(8, 24), 0.25, [0, 2, 1, 2, 3, 2, 1, 2], 4,
             lambda n, s: pulse(n, s, duty=0.125, volume=0.06, decay=0.05, sustain=0.25))
    crawl = [(0, 0.5, 0), (0.5, 0.5, 0), (1, 0.5, 12), (1.5, 0.5, 0), (2, 0.5, 1), (2.5, 0.5, 0), (3, 0.5, 3),
             (3.5, 0.5, 1)]
    bass(piece, chords, range(24), crawl, midi("e1") + 12, 0.45)
    drums(piece, range(24), {"kick": [0, 1, 2, 3], "snare": [1, 3], "hat": [i * 0.25 for i in range(16)]},
          volume=0.9, fill_every=8)
    for bar in (0, 8, 16):
        piece.put(bar * 4.0, crash(0.14))
    return piece.mixdown(echo_beats=0.5, feedback=0.3, wet=0.4, cutoff=7000)


# ---- The stingers ----------------------------------------------------------------------

def countdown() -> list[float]:
    """Three ticks a third of a second apart, matching the count on screen, and a chord as the fight starts."""
    piece = Piece(180, 1, loop=False, tail=1.2)
    for beat in range(3):
        piece.put(beat, pulse(midi("a4"), 0.1, duty=0.5, volume=0.35, decay=0.05, sustain=0.4))
        piece.put(beat, triangle(midi("a3"), 0.1, 0.4))
    for note in (midi("a5"), midi("e5"), midi("c#5")):
        piece.put(3, pulse(note, 0.45, duty=0.25, volume=0.18, vibrato=0.004, decay=0.2, sustain=0.5, release=0.25))
    piece.put(3, triangle(midi("a2"), 0.45, 0.5, release=0.2))
    piece.put(3, crash(0.15))
    piece.put(3, kick(0.8))
    return piece.mixdown(echo_beats=0.5, feedback=0.25, wet=0.4, cutoff=7000)


def round_won() -> list[float]:
    piece = Piece(150, 2, loop=False, tail=1.0)
    for index, name in enumerate(("c5", "e5", "g5", "c6")):
        piece.put(index * 0.25, pulse(midi(name), 0.1, duty=0.25, volume=0.25, decay=0.05, sustain=0.5))
    piece.put(1, pulse(midi("c6"), 0.6, duty=0.25, volume=0.22, vibrato=0.005, decay=0.2, sustain=0.6, release=0.2))
    piece.put(1, pulse(midi("g5"), 0.6, duty=0.5, volume=0.14, decay=0.2, sustain=0.6, release=0.2))
    piece.put(1, triangle(midi("c3"), 0.6, 0.5, release=0.15))
    piece.put(1, kick(0.8))
    piece.put(1, crash(0.12))
    return piece.mixdown(echo_beats=0.5, feedback=0.25, wet=0.4, cutoff=7000)


def match_won() -> list[float]:
    """A fanfare: three pickups, the tonic, and a climb to the top."""
    piece = Piece(140, 2.5, loop=False, tail=1.5)
    third = 1.0 / 3.0
    tune = [(0.0, third, "g4"), (third, third, "g4"), (2 * third, third, "g4"), (1.0, 1.0, "c5"), (2.0, 0.5, "g4"),
            (2.5, 0.5, "c5"), (3.0, 1.0, "e5"), (4.0, 0.5, "d5"), (4.5, 0.5, "e5"), (5.0, 2.5, "g5")]
    parts = [(beat, beats, midi(name)) for beat, beats, name in tune]
    piece.line(parts, lambda n, s: pulse(n, s, duty=0.25, volume=0.24, vibrato=0.005, decay=0.25, sustain=0.65,
                                         release=0.3), echo=True)
    piece.line(harmony(parts, scale("c", "d", "e", "f", "g", "a", "b")),
               lambda n, s: pulse(n, s, duty=0.5, volume=0.13, decay=0.25, sustain=0.6, release=0.3))
    for beat, beats, name in ((1.0, 1.0, "c3"), (2.0, 1.0, "g2"), (3.0, 1.0, "c3"), (4.0, 1.0, "g2"),
                              (5.0, 2.5, "c3")):
        piece.put(beat, triangle(midi(name), piece.seconds(beats) * 0.95, 0.5, release=0.2))
    for beat in (0.0, third, 2 * third):
        piece.put(beat, snare(0.35))
    for beat in (1.0, 3.0, 5.0):
        piece.put(beat, kick(0.8))
    piece.put(5.0, crash(0.16))
    return piece.mixdown(echo_beats=0.5, feedback=0.25, wet=0.4, cutoff=7000)


def stage_cleared() -> list[float]:
    """A quick bright run up the scale to a ringing high note."""
    piece = Piece(160, 1.5, loop=False, tail=1.2)
    for index, name in enumerate(("c5", "d5", "e5", "g5", "a5", "c6")):
        piece.put(index * 0.25, pulse(midi(name), 0.08, duty=0.125, volume=0.22, decay=0.05, sustain=0.5))
    piece.put(1.5, pulse(midi("e6"), 0.5, duty=0.25, volume=0.18, vibrato=0.006, decay=0.2, sustain=0.5, release=0.3),
              echo=True)
    piece.put(1.5, pulse(midi("c6"), 0.5, duty=0.5, volume=0.12, decay=0.2, sustain=0.5, release=0.3))
    piece.put(1.5, triangle(midi("c4"), 0.4, 0.4, release=0.15))
    piece.put(1.5, hat(0.12, open_hat=True))
    return piece.mixdown(echo_beats=0.5, feedback=0.35, wet=0.5, cutoff=7000)


def defeat() -> list[float]:
    """Down a minor scale, slowly, to a low note that wavers."""
    piece = Piece(96, 1.5, loop=False, tail=1.4)
    for beat, beats, name, low in ((0, 1, "a4", "a2"), (1, 1, "g4", "g2"), (2, 1, "f4", "f2"), (3, 3, "e4", "e2")):
        piece.put(beat, pulse(midi(name), piece.seconds(beats) * 0.95, duty=0.5, volume=0.24,
                              vibrato=0.012 if beats > 1 else 0.0, decay=0.3, sustain=0.6, release=0.25), echo=True)
        piece.put(beat, triangle(midi(low), piece.seconds(beats) * 0.95, 0.45, release=0.2))
    piece.put(3, lfsr_noise(0.9, 2500, 0.35, 0.08))
    return piece.mixdown(echo_beats=0.75, feedback=0.3, wet=0.45, cutoff=5000)


LOOPS = {"menu": menu_theme, "match": match_theme, "boss": boss_theme}
STINGERS = {"countdown": countdown, "round_won": round_won, "match_won": match_won, "stage_cleared": stage_cleared,
            "defeat": defeat}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parents[1] / "assets")
    parser.add_argument("--only", nargs="+", choices=[*LOOPS, *STINGERS], help="write only these")
    parser.add_argument("--force", action="store_true", help="write over tracks that were replaced by hand too")
    args = parser.parse_args()

    folder = args.out / "music"
    folder.mkdir(parents=True, exist_ok=True)
    known = written_before(folder)
    for name, make in [*LOOPS.items(), *STINGERS.items()]:
        if args.only and name not in args.only:
            continue
        samples = make()
        looped = name in LOOPS
        if not looped:
            # A stinger ends where its last echo falls 60 dB under its peak.
            floor = max(abs(s) for s in samples) * 0.001
            last = max(i for i, s in enumerate(samples) if abs(s) > floor)
            samples = samples[:last + 1]
        data, level = encode(samples, LOOP_LUFS if looped else STINGER_LUFS,
                             LOOP_CEILING if looped else STINGER_CEILING, None if looped else 0.4)
        if keep_or_write(folder, f"{name}.wav", data, known, args.force):
            print(f"music/{name}.wav: {len(samples) / RATE:.1f} s, {level:.1f} LUFS")
        else:
            print(f"music/{name}.wav: kept, since it was replaced by hand (--force writes over it)")
    remember(folder, known)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
