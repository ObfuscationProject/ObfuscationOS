#!/usr/bin/env python3
"""Print a desktop boot table, or prefix a live serial stream with host receipt times."""
import argparse
from dataclasses import dataclass
import re
import sys
import time

from startup import ACCEPTED, EVENT, MARK, ms


@dataclass
class Point:
    line: int
    guest: int | None = None
    host: int | None = None


def delta(start, end):
    return ms(end - start) if start is not None and end is not None and end >= start else "-"


def report(lines):
    rows, launches = [], {}
    services, ready = {}, {}
    kernel = pid1 = form = submit = panel = None
    locked = menu = compositor = False
    first_form = None
    busy = 0
    for number, line in enumerate(lines, 1):
        prefix = re.match(r"host_us=(\d+) ", line)
        point = Point(number, host=int(prefix[1]) if prefix else None)
        if "OK_BOOT_MEMORY version=" in line:
            if kernel:
                raise ValueError("use one boot per log")
            kernel = point
            rows.append(("kernel first line", point, None))
        elif "OK_KERNEL_BOOT " in line and "status=ready" in line:
            rows.append(("kernel ready", point, None))
        event = EVENT.search(line)
        if event:
            step, name, pid, gen, stamp, *_ = event.groups()
            point.guest = int(stamp) * 1000
            key = name, pid, gen
            if step in ("control-enabled", "control-unavailable"):
                rows.append(("PID 1 control", point, None))
            elif step == "launch" and not first_form:
                launches[key] = len(rows)
                services[number] = name, pid
                rows.append((name + " pending", point, None))
            elif key in launches and step in ACCEPTED | {"exec-failed", "notify-failed", "reap"}:
                # A successful oneshot is reaped before PID 1 accepts it.
                index = launches[key] if step == "reap" else launches.pop(key)
                rows[index] = (name + " " + step, rows[index][1], point)
            continue

        mark = MARK.search(line)
        if mark:
            stamp, pid, task, step, peer = mark.groups()
            point.guest = int(stamp)
            if (task, step) == ("pid1", "start"):
                pid1 = point
                rows.append(("PID 1 start", point, None))
            elif (task, step) == ("compositor", "first-frame") and not compositor:
                rows.append(("compositor first frame", point, None))
                compositor = True
            elif (task, step) == ("greeter", "ready") and peer != "lock" and not locked:
                form = point
                rows.append(("form " + peer, point, None))
            elif task == "greeter" and step in ("login-submit", "enroll-submit"):
                submit, busy = point, 0
                rows.append((step, point, None))
            elif (task, step) == ("shell", "ready"):
                panel = point
                rows.append(("panel presented", point, None))
            elif (task, step) == ("shell", "menu-ready") and not menu:
                menu = True
                rows.append(("first menu", point, None))
            elif step == "ready":
                ready.setdefault((task, pid), point.guest)
            elif task == "sessiond" and step in ("query-start", "query-done", "auth-start", "auth-done",
                                                 "shell-launched", "desktop-shown") and not locked:
                rows.append((step, point, None))
        elif not compositor and "OK_WINDOW_COMPOSITOR frame=1 " in line:
            compositor = True
            rows.append(("compositor first frame", point, None))
        elif "OK_SESSIOND event=greeter " in line:
            form = submit = panel = None
            menu = False
            locked = "mode=lock" in line
            if not locked:
                rows.append(("greeter launched", point, None))
            busy = 0
        elif locked:
            continue
        elif "OK_GREETER ready output=" in line:
            rows.append(("greeter surface", point, None))
        elif "OK_GREETER frame=1 " in line and "mode=starting " in line:
            rows.append(("waiting frame", point, None))
        elif not form and (match := re.search(r"OK_GREETER frame=\d+ .*? (?:mode=(login|enroll)|setup=(\d+))\b", line)):
            form = point
            rows.append(("form " + (match[1] or "setup"), point, None))
        elif (match := re.search(r"OK_GREETER request=([23]) result=sent", line)):
            if not submit or submit.guest is None:
                submit, busy = point, 0
                rows.append(("login sent" if match[1] == "3" else "enroll sent", point, None))
        elif submit and (match := re.search(r"OK_GREETER frame=\d+ .* busy=1 running=[23] elapsed=(\d+)", line)):
            busy = max(busy, int(match[1]))
        elif re.search(r"OK_GREETER (reply=(error|closed)|request=[23] result=errno=)", line):
            submit = None
        elif (match := re.search(r"OK_SESSIOND event=(?:enroll-login|authenticate) result=(\S+)", line)):
            if match[1] == "ok":
                rows.append(("authentication ok", point, None))
            else:
                submit = None
        elif "OK_SESSIOND event=program-ready program=shell " in line:
            rows.append(("shell serving", point, None))
        elif "OK_SESSIOND event=ready id=" in line:
            rows.append(("session shown", point, None))
        elif not panel and "OK_DESKTOP frame=1 surface=panel " in line:
            panel = point
            rows.append(("panel presented", point, None))
        elif panel and not menu and "OK_DESKTOP frame=1 surface=menu " in line:
            menu = True
            rows.append(("first menu", point, None))
        elif "netd: dhcp: bound " in line and not panel:
            rows.append(("DHCP bound", point, None))

        if form is point and not first_form:
            first_form = form
            if kernel:
                rows.append(("kernel to first form", kernel, form))
            if pid1 and form.guest is not None:
                rows.append(("PID 1 to first form", pid1, form))
        if panel is point and submit:
            label = "submit to panel"
            if busy and submit.guest is None:
                label += f" (>={busy}s)"
            rows.append((label, submit, panel))
            submit = None

    print("step                              lines     guest ms       end ms     delta ms    host Δ ms   service ms")
    for label, start, end in rows:
        span = f"{start.line}-{end.line}" if end else str(start.line)
        stop = end or Point(0)
        own = ready.get(services.get(start.line))
        print(f"{label:29} {span:>9} {delta(0, start.guest):>12} {delta(0, stop.guest):>12} "
              f"{delta(start.guest, stop.guest):>12} {delta(start.host, stop.host):>12} {delta(0, own):>12}")
    print("Guest times are monotonic. Host deltas use serial receipt times. Missing times are '-'.")
    print("For services, end is PID 1's observation and service is the process's own ready mark.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?", default="-", help="serial log or - for stdin")
    parser.add_argument("--stamp", action="store_true", help="timestamp live stdin instead of reporting")
    args = parser.parse_args()
    if args.stamp:
        if args.log != "-":
            parser.error("--stamp requires live stdin")
        for line in sys.stdin.buffer:
            sys.stdout.buffer.write(f"host_us={time.monotonic_ns() // 1000} ".encode() + line)
            sys.stdout.buffer.flush()
    else:
        stream = sys.stdin.buffer if args.log == "-" else open(args.log, "rb")
        try:
            report(line.decode(errors="replace") for line in stream)
        except ValueError as error:
            parser.error(str(error))
        finally:
            if args.log != "-":
                stream.close()


if __name__ == "__main__":
    main()
