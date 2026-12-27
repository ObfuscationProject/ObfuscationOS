#!/usr/bin/env python3
"""Drive a native-host-architecture port build on a hosted controlling PTY."""
import errno
import fcntl
import os
from pathlib import Path
import random
import resource
import select
import signal
import subprocess
import sys
import tempfile
import termios
import time
import unittest

BUSYBOX = Path(sys.argv.pop(1)).resolve()
PROMPT = b"\033[33m$ \033[0m"


class Session:
    def __init__(self, case, home, *argv, graphical=False, file_limit=None, cols=20, memory_limit=None):
        master, slave = os.openpty()
        self.master = master
        self.original_mode = termios.tcgetattr(slave)
        self.output = b""
        case.addCleanup(os.close, master)
        termios.tcsetwinsize(slave, (12, cols))
        env = dict(HOME=str(home), PATH=str(case.bin), LANG="C.UTF-8", TERM="vt100", PS1="$ ")
        if graphical:
            env.update(TERM="xterm", PS1="\\[\033[33m\\]$ \\[\033[0m\\]")

        def acquire():
            if file_limit is not None:
                signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
                resource.setrlimit(resource.RLIMIT_FSIZE, (file_limit, file_limit))
            if memory_limit is not None:
                resource.setrlimit(resource.RLIMIT_AS, (memory_limit, memory_limit))
            os.setsid()
            fcntl.ioctl(0, termios.TIOCSCTTY, 0)

        try:
            self.child = subprocess.Popen([BUSYBOX, *argv], stdin=slave, stdout=slave, stderr=slave,
                                          env=env, cwd=home, preexec_fn=acquire)
        finally:
            os.close(slave)
        case.addCleanup(self.close)

    def close(self):
        if self.child.poll() is None:
            self.child.kill()
        self.child.wait(timeout=5)

    def send(self, keys):
        os.write(self.master, keys.encode(errors="surrogateescape"))

    def expect(self, token):
        deadline = time.monotonic() + 5
        while token not in self.output:
            if not select.select([self.master], [], [], max(0, deadline - time.monotonic()))[0]:
                self.fail(token)
            try:
                data = os.read(self.master, 4096)
            except OSError as error:
                if error.errno != errno.EIO:
                    raise
                self.fail(token)
            if not data:
                self.fail(token)
            self.output += data
        prefix, _, self.output = self.output.partition(token)
        return prefix

    def fail(self, token):
        raise AssertionError(f"missing {token!r} in {self.output[-512:]!r}")

    def exit(self, keys):
        self.send(keys)
        # A save waits for fsync on the host filesystem.
        self.child.wait(timeout=30 if keys.endswith(":wq\r") else 5)
        if self.child.returncode:
            raise AssertionError(f"exit status {self.child.returncode}")


class Interactive(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.home = Path(scratch.name)
        self.bin = self.home / "bin"
        self.bin.mkdir()
        for name in ("cat", "sleep"):
            (self.bin / name).symlink_to(BUSYBOX)

    def test_home_isolation_and_completion(self):
        for user in ("alice", "bob"):
            home = self.home / user
            home.mkdir()
            (home / (user + ".txt")).touch()
            sh = Session(self, home, "sh", "-i")
            sh.expect(b"$ ")
            sh.send("echo " + user[:2] + "\t\r")
            sh.expect(f"\r\n{user}.txt\r\n".encode())
            sh.exit("exit\r")
        for user, other in (("alice", "bob"), ("bob", "alice")):
            history = (self.home / user / ".ash_history").read_text()
            self.assertIn(user + ".txt", history)
            self.assertNotIn(other + ".txt", history)

    def test_history_trim(self):
        history = self.home / ".ash_history"
        history.write_text("".join(f"echo {n}\n" for n in range(512)))
        first = Session(self, self.home, "sh", "-i")
        second = Session(self, self.home, "sh", "-i")
        for sh in (first, second):
            sh.expect(b"$ ")
        with (self.home / ".ash_history.lock").open("w") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            first.send("echo red\r")
            second.send("echo blue\r")
            first.expect(b"echo red")
            second.expect(b"echo blue")
            # Both writers must wait before opening the replaceable file.
            time.sleep(.15)
            self.assertEqual(len(history.read_text().splitlines()), 512)
        for sh in (first, second):
            sh.expect(b"$ ")
        lines = history.read_text().splitlines()
        self.assertEqual(len(lines), 128)
        self.assertCountEqual(lines[-2:], ["echo red", "echo blue"])
        for sh in (first, second):
            sh.exit("exit\r")

    def test_history_trim_conflict(self):
        history = self.home / ".ash_history"
        seed = "".join(f"echo {n}\n" for n in range(512))
        history.write_text(seed)
        sh = Session(self, self.home, "sh", "-i")
        sh.expect(b"$ ")
        # A failed temporary creation must preserve the successful append.
        tmp = self.home / f".ash_history.{sh.child.pid}.new"
        tmp.write_text("reserved")
        sh.send("echo final\r")
        sh.expect(b"$ ")
        self.assertEqual(history.read_text(), seed + "echo final\n")
        self.assertEqual(tmp.read_text(), "reserved")
        sh.exit("exit\r")

    def test_edit_and_recall(self):
        for graphical in (False, True):
            with self.subTest(graphical=graphical):
                home = self.home / ("gui" if graphical else "serial")
                home.mkdir()
                prompt = PROMPT if graphical else b"$ "
                sh = Session(self, home, "sh", "-i", graphical=graphical)
                sh.expect(prompt)
                sh.send("echo café界X!\033[D\033[D\033[3~\033[C\177好\r")
                sh.expect("café界好\r\n".encode())
                sh.expect(prompt)
                sh.exit("exit\r")
                history = home / ".ash_history"
                self.assertIn("echo café界好", history.read_text().splitlines())
                self.assertEqual(history.stat().st_mode & 0o077, 0)
                sh = Session(self, home, "sh", "-i", graphical=graphical)
                sh.expect(prompt)
                sh.send("\033[A\033[A\r")
                sh.expect("café界好\r\n".encode())
                sh.expect(prompt)
                # Two prompt cells leave one column before the ideograph.
                sh.send("echo 123456789012界")
                sh.expect("\n界".encode())
                sh.send("\033[D\033[3~好\r")
                sh.expect("123456789012好\r\n".encode())
                sh.exit("exit\r")

    def test_ash_cell_boundaries(self):
        sh = Session(self, self.home, "sh", "-i", graphical=True)
        sh.expect(PROMPT)
        sh.send("echo 123456789012界")
        sh.expect("\n界".encode())
        sh.send("\033[D\033[3~q")
        # Replacing the wide character fills the gap on the preceding row.
        sh.expect(b"q\r\r\n")
        sh.send("\r")
        sh.expect(b"123456789012q\r\n")
        sh.expect(PROMPT)
        sh.send("echo e\u0301界!\033[D\033[D\177\r")
        sh.expect("\r\n界!\r\n".encode())
        sh.exit("exit\r")

    def test_jobs(self):
        sh = Session(self, self.home, "sh", "-i")
        sh.expect(b"$ ")
        sh.send("echo pipe | cat\r")
        sh.expect(b"pipe\r\n")
        sh.expect(b"$ ")
        sh.send("sleep 10\r")
        self.foreground(sh)
        sh.send("\032")
        sh.expect(b"$ ")
        sh.send("jobs\r")
        sh.expect(b"Stopped")
        sh.expect(b"$ ")
        sh.send("bg\r")
        sh.expect(b"$ ")
        sh.send("fg\r")
        self.foreground(sh)
        sh.send("\003")
        sh.expect(b"$ ")
        sh.exit("exit 0\r")

    def foreground(self, sh):
        deadline = time.monotonic() + 5
        while os.tcgetpgrp(sh.master) == sh.child.pid:
            self.assertLess(time.monotonic(), deadline)
            time.sleep(.01)

    def vi_edit(self, line, keys, expected):
        path = self.home / "note"
        path.write_bytes((line + "\n").encode(errors="surrogateescape"))
        vi = Session(self, self.home, "vi", "note", cols=80)
        vi.expect(b"note")
        if keys.endswith("\033"):
            vi.send(keys)
            vi.expect(b"- note [Modified]")
            keys = ""
        vi.exit(keys + ":wq\r")
        self.assertEqual(path.read_bytes(), (expected + "\n").encode(errors="surrogateescape"), (line, keys))

    def test_vi_random_edits(self):
        rng = random.Random(20261227)
        # Each entry is one motion, including an invalid byte in the file.
        alphabet = ["a", "é", "界", "e\u0301", "𠀀", "a\u0301\u0302", "\udcff", "\udc80"]
        for trial in range(12):
            cells = alphabet * 3
            rng.shuffle(cells)
            line = "".join(cells)
            pos = 0
            keys = []
            for _ in range(40):
                key = rng.choice(["0", "$", "h", "l", "r", "r", "x", "dl", "d2l"])
                if key == "0":
                    pos = 0
                elif key == "$":
                    pos = len(cells) - 1
                elif key == "h":
                    pos = max(0, pos - 1)
                elif key == "l":
                    pos = min(pos + 1, len(cells) - 1)
                elif key == "r":
                    cells[pos] = rng.choice(["b", "à", "語", "𠀁"])
                    key += cells[pos]
                else:
                    del cells[pos:pos + (2 if key == "d2l" else 1)]
                    pos = min(pos, len(cells) - 1)
                keys.append(key)
                if not cells:
                    break
            with self.subTest(trial=trial):
                self.vi_edit(line, "".join(keys), "".join(cells))

    def test_vi_forward_range(self):
        for keys, expected in (("dl", "文字x"), ("d2l", "字x"), ("4dl", ""),
                               ("clZ\033", "Z文字x"), ("ylP", "界界文字x")):
            with self.subTest(keys=keys):
                self.vi_edit("界文字x", keys, expected)
        self.vi_edit("éàx", "d ", "àx")
        self.vi_edit("e\u0301àx", "dl", "àx")

    def test_vi_word_end(self):
        self.vi_edit("éab bar", "ex", "éa bar")
        self.vi_edit("éab bar", "de", " bar")
        self.vi_edit("éab bar", "cetea\033", "tea bar")
        self.vi_edit("café bar foo", "2Ex", "café ba foo")
        self.vi_edit("界文 a", "Ex", "界 a")

    def test_libc_widths(self):
        # Musl 1.2.5 counts these as 1, 0, 2 and 0 cells respectively.
        text = "\U0001f972\u2de0\U00030000\U000e0100"
        sh = Session(self, self.home, "sh", "-i")
        sh.expect(b"$ ")
        sh.send("echo " + text + "z")
        sh.expect(("echo " + text + "z").encode())
        sh.send("\033[D\033[DX\r")
        sh.expect("\r\n\U0001f972\u2de0X\U00030000\U000e0100z\r\n".encode())
        sh.exit("exit\r")
        (self.home / "note").write_text(text + "z\n")
        vi = Session(self, self.home, "vi", "note")
        vi.expect((text + "z").encode())
        vi.send("$")
        vi.expect(b"\033[1;4H")
        vi.exit(":q\r")

    def test_vi_word_class(self):
        self.vi_edit("café bar", "dw", "bar")
        self.vi_edit("Straße xy", "cwtea\033", "tea xy")
        self.vi_edit("e\u0301 a", "wx", "e\u0301 ")
        self.vi_edit("été bar", "ceZ\033", "Z bar")
        self.vi_edit("界文 abc", "de", " abc")
        self.vi_edit("café abc", "wbx", "afé abc")

    def test_vi_leading_mark(self):
        path = self.home / "note"
        path.write_text("\ufeffa\u0301bc\n")
        vi = Session(self, self.home, "vi", "note")
        vi.expect("?a\u0301bc".encode())
        vi.send("$")
        vi.expect(b"\033[1;4H")
        vi.exit("x:wq\r")
        self.assertEqual(path.read_text(), "\ufeffa\u0301b\n")

    def test_vi_replace_suffix(self):
        self.vi_edit("ABC", "Re\u0301\033", "e\u0301BC")
        self.vi_edit("ABC", "R界\u0301\u0302Z\033", "界\u0301\u0302ZC")
        note = self.home / "note"
        note.write_text("ABC\n")
        vi = Session(self, self.home, "vi", "note", cols=80)
        vi.expect(b"note")
        vi.send("Re\u0301\033")
        vi.expect(b"- note [Modified]")
        vi.exit("u:wq\r")
        self.assertEqual(note.read_text(), "ABC\n")

    def test_vi_insert_before_mark(self):
        self.vi_edit("\ufeffZ", "iAB\033", "AB\ufeffZ")
        self.vi_edit("\u0301Z", "i文A\033", "文A\u0301Z")

    def test_vi_replace_control(self):
        self.vi_edit("ab界", "lr\r", "a\n界")
        self.vi_edit("ab界", "lr\t", "a\t界")
        self.vi_edit("a界b", "lr\ru", "a界b")

    def test_ash_random_edits(self):
        rng = random.Random(7301)
        alphabet = ["a", "é", "界", "e\u0301", "𠀀", "o\u0301\u0302"]
        left, right = "\033[D", "\033[C"
        for cols in (10, 11, 16):
            sh = Session(self, self.home, "sh", "-i", cols=cols)
            sh.expect(b"$ ")
            for trial in range(12):
                cells = alphabet.copy()
                rng.shuffle(cells)
                # The port ignores invalid input bytes. Leave a word after
                # the editable text to catch deletion past the boundary.
                keys = ["echo ", "\udcff", "".join(cells), " keep", left * 5]
                pos = len(cells)
                for _ in range(40):
                    key = rng.choice([left, right, "\177", "\033[3~", *alphabet])
                    if key in (left, "\177"):
                        if not pos:
                            continue
                        pos -= 1
                        if key == "\177":
                            del cells[pos]
                    elif key in (right, "\033[3~"):
                        if pos == len(cells):
                            continue
                        if key == right:
                            pos += 1
                        else:
                            del cells[pos]
                    else:
                        cells.insert(pos, key)
                        pos += 1
                    keys.append(key)
                if trial % 3 == 1:
                    keys.append(left * pos + "\033dX")
                    cells = ["X"]
                elif trial % 3 == 2:
                    keys.append(right * (len(cells) - pos) + "\033\177X")
                    cells = ["X"]
                sh.send("".join(keys) + "\r")
                output = sh.expect(b"\r\n$ ")
                self.assertTrue(output.endswith(("\r\n" + "".join(cells) + " keep").encode()),
                                (cols, trial, keys, cells, output[-128:]))
            sh.exit("exit\r")

    def test_ash_word_delete(self):
        root = Path(__file__).resolve().parents[2]
        encoder = self.home / "terminal-key"
        subprocess.run(["cc", "-std=c11", "lib/gui/utf8.c",
                        "-Ilib/gui", "-Iapps/gui/terminal", "lib/gui/keymap.c", "apps/gui/terminal/vt.c",
                        "tests/userland/terminal_key.c", "-o", encoder], check=True, cwd=root)
        alt_backspace = subprocess.check_output([encoder]).decode("ascii")
        self.assertEqual(alt_backspace, "\033\177")
        sh = Session(self, self.home, "sh", "-i", cols=16)
        sh.expect(b"$ ")
        for word in ("cafe\u0301", "cafe\u0301\u0302"):
            for keys in (alt_backspace, "\033[D" * 4 + "\033d"):
                sh.send("echo " + word + " keep" + "\033[D" * 5 + keys + "X\r")
                sh.expect(b"\r\nX keep\r\n")
                sh.expect(b"$ ")
        sh.exit("exit\r")

    def test_vi_find_character(self):
        self.vi_edit("a文斌b", "f斌x", "a文b")
        self.vi_edit("aéèb", "fèx", "aéb")
        self.vi_edit("a斌文b", "$F斌x", "a文b")
        self.vi_edit("a文斌b", "t斌x", "a斌b")
        self.vi_edit("a斌文b", "$T斌x", "a斌b")
        self.vi_edit("aèéèb", "fè;x", "aèéb")
        self.vi_edit("aèéèb", "2fè,x", "aéèb")
        self.vi_edit("a𠀀𠀁z", "df𠀁", "z")

    def test_vi_out_of_memory(self):
        with (self.home / "big").open("wb") as file:
            file.truncate(32 * 1024 * 1024)
        vi = Session(self, self.home, "vi", "big", memory_limit=20 * 1024 * 1024)
        vi.expect(b"out of memory")
        self.assertGreater(vi.child.wait(timeout=5), 0)
        self.assertEqual(termios.tcgetattr(vi.master), vi.original_mode)

    def test_vi_unicode(self):
        path = self.home / "note"
        path.write_text("a界é𠀀z\n")
        vi = Session(self, self.home, "vi", "note")
        vi.expect("a界é𠀀z".encode())
        vi.send("l")
        vi.expect(b"\033[1;2H")
        vi.send("l")
        vi.expect(b"\033[1;4H")
        vi.send("x")
        vi.expect(b"- note [Modified]")
        vi.send("i你\177好\033")
        vi.expect(b"- note [Modified]")
        vi.exit("lx:wq\r")
        self.assertEqual(path.read_text(), "a界好z\n")

    def test_vi_margin(self):
        path = self.home / "note"
        path.write_text("a" * 19 + "語文\n")
        vi = Session(self, self.home, "vi", "note")
        vi.expect(b"a" * 19)
        vi.send("$")
        vi.expect("語文".encode())
        vi.expect(b"\033[1;19H")
        vi.exit("hx:wq\r")
        self.assertEqual(path.read_text(), "a" * 19 + "文\n")

    def test_vi_short_write(self):
        path = self.home / "note"
        path.write_text("original\n")
        vi = Session(self, self.home, "vi", "note", file_limit=4, cols=80)
        vi.expect(b"original")
        vi.send("A!\033")
        vi.expect(b"- note [Modified]")
        vi.send(":wq\r")
        vi.expect(b"File too large")
        self.assertEqual(path.read_text(), "original\n")
        vi.send(":q\r")
        vi.expect(b"No write")
        vi.exit(":q!\r")

    def test_vi(self):
        path = self.home / "note"
        path.write_text("first\nsecond\n")
        vi = Session(self, self.home, "vi", "note")
        vi.expect(b"first")
        vi.send("/second\r")
        vi.expect(b"/second")
        vi.send("ix\033")
        vi.expect(b"- note [Modified]")
        vi.send("uA!\033")
        vi.expect(b"- note [Modified]")
        vi.exit(":wq\r")
        self.assertEqual(path.read_text(), "first\nsecond!\n")
        vi = Session(self, self.home, "vi", "-R", "note")
        vi.expect(b"second!")
        vi.send("ioops\033")
        vi.expect(b"- note [Readonly] [M")
        vi.send(":w\r")
        vi.expect(b"read only")
        vi.exit(":q!\r")
        self.assertEqual(path.read_text(), "first\nsecond!\n")


if __name__ == "__main__":
    unittest.main()
