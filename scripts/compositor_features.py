"""The compositor checks shared by the guest gate (scripts/test_compositor.py)
and the hosted model test (tests/compositor/run_host_tests.py).

Both drive the same clients with the same input through a `Driver` (QMP
events in a guest, a FIFO of commands on the host) and read the same markers
(apps/compositor/main.c, apps/wlprobe/main.c, apps/wlgrow/main.c). Pixel
images come from QMP screendumps in a guest and from the fake backend's
frame dumps on the host; both show the scanout, cursor included.
"""
from __future__ import annotations

import re
import time

BACKGROUND = (0x20, 0x30, 0x40)  # apps/compositor/main.c default
BORDER = 0x00ffffff
# apps/wlprobe/pattern.h: quadrants TL, TR, BL, BR per pattern.
PATTERNS = {
    "A": (0x00ff0000, 0x0000ff00, 0x000000ff, 0x00ffff00),
    "B": (0x0000ffff, 0x00ff00ff, 0x00808080, 0x00ff8000),
    "C": (0x00800000, 0x00008000, 0x00000080, 0x00808000),
    "D": (0x00ff8080, 0x0080ff80, 0x008080ff, 0x00ffff80),
    "E": (0x00404040, 0x00c0c0c0, 0x00ff00c0, 0x0000c0ff),
    "F": (0x00a0a000, 0x0000a0a0, 0x00a000a0, 0x00602000),
}
# apps/compositor/compositor.h: server-side frame.
# lib/gui/theme.h: the title bar (its focus line included) and the frame's border.
TITLE_HEIGHT, FRAME_BORDER = 32, 2
TITLE_FOCUSED = 0x00e6dcc6
DAMAGE_COLOUR = 0x00123456  # apps/wlprobe/main.c KEY_D
# evdev codes the gate sends (KEY_*, BTN_LEFT).
KEY = {"esc": 1, "w": 17, "p": 25, "a": 30, "s": 31, "d": 32, "shift": 42}
BTN_LEFT = 272
REPEAT_RATE, REPEAT_DELAY = 25, 400  # the compositor's defaults

# Upstream pixman's colour conversion shifts an 8-bit value into the sign bit
# of an int (every fill does); gcc defines that. Anything else fails the run.
KNOWN_REPORT = re.compile(r"pixman/pixman\.c:\d+:\d+: runtime error: left shift of \d+ by 24 places")


def pattern_pixel(pattern: str, x: int, y: int, width: int, height: int) -> int:
    if x < 4 or y < 4 or x + 4 >= width or y + 4 >= height:
        return BORDER
    quadrant = (0 if y < height // 2 else 2) + (0 if x < width // 2 else 1)
    return PATTERNS[pattern][quadrant]


def digest_pixels(pixels) -> int:
    """apps/compositor/frame_digest.h: FNV-1a over 0x00RRGGBB as four little-endian bytes."""
    hash_value = 0x811C9DC5
    for pixel in pixels:
        pixel &= 0x00FFFFFF
        for shift in (0, 8, 16, 24):
            hash_value ^= (pixel >> shift) & 0xFF
            hash_value = (hash_value * 0x01000193) & 0xFFFFFFFF
    return hash_value


def pattern_digest(pattern: str, width: int, height: int) -> int:
    return digest_pixels(pattern_pixel(pattern, x, y, width, height) for y in range(height) for x in range(width))


def rgb(pixel: int) -> tuple[int, int, int]:
    return ((pixel >> 16) & 0xFF, (pixel >> 8) & 0xFF, pixel & 0xFF)


CONTENT = re.compile(r"OK_COMPOSITOR content surface=(\d+) frame=(\d+) rect=(-?\d+),(-?\d+),(\d+)x(\d+) "
                     r"digest=0x([0-9a-f]{8})")
FRAME = re.compile(r"OK_COMPOSITOR frame=(\d+) sequence=(\d+) damage=(\d+),(\d+),(\d+)x(\d+) rects=(\d+) "
                   r"damage_digest=0x([0-9a-f]{8}) frame_digest=0x([0-9a-f]{8}) pointer=(-?\d+),(-?\d+)")
CLIENT_FRAME = re.compile(r"OK_WL_(?:CLIENT|GROW) frame=(\d+) pattern=([A-F]) size=(\d+)x(\d+)"
                          r"(?: offset=(\d+))? digest=0x([0-9a-f]{8})")
MAPPED = re.compile(r"OK_COMPOSITOR toplevel=mapped surface=(\d+) title=(\S+) app_id=\S+ x=(-?\d+) y=(-?\d+) "
                    r"width=(\d+) height=(\d+) decoration=(server|client)")


def frame_line(transcript: str, number: int) -> re.Match | None:
    for match in FRAME.finditer(transcript):
        if int(match.group(1)) == number:
            return match
    return None


def content_check(transcript: str, surface: int, rect: tuple, digest: int, what: str) -> dict:
    """A content line of `surface` with exactly `rect` and `digest`, and its presented frame."""
    found = [m for m in CONTENT.finditer(transcript) if int(m.group(1)) == surface and
             int(m.group(7), 16) == digest]
    if not found:
        seen = [m.group(0) for m in CONTENT.finditer(transcript) if int(m.group(1)) == surface][-3:]
        raise RuntimeError(f"{what}: no content line of surface {surface} with digest {digest:08x}; last {seen}")
    match = found[-1]
    got = tuple(int(match.group(i)) for i in range(3, 7))
    if got != tuple(rect):
        raise RuntimeError(f"{what}: content rectangle {got} differs from {tuple(rect)}")
    frame = frame_line(transcript, int(match.group(2)))
    return {"surface": surface, "digest": f"0x{digest:08x}", "compositor_frame": int(match.group(2)),
            "vblank_sequence": int(frame.group(2)) if frame else None,
            "pointer": [int(frame.group(10)), int(frame.group(11))] if frame else None}


def frame_checks(transcript: str, pattern: str, window: dict) -> dict:
    """The digest chain for the client frame that drew `pattern` at the window's size."""
    client = [m for m in CLIENT_FRAME.finditer(transcript)
              if m.group(2) == pattern and (int(m.group(3)), int(m.group(4))) == (window["width"], window["height"])]
    if not client:
        raise RuntimeError(f"no client frame with pattern {pattern} at {window['width']}x{window['height']}")
    client_digest = int(client[-1].group(6), 16)
    expected = pattern_digest(pattern, window["width"], window["height"])
    if client_digest != expected:
        raise RuntimeError(f"client digest {client_digest:08x} differs from the pattern's {expected:08x}")
    record = content_check(transcript, window["surface"], (window["x"], window["y"], window["width"], window["height"]),
                           expected, f"pattern {pattern}")
    record.update({"pattern": pattern, "expected_digest": f"0x{expected:08x}", "client_digest": f"0x{client_digest:08x}"})
    if client[-1].group(5) is not None:
        record["pool_offset"] = int(client[-1].group(5))
    return record


class Image:
    """An RGB image (width, height, packed bytes) with point sampling."""

    def __init__(self, width: int, height: int, pixels: bytes):
        self.width, self.height, self.pixels = width, height, pixels

    def at(self, x: int, y: int) -> tuple[int, int, int]:
        offset = (y * self.width + x) * 3
        return tuple(self.pixels[offset:offset + 3])


def check_window_image(image: Image, pattern: str, window: dict, decorated: bool, cursor: tuple | None = None,
                       focused: bool = True) -> dict:
    """The pattern's quadrants inside the window, its white border, the title
    bar of a server-side frame and the background outside; sample points
    under the cursor (x0, y0, x1, y1) are skipped."""
    x0, y0, w, h = window["x"], window["y"], window["width"], window["height"]
    samples = {"top_left": (x0 + w // 4, y0 + h // 4), "top_right": (x0 + 3 * w // 4, y0 + h // 4),
               "bottom_left": (x0 + w // 4, y0 + 3 * h // 4), "bottom_right": (x0 + 3 * w // 4, y0 + 3 * h // 4),
               "border": (x0 + 1, y0 + 1)}
    expected = dict(zip(("top_left", "top_right", "bottom_left", "bottom_right"), map(rgb, PATTERNS[pattern])))
    expected["border"] = rgb(BORDER)
    if decorated:
        samples["title"] = (x0 + 10, y0 - TITLE_HEIGHT // 2)
        expected["title"] = rgb(TITLE_FOCUSED) if focused else None
    top = y0 - (TITLE_HEIGHT + FRAME_BORDER if decorated else 0) - 8
    samples["background"] = (max(0, x0 - 12), max(0, top))
    expected["background"] = BACKGROUND

    def hidden(point):
        return cursor and cursor[0] <= point[0] < cursor[2] and cursor[1] <= point[1] < cursor[3]

    found = {name: image.at(*point) for name, point in samples.items() if not hidden(point)}
    wrong = {name: (found[name], expected[name]) for name in found if expected[name] is not None and
             found[name] != expected[name]}
    if wrong:
        raise RuntimeError(f"window image: {wrong} (found, expected) for pattern {pattern} at {window}")
    return {"samples": found}


class Driver:
    """What the feature sequence needs from a harness."""

    def key(self, name: str, down: bool) -> None: raise NotImplementedError
    def rel(self, dx: int, dy: int) -> None: raise NotImplementedError
    def button(self, down: bool) -> None: raise NotImplementedError
    def view(self) -> str: raise NotImplementedError
    def wait(self, pattern: str, what: str, timeout: float = 30.0) -> re.Match: raise NotImplementedError
    def image(self, name: str, sequence: int | None) -> Image | None: raise NotImplementedError

    def tap(self, name: str) -> None:
        self.key(name, True)
        self.key(name, False)


def run_features(driver: Driver, window: dict, pointer: list[int]) -> dict:
    """The third increment's features on a wlprobe window that shows pattern C
    (window: surface, x, y, width, height; pointer: the cursor's position,
    updated as the sequence moves it). Returns the evidence per feature."""
    result = {}
    s = window["surface"]

    def move_to(x: int, y: int) -> None:
        driver.rel(x - pointer[0], y - pointer[1])
        pointer[0], pointer[1] = x, y

    def cursor_box(hotspot=(1, 1), size=(16, 18)):
        return (pointer[0] - hotspot[0] - 1, pointer[1] - hotspot[1] - 1, pointer[0] + size[0], pointer[1] + size[1])

    # Keymap: the compositor's xkb_v1 keymap reached the client, which compiled it.
    text = driver.view()
    server = re.search(r"OK_COMPOSITOR keymap=xkb_v1 size=(\d+) digest=0x([0-9a-f]{8}) keys=(\d+)", text)
    client = re.search(r"OK_WL_CLIENT keymap=xkb_v1 size=(\d+) digest=0x([0-9a-f]{8}) sym_a=0x([0-9a-f]+)", text)
    if not server or not client or server.group(1, 2) != client.group(1, 2) or client.group(3) != "61":
        raise RuntimeError(f"keymap: compositor {server and server.group(0)} client {client and client.group(0)}")
    result["keymap"] = {"size": int(server.group(1)), "digest": f"0x{server.group(2)}", "keys": int(server.group(3)),
                        "client_sym_a": "0x61"}
    # Modifiers: Shift+A is XKB_KEY_A under the compositor's modifier state.
    driver.key("shift", True)
    driver.tap("a")
    driver.key("shift", False)
    driver.wait(r"OK_WL_CLIENT key=30 state=1 sym=0x41\n", "Shift+A as XKB_KEY_A at the client")
    driver.wait(r"OK_COMPOSITOR input=key code=42 state=0 focus=\d+ sym=0x[0-9a-f]+ mods=0x0\n", "Shift released")
    result["modifiers"] = {"shift_a": "0x41"}
    # Key repeat: KEY_W held 1.2 s; the client repeats on its timerfd.
    driver.key("w", True)
    time.sleep(1.2)
    driver.key("w", False)
    repeat = driver.wait(r"OK_WL_CLIENT repeat key=17 count=(\d+) rate=(\d+) delay=(\d+)\n", "the repeat count")
    if int(repeat.group(1)) < 5 or (int(repeat.group(2)), int(repeat.group(3))) != (REPEAT_RATE, REPEAT_DELAY):
        raise RuntimeError(f"key repeat: {repeat.group(0).strip()}")
    result["repeat"] = {"count": int(repeat.group(1)), "rate": REPEAT_RATE, "delay_ms": REPEAT_DELAY}
    # Cursor: the client's 16x16 cursor surface, hot spot 4,4.
    text = driver.view()
    client_cursor = re.search(r"OK_WL_CLIENT cursor=set size=16x16 hotspot=4,4 digest=0x([0-9a-f]{8})", text)
    server_cursor = [m for m in re.finditer(r"OK_COMPOSITOR cursor=surface surface=\d+ size=16x16 hotspot=4,4 "
                                            r"digest=0x([0-9a-f]{8})", text)]
    expected_cursor = pattern_digest("D", 16, 16)
    if not client_cursor or int(client_cursor.group(1), 16) != expected_cursor or not server_cursor or \
            int(server_cursor[-1].group(1), 16) != expected_cursor:
        raise RuntimeError("cursor: the client's cursor surface did not become the cursor image")
    result["cursor"] = {"digest": f"0x{expected_cursor:08x}"}
    # Decorations: server-side, as the client asked.
    if not re.search(rf"OK_COMPOSITOR decoration=server_side surface={s}\n", text) or \
            "OK_WL_CLIENT decoration=server_side" not in text:
        raise RuntimeError("decoration: no server-side decoration")
    result["decoration"] = {"mode": "server_side"}
    # Partial damage: only the redrawn rectangle is damaged and recomposed.
    driver.tap("d")
    damage = driver.wait(r"OK_WL_CLIENT damage=16,16,40x24 digest=0x([0-9a-f]{8})\n", "the client's damage")
    patch = digest_pixels([DAMAGE_COLOUR] * (40 * 24))
    if int(damage.group(1), 16) != patch:
        raise RuntimeError("partial damage: client digest differs from the rectangle's")
    want = rf"OK_COMPOSITOR frame=(\d+) sequence=(\d+) damage={window['x'] + 16},{window['y'] + 16},40x24 rects=1 " \
           rf"damage_digest=0x{patch:08x} "
    frame = driver.wait(want, "a frame that recomposed only the damaged rectangle")
    result["damage"] = {"rect": [window["x"] + 16, window["y"] + 16, 40, 24], "digest": f"0x{patch:08x}",
                        "compositor_frame": int(frame.group(1))}
    image = driver.image("damage", int(frame.group(2)))
    if image:
        got = image.at(window["x"] + 30, window["y"] + 28)
        if got != rgb(DAMAGE_COLOUR):
            raise RuntimeError(f"partial damage: the image shows {got} in the rectangle")
        if image.at(window["x"] + 12, window["y"] + 28) != rgb(PATTERNS["C"][0]):
            raise RuntimeError("partial damage: the pixels beside the rectangle changed")
    # Popup: positioned by its positioner relative to the parent.
    driver.tap("p")
    driver.wait(r"OK_WL_CLIENT popup=configured x=64 y=62 width=96 height=48\n", "the popup's configure")
    popup_digest = pattern_digest("E", 96, 48)
    driver.wait(rf"OK_WL_CLIENT popup=committed size=96x48 digest=0x{popup_digest:08x}\n", "the popup's content")
    mapped = driver.wait(rf"OK_COMPOSITOR popup=mapped surface=(\d+) parent={s} x=64 y=62 width=96 height=48 "
                         rf"abs_x=(-?\d+) abs_y=(-?\d+)\n", "the popup's placement")
    ax, ay = int(mapped.group(2)), int(mapped.group(3))
    if (ax, ay) != (window["x"] + 64, window["y"] + 62):
        raise RuntimeError(f"popup placed at {ax},{ay}")
    driver.wait(rf"OK_COMPOSITOR content surface={mapped.group(1)} frame=\d+ rect={ax},{ay},96x48 "
                rf"digest=0x{popup_digest:08x}\n", "the popup's content in a presented frame")
    record = content_check(driver.view(), int(mapped.group(1)), (ax, ay, 96, 48), popup_digest, "popup")
    image = driver.image("popup", record["vblank_sequence"])
    if image and image.at(ax + 24, ay + 12) != rgb(PATTERNS["E"][0]):
        raise RuntimeError(f"popup: the image shows {image.at(ax + 24, ay + 12)} in the popup")
    driver.tap("p")
    driver.wait(r"OK_WL_CLIENT popup=destroyed\n", "the popup's destruction")
    driver.wait(rf"OK_COMPOSITOR popup=unmapped surface={mapped.group(1)}\n", "the popup's unmap")
    result["popup"] = {"relative": [64, 62], "absolute": [ax, ay], "size": [96, 48], "digest": f"0x{popup_digest:08x}"}
    # Subsurface: synchronized, applied with the parent's commit.
    driver.tap("s")
    sub_digest = pattern_digest("F", 48, 32)
    driver.wait(rf"OK_WL_CLIENT subsurface=committed x=200 y=16 size=48x32 digest=0x{sub_digest:08x}\n",
                "the subsurface's commit")
    sub = driver.wait(rf"OK_COMPOSITOR subsurface=mapped surface=(\d+) parent={s} x=200 y=16 width=48 height=32\n",
                      "the subsurface's mapping")
    sx, sy = window["x"] + 200, window["y"] + 16
    driver.wait(rf"OK_COMPOSITOR content surface={sub.group(1)} frame=\d+ rect={sx},{sy},48x32 "
                rf"digest=0x{sub_digest:08x}\n", "the subsurface's content in a presented frame")
    record = content_check(driver.view(), int(sub.group(1)), (sx, sy, 48, 32), sub_digest, "subsurface")
    image = driver.image("subsurface", record["vblank_sequence"])
    if image and image.at(sx + 12, sy + 8) != rgb(PATTERNS["F"][0]):
        raise RuntimeError("subsurface: the image does not show it")
    driver.tap("s")
    driver.wait(r"OK_WL_CLIENT subsurface=destroyed\n", "the subsurface's destruction")
    driver.wait(rf"OK_COMPOSITOR subsurface=unmapped surface={sub.group(1)}\n", "the subsurface's unmap")
    result["subsurface"] = {"position": [200, 16], "size": [48, 32], "digest": f"0x{sub_digest:08x}"}
    # Move: drag the title bar by (+30, +20).
    move_to(window["x"] + 40, window["y"] - TITLE_HEIGHT // 2)
    driver.button(True)
    driver.wait(rf"OK_COMPOSITOR grab=move surface={s} ", "the move grab")
    move_to(pointer[0] + 30, pointer[1] + 20)
    driver.button(False)
    moved = driver.wait(rf"OK_COMPOSITOR toplevel=moved surface={s} x=(-?\d+) y=(-?\d+)\n", "the move's end")
    if (int(moved.group(1)), int(moved.group(2))) != (window["x"] + 30, window["y"] + 20):
        raise RuntimeError(f"move: window at {moved.group(1)},{moved.group(2)}")
    window = dict(window, x=window["x"] + 30, y=window["y"] + 20)
    result["move"] = {"to": [window["x"], window["y"]]}
    # Resize: drag the frame's bottom-right corner by (+40, +20): a configure
    # round trip, then the client's redraw at the new size.
    move_to(window["x"] + window["width"] + 2, window["y"] + window["height"] + 2)
    driver.button(True)
    driver.wait(rf"OK_COMPOSITOR grab=resize surface={s} ", "the resize grab")
    move_to(pointer[0] + 40, pointer[1] + 20)
    driver.button(False)
    width, height = window["width"] + 40, window["height"] + 20
    driver.wait(rf"OK_COMPOSITOR toplevel=resize-requested surface={s} width={width} height={height}\n",
                "the resize request")
    driver.wait(rf"OK_WL_CLIENT configured serial=\d+ width={width} height={height} resizing=0\n",
                "the client's final configure")
    driver.wait(rf"OK_WL_CLIENT frame=\d+ pattern=C size={width}x{height} digest=0x[0-9a-f]{{8}}\n",
                "the client's frame at the new size")
    window = dict(window, width=width, height=height)
    driver.wait(rf"OK_COMPOSITOR content surface={s} frame=\d+ rect={window['x']},{window['y']},{width}x{height} ",
                "the resized content in a presented frame")
    record = frame_checks(driver.view(), "C", window)
    image = driver.image("resized", record["vblank_sequence"])
    if image:
        record["image"] = check_window_image(image, "C", window, True, cursor_box())
    result["resize"] = {"size": [width, height], "digest": record["expected_digest"]}
    result["window"] = window
    return result
