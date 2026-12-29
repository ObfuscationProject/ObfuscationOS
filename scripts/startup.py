#!/usr/bin/env python3
"""Turn one guest serial log into monotonic startup timelines."""
import argparse
from collections import defaultdict
from dataclasses import dataclass
import re
import sys

MARK = re.compile(r"OK_STARTUP us=(\d+) pid=(\d+) task=([\w.-]+) step=([\w-]+) peer=([\w.-]+)")
EVENT = re.compile(r"NATIVE_PID1 scope=hardware profile=\S+ event=(\S+) service=(\S+) pid=(\d+) "
                   r"generation=(\d+) time_ms=(\d+) next_ms=(\d+) errno=(\d+) status=(\d+)")
ACCEPTED = {"notify-ready", "simple-ready", "oneshot-ready"}


@dataclass
class Row:
    us: int
    task: str
    pid: int
    step: str
    detail: str
    generation: int | None = None


def parse(lines):
    rows = []
    broken = 0
    for line in lines:
        for m in MARK.finditer(line):
            us, pid, task, step, peer = m.groups()
            rows.append(Row(int(us), task, int(pid), step, peer))
        for m in EVENT.finditer(line):
            step, task, pid, gen, ms, retry, error, status = m.groups()
            detail = f"gen={gen}"
            if error != "0" or status != "0":
                detail += f" errno={error} status={status}"
            if step == "restart":
                detail += f" next_ms={retry}"
            rows.append(Row(int(ms) * 1000, task, int(pid), step, detail, int(gen)))
        broken += line.count("OK_STARTUP ") - len(MARK.findall(line))
        broken += line.count("NATIVE_PID1 scope=hardware ") - len(EVENT.findall(line))
    rows.sort(key=lambda row: row.us)
    return rows, broken


def ms(us):
    return f"{us / 1000:.3f}"


def report(lines):
    rows, broken = parse(lines)
    starts = [r.us for r in rows if (r.task, r.step) == ("pid1", "start")]
    if len(starts) != 1:
        raise ValueError("expected one PID 1 start mark (one boot per log, build with OK_STARTUP_TRACE=1)")
    zero = starts[0]
    if broken:
        print(f"Incomplete records skipped = {broken}")
    print("      mono_ms     pid1+ms    delta_ms  process/pid           step                  peer or supervisor detail")
    last, pending, first = {}, {}, {}
    needs = defaultdict(list)
    spans, launches, active, chains = [], {}, {}, []
    # The ms timer can round a launch down to before the graph dump.
    for r in rows:
        if r.step == "needs":
            needs[r.task].append(r.detail)
    oneshots = {((r.task, r.pid), r.generation) for r in rows if r.step == "oneshot-ready"}
    greeter_launch = next((r for r in rows if (r.task, r.step) == ("sessiond", "greeter-launched")), None)
    session = None
    workers = {}
    for r in rows:
        key = r.task, r.pid
        # Supervisor stamps have millisecond resolution and their own clock deltas.
        track = key, r.generation
        delta = ms(r.us - last[track]) if track in last else "-"
        label = f"{r.task}/{r.pid}"
        print(f"{ms(r.us):>13} {ms(r.us-zero):>11} {delta:>11}  {label:<21} {r.step:<21} {r.detail}")
        if r.step == "needs":
            continue
        last[track] = r.us
        first.setdefault((r.task, r.step), r.us)
        if r.generation is None:
            if r.task == "sessiond":
                action, _, phase = r.step.partition("-")
                if action in {"auth", "query"}:
                    worker = key, action
                    if phase == "start":
                        workers[worker] = r.us
                    elif phase in {"done", "cancel"} and worker in workers:
                        state = " cancelled" if phase == "cancel" else ""
                        spans.append((workers.pop(worker), r.us, f"{label} for accounts ({action}){state}"))
            if key in pending:
                wait = pending.pop(key)
                spans.append((wait.us, r.us, f"{label} for {wait.detail}"))
            if r.step == "wait":
                pending[key] = r
            continue
        if r.step == "launch":
            active.pop(r.task, None)
            parents = [active.get(name) for name in needs[r.task]]
            if all(parents):
                # Snapshot the prerequisites at launch, before any restart.
                path = max((p[1] for p in parents), default=(0, []))
                launches[track] = r.us, path
            else:
                print(f"  missing prerequisite acceptance for {label}")
        elif r.step in ACCEPTED and track in launches:
            start, (length, path) = launches.pop(track)
            chain = (length + r.us - start, path + [(start, r.us, label)])
            active[r.task] = track, chain
            chains.append(chain)
            # On SMP the child can start the greeter before PID 1 reads R.
            if (r.task == "sessiond" and greeter_launch and r.pid == greeter_launch.pid
                    and start <= greeter_launch.us):
                session = chain
        elif r.step == "reap" and track in oneshots:
            continue
        elif r.step in {"reap", "exec-failed", "notify-failed"}:
            launches.pop(track, None)
            if active.get(r.task, (None,))[0] == track:
                del active[r.task]
    for ((task, pid), action) in workers:
        print(f"Open wait {task}/{pid} for accounts ({action})")
    for (task, pid), wait in pending.items():
        print(f"Open wait {task}/{pid} for {wait.detail}")
    for ((task, pid), gen) in launches:
        print(f"No acceptance {task}/{pid} gen={gen}")
    if chains:
        duration, names = max(chains)
        print(f"Longest supervisor wait chain (launch to acceptance, ms) {ms(duration)}  "
              + " -> ".join(f"{name} ({ms(b-a)})" for a, b, name in names))
    end = first.get(("shell", "ready"))
    for a, b, label in spans:
        print(f"Wait ms {ms(b-a):>10}  {label}")
    # Explicit blocking intervals on the path to the first desktop. Overlap
    # between two processes is counted at most once.
    if end is not None:
        greeter = first.get(("greeter", "ready"), end)
        prefix = [span for span in spans if span[2].startswith("pid1/") and span[1] <= greeter]
        if session:
            prefix.extend(session[1])
        path = prefix + [s for s in spans if (s[2].startswith("greeter/") and s[1] <= greeter)
                         or (s[2].startswith("shell/") and s[1] <= end)]
        launch = first.get(("sessiond", "shell-launched"), end)
        completed = [s for s in spans if s[2].endswith("accounts (auth)") and s[1] <= launch]
        if completed:
            path.append(completed[-1])
        total, cursor = 0, zero
        path.sort()
        for a, b, _ in path:
            total += max(0, b - max(a, cursor))
            cursor = max(cursor, b)
        print(f"Desktop waits through first frames (ms) {ms(total)}  " + " -> ".join(s[2] for s in path))
    for task, step in (("greeter", "ready"), ("sessiond", "auth-start"), ("sessiond", "desktop-shown"),
                       ("shell", "ready")):
        when = first.get((task, step))
        print(f"PID1 to {task} {step} ms " + ("missing" if when is None else ms(when-zero)))
    if end is not None:
        auth = [r.us for r in rows if (r.task, r.step) == ("sessiond", "auth-start") and r.us <= end]
        if auth:
            print(f"Last auth start to shell frame ms {ms(end-auth[-1])}")

    menu = first.get(("shell", "menu-ready"))
    start = first.get(("shell", "menu-start"))
    if start is not None and menu is not None:
        print(f"First menu request to frame ms {ms(menu-start)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=argparse.FileType("r", errors="replace"), help="serial log or - for stdin")
    args = parser.parse_args()
    try:
        report(args.log)
    except ValueError as error:
        sys.exit(str(error))


if __name__ == "__main__":
    main()
