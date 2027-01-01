#!/usr/bin/env python3
"""Write lib/gui/icons.c: the desktop's icons as flattened outlines.

The drawings are this project's own (docs/design/ART_DIRECTION.md): a 24-unit
grid, ink strokes of 1.75 and exactly one cinnabar stroke, the joke. The
sources below are SVG path strings; this script flattens their curves to
polylines in 1/64 unit, so the toolkit draws them with integers only.

  icons.py [--check]     write the file, or check that it is up to date
"""
from __future__ import annotations

import math
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TARGET = ROOT / "lib/gui/icons.c"
NETWORK = "M9 4h6v5H9zM3.5 15h6v5h-6zM14.5 15h6v5h-6zM12 9v3M6.5 15v-3h11v3"
# name: (ink, mark)
ICONS = {
    "app": ("M4 5h16v14H4zM4 9h16", "M7 7h.01"),
    "terminal": ("M4 5h16a1 1 0 0 1 1 1v12a1 1 0 0 1-1 1H4a1 1 0 0 1-1-1V6a1 1 0 0 1 1-1zM7 10l3 2-3 2", "M12.5 15h4.5"),
    "editor": ("M6 3h9l4 4v14H6zM15 3v4h4M9 11h7M9 14h7", "M9 17.5h1.5M12.5 17.5h1.5"),
    "files": ("M3 7V5h6l2 2h10v12H3z", "M8.5 13.5c2 2 5 2 7 0M9.5 15.5l-1 1.2M14.5 15.5l1 1.2"),
    "settings": ("M12 3v3M12 18v3M3 12h3M18 12h3M5.6 5.6l2.1 2.1M16.3 16.3l2.1 2.1M5.6 18.4l2.1-2.1M16.3 7.7l2.1-2.1"
                 "M12 7a5 5 0 1 0 0 10a5 5 0 1 0 0-10z", "M10.5 12h3"),
    "tasks": ("M5 4h14v16H5zM8 9l1.5 1.5L12 8M14 9.5h3M14 15.5h3", "M8 14l3 3M11 14l-3 3"),
    "clock": ("M12 3a9 9 0 1 0 0 18a9 9 0 1 0 0-18", "M12 6v6l4 2"),
    "calc": ("M5 3h14v18H5zM8 7h8M8 11h1M12 11h.01M15 11h1M8 15h1M12 15h.01M8 18h4", "M15 15l1 3"),
    "screenshot": ("M3 9V4h5M16 4h5v5M21 15v5h-5M8 20H3v-5M7 12c2-5 8-5 10 0", "M7 13c2 4 8 4 10 0"),
    "logs": ("M4 5h16v11H10l-4 4v-4H4z", "M10 8.5h4l-4 4h4"),
    "viewer": ("M3 5h18v14H3zM3 16l6-6 5 5 3-3 4 4", "M16 7.5a1.5 1.5 0 1 1 0 3a1.5 1.5 0 1 1 0-3"),
    "music": ("M8 17V6l11-3v11M8 17a3 2.5 0 1 1-6 0a3 2.5 0 1 1 6 0", "M19 15a3 2.5 0 1 1-6 0a3 2.5 0 1 1 6 0"),
    "pkg": ("M4 7.5l8-4 8 4v9l-8 4-8-4zM4 7.5l8 4 8-4M12 11.5v9", "M16 12.5v4M14 14.5h4"),
    "lockscreen": ("M6 11h12v9H6zM8.5 11V8a3.5 3.5 0 0 1 7 0v3", "M9.5 15.5h1M13.5 15.5h1"),
    "logout": ("M13 4H5v16h8M10 12h10", "M16.5 8.5L20 12l-3.5 3.5"),
    "restart": ("M19 12a7 7 0 1 1-2-4.9", "M17 3.5v3.6h-3.6"),
    "shutdown": ("M7.5 7.5a6.5 6.5 0 1 0 9 0", "M12 3.5v7"),
    "network": (NETWORK, ""),
    "network-wait": (NETWORK, "M12 17.5h.01"),
    "network-off": (NETWORK, "M4 20L20 4"),
}


def arc(x0, y0, rx, ry, rotation, large, sweep, x, y, steps=None):
    """SVG endpoint arc to points (rotation is always 0 here)."""
    assert rotation == 0
    dx, dy = (x0 - x) / 2, (y0 - y) / 2
    scale = dx * dx / (rx * rx) + dy * dy / (ry * ry)
    if scale > 1:
        rx, ry = rx * math.sqrt(scale), ry * math.sqrt(scale)
    square = max(0.0, (rx * rx * ry * ry - rx * rx * dy * dy - ry * ry * dx * dx) /
                 (rx * rx * dy * dy + ry * ry * dx * dx))
    factor = math.sqrt(square) * (-1 if large == sweep else 1)
    cx, cy = factor * rx * dy / ry, -factor * ry * dx / rx
    start = math.atan2((dy - cy) / ry, (dx - cx) / rx)
    end = math.atan2((-dy - cy) / ry, (-dx - cx) / rx)
    turn = end - start
    if sweep and turn < 0:
        turn += 2 * math.pi
    if not sweep and turn > 0:
        turn -= 2 * math.pi
    count = steps or max(2, math.ceil(abs(turn) / (math.pi / 12)))
    mx, my = (x0 + x) / 2 + cx, (y0 + y) / 2 + cy
    return [(mx + rx * math.cos(start + turn * i / count), my + ry * math.sin(start + turn * i / count))
            for i in range(1, count)] + [(x, y)]


def flatten(path: str) -> list[list[tuple[float, float]]]:
    tokens = re.findall(r"[MLHVZCAmlhvzca]|-?(?:\d+\.?\d*|\.\d+)", path)
    lines: list[list[tuple[float, float]]] = []
    x = y = 0.0
    command, index = "", 0

    def number() -> float:
        nonlocal index
        index += 1
        return float(tokens[index - 1])

    while index < len(tokens):
        if tokens[index].isalpha():
            command = tokens[index]
            index += 1
            if command in "Zz":
                lines[-1].append(lines[-1][0])
                x, y = lines[-1][0]
                continue
        base = (x, y) if command.islower() else (0.0, 0.0)
        kind = command.upper()
        if kind == "M":
            x, y = base[0] + number(), base[1] + number()
            lines.append([(x, y)])
            command = "l" if command == "m" else "L"
            continue
        if lines[-1][-1] != (x, y):
            lines.append([(x, y)])
        if kind == "L":
            x, y = base[0] + number(), base[1] + number()
            points = [(x, y)]
        elif kind == "H":
            x = base[0] + number()
            points = [(x, y)]
        elif kind == "V":
            y = base[1] + number()
            points = [(x, y)]
        elif kind == "C":
            p = [(x, y)] + [(base[0] + number(), base[1] + number()) for _ in range(3)]
            points = []
            for step in range(1, 9):
                t = step / 8
                w = ((1 - t) ** 3, 3 * t * (1 - t) ** 2, 3 * t * t * (1 - t), t ** 3)
                points.append(tuple(sum(w[i] * p[i][axis] for i in range(4)) for axis in (0, 1)))
            x, y = p[3]
        elif kind == "A":
            rx, ry, rotation, large, sweep = (number() for _ in range(5))
            target = (base[0] + number(), base[1] + number())
            points = arc(x, y, rx, ry, rotation, bool(large), bool(sweep), *target)
            x, y = target
        else:
            raise ValueError(command)
        lines[-1] += points
    return lines


def encode(path: str) -> list[int]:
    """count, then x, y pairs per polyline; 0 ends the drawing."""
    out: list[int] = []
    for line in flatten(path):
        points = [(round(px * 64), round(py * 64)) for px, py in line]
        out.append(len(points))
        for point in points:
            out += point
    return out + [0]


def render() -> str:
    text = ["/* Written by tools/desktop/icons.py from its path strings; do not edit.",
            " * Polylines in 1/64 of the 24-unit grid: a point count, then x and y of",
            " * each point; a count of 0 ends the drawing. */", '#include "gui.h"', "", "#include <string.h>", ""]
    for name, paths in ICONS.items():
        for part, path in zip(("ink", "mark"), paths):
            values = [str(value) for value in encode(path)]
            lines, line = [], "   "
            for value in values:
                if len(line) + len(value) + 2 > 116:
                    lines.append(line)
                    line = "   "
                line += f" {value},"
            lines.append(line)
            text += [f"static const int16_t {name.replace('-', '_')}_{part}[] = {{", *lines, "};"]
    text += ["", "static const struct {", "    const char *name;", "    const int16_t *ink, *mark;", "} icons[] = {"]
    for name in ICONS:
        ident = name.replace("-", "_")
        text.append(f'    {{"{name}", {ident}_ink, {ident}_mark}},')
    text += ["};", ""]
    text.append("""int gui_icon_find(const char *name)
{
    for (int index = 0; name && index < (int)(sizeof(icons) / sizeof(icons[0])); ++index)
        if (!strcmp(icons[index].name, name))
            return index;
    return -1;
}

static void strokes(gui_canvas *canvas, const int16_t *data, int x, int y, int size, int width_quarters, uint32_t rgb)
{
    gui_mask mask;
    if (!*data || gui_mask_init(&mask, x, y, size, size))
        return;
    /* The stroke's half width: width_quarters / 4 units of the 24-unit grid. */
    const int radius = width_quarters * size * GUI_UNIT / (24 * 4 * 2);
    while (*data) {
        int count = *data++;
        int px = 0, py = 0;
        for (int point = 0; point < count; ++point, data += 2) {
            int nx = x * GUI_UNIT + data[0] * size / 24, ny = y * GUI_UNIT + data[1] * size / 24;
            if (point || count == 1)
                gui_mask_segment(&mask, point ? px : nx, point ? py : ny, nx, ny, radius);
            px = nx;
            py = ny;
        }
    }
    gui_mask_paint(canvas, &mask, rgb);
    gui_mask_free(&mask);
}

void gui_icon_draw(gui_canvas *canvas, int icon, int x, int y, int size, uint32_t ink, uint32_t mark)
{
    if (icon < 0 || icon >= (int)(sizeof(icons) / sizeof(icons[0])))
        icon = 0;
    strokes(canvas, icons[icon].ink, x, y, size, 7, ink);
    strokes(canvas, icons[icon].mark, x, y, size, 8, mark);
}

void gui_icon_tile(gui_canvas *canvas, int icon, int x, int y, int size)
{
    /* The specified tile: radius 12, a 1.5 px border and a 3 px hard shadow at 60 px. */
    const int radius = OK_THEME_RADIUS_ICON * size / 60, border = size >= 40 ? 2 : 1, inner = size * 34 / 60;
    gui_box_shadow(canvas, x, y, size, size, radius, size >= 40 ? OK_THEME_SHADOW_BUTTON : 1, OK_THEME_SHADOW);
    gui_box(canvas, x, y, size, size, radius, OK_THEME_PAPER, OK_THEME_INK, border);
    gui_icon_draw(canvas, icon, x + (size - inner) / 2, y + (size - inner) / 2, inner, OK_THEME_TEXT,
                  OK_THEME_CINNABAR);
}""")
    return "\n".join(text) + "\n"


def main() -> int:
    text = render()
    if "--check" in sys.argv[1:]:
        if TARGET.read_text() != text:
            print("lib/gui/icons.c is out of date: run tools/desktop/icons.py", file=sys.stderr)
            return 1
        return 0
    TARGET.write_text(text)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
