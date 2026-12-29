#!/usr/bin/env python3
"""Guest gate of the clipboard and the task manager (scope=hardware: QEMU
emulated devices; docs/DESKTOP_APPS.md). The image, the devices and the
reference renderer are those of scripts/test_desktop_apps.py.

Boot 1, on the serial shell:

  clipboard  the compositor with wledit on a new file and wlterm. In the
             terminal `echo clip$((6*7))` and the first line of the CJK
             sample; a double click selects clip42, Ctrl+Shift+C copies it, a
             click into the editor and Ctrl+V pastes it; the sample's
             ideographs follow by a drag. Ctrl+S saves, Ctrl+Q quits.
  runaway    two busy loops, one of which ignores SIGTERM, and wltasks: PID 1
             is refused; the first loop ends when asked, the second only by
             the forced end. The CPU shares must show the loops at the top.

Every frame both clients and wltasks reported must equal the reference
renderer's, and the last ones the screendump. Then QEMU is killed without a
shutdown and debugfs must read the pasted document on the host.

With --procps BINARY, a static BusyBox of the guest's architecture that has
ps, top, free, uptime and pidof is put into the image, and these must work on
the kernel's /proc (tools this repository does not build).
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
import tempfile
import time
import traceback
from pathlib import Path

import desktop_session as ds
from test_desktop_apps import COMPOSITOR, SAMPLE, Guest, boot, checkpoint, end_session, strip

DOCUMENT = "/root/copied.txt"
HANZI = "中文显示测试"
CONTENT = f"clip42\n{HANZI}\n"


def buttons(guest: Guest, *states: bool) -> None:
    """Presses and releases, then their confirmation: the keyboard is another
    device, whose events may overtake these."""
    before = guest.view().count("OK_COMPOSITOR input=button ")
    for down in states:
        guest.qmp.command("input-send-event", device="gpu0",
                          events=[{"type": "btn", "data": {"down": down, "button": "left"}}])
    guest.until(lambda: guest.view().count("OK_COMPOSITOR input=button ") == before + len(states), "the compositor's buttons")


def at(guest: Guest, x: int, y: int) -> None:
    guest.until(lambda: re.findall(r"OK_COMPOSITOR frame=.* pointer=(-?\d+,-?\d+)\n", guest.view())[-1:] == [f"{x},{y}"],
                f"a frame with the pointer at {x},{y}")


def move(guest: Guest, x: int, y: int) -> None:
    guest.pointer(-9999, -9999)
    at(guest, 0, 0)
    guest.pointer(x, y)
    at(guest, x, y)


def click(guest: Guest, point: tuple[int, int], count: int = 1) -> None:
    move(guest, *point)
    buttons(guest, *[True, False] * count)


def drag(guest: Guest, start: tuple[int, int], end: tuple[int, int]) -> None:
    move(guest, *start)
    buttons(guest, True)
    guest.settle(1.0, "OK_")  # a title press: the client asks for the move
    guest.pointer(end[0] - start[0], end[1] - start[1])
    at(guest, *end)
    buttons(guest, False)
    guest.settle(0.5, "OK_COMPOSITOR frame=")


def copy_from_terminal(guest: Guest, copies: int) -> None:
    for name in ("ctrl", "shift", "c"):
        guest.key(name, True)
    for name in ("c", "shift", "ctrl"):
        guest.key(name, False)
    guest.until(lambda: len(re.findall(r"OK_TERM copy bytes=\d+ fnv=0x[0-9a-f]{8} result=0\n", guest.view())) == copies,
                f"copy {copies}")


def clipboard_session(guest: Guest, reference: dict) -> dict:
    guest.shell(f"{COMPOSITOR} /bin/sh -c '/bin/wledit --size 360x200 {DOCUMENT} & exec /bin/wlterm --cols 50 --rows 7'")
    guest.until(lambda: "OK_EDIT io=load" in guest.view() and "OK_EDIT frame=" in guest.view() and
                ds.TERM_FRAME.search(guest.view()) is not None and
                len(ds.MAPPED.findall(guest.view())) == 2, "both windows")
    guest.settle(2.0)

    def place(app: str, x: int, y: int) -> tuple[int, int, int, int]:
        for _ in range(3):  # a slow client may ask after the release
            window = ds.window_of(guest.view(), app)
            if window[:2] == (x, y):
                break
            drag(guest, (window[0] + 250, window[1] + 10), (x + 250, y + 10))  # clear of the other window
        window = ds.window_of(guest.view(), app)
        if window[:2] != (x, y):
            raise RuntimeError(f"the {app} window is at {window[:2]} after a drag of its title to {(x, y)}")
        return window

    # Both open in the middle: the one on top first, clear of the other's title.
    order = [m.group(2).rsplit(".", 1)[1] for m in ds.MAPPED.finditer(guest.view())]
    places = {"terminal": (4, 4), "editor": (4, 250)}
    windows = {app: place(app, *places[app]) for app in reversed(order)}
    terminal, editor = windows["terminal"], windows["editor"]
    if terminal[1] + terminal[3] > editor[1]:
        raise RuntimeError(f"the windows overlap: {windows}")

    def screen() -> dict:
        return ds.terminal_script(guest.view())[1]["screen"]

    def cell(needle: str, end: bool = False) -> tuple[int, int]:
        summary = ds.terminal_script(guest.view())[1]
        row, text = next((r, t) for r, t in summary["screen"].items() if t["text"].startswith(needle))
        x, y = ds.cell_point(summary, row, 2 * len(needle) if end else 0)
        return terminal[0] + x, terminal[1] + y

    click(guest, (terminal[0] + 200, terminal[1] + terminal[3] - 20))
    guest.type("echo clip$((6*7))\n", "terminal")
    guest.until(lambda: any(row["text"] == "clip42" for row in screen().values()), "clip42 from the shell")
    guest.type(f"head -n 1 {SAMPLE}\n", "terminal")
    guest.until(lambda: any(row["text"].startswith(HANZI) for row in screen().values()), "the CJK sample")
    guest.settle(1.5)

    into_editor = (editor[0] + 40, editor[1] + editor[3] - 60)

    def paste(count: int) -> None:
        click(guest, into_editor)
        guest.tap("end", "ctrl", ("OK_EDIT ev=", 4))
        guest.chord("v", "ctrl")
        guest.until(lambda: len(re.findall(r"OK_EDIT ev=\d+ paste=", guest.view())) == count, f"paste {count}")
        guest.tap("ret", None, ("OK_EDIT ev=", 2))

    click(guest, cell("clip42"), 2)
    copy_from_terminal(guest, 1)
    paste(1)
    drag(guest, cell(HANZI), cell(HANZI, end=True))
    copy_from_terminal(guest, 2)
    paste(2)
    pasted = [bytes.fromhex(h).decode() for h in re.findall(r"OK_EDIT ev=\d+ paste=([0-9a-f]+) ", guest.view())]
    if pasted != ["clip42", HANZI]:
        raise RuntimeError(f"pasted {pasted}")
    guest.chord("s", "ctrl")
    guest.until(lambda: "OK_EDIT io=save" in guest.view(), "the save")
    saved = checkpoint(guest, "editor", "clipboard-editor", reference, alone=False)
    last = saved["summary"]["frames"][-1]
    if last["dirty"] or last["fnv"] != f"{ds.fnv1a(CONTENT.encode()):08x}":
        raise RuntimeError(f"the saved frame is not the pasted document: {last}")
    shown = checkpoint(guest, "terminal", "clipboard-terminal", reference, alone=False)
    if shown["summary"]["frames"][-1]["select"] == "-":
        raise RuntimeError("the terminal shows no selection")
    guest.tap("q", "ctrl")
    guest.until(lambda: "OK_EDIT exit=0" in guest.view(), "the editor's exit")
    click(guest, (terminal[0] + 200, terminal[1] + terminal[3] - 20))
    guest.type("exit\n", "terminal")
    end = end_session(guest, "OK_TERM exit=0")
    return {"pasted": pasted, "editor": strip(saved), "terminal": strip(shown), **end}


def samples(text: str) -> list[dict]:
    """Each sample as {pid: fields}."""
    result = []
    for record in ds.task_records(text, live=True):
        match = re.fullmatch(r"OK_TASKS ev=\d+ sample=([0-9a-f]+)", record)
        if not match:
            continue
        data = match[1]
        rows = {}
        for line in bytes.fromhex(data).decode().splitlines():
            if line.startswith("T "):
                total = [int(v) for v in line.split()[1:]]
            elif line.startswith("P "):  # the other lines are totals and details
                pid, parent, uid, state, may, start, ticks, resident, user, name = line.split(" ", 10)[1:]
                rows[int(pid)] = {"uid": int(uid), "state": state, "may": int(may), "ticks": int(ticks),
                                  "resident_kb": int(resident), "user": user, "name": name}
        result.append({"total": total, "rows": rows})
    return result


def runaway_session(guest: Guest, reference: dict) -> dict:
    loops = ("trap \"\" TERM; while :; do :; done", "while :; do :; done")
    for loop in loops:
        guest.shell(f"/bin/sh -c '{loop}' &")
        guest.until(lambda: "oksh> " in guest.view(), "the prompt after a background loop")
    guest.shell(f"{COMPOSITOR} /bin/wltasks --interval 5000")
    guest.until(lambda: re.search(r"OK_TASKS frame=\d+ events=\d+ tasks=\d+ shown=\d+ ", guest.view()) is not None and
                len(samples(guest.view())) >= 3, "three samples")

    def state() -> dict:
        found = re.findall(r"OK_TASKS frame=\d+ events=(\d+) tasks=(\d+) shown=(\d+) selected=(\d+) step=(\d+) ", guest.view())
        return dict(zip(("events", "tasks", "shown", "selected", "step"), map(int, found[-1])))

    def tap(name: str, modifier: str | None = None) -> None:
        guest.tap(name, modifier, ("OK_TASKS ev=", 4 if modifier else 2))

    def drawn() -> None:
        """Until the newest frame shows every event."""
        guest.until(lambda: ds.caught_up(guest.view(), "OK_TASKS", state()["events"],
                                         int(re.findall(r"OK_TASKS ev=(\d+) ", guest.view())[-1])),
                    "a frame showing every input")

    first, last = samples(guest.view())[-2:]
    spent = {pid: row["ticks"] - first["rows"].get(pid, {"ticks": 0})["ticks"] for pid, row in last["rows"].items()}
    busiest = sorted(sorted(spent, key=spent.get)[-2:])
    if any(last["rows"][pid]["name"] != "sh" or last["rows"][pid]["user"] != "root" for pid in busiest):
        raise RuntimeError(f"the busiest processes are not the loops: {spent} {last['rows']}")
    uptime, busy, everything, total, free = last["total"]
    if not (0 < busy <= everything and 0 < free < total and uptime > 0) or 1 not in last["rows"]:
        raise RuntimeError(f"implausible totals: {last}")
    stubborn, runaway = busiest

    def choose(pid: int) -> None:
        tap("f", "ctrl")
        tap("a", "ctrl")
        for qcode, _ in ds.key_strokes(str(pid)):
            tap(qcode)
        tap("down")
        tap("home")
        drawn()

    choose(1)
    while state()["selected"] != 1:  # other PIDs begin with 1 as well; sorted by CPU
        before = state()["selected"]
        tap("down")
        drawn()
        if state()["selected"] == before:
            raise RuntimeError("PID 1 is not listed")
    tap("delete")
    drawn()
    if state()["step"] or "io=kill" in guest.view():
        raise RuntimeError("PID 1 was not refused")

    def end(pid: int, signal: int) -> None:
        tap("tab", "shift")
        tap("ret")
        guest.until(lambda: f"OK_TASKS io=kill pid={pid} signal={signal} result=0\n" in guest.view(), f"signal {signal}")

    def gone(pid: int) -> None:
        def absent() -> bool:
            row = samples(guest.view())[-1]["rows"].get(pid)
            return row is None or row["state"] == "Z"
        guest.until(absent, f"the end of {pid}")

    choose(runaway)
    if state()["selected"] != runaway:
        raise RuntimeError(f"searched {runaway}, selected {state()}")
    tap("delete")
    guest.until(lambda: state()["step"] == 1, "the question")
    end(runaway, 15)
    gone(runaway)
    choose(stubborn)
    tap("delete")
    guest.until(lambda: state()["step"] == 1, "the question")
    end(stubborn, 15)
    guest.until(lambda: state()["step"] == 3, "the forced end offered")
    for attempt in range(4):  # a sample may draw between the replay and the screendump
        frames = guest.view().count("OK_TASKS frame=")
        try:
            offered = checkpoint(guest, "tasks", f"tasks-forced-{attempt}", reference)
            break
        except RuntimeError:
            if attempt == 3 or guest.view().count("OK_TASKS frame=") == frames:
                raise
    end(stubborn, 9)
    gone(stubborn)
    guest.settle(1.0, "OK_TASKS frame=")
    guest.tap("q", "ctrl")
    finished = end_session(guest, "OK_TASKS exit=0")
    script, summary = ds.app_script(guest.view(), "OK_TASKS")
    replay = ds.run_reference(reference["tool"], reference["fonts"], script, guest.out, "tasks-final")
    if replay["status"] != 0 or replay["mismatched"]:
        raise RuntimeError(f"task manager replay: {replay['output'][-800:]}")
    return {"kills": summary["io"], "frames": replay["frames"], "loops": {"polite": runaway, "stubborn": stubborn},
            "ticks_between_samples": spent, "totals": last["total"], "processes": last["rows"], "offered": strip(offered),
            **finished}


def procps_session(guest: Guest) -> dict:
    """Ordinary tools on the kernel's /proc."""
    def output(command: str) -> str:
        guest.shell(command)
        guest.until(lambda: "oksh> " in guest.view()[guest.view().find("\n"):], command)
        return guest.view()
    ps = output("/root/busybox-procps ps -o pid,user,vsz,stat,args")
    # A kernel record taken out of the view may leave a row on the line before.
    if not re.search(r"(?<!\d)1 root .*init", ps) or "busybox-procps ps" not in ps:
        raise RuntimeError("ps: " + ps[:1500])
    free = output("/root/busybox-procps free")
    if not re.search(r"^Mem:\s+[1-9]\d* +[1-9]\d* +[1-9]\d*", free, re.M):
        raise RuntimeError("free: " + free[:1500])
    top = output("/root/busybox-procps top -b -n 1")
    if not re.search(r"^CPU: .*idle", top, re.M) or not re.search(r"^\s*1\s+0 root .*init", top, re.M):
        raise RuntimeError("top: " + top[:1500])
    uptime = output("/root/busybox-procps uptime")
    if not re.search(r" up .*load average: ", uptime):
        raise RuntimeError("uptime: " + uptime[:1500])
    pidof = output("/root/busybox-procps pidof oksh")
    if not re.search(r"^[1-9]\d*$", pidof, re.M):
        raise RuntimeError("pidof: " + pidof[:1500])
    return {"ps": ps, "free": free, "top": top, "uptime": uptime, "pidof": pidof}


def check_kernel(view: str) -> None:
    """The debug kernel's lock checks found nothing: /proc is read by calls
    that run without the kernel lock."""
    checks = re.findall(r"OK_SMP_KERNEL_CHECKS scope=hardware debug=1 (.*)\n", view)
    if not checks:
        raise RuntimeError("no OK_SMP_KERNEL_CHECKS record of a debug kernel")
    failed = [field for field in checks[-1].split()
              if re.fullmatch(r"\w+(?:asserts|violations|mismatch|timeouts|repairs)=[1-9]\d*", field)]
    if failed or "OK_SMP_KERNEL_ASSERT" in view:
        raise RuntimeError(f"kernel lock checks failed: {failed} "
                           f"{sorted(set(re.findall(r'OK_SMP_KERNEL_ASSERT .*', view)))}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", required=True, choices=("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                                                          "loongarch64", "mips", "mips64", "ppc"))
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path, help="The distribution's kernel.bin")
    parser.add_argument("--rootfs", required=True, type=Path, help="rootfs.ext4.img with the desktop staged")
    parser.add_argument("--reference", required=True, type=Path, help="tools/build_desktop.py host build")
    parser.add_argument("--out", required=True, type=Path, help="New directory for logs, screendumps and result")
    parser.add_argument("--procps", type=Path, help="A static BusyBox with ps, top, free, uptime and pidof")
    parser.add_argument("--native-profile", action="store_true", help="The qualified native PPC CPU profile")
    parser.add_argument("--timeout", type=float, default=900, help="Seconds for the boot")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    reference = {"tool": args.reference.resolve() / "stage/bin/reference",
                 "fonts": args.reference.resolve() / "stage/share/fonts/okgui"}
    if not reference["tool"].is_file():
        raise SystemExit(f"no reference renderer in {args.reference}")
    result: dict = {"architecture": args.arch, "scope": "hardware (QEMU emulated devices)", "status": "running",
                    "rootfs_sha256": ds.sha256_file(args.rootfs), "kernel_sha256": ds.sha256_file(args.kernel)}
    guest = None
    with tempfile.TemporaryDirectory(prefix="ok-clip-") as directory:
        disk = Path(directory) / "rootfs.img"
        shutil.copy2(args.rootfs, disk)
        ds.enable_reports(disk)
        try:
            if args.procps:
                subprocess.run(["debugfs", "-w", "-R", f"write {args.procps.resolve()} /root/busybox-procps", str(disk)],
                               check=True, capture_output=True)
                subprocess.run(["debugfs", "-w", "-R", "set_inode_field /root/busybox-procps mode 0100755", str(disk)],
                               check=True, capture_output=True)
            guest = Guest(args, disk, Path(directory) / "qmp.sock", out, "boot1")
            result["command"] = guest.command
            result["storage"] = boot(guest)
            if b"OK_PROC source=kernel" not in guest.serial:
                raise RuntimeError("the boot module did not mount /proc")
            if args.procps:
                result["procps"] = procps_session(guest)
            result["clipboard"] = clipboard_session(guest, reference)
            result["tasks"] = runaway_session(guest, reference)
            check_kernel(guest.view())
            guest.stop()  # a power cut: no shutdown, no sync
            guest = None
            content = subprocess.run(["debugfs", "-R", f"cat {DOCUMENT}", str(disk)], capture_output=True).stdout
            result["document_on_disk"] = content == CONTENT.encode()
            if not result["document_on_disk"]:
                raise RuntimeError(f"debugfs reads {content!r} after the power cut")
            result["status"] = "passed"
            print(f"PASS scope=hardware arch={args.arch} clipboard=terminal>editor pasted=clip42,hanzi durable=pass "
                  f"tasks=refused(1),ended(15),forced(9) procps={'pass' if args.procps else 'not-run'} "
                  f"frames={result['clipboard']['terminal']['frames']}+{result['clipboard']['editor']['frames']}+"
                  f"{result['tasks']['frames']}", flush=True)
            return 0
        except BaseException as error:
            result["status"] = "failed"
            result["error"] = repr(error)
            result["traceback"] = traceback.format_exc()
            print(f"FAIL arch={args.arch}: {error}", flush=True)
            return 1
        finally:
            if guest is not None:
                guest.stop()
            (out / "result.json").write_text(json.dumps(result, indent=2, default=str, ensure_ascii=False) + "\n")


if __name__ == "__main__":
    sys.exit(main())
