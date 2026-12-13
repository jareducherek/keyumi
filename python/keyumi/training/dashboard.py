"""Dashboards for a solo run and for the lab, drawn from metrics.jsonl.

    python -m keyumi.training.report dashboard runs/lab/exp-01     # one run
    python -m keyumi.training.report dashboard lab                 # the lab: every experiment

Each writes three files beside the rows they are drawn from:

    summary.json     small and stable (docs/metrics.md): what an agent reads first
    dashboard.md     the headline, the course table, what changed since the last
                     milestone, and how to watch each one, for a terminal
    dashboard.html   one self-contained page for people: inline SVG charts and
                     heatmaps, no scripts or styles from anywhere else, so it
                     opens offline. Its Watch buttons open the client through
                     `lab serve`; opened as a file they show the command to copy.

Training writes a run's dashboard again after every eval and probe.
"""

from __future__ import annotations

import base64
import html
import json
import math
import os
import pathlib
import struct
import zlib
from collections.abc import Sequence

from keyumi import paths
from keyumi.training import metrics, report
from keyumi.training.evolution import steps_label

COLOURS = {"score": "#2b6cb0", "clear": "#2f855a", "speed": "#b7791f", "champion": "#718096"}
STAGE_COLOURS = ("#2b6cb0", "#c05621", "#2f855a", "#6b46c1", "#b83280", "#2c7a7b", "#975a16", "#4a5568")
CAUSE_COLOURS = ("#c53030", "#dd6b20", "#d69e2e", "#38a169", "#319795", "#3182ce", "#5a67d8", "#805ad5", "#d53f8c",
                 "#718096")


# ---- Small pieces --------------------------------------------------------------


def esc(text: object) -> str:
    return html.escape(str(text), quote=True)


def pct(value: float | None, digits: int = 0) -> str:
    return "-" if value is None or not math.isfinite(value) else f"{100 * value:.{digits}f}%"


def num(value: float | None, digits: int = 1) -> str:
    return "-" if value is None or not math.isfinite(value) else f"{value:.{digits}f}"


def signed(value: float | None, digits: int = 1, scale: float = 1.0, unit: str = "") -> str:
    if value is None or not math.isfinite(value):
        return ""
    return f"{value * scale:+.{digits}f}{unit}"


def root_relative(path: pathlib.Path) -> str:
    """``path`` from the checkout's root when it is inside it, as the client and `lab serve` take it."""
    try:
        return path.resolve().relative_to(paths.root().resolve()).as_posix()
    except ValueError:
        return path.resolve().as_posix()


def png(width: int, height: int, rgba: bytes) -> bytes:
    """An RGBA image as a PNG, with nothing beyond the standard library."""
    raw = b"".join(b"\x00" + rgba[y * width * 4:(y + 1) * width * 4] for y in range(height))

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")


def heat_png(cells: Sequence[Sequence[int]], grid: Sequence[int]) -> str:
    """A heatmap's sparse [row, column, samples] cells as a data URI, hotter where it spent longer."""
    width, height = grid
    pixels = bytearray(width * height * 4)
    peak = max((count for _, _, count in cells), default=0)
    for row, column, count in cells:
        at = (row * width + column) * 4
        heat = math.sqrt(count / peak) if peak else 0.0
        pixels[at:at + 4] = bytes((230, int(160 - 120 * heat), 30, int(40 + 200 * heat)))
    return "data:image/png;base64," + base64.b64encode(png(width, height, bytes(pixels))).decode()


# ---- Charts --------------------------------------------------------------------


def x_scale(xs: Sequence[float], left: float, right: float, log: bool):
    xs = [max(x, 1.0) for x in xs] or [1.0]
    low, high = min(xs), max(xs)
    if log:
        low, high = math.log10(low), math.log10(high)
    span = (high - low) or 1.0

    def at(x: float) -> float:
        value = math.log10(max(x, 1.0)) if log else x
        return left + (value - low) / span * (right - left) if high != low else (left + right) / 2

    return at


def line_chart(series: Sequence[tuple[str, str, Sequence[tuple[float, float | None]]]], width: int = 640,
               height: int = 220, y_range: tuple[float, float] | None = None, y_format=lambda v: f"{v:g}",
               lines: Sequence[tuple[float, str, str]] = (), markers: Sequence[tuple[float, str]] = (),
               log: bool = True, title: str = "") -> str:
    """Lines over steps: ``series`` of (label, colour, points), dashed ``lines`` of (y, label, colour), and
    ``markers`` of (step, link) along the bottom, linked."""
    left, right, top, bottom = 48, width - 12, 22, height - 28
    xs = [x for _, _, points in series for x, y in points if y is not None] + [x for x, _ in markers]
    ys = [y for _, _, points in series for _, y in points if y is not None] + [y for y, _, _ in lines]
    if not xs or not ys:
        return f'<svg width="{width}" height="{height}" class="chart"><text x="10" y="40">no data yet</text></svg>'
    low, high = y_range if y_range else (min(ys), max(ys))
    if high == low:
        high = low + 1
    at_x = x_scale(xs, left, right, log)

    def at_y(y: float) -> float:
        return bottom - (y - low) / (high - low) * (bottom - top)

    out = [f'<svg width="{width}" height="{height}" class="chart" role="img">']
    if title:
        out.append(f'<text x="{left}" y="14" class="title">{esc(title)}</text>')
    for tick in range(5):
        y = low + (high - low) * tick / 4
        out.append(f'<line x1="{left}" x2="{right}" y1="{at_y(y):.1f}" y2="{at_y(y):.1f}" class="grid"/>'
                   f'<text x="{left - 6}" y="{at_y(y) + 4:.1f}" class="axis" text-anchor="end">'
                   f"{esc(y_format(y))}</text>")
    shown_at = -math.inf
    for x in sorted(set(xs), reverse=True):
        # From the right, so the latest step is always labelled; one too close to the last is left out.
        if abs(shown_at - at_x(x)) < 30:
            continue
        shown_at = at_x(x)
        out.append(f'<text x="{at_x(x):.1f}" y="{height - 8}" class="axis" text-anchor="middle">{steps_label(int(x))}'
                   "</text>")
    for y, label, colour in lines:
        out.append(f'<line x1="{left}" x2="{right}" y1="{at_y(y):.1f}" y2="{at_y(y):.1f}" stroke="{colour}" '
                   f'stroke-dasharray="5 4"/><text x="{right - 2}" y="{at_y(y) - 4:.1f}" class="axis" '
                   f'text-anchor="end" fill="{colour}">{esc(label)}</text>')
    for x, link in markers:
        out.append(f'<a href="{esc(link)}"><line x1="{at_x(x):.1f}" x2="{at_x(x):.1f}" y1="{top}" y2="{bottom}" '
                   f'class="marker"/><circle cx="{at_x(x):.1f}" cy="{bottom}" r="4" class="marker-dot">'
                   f"<title>milestone {steps_label(int(x))}</title></circle></a>")
    for index, (label, colour, points) in enumerate(series):
        shown = [(x, y) for x, y in points if y is not None]
        if not shown:
            continue
        path = " ".join(f"{'M' if i == 0 else 'L'}{at_x(x):.1f},{at_y(y):.1f}" for i, (x, y) in enumerate(shown))
        out.append(f'<path d="{path}" fill="none" stroke="{colour}" stroke-width="2"/>')
        out += [f'<circle cx="{at_x(x):.1f}" cy="{at_y(y):.1f}" r="2.5" fill="{colour}"><title>{esc(label)} '
                f"{esc(y_format(y))} at {steps_label(int(x))}</title></circle>" for x, y in shown]
        if len(series) > 1:
            spacing = min(90, (right - left - 16) / len(series))
            out.append(f'<text x="{left + 8 + spacing * index:.0f}" y="{top + 12}" fill="{colour}" class="legend">'
                       f"{esc(label)}</text>")
    out.append("</svg>")
    return "".join(out)


def stacked_bars(columns: Sequence[tuple[str, dict[str, int]]], width: int = 420, height: int = 170,
                 title: str = "", colours: dict[str, str] | None = None) -> str:
    """One bar per column, stacked by key, with a legend; for deaths by cause or by stage at each milestone."""
    keys = list(dict.fromkeys(key for _, counts in columns for key in counts))
    if colours:
        keys = [key for key in colours if key in keys]
    colours = colours or {key: CAUSE_COLOURS[i % len(CAUSE_COLOURS)] for i, key in enumerate(keys)}
    peak = max((sum(counts.values()) for _, counts in columns), default=0)
    left, top, bottom = 34, 20, height - 24
    legend_width = 120
    bar = max(6, min(36, (width - left - legend_width - 10) / max(len(columns), 1) - 6))
    out = [f'<svg width="{width}" height="{height}" class="chart" role="img">',
           f'<text x="{left}" y="14" class="title">{esc(title)}</text>']
    if not peak:
        out.append(f'<text x="{left}" y="{height / 2}" class="axis">no deaths</text></svg>')
        return "".join(out)
    out.append(f'<text x="{left - 6}" y="{top + 8}" class="axis" text-anchor="end">{peak}</text>')
    for index, (label, counts) in enumerate(columns):
        x = left + index * (bar + 6)
        y = bottom
        for key in keys:
            count = counts.get(key, 0)
            if not count:
                continue
            tall = count / peak * (bottom - top)
            y -= tall
            out.append(f'<rect x="{x:.1f}" y="{y:.1f}" width="{bar:.1f}" height="{tall:.1f}" fill="{colours[key]}">'
                       f"<title>{esc(label)}: {esc(key)} {count}</title></rect>")
        out.append(f'<text x="{x + bar / 2:.1f}" y="{height - 8}" class="axis" text-anchor="middle">'
                   f"{esc(label)}</text>")
    for index, key in enumerate(keys[:9]):
        y = top + index * 15
        out.append(f'<rect x="{width - legend_width}" y="{y}" width="10" height="10" fill="{colours[key]}"/>'
                   f'<text x="{width - legend_width + 14}" y="{y + 9}" class="axis">{esc(key)}</text>')
    out.append("</svg>")
    return "".join(out)


def map_panel(geometry: dict, heatmap: dict | None, stage: int, width: int = 180, label: str = "") -> str:
    """The level as drawn from its ruleset, with where the bot spent its time in ``stage`` over it."""
    half_w, half_h = geometry["half"]
    height = max(40, round(width * half_h / half_w))

    def px(x: float) -> float:
        return (x + half_w) / (2 * half_w) * width

    def py(y: float) -> float:
        return (half_h - y) / (2 * half_h) * height

    out = [f'<svg width="{width}" height="{height + 16}" class="map" role="img">',
           (f'<rect x="0" y="0" width="{width}" height="{height}" class="arena{" wrap-x" if geometry["wrap_x"] else ""}'
           f'{" wrap-y" if geometry["wrap_y"] else ""}"/>')]
    if heatmap and stage < len(heatmap["stages"]) and heatmap["stages"][stage]:
        out.append(f'<image href="{heat_png(heatmap["stages"][stage], heatmap["grid"])}" x="0" y="0" width="{width}" '
                   f'height="{height}" preserveAspectRatio="none" class="heat"/>')
    for cx, cy, hx, hy in geometry["walls"]:
        out.append(f'<rect x="{px(cx - hx):.1f}" y="{py(cy + hy):.1f}" width="{2 * hx / (2 * half_w) * width:.1f}" '
                   f'height="{2 * hy / (2 * half_h) * height:.1f}" class="wall"/>')
    for cx, cy, half, vertical in geometry["platforms"]:
        if vertical:
            out.append(f'<line x1="{px(cx):.1f}" x2="{px(cx):.1f}" y1="{py(cy + half):.1f}" y2="{py(cy - half):.1f}" '
                       'class="ledge"/>')
        else:
            out.append(f'<line x1="{px(cx - half):.1f}" x2="{px(cx + half):.1f}" y1="{py(cy):.1f}" y2="{py(cy):.1f}" '
                       'class="ledge"/>')
    if label:
        out.append(f'<text x="2" y="{height + 12}" class="axis">{esc(label)}</text>')
    out.append("</svg>")
    return "".join(out)


def geometry_of(course: str) -> dict | None:
    """A course's arena, walls, and ledges, from its ruleset."""
    for each in report.find_content():
        if each.key == course:
            config = each.load(1)
            return {"half": [float(config.arena_half_width), float(config.arena_half_height)],
                    "wrap_x": bool(config.wrap_x), "wrap_y": bool(config.wrap_y),
                    "walls": [list(wall) for wall in config.walls], "platforms": [list(p) for p in config.platforms]}
    return None


def shade(clear: float | None) -> str:
    if clear is None:
        return "background:#f7fafc"
    light = 96 - 62 * clear
    return f"background:hsl(145,55%,{light:.0f}%);color:{'#fff' if light < 60 else '#1a202c'}"


def watch_button(kind: str, path: pathlib.Path, label: str) -> str:
    return (f'<button class="watch" data-kind="{kind}" data-path="{esc(root_relative(path))}" '
            f'onclick="watch(this)">{esc(label)}</button>')


STYLE = """
body{font:14px/1.45 -apple-system,BlinkMacSystemFont,"Segoe UI",sans-serif;color:#1a202c;margin:0;background:#fff}
main{max-width:1180px;margin:0 auto;padding:20px 24px 80px}
h1{font-size:22px;margin:0 0 4px}h2{font-size:17px;margin:28px 0 8px;border-bottom:1px solid #e2e8f0;padding-bottom:4px}
h3{font-size:15px;margin:18px 0 6px}.sub{color:#4a5568;margin:0 0 14px}
.strip{display:flex;gap:14px;flex-wrap:wrap}.big{flex:1;min-width:170px;border:1px solid #e2e8f0;border-radius:8px;
padding:10px 14px}.big .v{font-size:30px;font-weight:600}.big .k{color:#4a5568;font-size:12px;text-transform:uppercase}
.big .d{font-size:12px;color:#4a5568}.up{color:#2f855a}.down{color:#c53030}
table{border-collapse:collapse;font-size:13px}td,th{border:1px solid #e2e8f0;padding:3px 7px;text-align:right}
th{background:#f7fafc}td:first-child,th:first-child{text-align:left}.grid td a{color:inherit;text-decoration:none;
display:block}.chart text,.map text{font-size:11px;fill:#4a5568}.chart .title{font-size:12px;font-weight:600;
fill:#1a202c}.chart .grid{stroke:#edf2f7}.marker{stroke:#a0aec0;stroke-dasharray:2 3}.marker-dot{fill:#a0aec0}
.legend{font-size:12px!important;font-weight:600}.arena{fill:#f7fafc;stroke:#2d3748;stroke-width:2}
.arena.wrap-x,.arena.wrap-y{stroke-dasharray:6 4}.wall{fill:#4a5568}.ledge{stroke:#805ad5;stroke-width:2.5}
.heat{image-rendering:pixelated}.films{display:flex;gap:8px;flex-wrap:wrap;align-items:flex-start}
.flags li{margin:2px 0}details{border:1px solid #e2e8f0;border-radius:8px;padding:6px 12px;margin:10px 0}
summary{cursor:pointer;font-weight:600}.watch{font-size:12px;margin:2px;padding:2px 8px;border:1px solid #cbd5e0;
border-radius:5px;background:#fff;cursor:pointer}.watch:hover{background:#ebf8ff}
#note{position:fixed;bottom:14px;right:14px;max-width:560px;background:#2d3748;color:#fff;padding:8px 12px;
border-radius:6px;font:12px monospace;display:none;white-space:pre-wrap}.row{display:flex;gap:14px;flex-wrap:wrap}
code{background:#f7fafc;padding:1px 4px;border-radius:3px}
"""

SCRIPT = """
function note(text){const n=document.getElementById('note');n.textContent=text;n.style.display='block';
clearTimeout(window._nt);window._nt=setTimeout(()=>n.style.display='none',9000)}
function watch(button){const kind=button.dataset.kind,path=button.dataset.path;
const command='build/keyumi_client --'+kind+' '+path;
if(location.protocol.startsWith('http')){fetch('/watch?'+kind+'='+encodeURIComponent(path)).then(r=>r.text())
.then(t=>note(t)).catch(()=>note('run from the checkout:\\n'+command))}
else{if(navigator.clipboard)navigator.clipboard.writeText(command).catch(()=>{});
note('copied; run from the checkout (or open this page through lab serve to watch from here):\\n'+command)}}
"""


def page(title: str, body: str) -> str:
    return (f"<!doctype html><html><head><meta charset='utf-8'><title>{esc(title)}</title><style>{STYLE}</style>"
            f"</head><body><main>{body}</main><div id='note'></div><script>{SCRIPT}</script></body></html>\n")


# ---- A run ---------------------------------------------------------------------


def headline_box(name: str, value: str, since: str, versus: str) -> str:
    def coloured(text: str) -> str:
        if not text:
            return ""
        return f'<span class="{"down" if text.startswith("-") else "up"}">{esc(text)}</span>'

    lines = []
    if since:
        lines.append(f"{coloured(since)} since the last measurement")
    if versus:
        lines.append(f"{coloured(versus)} against the champion on the same eval games")
    return (f'<div class="big"><div class="k">{esc(name)}</div><div class="v">{esc(value)}</div>'
            f'<div class="d">{"<br>".join(lines) or "&nbsp;"}</div></div>')


def run_columns(rows: list[dict]) -> tuple[dict[int, dict[str, dict]], dict[int, dict[str, dict]]]:
    """The milestones a run's grid and course pages are laid out by, its probes (else its last dozen evals),
    each course's row there taken from the eval at that step when there is one, for its larger number of
    games; and the probes themselves, for the heatmaps, behaviour, and replays."""
    courses = len(metrics.solo_courses())
    probes = metrics.complete(metrics.by_step(rows, "probe"), courses)
    evals = metrics.complete(metrics.by_step(rows, "eval"), courses)
    if not probes:
        return dict(list(evals.items())[-12:]), {}
    return {steps: {**table, **evals.get(steps, {})} for steps, table in probes.items()}, probes


def render_run(run: pathlib.Path, pars: dict[str, float] | None = None, champion: dict | None = None,
               comparison: dict | None = None) -> dict:
    """Writes the run's summary.json, dashboard.md, and dashboard.html; returns the summary."""
    from keyumi.training import lab

    pars = report.read_pars() if pars is None else pars
    champion = lab.read_champion() if champion is None else champion
    summary = metrics.run_summary(run, pars, champion)
    comparison = comparison if comparison is not None else read_json(run / "comparison.json")
    if comparison:
        summary["comparison"] = comparison
    rows = metrics.read_rows(run / "metrics.jsonl")
    write_json(run / "summary.json", summary)
    (run / "dashboard.md").write_text(run_markdown(run, summary, rows))
    (run / "dashboard.html").write_text(run_html(run, summary, rows, champion))
    return summary


def read_json(path: pathlib.Path) -> dict | None:
    return json.loads(path.read_text()) if path.is_file() else None


def write_json(path: pathlib.Path, value: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(metrics.clean(value), indent=1) + "\n")


def history_point(summary: dict, back: int) -> dict | None:
    history = summary.get("history", [])
    return history[-1 - back] if len(history) > back else None


def run_html(run: pathlib.Path, summary: dict, rows: list[dict], champion: dict | None) -> str:
    columns, probes = run_columns(rows)
    body = [f"<h1>{esc(run.name)}</h1>",
            (f'<p class="sub">{esc(run_relative(run))}: the bot alone on every mission, Co-op stages, and Survival, '
            f"from fixed seeds. Measured by {esc(summary.get('measured_by'))} games; "
            f"latest step {esc(steps_label(summary['latest_step']) if summary.get('latest_step') is not None else '-')}"
            ". The score is 100 times the mean over the 16 courses of clear times (0.8 + 0.2 times speed).</p>")]
    latest, previous = history_point(summary, 0), history_point(summary, 1)
    versus = summary.get("vs_champion") or {}
    theirs = champion_scores(champion, summary.get("measured_by"))

    def since(key: str, scale: float = 1.0, unit: str = "") -> str:
        if not latest or not previous or latest.get(key) is None or previous.get(key) is None:
            return ""
        return signed(latest[key] - previous[key], 1, scale, unit)

    body.append('<div class="strip">')
    body.append(headline_box("score", num(summary.get("score")), since("score"), signed(versus.get("score"))))
    body.append(headline_box("clear", pct(summary.get("clear")), since("clear", 100, " pts"),
                             signed(versus.get("clear"), 1, 100, " pts")))
    body.append(headline_box("speed", num(summary.get("speed"), 2), since("speed"), ""))
    body.append(headline_box("survival", report.clock(summary.get("survival_s") or math.nan),
                             since("survival_s", 1, " s"), ""))
    body.append("</div>")
    if summary.get("flags"):
        body.append("<h2>Flags</h2><ul class='flags'>" + "".join(f"<li>{esc(f)}</li>" for f in summary["flags"])
                    + "</ul>")
    if summary.get("comparison"):
        body.append(comparison_html(summary["comparison"]))

    history = summary.get("history", [])
    markers = [(steps, f"#step-{steps}") for steps in summary.get("milestones", [])]
    champion_lines = []
    if theirs:
        champion_lines.append((theirs["score"], f"champion {theirs['score']:.1f}", COLOURS["champion"]))
    body.append("<h2>Learning curves</h2><div class='row'>")
    tallest = max([h.get("score") or 0 for h in history] + [line[0] for line in champion_lines] + [0])
    body.append(line_chart([("score", COLOURS["score"], [(h["steps"], h.get("score")) for h in history])],
                           y_range=(0, min(100, 10 * math.ceil((tallest + 5) / 10))), lines=champion_lines,
                           markers=markers, title="score"))
    body.append(line_chart([("clear", COLOURS["clear"], [(h["steps"], h.get("clear")) for h in history]),
                            ("speed", COLOURS["speed"], [(h["steps"], h.get("speed")) for h in history])],
                           y_range=(0, 1), y_format=lambda v: f"{v:.2f}", markers=markers,
                           lines=[(theirs["clear"], "champion clear", COLOURS["champion"])] if theirs else (),
                           title="clear share and speed"))
    body.append("</div>")

    body.append("<h2>Courses at each milestone</h2><p class='sub'>The share cleared at the first try and the median "
                "time to clear (Survival: time lasted), from the eval games at the milestone, or the probe games "
                "where there was no eval; the column says how many. Click a cell for the course.</p>")
    body.append(course_grid(columns))
    body.append("<h2>Course pages</h2>")
    for course in metrics.solo_courses():
        body.append(course_html(run, course, rows, columns, probes, summary))
    return page(f"{run.name}: solo dashboard", "".join(body))


def run_relative(run: pathlib.Path) -> str:
    return root_relative(run)


def champion_scores(champion: dict | None, kind: str | None) -> dict | None:
    if not champion or not kind:
        return None
    results = champion.get("results", {}).get(kind)
    return report.solo_score(results, report.read_pars()) if results else None


def course_grid(columns: dict[int, dict[str, dict]]) -> str:
    head = "".join(f'<th id="step-{steps}">{steps_label(steps)}<br><small>{next(iter(table.values()))["games"]} '
                   "games</small></th>" for steps, table in columns.items())
    out = [f"<table class='grid'><tr><th>course</th>{head}</tr>"]
    for course in metrics.solo_courses():
        cells = []
        for steps, table in columns.items():
            row = table.get(course.key)
            if row is None:
                cells.append("<td></td>")
                continue
            text = (f"{pct(row['clear_rate'])} · {report.clock(row['median_s'] or math.nan)}" if row["survival"]
                    else f"{pct(row['clear_rate'])} · {report.clock(row['median_clear_s'] or math.nan)}")
            cells.append(f'<td style="{shade(row["clear_rate"])}"><a href="#course-{course.key}-{steps}" '
                         f'title="{esc(course.title)} at {steps_label(steps)}">{esc(text)}</a></td>')
        out.append(f'<tr><td><a href="#course-{course.key}">{esc(course.title)}</a></td>{"".join(cells)}</tr>')
    out.append("</table>")
    return "".join(out)


def course_html(run: pathlib.Path, course: report.Content, rows: list[dict], columns: dict[int, dict[str, dict]],
                probe_table: dict[int, dict[str, dict]], summary: dict) -> str:
    key = course.key
    measured = metrics.by_step(rows, summary.get("measured_by") or "eval")
    points = [(steps, table[key]) for steps, table in measured.items() if key in table]
    view = (summary.get("courses") or {}).get(key, {})
    line = (f"clears {pct(view.get('clear'))} ({pct(view.get('low'))} to {pct(view.get('high'))}), median "
            f"{report.clock(view.get('median_clear_s') or math.nan)}, "
            f"p90 {report.clock(view.get('p90_clear_s') or math.nan)}"
            if view else "not measured")
    out = [f'<details id="course-{key}"><summary>{esc(course.title)}: {esc(line)}</summary>']
    out += [f'<a id="course-{key}-{steps}"></a>' for steps in columns]
    out.append("<div class='row'>")
    out.append(line_chart([("clear", COLOURS["clear"], [(s, r["clear_rate"]) for s, r in points])], width=360,
                          height=170, y_range=(0, 1), y_format=lambda v: f"{v:.0%}", title="clear"))
    timing = "median_s" if course.survival else "median_clear_s"
    out.append(line_chart([("seconds", COLOURS["score"], [(s, r.get(timing)) for s, r in points])], width=360,
                          height=170, y_format=lambda v: f"{v:.0f}s",
                          title="median time lasted" if course.survival else "median time to clear"))
    stages = max((len(r.get("stage_split_s") or []) for _, r in points), default=0)
    if stages > 1:
        out.append(line_chart([(f"stage {k + 1}", STAGE_COLOURS[k % len(STAGE_COLOURS)],
                                [(s, (r.get("stage_split_s") or [None] * stages)[k]) for s, r in points])
                               for k in range(stages)], width=360, height=170, y_format=lambda v: f"{v:.0f}s",
                              title="median seconds per stage"))
    out.append("</div><div class='row'>")
    milestone_rows = [(steps, table[key]) for steps, table in columns.items() if key in table]
    out.append(stacked_bars([(steps_label(s), r.get("deaths_by_cause") or {}) for s, r in milestone_rows],
                            title="deaths by cause"))
    out.append(stacked_bars([(steps_label(s), {f"stage {k}": v for k, v in (r.get("deaths_by_stage") or {}).items()})
                             for s, r in milestone_rows], title="deaths by stage",
                            colours={f"stage {k + 1}": STAGE_COLOURS[k % len(STAGE_COLOURS)] for k in range(8)}))
    out.append("</div>")
    probes = [(s, table[key]) for s, table in probe_table.items() if key in table]
    if probes:
        geometry = geometry_of(key)
        if geometry is not None:
            out.append("<h3>Where it spends its time</h3>")
            for stage in range(max(len(r.get("heatmap", {}).get("stages", [])) for _, r in probes)):
                panels = [map_panel(geometry, r.get("heatmap"), stage, label=steps_label(s)) for s, r in probes]
                out.append(f"<div><b>stage {stage + 1}</b></div><div class='films'>{''.join(panels)}</div>")
        out.append("<h3>What it does</h3>")
        out.append(behaviour_table(probes))
        out.append("<h3>Watch</h3>")
        out.append(watch_table(run, key, probes))
    out.append("</details>")
    return "".join(out)


def behaviour_table(probes: list[tuple[int, dict]]) -> str:
    head = ["", "idle", "moving", *(f"{b}/min" for b in metrics.BUTTONS), "airborne", "speed",
            *(f"{s}/game" for s in metrics.SKILLS)]
    out = ["<table><tr>" + "".join(f"<th>{esc(h)}</th>" for h in head) + "</tr>"]
    for steps, row in probes:
        b = row.get("behaviour") or {}
        cells = [steps_label(steps), pct(b.get("idle")), pct(b.get("moving")),
                 *(num((b.get("presses_per_min") or {}).get(name), 0) for name in metrics.BUTTONS),
                 pct(b.get("airborne")), num(b.get("speed")),
                 *(num((b.get("skills") or {}).get(name), 2) for name in metrics.SKILLS)]
        out.append("<tr>" + "".join(f"<td>{esc(c)}</td>" for c in cells) + "</tr>")
    out.append("</table>")
    return "".join(out)


def watch_table(run: pathlib.Path, course: str, probes: list[tuple[int, dict]]) -> str:
    playlist = run / "probes" / f"{course}.playlist.toml"
    out = [watch_button("playlist", playlist, "watch this course at every milestone in order") if playlist.is_file()
           else "", "<table><tr><th>milestone</th><th>games</th><th></th></tr>"]
    for steps, row in probes:
        games = row.get("games_played") or []
        buttons = []
        for wanted, label in ((True, "watch a clear"), (False, "watch a failure")):
            game = next((g for g in games if g["won"] == wanted and g["replay"]), None)
            if game:
                buttons.append(watch_button("replay", run / "probes" / str(steps) / game["replay"],
                                            f"{label} ({report.clock(game['seconds'])})"))
        record = " ".join("✓" if g["won"] else "✗" for g in games)
        out.append(f"<tr><td>{steps_label(steps)}</td><td>{esc(record)}</td><td>{''.join(buttons)}</td></tr>")
    out.append("</table>")
    return "".join(out)


def comparison_html(comparison: dict) -> str:
    out = [f"<h2>Against {esc(comparison.get('against'))}</h2>",
           (f"<p class='sub'>{esc(comparison.get('candidate'))} and {esc(comparison.get('against'))} on the same games "
           f"from the judge's seeds, {comparison.get('games')} of each course.</p><table><tr><th>seeds</th>"
           "<th>candidate</th><th>against</th><th>difference</th></tr>")]
    for seeds, scores in comparison.get("scores", {}).items():
        out.append(f"<tr><td>{esc(seeds)}</td><td>{num(scores['candidate'])}</td><td>{num(scores['against'])}</td>"
                   f"<td>{signed(scores['candidate'] - scores['against'])}</td></tr>")
    out.append("</table>")
    drops = comparison.get("course_changes", {})
    if drops:
        out.append("<p class='sub'>Clear share by course, the two seed sets together:</p><table><tr><th>course</th>"
                   "<th>candidate</th><th>against</th><th>points</th></tr>")
        for course, change in drops.items():
            out.append(f"<tr><td>{esc(course)}</td><td>{pct(change['candidate'])}</td><td>{pct(change['against'])}</td>"
                       f"<td>{signed(100 * (change['candidate'] - change['against']), 0)}</td></tr>")
        out.append("</table>")
    return "".join(out)


def run_markdown(run: pathlib.Path, summary: dict, rows: list[dict]) -> str:
    lines = [f"# {run.name}", ""]
    if summary.get("latest_step") is None:
        return "\n".join([*lines, "Nothing measured yet.", ""])
    versus = summary.get("vs_champion") or {}
    lines.append(f"At {steps_label(summary['latest_step'])} steps ({summary['measured_by']} games): score "
                 f"**{num(summary.get('score'))}**, clear {pct(summary.get('clear'))}, speed "
                 f"{num(summary.get('speed'), 2)}, Survival lasts {report.clock(summary.get('survival_s') or math.nan)}"
                 + (f"; against the champion {signed(versus.get('score'))} score, "
                    f"{signed(versus.get('clear'), 1, 100)} points of clear" if versus else "") + ".")
    lines.append("")
    courses = summary.get("courses", {})
    table_rows = [[view["title"], pct(view["clear"]), f"{pct(view['low'])}-{pct(view['high'])}",
                   report.clock(view["median_clear_s"] or math.nan), report.clock(view["p90_clear_s"] or math.nan),
                   num(view["speed"], 2), ", ".join(f"{k} {v}" for k, v in list(view["deaths_by_cause"].items())[:3])]
                  for view in courses.values()]
    lines += report.table(["course", "clear", "95%", "median", "p90", "speed", "top causes of death"], table_rows)
    if summary.get("flags"):
        lines += ["", "## Flags", "", *(f"- {flag}" for flag in summary["flags"])]
    columns = metrics.complete(metrics.by_step(rows, summary["measured_by"]), len(metrics.solo_courses()))
    steps = list(columns)
    if len(steps) >= 2:
        before, after = columns[steps[-2]], columns[steps[-1]]
        changes = []
        for course, row in after.items():
            if course in before:
                change = round(100 * (row["clear_rate"] - before[course]["clear_rate"]))
                if abs(change) >= 5:
                    changes.append(f"- {row['title']}: clear {change:+d} points ({pct(before[course]['clear_rate'])} "
                                   f"to {pct(row['clear_rate'])})")
        lines += ["", f"## What changed from {steps_label(steps[-2])} to {steps_label(steps[-1])}", "",
                  *(changes or ["- no course moved by 5 points or more"])]
    probes = run / "probes"
    playlists = sorted(probes.glob("*.playlist.toml")) if probes.is_dir() else []
    if playlists:
        lines += ["", "## Watch", "", "Each course's probe games at every milestone, in order:", ""]
        lines += [f"    build/keyumi_client --playlist {root_relative(p)}" for p in playlists]
    return "\n".join(lines) + "\n"


# ---- The lab -------------------------------------------------------------------


def render_lab(lab_dir: pathlib.Path | None = None) -> dict:
    """runs/lab/summary.json, dashboard.md, and dashboard.html, over every experiment."""
    from keyumi.training import lab

    lab_dir = lab_dir if lab_dir is not None else lab.lab_dir()
    summary = lab.lab_summary(lab_dir)
    write_json(lab_dir / "summary.json", summary)
    experiments = lab.read_experiments(lab_dir)
    (lab_dir / "dashboard.md").write_text(lab_markdown(summary, experiments))
    (lab_dir / "dashboard.html").write_text(lab_html(lab_dir, summary, experiments))
    return summary


def lab_markdown(summary: dict, experiments: list[dict]) -> str:
    champion = summary.get("champion") or {}
    scores = champion.get("scores") or {}
    lines = ["# The solo lab", "",
             (f"Champion: {champion.get('label', 'none')}, score {num(scores.get('A'))} on A and "
             f"{num(scores.get('B'))} on B."), ""]
    rows = [[e["name"], e.get("verdict", "?"), num(e.get("score")), signed(e.get("delta")),
             e.get("hypothesis", "")[:70]] for e in experiments]
    lines += report.table(["experiment", "verdict", "score", "against champion", "hypothesis"], rows)
    if summary.get("flags"):
        lines += ["", "## Flags", "", *(f"- {flag}" for flag in summary["flags"])]
    return "\n".join(lines) + "\n"


def lab_html(lab_dir: pathlib.Path, summary: dict, experiments: list[dict]) -> str:
    champion = summary.get("champion") or {}
    scores = champion.get("scores") or {}
    body = ["<h1>The solo lab</h1>",
            (f"<p class='sub'>Each experiment trains a change and is judged against the champion on seeds A and B, "
            f"then confirmed on the holdout C. Champion: <b>{esc(champion.get('label', 'none'))}</b>.</p>"),
            '<div class="strip">',
            headline_box("champion score (A)", num(scores.get("A")), "", ""),
            headline_box("champion score (B)", num(scores.get("B")), "", ""),
            headline_box("experiments", str(len(experiments)), "", ""),
            headline_box("promoted", str(sum(e.get("verdict") == "promoted" for e in experiments)), "", ""),
            "</div>"]
    budget = summary.get("budget") or {}
    if budget:
        body.append(f"<p class='sub'>Night budget: {num(budget.get('used_minutes'), 0)} of "
                    f"{num(budget.get('minutes'), 0)} minutes used.</p>")
    if summary.get("flags"):
        body.append("<h2>Flags</h2><ul class='flags'>" + "".join(f"<li>{esc(f)}</li>" for f in summary["flags"])
                    + "</ul>")
    body.append("<h2>Through the night</h2>")
    body.append(experiment_chart(experiments, summary.get("baseline_score")))
    body.append("<h2>Experiments</h2><table><tr><th>experiment</th><th>hypothesis</th><th>verdict</th>"
                "<th>score A</th><th>score B</th><th>holdout C</th><th>against champion</th><th>minutes</th></tr>")
    for e in experiments:
        run = pathlib.Path(e.get("run", ""))
        page_path = run / "dashboard.html"
        link = (f'<a href="{esc(os.path.relpath(page_path, lab_dir))}">{esc(e["name"])}</a>' if page_path.is_file()
                else esc(e["name"]))
        judged = e.get("scores") or {}
        body.append(f"<tr><td>{link}</td><td>{esc(e.get('hypothesis', ''))}</td><td>{esc(e.get('verdict', ''))}</td>"
                    f"<td>{num((judged.get('A') or {}).get('candidate'))}</td>"
                    f"<td>{num((judged.get('B') or {}).get('candidate'))}</td>"
                    f"<td>{num((judged.get('C') or {}).get('candidate'))}</td><td>{signed(e.get('delta'))}</td>"
                    f"<td>{num(e.get('minutes'), 0)}</td></tr>")
    body.append("</table>")
    return page("The solo lab", "".join(body))


def experiment_chart(experiments: list[dict], baseline: float | None, width: int = 900, height: int = 260) -> str:
    """Each experiment's score (the mean of A and B) in order, labelled with its verdict, and the champion's
    level stepping up as experiments are promoted."""
    left, right, top, bottom = 48, width - 16, 20, height - 40
    if not experiments:
        return f'<svg width="{width}" height="80" class="chart"><text x="10" y="40">no experiments yet</text></svg>'
    values = [v for e in experiments for v in (e.get("score"), e.get("champion_score")) if v is not None]
    values += [baseline] if baseline is not None else []
    low, high = (min(values) - 3, max(values) + 3) if values else (0, 100)

    def at_x(index: int) -> float:
        return left + (index + 0.5) / len(experiments) * (right - left)

    def at_y(value: float) -> float:
        return bottom - (value - low) / ((high - low) or 1) * (bottom - top)

    colours = {"promoted": "#2f855a", "noise": "#d69e2e", "rejected": "#c53030", "failed": "#718096"}
    out = [f'<svg width="{width}" height="{height}" class="chart" role="img">']
    for tick in range(5):
        y = low + (high - low) * tick / 4
        out.append(f'<line x1="{left}" x2="{right}" y1="{at_y(y):.1f}" y2="{at_y(y):.1f}" class="grid"/>'
                   f'<text x="{left - 6}" y="{at_y(y) + 4:.1f}" class="axis" text-anchor="end">{y:.0f}</text>')
    level = [(i, e.get("champion_after", e.get("champion_score"))) for i, e in enumerate(experiments)]
    path = []
    for i, value in level:
        if value is None:
            continue
        x0, x1 = at_x(i) - (right - left) / len(experiments) / 2, at_x(i) + (right - left) / len(experiments) / 2
        path.append(f"{'M' if not path else 'L'}{x0:.1f},{at_y(value):.1f} L{x1:.1f},{at_y(value):.1f}")
    if path:
        out.append(f'<path d="{" ".join(path)}" fill="none" stroke="{COLOURS["champion"]}" stroke-width="2" '
                   'stroke-dasharray="6 3"/>')
    for i, e in enumerate(experiments):
        if e.get("score") is None:
            continue
        colour = colours.get(e.get("verdict", ""), "#4a5568")
        out.append(f'<circle cx="{at_x(i):.1f}" cy="{at_y(e["score"]):.1f}" r="5" fill="{colour}"><title>'
                   f'{esc(e["name"])}: {esc(e.get("hypothesis", ""))} ({esc(e.get("verdict", ""))}, '
                   f'{e["score"]:.1f})</title></circle>'
                   f'<text x="{at_x(i):.1f}" y="{height - 24}" class="axis" text-anchor="middle">{esc(e["name"][-8:])}'
                   f'</text><text x="{at_x(i):.1f}" y="{height - 10}" class="axis" text-anchor="middle" '
                   f'fill="{colour}">{esc(e.get("verdict", ""))}</text>')
    out.append("</svg>")
    return "".join(out)
