#!/usr/bin/env python3
"""The system's desktop on the display of a Linux graphics driver in a driver
domain (scope=hardware: QEMU emulated devices; docs/DRIVER_MODULES.md).

  test_linux_desktop.py --arch x86_64 --qemu QEMU --kernel kernel.bin --rootfs rootfs.desktop.img
                        --reference REFERENCE --probe bootstrap.elf --out DIR [--smp 4] [--network-driver] [--load 60]

The image is `rootfs-desktop` with the native desktop. Its boot archive carries
the virtio_gpu package of the liblinux repository (--linux_graphics_driver=FILE)
and the kernel is a debug build with --liblinux=y. A virtio-gpu is the only
card. The probe is tests/musl/graphics_static.c, REFERENCE a host build of
tools/build_desktop.py.

  account   the greeter on the display that the domain offers, pixel by pixel
  desktop   the session, a terminal and an editor with typed text
  server    a Linux display server's requests take the screen and give it back
  load      with --load: buffers, fences and threads on /dev/dri from two programs,
            downloads compared byte by byte, and typing, all at once
  restart   the driver ends under the running desktop, twice. A program's open
            files report the loss, and its mappings never show other memory.
            Typing goes on, and the next driver shows the whole picture
  recovery  the compositor is killed: its successor gets the lease and the display
  shut down from the panel; QEMU exits by itself and e2fsck finds the root clean

The downloads need the network programs in the image (--net_services_build).
With --network-driver the image also has the virtio_net package, so that two
domains run, and the network's driver must outlive the ends of the other.
Every picture is compared with the hosted reference's pixels.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile
import time
import traceback

import desktop_session as ds
import desktop_shell as shell
from qemu_desktop import check_desktop_smp
import test_desktop_apps as apps
import test_desktop_shell as gate
import test_desktop_workflow as day
from test_session_devices import install

ATTACHED = r"^OK_LIBLINUX graphics=attached$"
ENDED = r"^OK_LIBLINUX graphics_end=(\w+) "
NETWORK = r"^OK_LIBLINUX net=attached$"
# The kernel allows four starts in a row, and a healthy minute starts the count anew.
RESTARTS = 2
RESTART_LIMIT_MS = 10000


def own_line(command: list[str]) -> list[str]:
    """The place of the network card that its driver domain expects, and no other card on its interrupt line."""
    free = iter(slot for slot in range(3, 32) if slot % 4)
    return [word if not re.match(r"[\w-]+-pci(-\w+)?,|[\w-]+-pci$", word)
            else f"{word},addr=0x8,romfile=" if word.startswith("virtio-net-pci")
            else f"{word},addr={next(free):#x}" for word in command]


def judge_domains(text: str, restarts: int, network: bool) -> str | None:
    """What the kernel's lines of a whole run say against the drivers, if anything."""
    ends = re.findall(ENDED, text, re.M)
    if "OK_LIBLINUX screen=offered" not in text:
        return "the driver offered no display"
    if ends != ["fault"] * restarts or text.count("OK_LIBLINUX graphics=inject-fault") != restarts:
        return f"the graphics driver ended {len(ends)} times instead of {restarts}: {ends}"
    if len(re.findall(ATTACHED, text, re.M)) != restarts + 1:
        return "the graphics driver did not come back each time"
    if network and (len(re.findall(NETWORK, text, re.M)) != 1 or "OK_LIBLINUX net_end=" in text):
        return "the network driver did not run through"
    violations = [int(count) for count in re.findall(r"\bviolations=(\d+)", text)]
    return f"lock violations {violations}" if any(violations) else None


class Guest(day.Guest):
    def machine(self, args, disk: Path, qmp_path: Path) -> tuple[list[str], tuple[int, ...]]:
        command, inherited = super().machine(args, disk, qmp_path)
        command = [word.replace("virtio-gpu-pci,", args.card + ",") for word in command]
        return own_line(command) if args.network_driver else command, inherited

    def probe(self, mode: str) -> None:
        self.console(f"/root/graphics {mode}".rstrip())


def account(g: Guest) -> dict:
    # A driver that is refused leaves the greeter without a card, so say that first.
    g.until(lambda: "OK_LIBLINUX package=" in g.view() or "OK_GREETER ready " in g.view(), "the driver's package")
    g.expect(r"^OK_LIBLINUX screen=offered$", "a display of the driver domain")
    gate.account(g)
    ready = g.expect(r"^OK_WINDOW_COMPOSITOR ready display=liblinux mode=(\d+)x(\d+)$", "the compositor on it")
    if tuple(map(int, ready.groups())) != tuple(g.mode) or g.count(r"^OK_SEAT_DEVICE name=\w[\w-]* node=/dev/display"):
        raise RuntimeError("another display took part")
    # A larger screen shows a desktop of the largest size that the seat's buffers have.
    if g.mode != tuple(min(*pair) for pair in zip(map(int, g.args.size.split("x")), (1920, 1080))):
        raise RuntimeError(f"a desktop of {g.mode} on a screen of {g.args.size}")
    if g.args.network_driver:
        g.expect(NETWORK, "the network's driver domain")
    if g.args.load:
        g.expect(r"^netd: configured eth0 \w+ \S+ .* applied", "the network configured")
    return {"mode": list(g.mode)}


def desktop(g: Guest) -> dict:
    gate.desktop(g, 1)
    g.use_tablet()
    g.quiet()
    g.screen("desktop", {"panel": (0, 0)}, [])
    day.started(g, "terminal", "OK_TERM")
    day.output(g, "echo shown-$((6*7))", r"^shown-42$", "a command in the terminal")
    day.started(g, "editor", "OK_EDIT")
    g.type("on a linux driver\n", "editor")
    result = day.editor_window(g, "typed")
    console(g)
    return result


def console(g: Guest) -> None:
    """The administrator on the serial console, for the probe."""
    at = 0
    for answer, pattern in ((None, rb"Login: "), ("root", rb"Password: "), (gate.PASSWORD, rb"oksh> ")):
        if answer:
            g.console(answer)
        g.until(lambda: re.search(pattern, bytes(g.serial[at:])) is not None, "the serial login")
        at = len(g.serial)


def verdicts(g: Guest) -> int:
    failed = re.search(r"GRAPHICS_FAIL [^\n]*", g.text())
    if failed:
        raise RuntimeError(failed[0])
    return g.count(r"^(?:oksh> )?GRAPHICS_PASS ")


def typed(g: Guest, text: str, name: str) -> dict:
    """The editor takes text and the screen shows it, with the panel above."""
    day.show(g, "editor")
    g.type(text + "\n", "editor")
    result = day.editor_window(g, name)
    shell.write_png(g.out / f"{name}.ppm", g.out / f"{name}.png")
    g.screen(f"{name}-panel", {"panel": (0, 0)}, [])
    return result


def server(g: Guest) -> dict:
    done = verdicts(g)
    g.probe("")
    g.until(lambda: "GRAPHICS_STEP many" in g.text(), "the probe's own picture")
    g.until(lambda: verdicts(g) > done, "the end of the display server")
    # Nothing has changed, so the driver itself has to bring the picture back.
    g.quiet()
    g.screen("given-back", {"panel": (0, 0)}, [])
    return typed(g, "after a display server", "server")


def load(g: Guest) -> dict:
    done, seconds = verdicts(g), g.args.load
    day.show(g, "terminal")
    g.type(f"fetch -o first.bin {day.URL} >fetch.log 2>&1; wc -c <first.bin; n=0; bad=0; while [ ! -e stop ]; do "
           f"fetch -o next.bin {day.URL} >fetch.log 2>&1 && cmp first.bin next.bin && n=$((n+1)) || bad=$((bad+1)); done\n",
           "terminal")
    g.until(lambda: b"\n49152\r" in day.spoken(g), "the first download")
    for _ in range(2):
        g.probe(f"load {seconds} &")
        g.pump(0.5)
    day.show(g, "editor")
    keys = 0
    until = time.monotonic() + seconds
    while time.monotonic() < until or not keys:
        g.type("under load ", "editor")
        keys += 11
        verdicts(g)
    g.until(lambda: verdicts(g) >= done + 2, "the end of both programs")
    rounds = list(map(int, re.findall(r"GRAPHICS_LOAD rounds=(\d+)", g.text())))
    day.show(g, "terminal")
    # The shell reads the question after the loop. Another CPU's report can split an answer on the
    # serial line, so ask again.
    g.console("touch /home/ann/stop")
    answers: list = []
    while not answers:
        g.type("echo same=$n,$bad.\n", "terminal")
        limit = time.monotonic() + 30
        while not answers and time.monotonic() < limit:
            g.pump(0.2)
            answers = re.findall(rb"\nsame=(\d+),(\d+)\.", day.spoken(g))
        if time.monotonic() > g.deadline:
            raise RuntimeError("no end of the downloads")
    same, bad = map(int, answers[0])
    if bad or not same or min(rounds) < 1:
        raise RuntimeError(f"downloads={same} wrong={bad} rounds={rounds}")
    return typed(g, "after the load", "load") | {"downloads": same, "rounds": rounds, "keys": keys}


def restart(g: Guest) -> dict:
    result: dict = {"guest_ms": []}
    windows = ds.native_window(g.text(), "editor")
    for turn in range(1, RESTARTS + 1):
        day.show(g, "editor")
        done, attached = verdicts(g), g.count(ATTACHED)
        g.probe("restart")
        g.until(lambda: g.count(ENDED) == turn, "the end of the driver")
        g.type("typed meanwhile ", "editor")
        g.expect(ATTACHED, "the driver again", attached + 1)
        g.until(lambda: verdicts(g) > done, "the program that held the old files")
        milliseconds = int(re.findall(r"GRAPHICS_RESTART ms=(\d+)", g.text())[-1])
        if milliseconds > RESTART_LIMIT_MS:
            raise RuntimeError(f"new files came after {milliseconds} ms")
        result["guest_ms"].append(milliseconds)
        # The picture of the next driver as it is, before anything new is drawn.
        day.editor_window(g, f"restart-{turn}-same")
        typed(g, f"driver {turn + 1}", f"restart-{turn}")
        if ds.native_window(g.text(), "editor") != windows:
            raise RuntimeError("the editor's window moved")
    return result


def recovery(g: Guest) -> None:
    g.tap("s", "ctrl", ("OK_EDIT ev=", 4))
    g.expect(r"^OK_EDIT io=save path=\w+ result=0 ", "the text saved")
    day.show(g, "terminal")
    g.type("exit\n", "terminal")
    g.until_tasks(lambda tasks: tasks == [("org.obfuscationos.editor", 1)], "only the editor left")
    day.recovery(g)
    if g.count(r"^OK_WINDOW_COMPOSITOR ready display=") != g.count(r"^OK_WINDOW_COMPOSITOR ready display=liblinux "):
        raise RuntimeError("the next compositor took another display")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("x86_64",))
    for name in ("qemu", "kernel", "rootfs", "reference", "probe"):
        parser.add_argument(f"--{name}", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path, help="New directory for logs, pictures and the result")
    parser.add_argument("--smp", type=int, default=1, help="Number of guest CPUs (default 1)")
    parser.add_argument("--size", default="1024x768", help="The screen that the card reports (default 1024x768)")
    parser.add_argument("--card", default="virtio-gpu-pci", choices=("virtio-gpu-pci", "virtio-vga"),
                        help="virtio-vga is also the firmware's VGA card until the driver takes it")
    parser.add_argument("--memory", help="RAM as QEMU takes it, such as 1024M (default: the profile's)")
    parser.add_argument("--network-driver", action="store_true", help="The image has the virtio_net package too")
    parser.add_argument("--load", type=int, default=0, metavar="SECONDS")
    parser.add_argument("--timeout", type=float, default=2400)
    args = parser.parse_args()
    if not re.fullmatch(r"[1-9]\d{2,3}x[1-9]\d{2,3}", args.size):
        parser.error("--size is WIDTHxHEIGHT")
    args.clock_offset, args.native_profile = 0, False
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    apps.FAILURES += (b"OK_WINDOW_COMPOSITOR fail=", b"OK_GREETER fail=", b"OK_DESKTOP fail=", b"result=errno=",
                      b"OK_LIBLINUX package=refused", b"PANIC")
    result: dict = {"architecture": args.arch, "cpus": args.smp, "scope": "hardware (QEMU emulated devices)",
                    "status": "running", "rootfs_sha256": ds.sha256_file(args.rootfs),
                    "kernel_sha256": ds.sha256_file(args.kernel), "steps": {}}
    steps = [("account", account), ("desktop", desktop), ("server", server)]
    steps += [("load", load)] if args.load else []
    steps += [("restart", restart), ("recovery", recovery)]
    guest = None
    with tempfile.TemporaryDirectory(prefix="ok-linux-desktop-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        install(disk, Path(directory), {"/root/graphics": args.probe.read_bytes()}, mode="0755")
        ds.enable_reports(disk)
        try:
            guest = Guest(args, disk, Path(directory) / "qmp.sock", out, "boot")
            result["command"] = guest.command
            for name, step in steps:
                began = time.monotonic()
                print(f"{name}:", flush=True)
                details = step(guest)
                result["steps"][name] = {"seconds": round(time.monotonic() - began, 1)} | (details or {})
            guest.powered_off()
            guest.stop()
            wrong = judge_domains(guest.text(), RESTARTS, args.network_driver)
            if wrong:
                raise RuntimeError(wrong)
            if args.smp > 1:
                result["smp"] = check_desktop_smp(guest.serial, args.arch, args.smp)
            result["replay"] = shell.replay(guest.tools(), shell.frames(guest.text(), None, guest.mode), guest.entries,
                                            out / "replay.txt", [f"users {gate.ADMINISTRATOR},{gate.USER}", f"lock {gate.USER}"])
            day.clean(disk, out, "boot")
            result["status"] = "passed"
            print(f"LINUX_DESKTOP PASS scope=hardware arch={args.arch} cpus={args.smp} steps={','.join(result['steps'])} "
                  f"restarts={RESTARTS} frames={result['replay']['frames']} "
                  f"seconds={sum(step['seconds'] for step in result['steps'].values()):.0f}", flush=True)
            return 0
        except BaseException as error:
            result["status"], result["error"], result["traceback"] = "failed", repr(error), traceback.format_exc()
            result["qemu_status"] = guest.process.poll() if guest is not None else None
            print(f"LINUX_DESKTOP FAIL arch={args.arch} cpus={args.smp}: {error}", flush=True)
            if guest is not None and guest.process.poll() is None:
                try:
                    shell.write_png(guest.screendump("failure"), out / "failure.png")
                except Exception:  # the first error is the one to report
                    pass
            return 1
        finally:
            if guest is not None:
                guest.stop()
            (out / "result.json").write_text(json.dumps(result, indent=2, default=str, ensure_ascii=False) + "\n")


if __name__ == "__main__":
    sys.exit(main())
