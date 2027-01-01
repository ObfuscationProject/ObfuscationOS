"""Record a program's first 44 by 10 screen for program_tests on a PTY host."""

import fcntl
import os
from pathlib import Path
import pty
import select
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import time


def capture(command, directory, model=None):
    directory = directory.resolve()
    env = dict(os.environ, TERM="wlterm-256color", COLORTERM="truecolor", LC_ALL="C.UTF-8", SHELL="/bin/sh", PS1="> ")
    env["TERMINFO"] = str(directory / "info")
    source = Path(__file__).resolve().parents[2] / "apps/gui/terminal/wlterm.terminfo"
    subprocess.run(["tic", "-x", "-o", env["TERMINFO"], source], check=True)
    for key in ("HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME",
                "XDG_RUNTIME_DIR", "TMUX_TMPDIR", "TMPDIR"):
        env[key] = str(directory)
    for key in ("TMUX", "LINES", "COLUMNS", "LESS", "LESSOPEN", "LESSCLOSE", "VIMINIT", "EXINIT"):
        env.pop(key, None)
    (directory / "sample.c").write_text("int main(void) {\n    return 42;\n}\n")
    if command == ["tmux"]:
        (directory / "tmux.conf").write_text('set -g status-left "demo"\nset -g status-right "ready"\n')
        command = ["tmux", "-S", "./session.sock", "-f", "tmux.conf", "new-session", "-s", "demo",
                   "echo session-ready; read answer"]
    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(directory)
        fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", 10, 44, 0, 0))
        os.execvpe(command[0], command, env)
    stream = bytearray()
    try:
        end = time.monotonic() + 4
        while time.monotonic() < end:
            if not select.select([fd], [], [], 0.5)[0]:
                # Editors pause during their terminal feature probes.
                if stream and time.monotonic() >= end - 2:
                    break
                continue
            try:
                chunk = os.read(fd, 512)
            except OSError:
                break
            if not chunk:
                break
            stream.extend(chunk)
            if len(stream) > 1 << 20:
                raise RuntimeError("unexpected PTY flood")
            if model:
                model.stdin.write(f"{len(chunk)}\n".encode() + chunk)
                model.stdin.flush()
                reply = model.stdout.read(int(model.stdout.readline()))
                if reply:
                    os.write(fd, reply)
        if b"\033[?1049h" not in stream:
            raise RuntimeError(f"no alternate screen in {stream[:200]!r}")
        if command[0] == "tmux":
            os.write(fd, b"done\r")
        return stream
    finally:
        os.close(fd)
        for _ in range(20):
            if os.waitpid(pid, os.WNOHANG)[0]:
                break
            time.sleep(0.05)
        else:
            os.kill(pid, signal.SIGKILL)
            os.waitpid(pid, 0)


def matches(program, rows):
    sample = ["int main(void) {", "    return 42;", "}"]
    if len(rows) != 10:
        return False
    if program in ("vim", "nvim"):
        return rows[:8] == sample + ["~"] * 5 and any("sample.c" in row for row in rows[8:])
    if program == "tmux":
        return rows[:9] == ["session-ready"] + [""] * 8 and rows[9].startswith("demo") and rows[9].endswith("ready")
    if program == "htop":
        return (any("Mem[" in row and "Tasks:" in row for row in rows)
                and any("Swp[" in row for row in rows) and rows[-1].startswith("F1Help  F2Setup F3Search"))
    if program == "less":
        return rows[:3] == sample and "(END)" in rows[3] and not any(rows[4:])
    if program == "nano":
        return ("GNU nano" in rows[0] and "sample.c" in rows[0] and rows[1:4] == sample
                and "^G Help" in rows[8] and "^X Exit" in rows[9])
    return False


def check(binary, programs):
    commands = [
        ["vim", "-Nu", "NONE", "-i", "NONE", "-n", "sample.c"],
        ["nvim", "--clean", "-i", "NONE", "-n", "sample.c"],
        ["tmux"], ["htop", "-d", "100"], ["less", "sample.c"], ["nano", "-I", "sample.c"],
    ]
    if unknown := set(programs) - {c[0] for c in commands}:
        sys.exit(f"unknown programs: {sorted(unknown)}")
    failed = []
    for command in commands:
        if programs and command[0] not in programs:
            continue
        with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as work:
            try:
                with subprocess.Popen([binary, "--pty"], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as model:
                    capture(command, Path(work), model)
                    output, _ = model.communicate(b"0\n", timeout=3)
                    rows = output.decode().split("\n")[:-1]
                    if model.returncode or not matches(command[0], rows):
                        raise RuntimeError(f"unexpected screen {rows!r}")
                    print(f"PASS {command[0]} (44x10)", flush=True)
            except (RuntimeError, OSError, ValueError) as error:
                print(command[0], error, flush=True)
                failed.append(command[0])
    if failed:
        sys.exit(f"failed: {failed}")


if __name__ == "__main__":
    if len(sys.argv) >= 3 and sys.argv[1] == "--check":
        check(sys.argv[2], sys.argv[3:])
    elif len(sys.argv) < 2:
        sys.exit("usage: record_terminal.py PROGRAM [ARGS...] > STREAM | --check SPEC_BINARY")
    else:
        with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as work:
            sys.stdout.buffer.write(capture(sys.argv[1:], Path(work)))
