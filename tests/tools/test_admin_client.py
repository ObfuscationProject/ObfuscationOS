"""scope=model: apps/admin, sanitized, on a terminal of the host against a stand-in for admind."""
import fcntl
import os
import pty
import signal
import socket
import struct
import subprocess
import tempfile
import termios
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROMPT = b"Administrator's password: "


class Service:
    """One connection at a time; `run` gets what RUN carried and the caller's terminal."""

    def __init__(self, path, run):
        self.run, self.requests = run, []
        self.listener = socket.socket(socket.AF_UNIX)
        self.listener.bind(path)
        self.listener.listen()
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            try:
                peer, _ = self.listener.accept()
            except OSError:
                return
            with peer, peer.makefile('rb') as lines:
                secret = lines.readline()
                self.requests.append(secret)
                if secret != b'OKADMIN1 AUTH secret=' + b'right'.hex().encode() + b'\n':
                    peer.sendall(b'OKADMIN1 ERROR code=denied\n')
                    continue
                peer.sendall(b'OKADMIN1 OK\n')
                words = lines.readline().split()
                if len(words) != 4:
                    continue
                number, size = (int(word.split(b'=')[1]) for word in words[2:])
                strings = lines.read(size).split(b'\0')
                self.requests.append(strings[:-1])
                terminal = os.open(f'/dev/pts/{number}', os.O_RDWR | os.O_NOCTTY)
                try:
                    self.run(peer, terminal)
                finally:
                    os.close(terminal)


@unittest.skipIf(os.geteuid() == 0, 'the administrator needs no service')
class AdminClientTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.directory.cleanup)
        cls.program = Path(cls.directory.name) / 'admin'
        cls.socket = f'{cls.directory.name}/s'
        subprocess.run(['cc', '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all', f'-DAD_PATH="{cls.socket}"',
                        'apps/admin/main.c', 'apps/admind/protocol.c', 'apps/admind/command.c', '-o', cls.program],
                       cwd=ROOT, check=True)

    def setUp(self):
        self.master, self.slave = pty.openpty()
        self.addCleanup(os.close, self.master)
        self.addCleanup(os.close, self.slave)
        self.before = termios.tcgetattr(self.slave)
        self.shown = b''

    def start(self, *arguments, run=None, **options):
        if run:
            service = self.service = Service(self.socket, run)
            self.addCleanup(os.unlink, self.socket)
            self.addCleanup(service.listener.close)
        process = subprocess.Popen([self.program, *arguments], stdin=self.slave, stderr=self.slave,
                                   env={'TERM': 'vt100', 'SECRET': 'x', 'ASAN_OPTIONS': 'detect_leaks=0'},
                                   **{'stdout': self.slave, 'cwd': '/'} | options)
        self.addCleanup(process.wait)
        self.addCleanup(process.kill)
        return process

    def until(self, text, count=1):
        limit = time.monotonic() + 20
        os.set_blocking(self.master, False)
        while self.shown.count(text) < count:
            self.assertLess(time.monotonic(), limit, (text, self.shown))
            try:
                self.shown += os.read(self.master, 4096)
            except BlockingIOError:
                time.sleep(0.01)

    def hidden(self):
        """The prompt is up: a line without echo, as the input method looks for."""
        flags = termios.tcgetattr(self.slave)[3]
        return flags & termios.ICANON and not flags & termios.ECHO

    def password(self, text, count=1):
        self.until(PROMPT, count)
        self.assertTrue(self.hidden())
        os.write(self.master, text + b'\n')

    def ended(self, process, status):
        self.assertEqual(process.wait(20), status, self.shown)
        self.assertEqual(termios.tcgetattr(self.slave), self.before)

    def test_command_output_and_status(self):
        def run(peer, terminal):
            os.write(terminal, b'x' * 20000 + b'\nlast\n')
            peer.sendall(b'OKADMIN1 EXIT status=7\n')
        process = self.start('pkg', '', 'a b', run=run)
        self.password(b'wrong')
        self.password(b'right', 2)
        self.until(b'last\r\n')
        self.ended(process, 7)
        self.assertIn(b'Wrong password.', self.shown)
        self.assertEqual(self.shown.count(b'x'), 20000)
        self.assertNotIn(b'right', self.shown)
        self.assertEqual(self.service.requests[-1], [b'/', b'vt100', b'pkg', b'', b'a b'])

    def test_giving_up(self):
        for keys in (b'\n', b'\x03', b'\x04', b'half\x03'):
            with self.subTest(keys=keys):
                self.shown = b''
                process = self.start()
                self.until(PROMPT)
                os.write(self.master, keys)
                self.ended(process, 1)

    def test_no_service(self):
        process = self.start()
        self.password(b'right')
        self.until(b'the administrator service does not run')
        self.ended(process, 125)

    def test_signals_restore_the_terminal(self):
        process = self.start()
        self.until(PROMPT)
        process.send_signal(signal.SIGTERM)
        self.ended(process, -signal.SIGTERM)

        gone = threading.Event()

        def run(peer, terminal):
            os.write(terminal, b'running')
            self.assertEqual(peer.recv(1), b'')
            gone.set()
        self.shown = b''
        process = self.start('sleep', run=run)
        self.password(b'right')
        self.until(b'running')
        self.assertFalse(termios.tcgetattr(self.slave)[3] & termios.ICANON)
        process.send_signal(signal.SIGHUP)
        self.ended(process, -signal.SIGHUP)
        self.assertTrue(gone.wait(10))

    def test_input_and_window_size(self):
        def size(terminal):
            return struct.unpack('HHHH', fcntl.ioctl(terminal, termios.TIOCGWINSZ, bytes(8)))[:2]

        def run(peer, terminal):
            os.write(terminal, b'size %d %d\n' % size(terminal))
            line = os.read(terminal, 100)
            limit = time.monotonic() + 10
            while size(terminal) != (50, 132) and time.monotonic() < limit:
                time.sleep(0.01)
            os.write(terminal, b'got %s size %d %d\n' % (line.strip(), *size(terminal)))
            peer.sendall(b'OKADMIN1 EXIT status=0\n')
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack('HHHH', 18, 80, 0, 0))
        process = self.start(run=run)
        self.password(b'right')
        self.until(b'size 18 80')
        os.write(self.master, b'typed\r')
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack('HHHH', 50, 132, 0, 0))
        process.send_signal(signal.SIGWINCH)  # the kernel's goes to a foreground group only
        self.until(b'got typed size 50 132')
        self.ended(process, 0)

    def test_passwd_gets_the_end_of_input(self):
        def run(peer, terminal):
            flags = termios.tcgetattr(terminal)
            flags[0], flags[3] = 0, 0  # every byte, as it was typed
            termios.tcsetattr(terminal, termios.TCSANOW, flags)
            os.write(terminal, b'ready\n')
            got = b''
            while got.count(b'\x04') < 2:
                got += os.read(terminal, 64)
            self.typed = got
            peer.sendall(b'OKADMIN1 EXIT status=0\n')
        process = self.start('passwd', 'alice', run=run)
        self.password(b'right')
        self.until(b'ready\r\n')
        os.write(self.master, b'half\x04')
        time.sleep(0.3)
        os.write(self.master, b'\x04')
        self.ended(process, 0)
        self.assertEqual(self.typed, b'half\x04\x04')

    def test_output_that_cannot_be_written_is_no_success(self):
        def run(peer, terminal):
            os.write(terminal, b'lost\n')
            peer.sendall(b'OKADMIN1 EXIT status=0\n')
        with open('/dev/full', 'wb') as full:
            process = self.start('ls', run=run, stdout=full)
            self.password(b'right')
            self.until(b'the output cannot be written')
            self.ended(process, 125)


if __name__ == '__main__':
    unittest.main()
