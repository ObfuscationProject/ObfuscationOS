#!/usr/bin/env python3
"""Run the Wayland compositor (WT3.2) in a QEMU guest on seat0 and check
frames, input round trips and growing wl_shm pools end to end.

The guest boots the compositor fixture image (tools/package_compositor_fixture.py:
the distribution with /bin/compositor, /bin/wlprobe and /bin/wlgrow in its
boot archive) with a virtio-gpu, a seat keyboard and a seat mouse bound to
the GPU's console (so QMP events reach exactly them), and, as in
scripts/test_display_input.py, the board's other displays and input devices.
The compositor (static musl, Linux personality) takes the seat0 lease itself,
allocates the dumb buffer it composes into and runs libwayland's epoll event
loop. On the serial shell the harness runs two sessions:

    /bin/compositor --exit-with-client -- /bin/wlprobe
    /bin/compositor --exit-with-client -- /bin/wlgrow

Session 1 (wlprobe, a sealed pool, server-side decorations): for patterns
A, B and C, the client's digest, the digest this script computes from the
pattern and the compositor's content digest of the window in a presented
frame are equal, and the QMP screendump shows the pattern, its title bar and
the background; KEY_A (wl_keyboard), a pointer motion and BTN_LEFT
(wl_pointer) travel kernel -> compositor -> wlprobe. Then the third
increment's features (scripts/compositor_features.py): the XKB keymap the
compositor sent is the one wlprobe compiled (KEY_A is XKB_KEY_a, Shift+A
XKB_KEY_A), a held KEY_W repeats on wlprobe's timerfd, the cursor is
wlprobe's cursor surface, KEY_D damages and recomposes only a 40x24
rectangle, KEY_P maps a popup where its positioner puts it, KEY_S maps a
synchronized subsurface, the title bar moves the window and the frame's
corner resizes it through a configure round trip. KEY_ESC ends it.

Session 2 (wlgrow, an unsealed memfd pool that grows with ftruncate and
wl_shm_pool.resize, the compositor following with mremap): the same checks
for patterns D, E and F, each in a buffer of the grown part, advanced by
KEY_SPACE; the third pool size is no multiple of the page.

Both sessions must end with the client and the compositor exiting 0, the
compositor reaping the client through libwayland's signalfd SIGCHLD source,
and the lease released. scope=hardware here means emulated QEMU devices driven by
the guest; no physical machine is involved.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import re
import select
import shutil
import subprocess
import tempfile
import time

from compositor_features import (BACKGROUND, BORDER, PATTERNS, Driver, Image, check_window_image,  # noqa: F401
                                 frame_checks, pattern_digest, pattern_pixel, run_features, MAPPED)
from qemu_distro import command_for
from test_display_input import MMIO, Qmp, client_view, read_ppm, seat_devices

SESSIONS = (b"/bin/compositor --exit-with-client -- /bin/wlprobe\n",
            b"/bin/compositor --exit-with-client -- /bin/wlgrow\n")
FAILURES = (b"OK_TEST_FAIL ", b"OK_COMPOSITOR fail=", b"OK_WL_CLIENT fail=", b"OK_WL_GROW fail=", b"state=failed")
QCODE = {"esc": "esc", "w": "w", "p": "p", "a": "a", "s": "s", "d": "d", "shift": "shift", "spc": "spc"}


def check_screendump(path: Path, pattern: str, window: dict, mode: tuple[int, int], decorated: bool,
                     cursor: tuple | None = None) -> dict:
    width, height, pixels = read_ppm(path)
    if (width, height) != mode:
        raise RuntimeError(f"{path.name} is {width}x{height}, expected {mode[0]}x{mode[1]}")
    record = check_window_image(Image(width, height, pixels), pattern, window, decorated, cursor)
    record["size"] = [width, height]
    return record


def guest_command(qemu: Path, arch: str, kernel: Path, disk: Path, qmp: Path, native_profile: bool,
                  cpus: int = 1) -> list[str]:
    command = command_for(qemu, arch, kernel, disk, "none", native_profile=native_profile, cpus=cpus)
    command = ["ramfb,id=ramfb0" if item == "ramfb" else item for item in command]
    bus = "device" if arch in MMIO else "pci"
    # The seat mouse is bound to the GPU console like the seat keyboard, so
    # QMP pointer events sent to gpu0 reach it and no other mouse.
    extra = [*seat_devices(arch), "-device", f"virtio-mouse-{bus},id=seatmouse,display=gpu0"]
    command = [command[0], *extra, *command[1:]] if arch in MMIO else [*command, *extra]
    return [*command, "-qmp", f"unix:{qmp},server=on,wait=off"]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path, help="The compositor fixture's kernel.bin")
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path, help="New directory for the log, screendumps and result")
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--timeout", type=float, default=600)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    serial = bytearray()
    result: dict = {"architecture": args.arch, "scope": "hardware (QEMU emulated devices)", "status": "running"}
    with tempfile.TemporaryDirectory(prefix="ok-comp-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        qmp_path = Path(directory) / "qmp.sock"
        command = guest_command(args.qemu.resolve(), args.arch, args.kernel.resolve(), disk, qmp_path,
                                args.native_profile)
        result["command"] = command
        process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        assert process.stdin is not None and process.stdout is not None
        deadline = time.monotonic() + args.timeout

        def receive_until(predicate, what: str):
            while not predicate():
                if time.monotonic() >= deadline:
                    raise RuntimeError(f"timeout waiting for {what}")
                readable, _, _ = select.select([process.stdout], [], [], 0.1)
                if not readable:
                    continue
                chunk = os.read(process.stdout.fileno(), 4096)
                if not chunk:
                    raise RuntimeError(f"QEMU exited while waiting for {what}")
                serial.extend(chunk)
                for bad in FAILURES:
                    if bad in serial:
                        raise RuntimeError(f"guest failure marker {bad.decode().strip()}")

        start = 0

        def view() -> str:
            return client_view(bytes(serial[start:])).decode(errors="replace").replace("\r", "")

        def client_line(pattern: str):
            # A whole line: the serial console delivers it in pieces.
            return re.search(rf"OK_WL_(?:CLIENT|GROW) frame=\d+ pattern={pattern} size=\d+x\d+(?: offset=\d+)? "
                             rf"digest=0x[0-9a-f]{{8}}\n", view())

        try:
            qmp = Qmp(qmp_path, deadline)
            receive_until(lambda: b"OK_DISTRIBUTION boot=complete" in serial and b"oksh> " in serial, "the shell")
            result["sessions"] = []
            for index, command_line in enumerate(SESSIONS):
                start = len(serial)
                process.stdin.write(command_line)
                process.stdin.flush()
                session = {"command": command_line.decode().strip(), "frames": {}, "screendumps": {}}
                result["sessions"].append(session)
                grow = index == 1
                first = "D" if grow else "A"
                receive_until(lambda: client_line(first) is not None, f"the first frame of session {index + 1}")
                transcript = view()
                lease = re.search(r"OK_COMPOSITOR seat lease=pass generation=(\d+) display=(\S+) node=(\S+) "
                                  r"mode=(\d+)x(\d+) pitch=\d+ refresh_mhz=\d+ inputs=(\d+)", transcript)
                if not lease or lease.group(2) != "virtio-gpu0":
                    raise RuntimeError(f"the compositor did not lease virtio-gpu0: {lease.group(0) if lease else 'no lease line'}")
                mode = (int(lease.group(4)), int(lease.group(5)))
                inputs = re.findall(r"OK_COMPOSITOR input index=\d+ device=(\S+) node=(\S+) capabilities=0x[0-9a-f]+",
                                    transcript)
                mapped = MAPPED.search(transcript)
                if not mapped or mapped.group(2) not in ("wlprobe", "wlgrow"):
                    raise RuntimeError("the compositor did not map the client's toplevel")
                window = {"surface": int(mapped.group(1)), "x": int(mapped.group(3)), "y": int(mapped.group(4)),
                          "width": int(mapped.group(5)), "height": int(mapped.group(6))}
                decorated = mapped.group(7) == "server"
                if decorated == grow:
                    raise RuntimeError(f"decoration {mapped.group(7)} for {mapped.group(2)}")
                pointer = [mode[0] // 2, mode[1] // 2]
                session.update({"lease": {"display": lease.group(2), "node": lease.group(3), "mode": list(mode),
                                          "generation": int(lease.group(1))},
                                "inputs": [{"device": d, "node": n} for d, n in inputs], "window": window})
                if not {"virtio-input0", "virtio-input1"} <= {d for d, _ in inputs}:
                    raise RuntimeError(f"the seat keyboard and mouse (virtio-input0/1) are not both open: {inputs}")

                def cursor_box():
                    return (pointer[0] - 5, pointer[1] - 5, pointer[0] + 20, pointer[1] + 20)

                def screendump(name: str) -> Path:
                    time.sleep(0.3)  # the flush has completed; let QEMU refresh the console surface
                    dump = out / f"session{index + 1}-{name}.ppm"
                    qmp.command("screendump", filename=str(dump), device="gpu0")
                    return dump

                def verify(pattern: str):
                    session["frames"][pattern] = frame_checks(view(), pattern, window)
                    session["screendumps"][pattern] = check_screendump(screendump(pattern), pattern, window, mode,
                                                                       decorated, cursor_box())

                def key(qcode, down):
                    return {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}}

                def tap(qcode):
                    for down in (True, False):
                        qmp.command("input-send-event", device="gpu0", events=[key(qcode, down)])

                class Guest(Driver):
                    def key(self, name: str, down: bool) -> None:
                        qmp.command("input-send-event", device="gpu0", events=[key(QCODE[name], down)])

                    def rel(self, dx: int, dy: int) -> None:
                        qmp.command("input-send-event", device="gpu0",
                                    events=[{"type": "rel", "data": {"axis": "x", "value": dx}},
                                            {"type": "rel", "data": {"axis": "y", "value": dy}}])

                    def button(self, down: bool) -> None:
                        qmp.command("input-send-event", device="gpu0",
                                    events=[{"type": "btn", "data": {"down": down, "button": "left"}}])

                    def view(self) -> str:
                        return view()

                    def wait(self, pattern: str, what: str, timeout: float = 30.0):
                        found = []
                        receive_until(lambda: found.append(re.search(pattern, view())) or found[-1] is not None, what)
                        return found[-1]

                    def image(self, name: str, sequence):
                        width, height, pixels = read_ppm(screendump(name))
                        return Image(width, height, pixels)

                verify(first)
                if not grow:
                    tap("a")
                    receive_until(lambda: client_line("B") is not None, "wlprobe's pattern B after KEY_A")
                    text = view()
                    if "OK_COMPOSITOR input=key code=30 state=1" not in text or "OK_WL_CLIENT key=30 state=1" not in text:
                        raise RuntimeError("KEY_A did not travel compositor -> wlprobe")
                    session["keyboard"] = {"code": 30}
                    verify("B")
                    Guest().rel(6, 4)
                    pointer[0] += 6
                    pointer[1] += 4
                    receive_until(lambda: "OK_WL_CLIENT pointer=motion" in view(), "wl_pointer motion at wlprobe")
                    for down in (True, False):
                        qmp.command("input-send-event", device="gpu0",
                                    events=[{"type": "btn", "data": {"down": down, "button": "left"}}])
                    receive_until(lambda: client_line("C") is not None, "wlprobe's pattern C after BTN_LEFT")
                    text = view()
                    motion = re.search(r"OK_WL_CLIENT pointer=motion x=(-?\d+) y=(-?\d+)", text)
                    if not re.search(r"OK_COMPOSITOR input=button code=272 state=1 focus=[1-9]", text) or \
                            not re.search(r"OK_WL_CLIENT button=272 state=1", text) or not motion:
                        raise RuntimeError("the pointer motion and BTN_LEFT did not travel compositor -> wlprobe")
                    session["pointer"] = {"button": 272, "motion": [int(motion.group(1)), int(motion.group(2))]}
                    verify("C")
                    session["features"] = run_features(Guest(), window, pointer)
                else:
                    for pattern in ("E", "F"):
                        tap("spc")
                        receive_until(lambda: client_line(pattern) is not None, f"wlgrow's pattern {pattern}")
                        verify(pattern)
                    text = view()
                    sizes = [int(size) for size in re.findall(r"OK_WL_GROW pool=(?:created|grown) size=(\d+)", text)]
                    if "sealed=no" not in text or len(sizes) != 3 or sizes[2] % 4096 == 0 or sizes != sorted(sizes):
                        raise RuntimeError(f"wlgrow's pool did not grow unsealed in three steps: {sizes}")
                    session["pool_sizes"] = sizes
                tap("esc")
                receive_until(lambda: re.search(r"OK_COMPOSITOR exit=\S+ client_exit=\S+ frames=\d+\n", view())
                              is not None, f"the end of session {index + 1}")
                text = view()
                spawned = re.search(r"OK_COMPOSITOR client=spawned pid=(\d+)", text)
                if not spawned or not re.search(rf"OK_COMPOSITOR sigchld=signalfd pid={spawned.group(1)} status=0\n",
                                                text):
                    raise RuntimeError(f"session {index + 1}: the client was not reaped through the signalfd source")
                session["sigchld"] = {"pid": int(spawned.group(1)), "source": "signalfd"}
                release = re.search(r"OK_COMPOSITOR release=(\S+) presents=(\d+)", text)
                client_exit = "OK_WL_GROW exit=0" if grow else "OK_WL_CLIENT exit=0"
                if not release or release.group(1) != "pass" or client_exit not in text or \
                        not re.search(r"OK_COMPOSITOR exit=0 client_exit=0 frames=\d+", text):
                    raise RuntimeError(f"unclean end of session {index + 1}: {release.group(0) if release else 'no release'}")
                session["presents"] = int(release.group(2))
                receive_until(lambda: view().rfind("oksh> ") > view().find("OK_COMPOSITOR exit="), "the prompt")
            result["status"] = "passed"
            first, second = result["sessions"]
            features = first["features"]
            print(f"PASS scope=hardware arch={args.arch} display=virtio-gpu0 mode={first['lease']['mode'][0]}x"
                  f"{first['lease']['mode'][1]} frames=A,B,C,D,E,F keyboard=pass pointer=pass "
                  f"keymap={features['keymap']['size']} repeat={features['repeat']['count']} cursor=pass damage=pass "
                  f"popup=pass subsurface=pass decoration=server_side move=pass "
                  f"resize={features['resize']['size'][0]}x{features['resize']['size'][1]} sigchld=signalfd "
                  f"pool_sizes={','.join(map(str, second['pool_sizes']))} presents={first['presents']}+{second['presents']}",
                  flush=True)
            return 0
        except BaseException as error:
            result["status"] = "failed"
            result["error"] = repr(error)
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            return 1
        finally:
            end = time.monotonic() + 1.0
            while process.poll() is None and time.monotonic() < end:
                readable, _, _ = select.select([process.stdout], [], [], 0.1)
                if readable:
                    chunk = os.read(process.stdout.fileno(), 4096)
                    if not chunk:
                        break
                    serial.extend(chunk)
            if process.poll() is not None:
                serial.extend(process.stdout.read() or b"")
                result["qemu_exit"] = process.returncode
            process.terminate()
            try:
                process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            (out / "serial.log").write_bytes(serial)
            (out / "result.json").write_text(json.dumps(result, indent=2, default=list) + "\n")


if __name__ == "__main__":
    raise SystemExit(main())
