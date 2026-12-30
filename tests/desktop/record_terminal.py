"""Record a program's first 44 by 10 screen for program_tests on a PTY host."""

import fcntl
import os
from pathlib import Path
import pty
import select
import signal
import struct
import sys
import tempfile
import termios
import time


def capture(command, directory):
    env = dict(os.environ, TERM="xterm-256color", LANG="C.UTF-8", SHELL="/bin/sh", PS1="> ")
    for key in ("HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME",
                "XDG_RUNTIME_DIR", "TMUX_TMPDIR"):
        env[key] = str(directory)
    for key in ("TMUX", "LINES", "COLUMNS"):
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
                chunk = os.read(fd, 8192)
            except OSError:
                break
            if not chunk:
                break
            stream.extend(chunk)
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


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: record_terminal.py PROGRAM [ARGS...] > STREAM")
    with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as work:
        sys.stdout.buffer.write(capture(sys.argv[1:], Path(work)))
