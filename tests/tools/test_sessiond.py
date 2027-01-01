"""sessiond's actual code as a host process, against stand-in peers.

main.c, accounts.c, members.c, process.c and both protocols run unchanged; the kernel's
credentials, /run, the account stores, PBKDF2 and PID1 are stand-ins
(sessiond_host.c), and so are the compositor, the greeter and the session
leader. It establishes the service's behaviour, not guest execution:
scripts/test_desktop_services.py is the guest gate.
"""
import errno
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = os.environ.get('OK_TEST_KERNEL_SDK')

SOURCES = ('tests/tools/sessiond_checks.c', 'apps/sessiond/accounts.c', 'apps/sessiond/process.c', 'apps/sessiond/runtime.c',
           'apps/session/session.c', 'apps/logging/protocol.c',
           'apps/session/compositor_protocol.c', 'apps/seat/seat_protocol.c', 'apps/seat/seat_transport.c',
           'apps/login/system_users.c')

COMPOSITOR = r'''
import os, socket, sys, time
from pathlib import Path
base = Path(sys.argv[1])
run = base / 'root/run/wayland'
(base / 'uid' / str(os.getpid())).write_text('71')
path = run / 'control'
path.unlink(missing_ok=True)
listener = socket.socket(socket.AF_UNIX)
os.umask(0o077)
listener.bind(str(path))
(base / 'owner' / str(path.lstat().st_ino)).write_text('71')
listener.listen(1)
log = open(base / 'compositor.log', 'a', buffering=1)
while True:
    peer = listener.accept()[0]
    peer.settimeout(0.02)
    log.write('connected\n')
    pending = b''
    while True:
        event = base / 'event'
        if event.exists():
            peer.sendall(event.read_bytes())
            event.unlink()
        if (base / 'disconnect').exists():
            (base / 'disconnect').unlink()
            break
        try:
            data = peer.recv(256)
        except TimeoutError:
            continue
        if not data:
            break
        pending += data
        while b'\n' in pending:
            line, pending = pending.split(b'\n', 1)
            words = line.decode().split()
            log.write(' '.join(words[1:]) + '\n')
            answer = 'OKCOMP1 OK'
            if (base / ('hold-' + words[1])).exists():
                continue
            refusal = base / ('refuse-' + words[1])
            if refusal.exists():
                answer = 'OKCOMP1 ERROR code=' + refusal.read_text()
            elif words[1] == 'GREETER':
                answer += ' display=/run/wayland/greeter'
            elif words[1] == 'START':
                answer += ' display=/run/wayland/session-' + words[2][3:]
            elif words[1] == 'STATUS':
                active = base / 'status-active'
                answer = 'OKCOMP1 STATUS active=%s locked=0 greeter=0 sessions=0 ready=0' % (active.read_text() if active.exists() else 0)
                active.unlink(missing_ok=True)
            peer.sendall(answer.encode() + b'\n')
    peer.close()
'''

# Greeter and session leader: record how they were started, then wait.
PROGRAM = r'''#!/usr/bin/python3
import json, os, select, signal, subprocess, sys, time
base = sys.argv[0].rsplit('/root/', 1)[0]
name = os.path.basename(sys.argv[0])
uid = open('%s/uid/%d' % (base, os.getpid())).read()
if name == 'wldesktop':
    startup = int(os.environ.pop('OK_DESKTOP_START_FD'))
    os.write(startup, b'R')
    select.select([startup], [], [])
    go = os.read(startup, 1)
    os.close(startup)
    if go != b'G':
        sys.exit(4)
fds = [int(fd) for fd in os.listdir('/proc/self/fd') if int(fd) >= 3 and os.path.exists('/proc/self/fd/' + fd)]
stubborn = 0
if name == 'wldesktop':
    # A program of the session in a process group of its own that ignores SIGTERM.
    stubborn = subprocess.Popen(['/bin/sh', '-c', 'trap "" TERM; while :; do /bin/sleep 0.2; done'], process_group=0).pid
    open('%s/uid/%d' % (base, stubborn), 'w').write(uid)
mask = os.umask(0)
with open('%s/%s.log' % (base, name), 'a') as log:
    log.write(json.dumps(dict(pid=os.getpid(), sid=os.getsid(0), pgrp=os.getpgrp(), uid=int(uid), env=dict(os.environ),
                              cwd=os.getcwd(), umask=mask, fds=fds,
                              stubborn=stubborn)) + '\n')
if os.path.exists('%s/%s-exits' % (base, name)):
    sys.exit(3)
time.sleep(600)
'''


@unittest.skipUnless(SDK, 'OK_TEST_KERNEL_SDK names no SDK')
class SessiondTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory(prefix='sessiond-')
        out = Path(cls.build.name)
        include = out / 'include/ok'
        include.mkdir(parents=True)
        (include / 'dirent.h').write_text('')
        cls.program = out / 'sessiond'
        cls.wait_model = out / 'wait-model'
        flags = ['-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                 '-fno-sanitize-recover=all', '-DSESSIOND_COMPOSITOR_MS=1500',
                 '-DOK_SDK_MAX_PROCESS_FDS=128', '-I', str(ROOT / 'tests/tools'),
                 '-I', str(out / 'include'), '-I', str(ROOT / 'lib/okcrt/include'), '-I', str(Path(SDK) / 'include')]
        host = ROOT / 'tests/tools/sessiond_host'
        subprocess.run(['cc', *flags, '-c', f'{host}.c', '-o', str(out / 'host.o')], check=True)
        # The process model supplies its own accounts and process seams.
        common = ['cc', *flags, '-include', f'{host}.h']
        sources = [ROOT / source for source in SOURCES[1:]]
        subprocess.run([*common, '-c', *sources], cwd=out, check=True)
        objects = [out / source.with_suffix('.o').name for source in sources]
        cls.process_model = out / 'process-model'
        cls.dispatch_model = out / 'dispatch-model'
        for target, main, dependencies in (
                (cls.program, SOURCES[0], objects),
                (cls.wait_model, 'tests/sessiond_wait_tests.c', objects),
                (cls.process_model, 'tests/sessiond_process_tests.c', objects[2:]),
                (cls.dispatch_model, 'tests/sessiond_dispatch_tests.c', objects)):
            subprocess.run([*common, ROOT / main, *dependencies, out / 'host.o', '-o', target], check=True)

    def test_dispatch_model(self):
        subprocess.run([str(self.dispatch_model)], check=True, timeout=10, env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))

    def test_process_model(self):
        subprocess.run([str(self.process_model)], check=True, timeout=10, env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))

    def test_wait_model(self):
        subprocess.run([str(self.wait_model)], check=True, timeout=10, env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def setUp(self):
        self.base = Path(tempfile.mkdtemp(prefix='sd-'))
        self.addCleanup(shutil.rmtree, self.base)
        if len(os.fsencode(self.base / 'root/run/wayland/control')) >= 108:
            # Unix socket paths are bounded even on a host with a long TMPDIR.
            parent = os.open(self.base, os.O_DIRECTORY)
            self.addCleanup(os.close, parent)
            self.base = Path(f'/proc/{os.getpid()}/fd/{parent}')
        root = self.base / 'root'
        for directory in ('uid', 'gid', 'owner', 'root/run', 'root/etc', 'root/bin', 'root/root', 'root/home/bob'):
            (self.base / directory).mkdir(parents=True)
        for directory in (root, root / 'run'):
            directory.chmod(0o755)
        for name in ('wlgreeter', 'wldesktop', 'wlinstall'):
            (root / 'bin' / name).write_text(PROGRAM)
            (root / 'bin' / name).chmod(0o755)
        (self.base / 'compositor.py').write_text(COMPOSITOR)
        self.children, self.sockets = [], []
        self.sessiond = None
        self.uid = None

    def tearDown(self):
        for connection in self.sockets:
            connection.close()
        for child in self.children:
            if child.poll() is None:
                child.kill()
            child.wait()
        # A job ends with its descriptor, so sessiond leaves no process behind.
        left = [pid for pid in self.started() if self.wait_gone(pid, 9)]
        for pid in left:
            os.kill(pid, signal.SIGKILL)
        output = (self.base / 'out').read_text() if (self.base / 'out').exists() else ''
        self.assertEqual(left, [], output)
        self.assertNotIn('runtime error', output)
        self.assertNotIn('AddressSanitizer', output)
        for secret in ('6869', '796f', 'secret'):
            # Not within a longer number: a process may be called 126869.
            self.assertNotRegex(output, rf'(?<!\d){secret}(?!\d)')

    # Helpers

    def started(self):
        pids = []
        for name in ('wlgreeter', 'wldesktop', 'wlinstall'):
            for entry in self.log(name):
                pids += [pid for pid in (entry['pid'], entry['stubborn']) if pid]
        return pids

    @staticmethod
    def alive(pid):
        try:
            return Path(f'/proc/{pid}/stat').read_text().rsplit(')', 1)[1].split()[0] != 'Z'
        except (FileNotFoundError, ProcessLookupError):
            return False

    def wait_gone(self, pid, seconds):
        end = time.monotonic() + seconds
        while self.alive(pid):
            if time.monotonic() > end:
                return True
            time.sleep(0.02)
        return False

    def until(self, check, what, seconds=12):
        end = time.monotonic() + seconds
        while True:
            value = check()
            if value:
                return value
            if time.monotonic() > end:
                self.fail(f'no {what}\n{(self.base / "out").read_text()}\n{self.commands()}')
            time.sleep(0.02)

    def log(self, name):
        path = self.base / f'{name}.log'
        return [json.loads(line) for line in path.read_text().splitlines()] if path.exists() else []

    def commands(self):
        path = self.base / 'compositor.log'
        return path.read_text().splitlines() if path.exists() else []

    def output(self):
        return (self.base / 'out').read_text()

    def start(self, compositor=True, administrator=True):
        if administrator:
            self.enrolled()
        with open(self.base / 'out', 'a') as out:
            self.sessiond = subprocess.Popen([str(self.program)], env={'SESSIOND_HOST': str(self.base), 'ASAN_OPTIONS': 'detect_leaks=0'},
                                             stdout=out, stderr=out, stdin=subprocess.DEVNULL)
        self.children.append(self.sessiond)
        self.until(lambda: 'OK_SESSIOND ready' in self.output(), 'readiness')
        if compositor:
            self.start_compositor()

    def enrolled(self):
        # struct ok_account: state, name, salt, verifier; the stand-in store reads it back.
        self.start(compositor=False, administrator=False)
        self.assertEqual(self.ask('ENROLL user=bob secret=6869', uid=72), ['OKSESS1 OK'])
        self.sessiond.terminate()
        self.sessiond.wait()
        (self.base / 'out').write_text('')

    def start_compositor(self):
        self.compositor = subprocess.Popen([sys.executable, str(self.base / 'compositor.py'), str(self.base)])
        self.children.append(self.compositor)
        return self.compositor

    def connect(self, request, uid=0):
        if uid != self.uid:  # rewriting it would race with sessiond reading it
            (self.base / 'uid' / str(os.getpid())).write_text(str(uid))
            self.uid = uid
        connection = socket.socket(socket.AF_UNIX)
        connection.settimeout(15)
        connection.connect(str(self.base / 'root/run/sessiond.sock'))
        connection.sendall(b'OKSESS1 ' + request.encode() + b'\n')
        self.sockets.append(connection)
        return connection

    def ask(self, request, uid=0):
        """Every line until sessiond closes."""
        connection = self.connect(request, uid)
        with connection.makefile() as lines:
            return lines.read().splitlines()

    def greeter(self, count=1, mode=None):
        """The count-th greeter started, once it runs."""
        entry = self.until(lambda: len(self.log('wlgreeter')) >= count and self.log('wlgreeter')[count - 1], f'greeter {count}')
        if mode:
            self.assertEqual(entry['env']['OK_GREETER_MODE'], mode)
        return entry

    def login(self, user='root', secret='6869', number=1):
        reply = self.ask(f'AUTHENTICATE user={user} secret={secret}', uid=72)
        self.assertRegex(reply[0], r'^OKSESS1 CREATED id=[1-9]')
        return int(reply[0].split('=')[1]), self.until(
            lambda: len(self.log('wldesktop')) >= number and self.log('wldesktop')[number - 1], 'session leader')

    def active(self):
        return self.ask('STATE')[0]

    # Cases

    def test_discovery_distinguishes_contention_and_store_errors(self):
        self.start()
        self.greeter()
        for fault, code in (('lock-timeout', 'lock-timeout'), ('bad-users', 'user-store')):
            path = self.base / fault
            path.touch()
            self.assertEqual(self.ask('USERS', 72), ['OKSESS1 ERROR code=' + code])
            path.unlink()
            self.assertRegex(self.output(), rf'event=accounts request=users reason={code} errno=\d+ lock_ms=\d+')
        self.assertEqual(self.ask('USERS', 72), ['USER uid=0 name=root', 'USER uid=1000 name=bob', 'END'])
        (self.base / 'account').unlink()
        (self.base / 'account').mkdir()
        self.assertEqual(self.ask('USERS', 72), ['OKSESS1 ERROR code=account-store'])

    def test_setup_mapped_live_desktop(self):
        (self.base / 'root/home/live').mkdir()
        (self.base / 'root/etc/okgui').mkdir()
        (self.base / 'root/etc/okgui/settings.conf').write_text('# setup 411120\nlocale = zh\n')
        (self.base / 'root/run/setup-live').touch()
        for name in ('wlgreeter', 'wlinstall'):
            (self.base / (name + '-exits')).touch()
        subprocess.run([self.program, 'setup'], check=True, timeout=10,
                       env={'SESSIOND_HOST': str(self.base), 'ASAN_OPTIONS': 'detect_leaks=0'})
        [installer] = self.log('wlinstall')
        self.assertEqual((installer['uid'], installer['env']['WAYLAND_DISPLAY']), (1000, '/run/wayland/session-1'))
        self.assertNotIn('TZ', installer['env'])
        self.assertEqual(installer['env']['OK_KEYBOARD'], 'gb')

    def test_setup_workers_under_interruption(self):
        self.worker(name="live", expected=2)
        (self.base / "root/run/setup-live").touch()
        self.worker(name="live")
        self.assertFalse((self.base / "account").exists())
        (self.base / "root/run/setup-live").unlink()
        fault = self.base / "fail-add"
        fault.touch()
        self.worker("first", "bob", expected=1)
        fault.unlink()
        self.assertFalse((self.base / "account").exists())
        fault = self.base / "fail-stage-publish"
        fault.touch()
        self.worker("first", "bob", expected=2)
        fault.unlink()
        self.worker("first", "bob", expected=2)
        self.assertTrue((self.base / "staged-add").exists())
        (self.base / "root/etc/okgui").mkdir()
        (self.base / "root/etc/okgui/first").touch()
        self.worker("first", "eve", expected=2)
        self.worker("first", "bob", "wrong", expected=2)
        self.worker("first", "bob")
        self.assertFalse((self.base / "staged-add").exists())
        self.worker("first", "eve", expected=2)

    def test_setup_live_identity_and_desktop_preferences(self):
        (self.base / 'root/home/live').mkdir()
        settings = self.base / 'root/etc/okgui/settings.conf'
        settings.parent.mkdir()
        settings.write_text('# setup 411120\nlocale = zh\n')
        self.start(administrator=False)
        self.greeter()
        request = 'AUTHENTICATE user=live secret=31'
        self.assertEqual(self.ask(request, 72), ['OKSESS1 ERROR code=unconfigured'])
        (self.base / 'root/run/setup-live').touch()
        self.assertEqual(self.ask(request, 72), ['OKSESS1 CREATED id=1'])
        leader = self.until(lambda: self.log('wldesktop'), 'live desktop')[0]
        self.assertEqual((leader['uid'], leader['env']['USER']), (1000, 'live'))
        (self.base / 'wlinstall-exits').touch()
        (self.base / 'event').write_text('OKCOMP1 EVENT ready id=1\n')
        installer = self.until(lambda: self.log('wlinstall'), 'automatic installer')[0]
        self.assertEqual((installer['uid'], installer['env']['WAYLAND_DISPLAY']), (1000, '/run/wayland/session-1'))
        self.assertNotIn('TZ', leader['env'])
        self.assertEqual(leader['env']['OK_KEYBOARD'], 'gb')
        self.assertFalse((self.base / 'account').exists())

    def test_setup_resumes_only_the_authenticated_first_add(self):
        marker = self.base / 'root/etc/okgui/first'
        marker.parent.mkdir()
        marker.touch()
        self.start(administrator=False)
        self.greeter()
        fault = self.base / 'fail-stage-publish'
        fault.touch()
        request = 'ENROLL_LOGIN user=bob secret=6869'
        self.assertEqual(self.ask(request, 72), ['OKSESS1 ERROR code=configured'])
        fault.unlink()
        self.assertEqual(self.ask(request.replace('bob', 'eve'), 72), ['OKSESS1 ERROR code=configured'])
        self.assertEqual(self.ask(request.replace('6869', '796f'), 72), ['OKSESS1 ERROR code=denied'])
        self.assertEqual(self.ask(request, 72), ['OKSESS1 CREATED id=1'])
        self.assertFalse((self.base / 'staged-add').exists())

    def test_first_login_derives_once(self):
        self.start(administrator=False)
        self.greeter()
        request = 'ENROLL_LOGIN user=bob secret=6869'
        self.assertEqual(self.ask(request, 72), ['OKSESS1 CREATED id=1'])
        leader = self.until(lambda: self.log('wldesktop'), 'session leader')[0]
        self.assertEqual((leader['uid'], leader['env']['USER']), (1000, 'bob'))
        self.assertEqual(self.ask(request, 72), ['OKSESS1 ERROR code=configured'])
        self.assertEqual((self.base / 'derivations').read_bytes(), b'+')
        self.assertFalse((self.base / 'root/etc/okgui').exists())  # no language was said

    def test_first_language_is_the_systems_unless_it_has_one(self):
        settings = self.base / 'root/etc/okgui/settings.conf'
        self.start(administrator=False)
        self.greeter()
        self.assertEqual(self.ask('ENROLL user=bob secret=6869 locale=zh', 72), ['OKSESS1 OK'])
        self.assertEqual((settings.read_text(), settings.stat().st_mode & 0o777), ('locale = zh\n', 0o644))
        self.assertEqual([p.name for p in settings.parent.iterdir()], ['settings.conf'])
        self.assertEqual(settings.parent.stat().st_mode & 0o777, 0o755)

    def test_first_language_keeps_the_systems_settings(self):
        settings = self.base / 'root/etc/okgui/settings.conf'
        settings.parent.mkdir()
        settings.write_text('names = fun\n')
        self.start(administrator=False)
        self.greeter()
        self.assertEqual(self.ask('ENROLL user=bob secret=6869 locale=zh', 72), ['OKSESS1 OK'])
        self.assertEqual(settings.read_text(), 'names = fun\n')

    def test_full_disk_leaves_setup_retryable(self):
        for point in ('fail-add', 'full-home', 'full-root'):
            fault = self.base / point
            fault.touch()
            self.worker('first', 'bob', expected=1)
            fault.unlink()
            for name in ('users', 'account', 'account-next', 'prepared-bob', 'staged-add'):
                self.assertFalse((self.base / name).exists(), name)
        self.worker('first', 'bob')
        self.worker('login', 'bob')

    def test_interrupted_before_administrator_selection(self):
        self.worker('first', 'bob')
        (self.base / 'account').unlink()
        (self.base / 'staged-add').touch()
        self.worker('first', 'eve')
        self.assertFalse((self.base / 'prepared-bob').exists())
        self.worker('login', 'eve')

    def test_resume_first_user_requires_current_root_password(self):
        self.enrolled()
        (self.base / 'users').unlink()
        (self.base / 'prepared-bob').rmdir()
        self.start(administrator=False)
        self.greeter()
        request = 'ENROLL_LOGIN user=bob secret=6869'
        self.assertEqual(self.ask('USERS', 72), ['USER uid=0 name=root', 'END'])
        root = (self.base / 'account').read_bytes()
        self.assertEqual(self.ask('ENROLL_LOGIN user=eve secret=796f', 72), ['OKSESS1 ERROR code=denied'])
        self.assertFalse((self.base / 'users').exists())
        self.assertEqual(self.ask(request, 72), ['OKSESS1 CREATED id=1'])
        self.assertEqual((self.base / 'account').read_bytes(), root)
        self.assertEqual(self.ask('USERS', 72), ['USER uid=0 name=root', 'USER uid=1000 name=bob', 'END'])
        self.assertEqual(self.until(lambda: self.log('wldesktop'), 'session leader')[0]['uid'], 1000)

    def test_an_unfinished_first_user_is_the_administrators_to_complete(self):
        self.start(administrator=False)
        self.greeter()
        fault = self.base / 'fail-stage-publish'
        fault.touch()
        self.assertEqual(self.ask('ENROLL_LOGIN user=bob secret=6869', 72), ['OKSESS1 ERROR code=configured'])
        fault.unlink()
        self.assertEqual(self.ask('USERS', 72), ['USER uid=0 name=root', 'END'])
        self.assertFalse(any(line.startswith('START ') for line in self.commands()))
        self.assertTrue((self.base / 'prepared-bob').is_dir())  # the home is made already
        self.login()
        self.assertEqual(self.ask('USERS', 72), ['USER uid=0 name=root', 'USER uid=1000 name=bob', 'END'])

    def test_console_wins_during_derivation(self):
        self.enrolled()
        (self.base / 'account').rename(self.base / 'concurrent')
        self.start(administrator=False)
        self.greeter()
        self.assertEqual(self.ask('ENROLL_LOGIN user=eve secret=796f', 72), ['OKSESS1 ERROR code=configured'])
        self.assertEqual(self.ask('USERS', 72)[0], 'USER uid=0 name=root')
        self.assertFalse(any(line.startswith('START ') for line in self.commands()))

    def worker(self, kind='login', name='root', password='hi', expected=0):
        result = subprocess.run([self.program, kind, name, password], timeout=10,
                                env={'SESSIOND_HOST': str(self.base), 'ASAN_OPTIONS': 'detect_leaks=0'})
        self.assertEqual(result.returncode, expected)

    def test_user_list_send_errors(self):
        for count in (0, 1, -1):
            with self.subTest(count=count):
                result = subprocess.run([self.program, 'users', str(count)], capture_output=True, check=True,
                                        env={'SESSIOND_HOST': str(self.base), 'ASAN_OPTIONS': 'detect_leaks=0'})
                expected = errno.EPIPE if count < 0 else errno.EIO
                self.assertIn(f'request=users reason=send errno={expected} '.encode(), result.stdout)

    def test_lock_appearance(self):
        (self.base / 'wlgreeter-exits').touch()
        public = self.base / 'root/etc/okgui'
        public.mkdir(mode=0o755)
        for count, (case, expected) in enumerate((('valid', '111'), ('missing', None), ('invalid', None), ('login', None)), 1):
            with self.subTest(case=case):
                for path in public.iterdir():
                    path.unlink()
                subprocess.run([self.program, 'appearance', case], check=True, timeout=10,
                               env={'SESSIOND_HOST': str(self.base), 'ASAN_OPTIONS': 'detect_leaks=0'})
                entry = self.greeter(count, 'login' if case == 'login' else 'lock')
                self.assertEqual(entry['env'].get('OK_GREETER_LOOK'), expected)
                words = {p.name: (p.read_bytes(), p.stat().st_mode & 0o777) for p in public.iterdir()}
                self.assertEqual(words, {'login-1000': (b'zh', 0o644), 'login-last': (b'zh', 0o644)}
                                 if case in ('valid', 'login') else {})
                self.assertEqual((entry['uid'], entry['env']['HOME']), (72, '/'))

    def test_created_requires_desktop_exec(self):
        desktop = self.base / 'root/bin/wldesktop'
        desktop.unlink()
        for case in ('exec', 'home', 'silent', 'success', 'shutdown', 'late', 'crossed', 'lost', 'unmapped', 'mapped', 'replay'):
            with self.subTest(case=case):
                if case == 'home':
                    desktop.write_text('#!/bin/sh\nexec /bin/sleep 10\n')
                    desktop.chmod(0o755)
                    (self.base / 'root/root').rmdir()
                elif case == 'silent':
                    (self.base / 'root/root').mkdir()
                    desktop.write_text('#!/bin/sh\nexit 0\n')
                elif case == 'success':
                    desktop.write_text('#!/usr/bin/python3\nimport os, time\n'
                                       'fd = int(os.environ["OK_DESKTOP_START_FD"])\n'
                                       'os.write(fd, b"R")\ntime.sleep(10)\n')
                result = subprocess.run([self.program, 'launch', case],
                                        env={'SESSIOND_HOST': str(self.base), 'ASAN_OPTIONS': 'detect_leaks=0'},
                                        capture_output=True, timeout=12)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                if case == 'replay':
                    self.assertEqual(result.stdout.count(b'event=ready id=1'), 1)
                if case in ('exec', 'home'):
                    self.assertIn(f'step={case}'.encode(), result.stdout)
                    self.assertNotIn(b'event=created', result.stdout)

    def test_login_requires_durable_publication(self):
        self.worker('enroll', 'bob')
        for name, password, store in [('root', 'hi', 'account'), ('bob', 'hi', 'users')]:
            fault = self.base / f'fail-{store}-sync'
            fault.touch()
            self.worker('login', name, password, expected=1)
            fault.unlink()
            self.worker('login', name, password)

    def test_full_disk_at_legacy_add_recovery(self):
        self.worker('enroll', 'bob')
        (self.base / 'prepared-bob').rmdir()
        (self.base / 'staged-add').touch()
        (self.base / 'full-home').touch()
        self.worker('login', 'bob', expected=2)
        self.worker('login', 'root')
        self.assertFalse((self.base / 'staged-add').exists())
        self.assertFalse((self.base / 'users').exists())
        (self.base / 'full-home').unlink()
        self.worker('first', 'eve', 'wrong', expected=2)
        self.worker('first', 'eve')

    def test_recovery_sync_precedes_home(self):
        self.worker('enroll', 'bob')
        (self.base / 'prepared-bob').rmdir()
        staged, fault = self.base / 'staged-add', self.base / 'fail-stage'
        staged.touch()
        fault.touch()
        self.worker(expected=1)
        self.assertFalse((self.base / 'prepared-bob').exists())
        self.assertTrue(staged.exists())
        fault.unlink()
        self.worker()
        self.assertTrue((self.base / 'prepared-bob').is_dir())
        self.assertFalse(staged.exists())

    def test_failed_activation_needs_authenticated_recovery(self):
        self.start(administrator=False)
        self.greeter()
        fault = self.base / 'fail-active'
        fault.touch()
        self.assertEqual(self.ask('ENROLL_LOGIN user=bob secret=6869', 72), ['OKSESS1 ERROR code=failed'])
        fault.unlink()
        self.assertEqual(self.ask('ENROLL_LOGIN user=eve secret=796f', 72), ['OKSESS1 ERROR code=configured'])
        self.assertEqual(self.ask('AUTHENTICATE user=root secret=00', 72), ['OKSESS1 ERROR code=denied'])
        self.assertFalse(any(line.startswith('START ') for line in self.commands()))
        self.login()

    def test_disconnected_enrollment_cannot_open_a_session(self):
        self.start(administrator=False)
        self.greeter()
        connection = self.connect('ENROLL_LOGIN user=bob secret=6869', 72)
        self.until(lambda: (self.base / 'derivations').exists(), 'worker')
        connection.close()
        self.until(lambda: self.ask('ENROLL user=bob secret=6869', 72) == ['OKSESS1 OK'], 'new enrollment')
        self.assertFalse(any(line.startswith('START ') for line in self.commands()))

    def test_first_account_then_login_logout_and_a_second_user(self):
        self.start(administrator=False)
        first = self.greeter(1, 'login')
        self.assertEqual((first['uid'], first['sid'], first['pgrp']), (72, first['pid'], first['pid']))
        self.assertEqual(first['fds'], [])
        self.assertEqual(first['env'], {'HOME': '/', 'USER': 'greeter', 'LOGNAME': 'greeter', 'PATH': '/bin:/usr/pkg/bin',
                                        'SHELL': '/bin/sh', 'LANG': 'C.UTF-8', 'WAYLAND_DISPLAY': '/run/wayland/greeter',
                                        'XDG_RUNTIME_DIR': '/run/user/72', 'XDG_SESSION_TYPE': 'wayland', 'OK_GREETER_MODE': 'login'})
        self.assertEqual(self.active(), 'OKSESS1 STATE accounts=unconfigured greeter=1 active=0')
        self.assertEqual(self.ask('USERS', 72), ['END'])
        self.assertEqual(self.ask('AUTHENTICATE user=root secret=6869', 72), ['OKSESS1 ERROR code=unconfigured'])
        for taken in ('greeter', 'root'):
            self.assertEqual(self.ask(f'ENROLL user={taken} secret=6869', 72), ['OKSESS1 ERROR code=name'])
        self.assertEqual(self.ask('ENROLL user=bob secret=6869', 72), ['OKSESS1 OK'])
        self.assertEqual(self.ask('ENROLL user=eve secret=6869', 72), ['OKSESS1 ERROR code=configured'])
        self.assertEqual(self.ask('USERS', 72), ['USER uid=0 name=root', 'USER uid=1000 name=bob', 'END'])

        begun = time.monotonic()
        self.assertEqual(self.ask('AUTHENTICATE user=root secret=00', 72), ['OKSESS1 ERROR code=denied'])
        self.assertGreater(time.monotonic() - begun, 1.0)  # the fixed delay
        self.assertEqual(self.ask('AUTHENTICATE user=nobody secret=6869', 72), ['OKSESS1 ERROR code=denied'])
        self.assertEqual(self.log('wldesktop'), [])

        session, leader = self.login()
        self.assertEqual((leader['uid'], leader['sid'], leader['pgrp']), (0, leader['pid'], leader['pid']))
        self.assertEqual((leader['fds'], leader['umask']), ([], 0o077))
        self.assertTrue(leader['cwd'].endswith('/root/root'))
        self.assertEqual(leader['env'], {'HOME': '/root', 'USER': 'root', 'LOGNAME': 'root', 'PATH': '/bin:/usr/pkg/bin',
                                         'SHELL': '/bin/sh', 'LANG': 'C.UTF-8', 'WAYLAND_DISPLAY': f'/run/wayland/session-{session}',
                                         'XDG_RUNTIME_DIR': '/run/user/0', 'XDG_SESSION_TYPE': 'wayland', 'OK_SESSION_ID': str(session)})
        self.assertEqual(self.active(), f'OKSESS1 STATE accounts=ready greeter=1 active={session}')
        self.assertEqual(self.ask('AUTHENTICATE user=bob secret=6869', 72), ['OKSESS1 ERROR code=busy'])
        # The greeter leaves once the session shows something.
        (self.base / 'event').write_text(f'OKCOMP1 EVENT ready id={session}\n')
        self.assertFalse(self.wait_gone(first['pid'], 5))
        self.assertEqual(len(self.log('wlgreeter')), 1)

        runtime = self.base / 'root/run/user/0'
        (runtime / 'deep/er').mkdir(parents=True)
        (runtime / 'deep/er/file').write_text('x')
        (runtime / 'link').symlink_to(self.base / 'uid')
        self.assertEqual(self.ask(f'LOGOUT id={session}'), ['OKSESS1 OK'])
        self.until(lambda: self.active().endswith('active=0'), 'the end of the session')
        self.assertFalse(self.alive(leader['pid']))
        self.assertFalse(self.alive(leader['stubborn']))  # ignored SIGTERM, in a group of its own
        self.assertFalse(runtime.exists())
        self.assertTrue((self.base / 'uid').exists())
        self.assertIn(f'END id={session}', self.commands())

        self.greeter(2, 'login')
        second, leader = self.login('bob', '6869', 2)
        self.assertEqual((second, leader['uid'], leader['env']['HOME'], leader['env']['XDG_RUNTIME_DIR']),
                         (session + 1, 1000, '/home/bob', '/run/user/1000'))
        self.assertTrue(leader['cwd'].endswith('/home/bob'))

    def test_a_retry_at_once_is_checked_and_not_busy(self):
        self.start()
        self.greeter()
        (self.base / 'linger').write_text('')  # the worker is still there when its verdict is answered
        for _ in range(3):
            begun = time.monotonic()
            self.assertEqual(self.ask('AUTHENTICATE user=root secret=00', 72), ['OKSESS1 ERROR code=denied'])
            self.assertGreater(time.monotonic() - begun, 1.0)  # every refusal costs its delay
        # One check at a time, its delay included: guesses cannot run side by side.
        first = self.connect('AUTHENTICATE user=root secret=00', 72)
        self.assertEqual(self.ask('AUTHENTICATE user=root secret=6869', 72), ['OKSESS1 ERROR code=busy'])
        time.sleep(0.8)  # past the derivation, inside the delay
        self.assertEqual(self.ask('AUTHENTICATE user=root secret=6869', 72), ['OKSESS1 ERROR code=busy'])
        self.assertEqual(self.log('wldesktop'), [])
        with first.makefile() as lines:
            self.assertEqual(lines.read(), 'OKSESS1 ERROR code=denied\n')
        self.login()

    def test_lock_and_unlock(self):
        self.start()
        self.greeter()
        account = self.base / 'account'  # the administrator has another password now
        self.assertEqual(account.read_bytes().count(b'right'), 1)
        account.write_bytes(account.read_bytes().replace(b'right', b'other'))
        session, leader = self.login('bob', '6869')
        watch = self.connect('WATCH', 1000).makefile()
        self.assertEqual(watch.readline(), 'OKSESS1 OK\n')  # accepted as 1000, before the uid file changes
        other = self.connect('WATCH', 1001).makefile()
        self.assertEqual(other.readline(), 'OKSESS1 OK\n')
        (self.base / 'event').write_text(f'OKCOMP1 EVENT ready id={session}\n')
        self.until(lambda: 'event=ready' in self.output(), 'ready')
        self.assertEqual(self.ask(f'LOCK id={session}', 1001), ['OKSESS1 ERROR code=permission'])
        self.assertEqual(self.ask(f'UNLOCK id={session} secret=6869', 72), ['OKSESS1 ERROR code=not-locked'])
        self.assertEqual(self.ask(f'LOCK id={session}', 1000), ['OKSESS1 OK'])
        lock = self.greeter(2, 'lock')
        self.assertNotIn('OK_GREETER_LOOK', lock['env'])
        self.assertEqual((lock['env']['OK_SESSION_ID'], lock['env']['OK_GREETER_USER']), (str(session), 'bob'))
        for uid in (0, 1000, 1001):
            self.assertEqual(self.ask(f'UNLOCK id={session} secret=6869', uid), ['OKSESS1 ERROR code=permission'])
        for wrong in ('00', '6372617368'):  # the administrator's, one that kills the worker
            expected = 'failed' if wrong == '6372617368' else 'denied'
            self.assertEqual(self.ask(f'UNLOCK id={session} secret={wrong}', 72), [f'OKSESS1 ERROR code={expected}'])
        self.assertNotIn(f'UNLOCK id={session}', self.commands())
        # A dead lock greeter comes back; the session stays locked meanwhile.
        os.kill(lock['pid'], signal.SIGKILL)
        again = self.greeter(3, 'lock')
        self.assertNotIn(f'UNLOCK id={session}', self.commands())
        self.assertEqual(self.ask(f'UNLOCK id={session} secret=6869', 72), ['OKSESS1 OK'])
        self.assertFalse(self.wait_gone(again['pid'], 5))
        self.assertIn(f'UNLOCK id={session}', self.commands())
        self.assertTrue(self.alive(leader['pid']))
        # Ten idle minutes lock too; less does not.
        (self.base / 'event').write_text('OKCOMP1 EVENT idle seconds=540\nOKCOMP1 EVENT idle seconds=600\n')
        self.greeter(4, 'lock')
        self.assertEqual(self.commands().count(f'LOCK id={session}'), 2)
        os.kill(leader['pid'], signal.SIGKILL)
        self.assertEqual([watch.readline() for _ in range(4)],
                         [f'OKSESS1 EVENT {name} id={session}\n' for name in ('locked', 'unlocked', 'locked', 'ended')])
        self.greeter(5, 'login')
        self.assertEqual(self.ask('SHUTDOWN'), ['OKSESS1 OK'])
        self.assertEqual(watch.readline(), 'OKSESS1 EVENT shutdown\n')
        self.assertEqual(other.readline(), 'OKSESS1 EVENT shutdown\n')  # nothing of another user's session

    def test_requests_need_their_peer(self):
        self.start()
        self.greeter()
        for request in ('USERS', 'ENROLL_LOGIN user=eve secret=00', 'ENROLL user=eve secret=00', 'AUTHENTICATE user=root secret=6869'):
            for uid in (0, 71, 1000):
                self.assertEqual(self.ask(request, uid), ['OKSESS1 ERROR code=permission'])
        for request in ('SHUTDOWN', 'REBOOT', 'LOCK id=1', 'LOGOUT id=1', 'ACTIVATE id=1', 'TERMINATE id=1'):
            self.assertEqual(self.ask(request, 1000), ['OKSESS1 ERROR code=permission'])
        self.assertEqual(self.ask('LOCK id=7'), ['OKSESS1 ERROR code=no-session'])
        for bad in ('OK', 'LOCK', 'LOCK id=0', 'STATE now', 'NOPE', 'AUTHENTICATE user=root secret=6', 'x' * 200):
            self.assertEqual(self.ask(bad, 72), ['OKSESS1 ERROR code=invalid'])
        # One user cannot use up the connections.
        silent = []
        for _ in range(5):
            silent.append(self.connect('WATCH', 1000))
            self.assertEqual(silent[-1].recv(64), b'OKSESS1 OK\n')
        try:
            self.assertEqual(self.ask('STATE', 1000), ['OKSESS1 ERROR code=busy'])
        except (ConnectionResetError, BrokenPipeError):
            pass  # closed before the request arrived
        self.assertEqual(self.active(), 'OKSESS1 STATE accounts=ready greeter=1 active=0')
        self.assertFalse((self.base / 'power').exists())

    def test_requests_are_served_during_a_password_check(self):
        self.start()
        self.greeter()
        check = self.connect('AUTHENTICATE user=root secret=00', 72)
        begun = time.monotonic()
        # The same user: its record must not change before sessiond reads it.
        self.assertEqual(self.ask('STATE', 72), ['OKSESS1 STATE accounts=ready greeter=1 active=0'])
        self.assertLess(time.monotonic() - begun, 1.0)
        self.assertEqual(self.ask('AUTHENTICATE user=bob secret=6869', 72), ['OKSESS1 ERROR code=busy'])
        self.assertEqual(check.recv(64), b'OKSESS1 ERROR code=denied\n')

    def test_an_answered_check_is_over_before_its_process_is(self):
        # Legacy clients may still submit separate requests.
        self.start(administrator=False)
        self.greeter()
        (self.base / 'linger').touch()
        self.assertEqual(self.ask('ENROLL user=bob secret=6869', 72), ['OKSESS1 OK'])
        self.assertEqual(self.ask('AUTHENTICATE user=root secret=6869', 72), ['OKSESS1 CREATED id=1'])

    def test_idle_wait_wakes_for_a_child_alone(self):
        self.start()
        greeter = self.greeter()
        self.until(lambda: 'idle wait' in self.output(), 'an untimed child and client wait')
        os.kill(greeter['pid'], signal.SIGKILL)
        self.until(lambda: 'event=greeter-exit' in self.output(), 'greeter exit without a client request')
        self.assertNotEqual(self.greeter(2)['pid'], greeter['pid'])

    def test_a_dying_greeter_backs_off(self):
        (self.base / 'wlgreeter-exits').touch()
        self.start()
        self.greeter(4)
        waits = [int(line.rsplit('=', 1)[1]) for line in self.output().splitlines() if 'event=greeter-exit' in line]
        self.assertEqual(waits[:3], [250, 500, 1000])
        (self.base / 'wlgreeter-exits').unlink()
        self.assertTrue(self.alive(self.greeter(5)['pid']) or self.greeter(6))

    def test_a_dead_leader_ends_its_session(self):
        self.start()
        self.greeter()
        session, leader = self.login()
        os.kill(leader['pid'], signal.SIGKILL)
        self.until(lambda: self.active().endswith('active=0'), 'the end of the session')
        self.assertFalse(self.alive(leader['stubborn']))
        self.assertIn(f'event=ending id={session} reason=leader-exit', self.output())

    def test_a_dead_compositor_ends_the_session_locked_or_not(self):
        self.start()
        self.greeter()
        session, leader = self.login()
        self.assertEqual(self.ask(f'LOCK id={session}'), ['OKSESS1 OK'])
        lock = self.greeter(2, 'lock')
        self.compositor.kill()
        self.compositor.wait()
        self.assertFalse(self.wait_gone(leader['pid'], 9))
        self.assertFalse(self.wait_gone(leader['stubborn'], 9))
        self.assertFalse(self.wait_gone(lock['pid'], 9))
        self.assertNotIn('event=unlocked', self.output())
        self.until(lambda: self.active().endswith('active=0'), 'the end of the session')  # until then it is busy
        self.assertEqual(self.ask('AUTHENTICATE user=root secret=6869', 72), ['OKSESS1 ERROR code=display'])
        self.start_compositor()
        self.greeter(3, 'login')
        self.login(number=2)

    def test_a_lost_connection_repeats_the_lock(self):
        self.start()
        self.greeter()
        session, leader = self.login()
        (self.base / 'hold-LOCK').touch()
        lock = self.connect(f'LOCK id={session}')
        self.until(lambda: f'LOCK id={session}' in self.commands(), 'the lock request')
        (self.base / 'hold-LOCK').unlink()
        (self.base / 'disconnect').touch()
        self.assertEqual(lock.recv(64), b'OKSESS1 OK\n')
        self.assertEqual(self.commands().count(f'LOCK id={session}'), 2)
        self.assertTrue(self.alive(leader['pid']))
        self.greeter(2, 'lock')

    def test_a_compositor_that_cannot_lock_loses_the_session(self):
        self.start()
        self.greeter()
        session, leader = self.login()
        (self.base / 'hold-LOCK').touch()
        self.assertEqual(self.ask(f'LOCK id={session}'), ['OKSESS1 ERROR code=no-session'])
        self.compositor.wait(timeout=5)  # killed by sessiond
        self.assertFalse(self.wait_gone(leader['pid'], 9))
        self.assertIn('event=compositor-hung', self.output())

    def test_a_refused_start_leaves_the_greeter(self):
        self.start()
        greeter = self.greeter()
        (self.base / 'refuse-START').write_text('failed')
        self.assertEqual(self.ask('AUTHENTICATE user=root secret=6869', 72), ['OKSESS1 ERROR code=display'])
        self.assertEqual(self.active(), 'OKSESS1 STATE accounts=ready greeter=1 active=0')
        self.assertTrue(self.alive(greeter['pid']))
        (self.base / 'refuse-START').unlink()
        self.login()

    def test_a_dead_sessiond_leaves_no_session(self):
        self.start()
        self.greeter()
        _, leader = self.login()
        self.sessiond.kill()
        self.sessiond.wait()
        for pid in self.started():
            self.assertFalse(self.wait_gone(pid, 9))
        # A new one closes what the compositor still shows.
        (self.base / 'status-active').write_text('1')
        self.start(compositor=False, administrator=False)
        self.until(lambda: 'END id=1' in self.commands(), 'the stale session closed')
        self.greeter(2, 'login')

    def test_shutdown_ends_the_session_first(self):
        self.start()
        self.greeter()
        session, leader = self.login('bob', '6869')
        (self.base / 'power-answer').write_text('1')
        for uid in (72, 1000):
            for request in ('REBOOT', 'SHUTDOWN', f'LOGOUT id={session}'):
                self.assertEqual(self.ask(request, uid), ['OKSESS1 ERROR code=permission'])
        self.assertTrue(self.alive(leader['pid']))
        self.assertEqual(self.ask('REBOOT'), ['OKSESS1 OK'])
        self.assertEqual(self.ask('AUTHENTICATE user=root secret=6869', 72), ['OKSESS1 ERROR code=shutdown'])
        self.until(lambda: (self.base / 'power').exists(), 'the request to PID1')
        self.assertEqual([pid for pid in self.started() if self.alive(pid)], [])
        self.assertTrue((self.base / 'power').read_text().endswith(' REBOOT\n'))
        # PID1 refused: the login screen comes back after the last try.
        self.greeter(2, 'login')
        self.assertEqual(len((self.base / 'power').read_text().splitlines()), 5)
        (self.base / 'power-answer').write_text('0')
        (self.base / 'power').unlink()
        self.assertEqual(self.ask('SHUTDOWN', 72), ['OKSESS1 OK'])
        self.until(lambda: (self.base / 'power').exists(), 'the request to PID1')
        self.assertTrue((self.base / 'power').read_text().endswith(' POWEROFF\n'))

    def test_a_machine_without_power_off_is_halted(self):
        self.start()
        self.greeter()
        (self.base / 'power-answer').write_text('no-poweroff')
        self.assertEqual(self.ask('SHUTDOWN', 72), ['OKSESS1 OK'])
        self.until(lambda: (self.base / 'power').exists() and
                   len((self.base / 'power').read_text().splitlines()) == 2, 'both requests')
        self.assertEqual([line.split()[-1] for line in (self.base / 'power').read_text().splitlines()],
                         ['POWEROFF', 'HALT'])

    def test_console_sessions(self):
        self.start(compositor=False)
        self.assertEqual(self.ask('CREATE tty=console'), ['OKSESS1 ERROR code=not-session-leader'])
        leader = subprocess.Popen([sys.executable, '-c', 'import socket, sys, time\n'
                                   's = socket.socket(socket.AF_UNIX)\ns.connect(sys.argv[1])\n'
                                   's.sendall(b"OKSESS1 CREATE tty=console\\n")\nprint(s.recv(64), flush=True)\ntime.sleep(60)',
                                   str(self.base / 'root/run/sessiond.sock')], start_new_session=True, stdout=subprocess.PIPE)
        self.children.append(leader)
        self.assertIn(b'CREATED id=1', leader.stdout.readline())
        leader.stdout.close()
        self.assertEqual(self.ask('LIST'), ['OKSESS1 LIST sessions=1 active=0',
                                            f'SESSION id=1 uid=0 leader={leader.pid} sid={leader.pid} tty=console seat=0', 'END'])
        self.assertEqual(self.ask('LOCK id=1'), ['OKSESS1 ERROR code=no-session'])  # not a graphical one
        self.assertEqual(self.active(), 'OKSESS1 STATE accounts=ready greeter=0 active=0')
        self.assertTrue((self.base / 'root/run/user/0').is_dir())
        self.assertEqual(self.ask('TERMINATE id=1'), ['OKSESS1 OK'])
        leader.wait(timeout=5)
        self.until(lambda: self.ask('LIST')[0].endswith('sessions=0 active=0'), 'the end of the session')
        self.assertFalse((self.base / 'root/run/user/0').exists())

    def console(self, session):
        leader = subprocess.Popen([sys.executable, '-c', 'import socket, sys, time\n'
                                   's = socket.socket(socket.AF_UNIX)\ns.connect(sys.argv[1])\n'
                                   's.sendall(b"OKSESS1 CREATE tty=console\\n")\nprint(s.recv(64), flush=True)\ntime.sleep(60)',
                                   str(self.base / 'root/run/sessiond.sock')], start_new_session=True, stdout=subprocess.PIPE)
        self.children.append(leader)
        self.assertIn(b'CREATED id=%d' % session, leader.stdout.readline())
        leader.stdout.close()
        return leader

    def restart(self, meanwhile=lambda: None, compositor=False):
        self.sessiond.kill()
        self.sessiond.wait()
        meanwhile()
        (self.base / 'out').write_text('')
        self.start(compositor=compositor, administrator=False)

    def test_a_successor_takes_over_the_consoles(self):
        self.start(compositor=False)
        lives, dies = self.console(1), self.console(2)
        runtime = self.base / 'root/run/user/0'
        (runtime / 'socket').write_text('in use')
        other = self.base / 'root/run/user/1000'
        other.mkdir()
        kept = self.base / 'root/run/sessiond'
        (kept / '7').write_text('1000 1000 0 graphical')  # its desktop ended with its sessiond
        (kept / '8').write_text('1000 10')  # cut short
        (kept / 'new').write_text('')

        def end_one():
            dies.kill()
            dies.wait()
        self.restart(end_one)
        self.assertEqual(self.ask('LIST'), ['OKSESS1 LIST sessions=1 active=0',
                                            f'SESSION id=1 uid=0 leader={lives.pid} sid={lives.pid} tty=console seat=0', 'END'])
        self.assertIn('event=restored id=1\n', self.output())
        self.assertEqual((runtime / 'socket').read_text(), 'in use')
        self.assertFalse(other.exists())
        self.assertEqual([path.name for path in kept.iterdir()], ['1'])
        self.console(8)  # no number is given out twice
        self.assertEqual(self.ask('TERMINATE id=1'), ['OKSESS1 OK'])
        lives.wait(timeout=5)
        self.until(lambda: self.ask('LIST')[0].endswith('sessions=1 active=0'), 'the end of the session')
        self.assertEqual((runtime / 'socket').read_text(), 'in use')
        self.assertEqual([path.name for path in kept.iterdir()], ['8'])

    def test_a_successor_keeps_the_promise_to_power_off(self):
        self.start()
        self.greeter()
        self.login('bob', '6869')
        (self.base / 'power-answer').write_text('0')
        self.assertEqual(self.ask('REBOOT'), ['OKSESS1 OK'])
        self.sessiond.kill()  # its programs have seconds left to end
        self.assertFalse((self.base / 'power').exists())
        self.restart()
        self.assertIn('event=power-resumed', self.output())
        self.assertEqual(self.ask('AUTHENTICATE user=root secret=6869', 72), ['OKSESS1 ERROR code=shutdown'])
        self.until(lambda: (self.base / 'power').exists(), 'the request to PID1')
        self.assertTrue((self.base / 'power').read_text().endswith(' REBOOT\n'))

    def test_a_refused_shutdown_is_not_resumed(self):
        self.start(compositor=False)
        (self.base / 'power-answer').write_text('1')
        self.assertEqual(self.ask('REBOOT'), ['OKSESS1 OK'])
        self.until(lambda: self.ask('CREATE tty=console')[0].endswith('not-session-leader'), 'the last refusal')
        self.restart()
        self.assertNotIn('power-resumed', self.output())

    def test_deep_runtime_directory(self):
        """Nothing a session left behind reaches the next one, however deep it lies."""
        old = self.base / 'root/run/sessiond-old'
        old.mkdir(0o700)
        (old / '7/left').mkdir(parents=True)  # by an earlier sessiond
        self.start(compositor=False)
        runtime = self.base / 'root/run/user/0'
        for session in (1, 2):
            leader = subprocess.Popen([sys.executable, '-c', 'import socket, sys, time\n'
                                       's = socket.socket(socket.AF_UNIX)\ns.connect(sys.argv[1])\n'
                                       's.sendall(b"OKSESS1 CREATE tty=console\\n")\nprint(s.recv(64), flush=True)\ntime.sleep(60)',
                                       str(self.base / 'root/run/sessiond.sock')], start_new_session=True, stdout=subprocess.PIPE)
            self.children.append(leader)
            self.assertIn(b'CREATED id=%d' % session, leader.stdout.readline())
            leader.stdout.close()
            self.assertEqual(list(runtime.iterdir()), [])
            deep = runtime
            for level in range(30):
                deep /= f'level{level}'
                deep.mkdir()
                (deep / 'file').write_text('old')
            (runtime / 'link').symlink_to(self.base / 'root/home')
            for number in range(200):
                (runtime / f'file{number}').write_text('old')
            leader.kill()
            leader.wait()
            self.until(lambda: not runtime.exists(), 'the end of the session')
        self.until(lambda: not list(old.iterdir()), 'the end of the cleanup')
        self.assertTrue((self.base / 'root/home/bob').is_dir())


if __name__ == '__main__':
    unittest.main()
