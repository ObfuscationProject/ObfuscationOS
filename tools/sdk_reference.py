"""Render a navigable reference from exactly the files in one application SDK."""
from __future__ import annotations

import json
import math
from pathlib import Path
import re

import app_sdk

PATH = "docs/SDK_REFERENCE.md"
INCLUDE = app_sdk.USR + "include/"
OAP = "lib/oap/include/oap/oap.h"

GUIDES = {
    "appkit/appkit.h": ("Greeting window", "appkit_show blocks through close. It returns zero on success. "
                        "Use [the C template](../tools/appkit/window.c) or [C++ template](../tools/appkit/window.cpp)."),
    "gui/appkit.h": ("Controls and services", "Keep handles on the UI thread. Most fallible calls return zero "
                     "or a positive error number. See [ownership and callbacks](APPKIT.md) and "
                     "[Welcome](../examples/app-sdk/welcome.c)."),
    "gui/appkit.hpp": ("C++ owner", "The owner destroys the app and its views on scope exit."),
    "gui/gui.h": ("Windows and drawing", "Keep the handler data alive through gui_window_close. "
                  "Draw only inside the clip. Strides count pixels. See [custom drawing](../examples/app-sdk/drawing.c)."),
    "gui/theme.h": ("Theme", "Use these colours and dimensions with the matching GUI archive."),
    "gui/find.h": ("Search", "Build the pattern from the search field before looking for matches."),
    "image/image.h": ("Image decoding", "Keep the input bytes alive until image_free."),
    "image/png_encode.h": ("PNG encoding", "Link libimage.a. Free the resulting buffer."),
    "audio/audio.h": ("Sound", "Link libokgui.a. Run in a signed-in desktop session with audiod. "
                      "audio_open returns NULL on failure. Write, drain and control return zero or -1 with errno. "
                      "Supply a short program name. Writes can block. Drain releases the stream even on error. "
                      "See [sound](../examples/app-sdk/sound.c)."),
    "eq/eq.h": ("Event queue", "Header only. Open /dev/events through eq_open and close the descriptor after use. "
                "Align operations and results to eight bytes. A negative eq_enter means no submissions. "
                "Otherwise mask with EQ_COUNT and check the flags before entering again. Use eq_errno on each "
                "completion. See [background work](../examples/app-sdk/worker.c)."),
    "ok/uapi/event_queue.h": ("Queue records", "Check the supported operations below. Keep buffers alive through "
                              "the final answer even after cancellation. Deadlines are absolute monotonic nanoseconds."),
    "ok/uapi/syscall.h": ("Queue error constants", "Only the constants used by eq_errno are exported."),
    "ok/uapi/window.h": ("Window records", "Provisional client protocol. Prefer gui_window_open."),
    "ok/uapi/input.h": ("Input codes", "Provisional key and button values for the window client."),
}


def check_limits(header: str, contract: dict) -> None:
    # The host writer and guest parser must advertise the same wire limits.
    sizes = {}
    for line in header.splitlines():
        match = re.fullmatch(r"#define OAP_(\w+) \(?([0-9]+u(?: \* [0-9]+u)*)\)?", line.partition("/*")[0].strip())
        if match:
            sizes[match[1]] = math.prod(int(n[:-1]) for n in match[2].split(" * "))
    for section, fields in (
        ("package", {"entries": "ENTRIES_MAX", "payload": "PACKAGE_MAX", "component": "COMPONENT_MAX",
                     "path": "PATH_MAX", "manifest_bytes": "MANIFEST_MAX", "rows": "INDEX_ROWS_MAX",
                     "index_bytes": "INDEX_MAX"}),
        ("launcher", {"bytes": "LAUNCHER_MAX", "icon_bytes": "ICON_MAX", "icon_side": "ICON_SIDE"}),
    ):
        for field, macro in fields.items():
            if sizes.get(macro) != contract[section][field]:
                raise ValueError(f"{section}.{field} disagrees with OAP_{macro} in {OAP}")


def render(root: Path) -> str:
    contract = json.loads((root / "interface.json").read_bytes())
    package_header = (root / OAP).read_text()
    check_limits(package_header, contract)
    if set(GUIDES) != {*app_sdk.HEADERS, *app_sdk.QUEUE_HEADERS, "appkit/appkit.h"}:
        raise ValueError("add each public SDK header to the reference")
    lines = ["# Application SDK reference", "", "Generated from the installed headers and [interface.json](../interface.json). "
             "Use `oksdk reference` to check this copy. Start with the [tutorial](SDK_TUTORIAL.md).", ""]
    sections = []
    for name, (title, guide) in GUIDES.items():
        if name not in contract["headers"]:
            raise ValueError(f"reference header missing from interface.json: {name}")
        path = INCLUDE + name
        source = (root / path).read_text()
        lines.append(f"- [{title}](#{title.lower().replace(' ', '-').replace('+', '')}) · `<{name}>`")
        sections.extend([f"## {title}", "", f"[`<{name}>`](../{path})", "", guide, ""])
        # Keep comments, typedefs, callbacks, macro branches and inline definitions intact.
        # The large drawing header has its own section markers.
        chunks = re.split(r"(?=^[ \t]*/\* ---- )", source, flags=re.M)
        for chunk in chunks:
            heading = re.match(r"\s*/\* ---- (.*?) -+", chunk)
            if heading:
                sections.extend(["### " + heading[1], ""])
            sections.extend(["```" + ("cpp" if name.endswith(".hpp") else "c"), chunk.rstrip(), "```", ""])
    lines.append("- [Packages and launchers](#packages-and-launchers)")
    lines.extend(["", *sections, "## Packages and launchers", "",
                  "Use `oksdk package`, `oksdk repo build`, `oksdk sign` and `oksdk repo check` as in the "
                  "[tutorial](SDK_TUTORIAL.md). The [format header](../" + OAP + ") describes the host parser. "
                  "Its functions are not a target library. See [package layout and installation](PACKAGES.md).", ""])
    for key in ("launcher", "package"):
        lines.extend([f"### {key.title()} fields", "", "| Field | Value |", "| --- | --- |"])
        for field, value in contract[key].items():
            text = json.dumps(value, ensure_ascii=False).replace("|", r"\|")
            lines.append(f"| `{field}` | `{text}` |")
        lines.append("")
    lines.extend(["### Host format declarations", "", "```c", package_header.rstrip(), "```", ""])
    return "\n".join(lines)


def check(root: Path) -> None:
    if (root / PATH).read_text() != render(root):
        raise ValueError(f"stale {PATH}. Re-export the application SDK.")
