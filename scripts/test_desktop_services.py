#!/usr/bin/env python3
"""The graphical session's services under PID1 (scope=hardware, QEMU).

  test_desktop_services.py --arch A --qemu QEMU --kernel kernel.bin --rootfs rootfs.desktop.img --out DIR

The image is `xmake -b rootfs-desktop` configured with
--desktop_session=stand-ins: config/services-desktop.conf and the seat's
device policy exactly as the product has them, with getty and login on the
serial console, and tests/native/session_stand_in.c in the place of the
compositor, the greeter and the session leader. Real: PID1, devd, seatd,
sessiond, getty, login, the account stores and PBKDF2, the kernel's
credentials, sockets, sessions and seat lease. Not covered: anything drawn.

 1. The graph comes up; the display user's compositor gets the seat0 lease;
    the greeter (72) may open none of the seat's nodes.
 2. The greeter enrolls the first account and the administrator; a second enrollment and a
    wrong password are refused, the right one starts session 1 (that account's).
    The idle console notices the new account, switches to the login prompt
    and logs the administrator in. The session is registered with sessiond.
 3. A user's program is refused on the seat nodes, as a seatd client and for
    every request that is not its own.
 4. Lock (the compositor confirms first), a wrong and the right password.
 5. Logout ends every process of the session, one that ignores SIGTERM too.
 6. The console login adds bob; bob gets a session as uid 1001 in /home/bob.
    Bob cannot touch the console's session, and cannot lock another's.
 7. A killed greeter comes back, a killed locked greeter does not unlock.
 8. A killed leader ends its session; a killed compositor ends the (locked)
    session and is restarted by PID1, then the login screen is back.
 9. A killed sessiond leaves no process of the session behind.
10. `SHUTDOWN` from the session's leader, but not from another program of its
    user: the session ends, PID1 stops the services, the durable root is sealed
    clean and the machine is off.
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import tempfile
import time
from pathlib import Path

from qemu_desktop import check_desktop_smp, check_poweroff
from qemu_distro import qemu_exit
from test_display_input import Qmp, console_prompt
from test_getty_login import KDF_SECONDS
from test_seat_broker import Guest as SeatGuest

ADMIN, FIRST, ADMIN_PASSWORD = 'root', 'ada', 'correct horse'  # made together, with one password
USER, USER_PASSWORD = 'bob', 'battery staple'
FAILURES = ('KERNEL PANIC', 'ASSERTION FAILED', 'event=fatal-hold', 'OK_TEST_FAIL ', 'state=failed')
SEALED = 'OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed platform=0 writer=durable'


class Guest(SeatGuest):
    """The console's root shell, and the records of the services beside it."""

    logins_from = 0

    def wait(self, pattern: str, what: str, start: int = 0, timeout: float = 90) -> re.Match:
        match = super().wait(pattern, what, start, timeout)
        if match.end() == len(match.string):  # possibly cut by the end of what has arrived
            try:
                super().wait(r'(?!)', 'more', start, 0.7)
            except RuntimeError as error:
                if 'timed out' not in str(error):
                    raise
            match = re.search(pattern, self.view(start))
        for bad in FAILURES:
            if bad in self.view():
                raise RuntimeError(f'guest failure ({bad}) while waiting for {what}')
        # Login gives up once on purpose: when its enrollment came too late.
        if self.logins_from and 'login: unable to establish' in self.view(self.logins_from):
            raise RuntimeError(f'login failed while waiting for {what}')
        return match

    def run(self, command: str, pattern: str, what: str, timeout: float = 90) -> re.Match:
        start = self.send(command)
        self.wait(pattern, what, start, timeout)
        self.wait(console_prompt('oksh>'), 'the prompt', start, timeout)
        return re.search(pattern, self.view(start))

    def ask(self, uid: int, request: str, reply: str, timeout: float = 90) -> re.Match:
        return self.run(f'session-stand-in as {uid} {request}',
                        rf'OK_STAND_IN name=session-stand-in reply (?:OKSESS1 )?{reply}(?![\w=-])', f'{request} as {uid}: {reply}',
                        timeout)

    def alive(self, *pids: int) -> dict[int, bool]:
        start = self.send('session-stand-in alive ' + ' '.join(map(str, pids)))
        return {pid: self.wait(rf'name=session-stand-in process pid={pid} alive=([01])', f'process {pid}', start)[1] == '1'
                for pid in pids}


def check_stand_ins(text: str) -> None:
    if not re.search(r'^OK_SESSIOND ready pid=\d+ protocols=OKCOMP1-ready,OKSESS1-enroll-login,desktop-start-fd\r?$', text, re.M):
        raise RuntimeError('the stand-in compositor requires sessiond with OKCOMP1 control')


def secret(password: str) -> str:
    return password.encode().hex()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--arch', required=True)
    parser.add_argument('--qemu', required=True, type=Path)
    parser.add_argument('--kernel', required=True, type=Path)
    parser.add_argument('--rootfs', required=True, type=Path)
    parser.add_argument('--out', required=True, type=Path)
    parser.add_argument('--smp', type=int, default=1)
    parser.add_argument('--timeout', type=float, default=3000)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    enroll_s, login_s = (max(floor, 4 * value) for floor, value in zip((300, 150), KDF_SECONDS[args.arch]))
    result: dict = {'arch': args.arch, 'scope': 'hardware (QEMU emulated devices)', 'cpus': args.smp, 'stand_ins': True, 'steps': []}

    with tempfile.TemporaryDirectory(prefix='ok-dsserv-') as name:
        directory = Path(name)
        disk = directory / 'disk.img'
        shutil.copy2(args.rootfs, disk)
        guest = Guest(args, disk, directory / 'qmp.sock', cpus=args.smp)
        result['command'] = guest.command
        begun = time.monotonic()

        def step(what: str, **facts) -> None:
            result['steps'].append(dict(step=what, seconds=round(time.monotonic() - begun, 1), **facts))
            print(f'[desktop-services] {result["steps"][-1]}', flush=True)

        def started(program: str, start: int, timeout: float = 120) -> dict:
            match = guest.wait(rf'OK_STAND_IN name={program} started pid=(\d+) uid=(\d+) gid=(\d+) leader=(\d)', program, start, timeout)
            pid = int(match[1])
            facts = dict(pid=pid, uid=int(match[2]), gid=int(match[3]), leader=int(match[4]))
            for key in ('OK_GREETER_MODE', 'OK_SESSION_ID', 'OK_GREETER_USER', 'HOME', 'USER', 'WAYLAND_DISPLAY', 'XDG_RUNTIME_DIR'):
                facts[key] = guest.wait(rf'name={program} environment {key}=([^\r\n]*)', key, start)[1]
            match = guest.wait(rf'name={program} directories cwd=(\S+) runtime_uid=(\d+) runtime_mode=(\d+)', 'directories', start)
            facts.update(cwd=match[1], runtime=(int(match[2]), int(match[3])))
            match = guest.wait(rf'name={program} nodes uid=\d+ seat=(\d+) display=(\d+) input=(\d+)', 'the seat nodes', start)
            # Only root, so also the administrator's own session, may open them.
            if match.groups() != (('13',) * 3 if facts['uid'] else ('0',) * 3):
                raise RuntimeError(f'{program} and the seat nodes: {match[0]}')
            if (facts['leader'], facts['runtime']) != (1, (facts['uid'], 0o700)):
                raise RuntimeError(f'{program} was started wrongly: {facts}')
            if program == 'wldesktop':
                facts['child'] = int(guest.wait(r'name=wldesktop child pid=(\d+)', 'the child', start)[1])
            return facts

        def greeter(start: int, mode: str, session: int = 0, user: str = '-') -> dict:
            facts = started('wlgreeter', start)
            expected = dict(uid=72, gid=72, OK_GREETER_MODE=mode, OK_SESSION_ID=str(session) if session else '-',
                            OK_GREETER_USER=user, HOME='/', cwd='/', WAYLAND_DISPLAY='/run/wayland/greeter',
                            XDG_RUNTIME_DIR='/run/user/72')
            if any(facts[key] != value for key, value in expected.items()):
                raise RuntimeError(f'greeter {facts} is not {expected}')
            return facts

        def login(user: str, password: str) -> tuple[int, dict]:
            start = len(guest.serial)
            session = int(guest.ask(72, f'AUTHENTICATE user={user} secret={secret(password)}', r'CREATED id=(\d+)', login_s)[1])
            facts = started('wldesktop', start)
            uid, home = (0, '/root') if user == ADMIN else (1001, f'/home/{user}')
            expected = dict(uid=uid, gid=uid, OK_SESSION_ID=str(session), USER=user, HOME=home, cwd=home,
                            WAYLAND_DISPLAY=f'/run/wayland/session-{session}', XDG_RUNTIME_DIR=f'/run/user/{uid}')
            if any(facts[key] != value for key, value in expected.items()):
                raise RuntimeError(f'session {facts} is not {expected}')
            return session, facts

        def gone(facts: dict) -> None:
            if any(guest.alive(facts['pid'], facts['child']).values()):
                raise RuntimeError(f'a process of the ended session is alive: {facts}')

        def ended(session: int, start: int, timeout: float = 60) -> None:
            guest.wait(rf'OK_SESSIOND event=ended id={session} ', f'the end of session {session}', start, timeout)

        def lock(session: int, by: int, user: str) -> dict:
            start = len(guest.serial)
            guest.ask(by, f'LOCK id={session}', 'OK')
            locked = guest.view(start)
            if locked.index(f'control OKCOMP1 LOCK id={session}') > locked.index('name=session-stand-in reply OKSESS1 OK'):
                raise RuntimeError('LOCK was answered before the compositor confirmed it')
            return greeter(start, 'lock', session, user)

        try:
            Qmp(directory / 'qmp.sock', guest.deadline, guest.process)
            # 1
            for service in ('OK_DEVD', 'OK_SEATD', 'OK_SESSIOND'):
                guest.wait(rf'{service} ready', service, timeout=args.timeout)
            guest.wait(r"OK_SESSIOND ready pid=\d+ protocols=[^\r\n]+\r?\n", "the control protocols")
            check_stand_ins(guest.view())
            guest.wait(r'name=compositor started pid=\d+ uid=71 gid=71', 'the compositor', timeout=300)
            guest.wait(r'name=compositor nodes uid=71 seat=0 display=0 input=0', "the display user's nodes")
            guest.wait(r'name=compositor seat lease=pass', 'the seat lease')
            guest.wait(r'event=notify-ready service=compositor', "PID1's readiness of the compositor")
            greeter(0, 'login')
            step('graph-ready')
            # 2
            guest.wait(r'name=wlgreeter reply OKSESS1 STATE accounts=unconfigured greeter=1 active=0', 'the first state')
            guest.wait(r'name=wlgreeter reply OKSESS1 ERROR code=unconfigured', 'a login without accounts')
            guest.wait(r'OK_SESSIOND event=enroll result=ok', 'the enrollment', timeout=enroll_s)
            guest.wait(r'name=wlgreeter reply OKSESS1 ERROR code=configured', 'a second enrollment refused')
            guest.wait(rf'name=wlgreeter reply USER uid=0 name={ADMIN}\s[\s\S]*?name=wlgreeter reply USER uid=1000 name={FIRST}\s',
                       'the account list')
            guest.wait(r'name=wlgreeter reply OKSESS1 ERROR code=denied', 'the wrong password', timeout=login_s)
            session = int(guest.wait(r'name=wlgreeter reply OKSESS1 CREATED id=(\d+)', 'the first login', timeout=login_s)[1])
            desktop = started('wldesktop', 0)
            if (desktop['uid'], desktop['OK_SESSION_ID'], desktop['HOME']) != (1000, str(session), f'/home/{FIRST}'):
                raise RuntimeError(f'the first session is {desktop}')
            guest.wait(rf'OK_SESSIOND event=ready id={session}\b', 'the first surface')
            guest.wait(r'OK_SESSIOND event=greeter-exit ', 'the greeter leaving')
            step('first-account-and-login', session=session)

            # The view splits a record of PID1 from the prompt and takes the space.
            guest.wait(r'Account name:[\s\S]*?The first account exists already\.[\s\S]*?Login:',
                       'the automatic return to login on the idle console')
            step('console-enrollment-refused')
            guest.logins_from = len(guest.serial)

            def console_login(password_prompt: int) -> None:
                guest.wait(console_prompt('Password:'), 'the password prompt', password_prompt)
                guest.send(ADMIN_PASSWORD)

            start = guest.send(ADMIN)
            console_login(start)
            guest.wait(console_prompt('oksh>'), 'the console shell', start, login_s)
            console = int(guest.wait(r'OK_SESSIOND event=created id=(\d+) uid=0 leader=\d+ sid=\d+ tty=console ',
                                     "the console session's registration", start)[1])
            guest.run('sessionctl list', rf'SESSION id={console} uid=0 leader=\d+ sid=\d+ tty=console seat=0', 'the list')
            step('console-login-registered', session=console)
            # 3
            nodes = guest.run('session-stand-in seat 1001', r'nodes uid=1001 seat=13 display=13 input=13[\s\S]*?seatd ([^\r\n]*)',
                              'a user refused on the seat')
            if nodes[1] != 'OKSEAT1 ERROR code=permission':
                raise RuntimeError(f'seatd answered a user: {nodes[1]}')
            for request in ('USERS', 'SHUTDOWN', f'LOCK id={session}', f'LOGOUT id={session}', f'UNLOCK id={session} secret=00',
                            f'TERMINATE id={console}', f'AUTHENTICATE user={ADMIN} secret={secret(ADMIN_PASSWORD)}'):
                guest.ask(1001, request, 'ERROR code=permission')
            step('unprivileged-refused')
            # 4
            lock(session, 1000, FIRST)
            guest.ask(0, f'UNLOCK id={session} secret={secret(ADMIN_PASSWORD)}', 'ERROR code=permission')
            guest.ask(72, f'UNLOCK id={session} secret=00', 'ERROR code=denied', login_s)
            if f'control OKCOMP1 UNLOCK id={session}' in guest.view():
                raise RuntimeError('a wrong password reached the compositor as UNLOCK')
            guest.ask(72, f'UNLOCK id={session} secret={secret(ADMIN_PASSWORD)}', 'OK', login_s)
            guest.wait(rf'control OKCOMP1 UNLOCK id={session}', 'UNLOCK at the compositor')
            step('lock-and-unlock')
            # 5
            start = guest.send(f'sessionctl logout {session}')
            ended(session, start)
            gone(desktop)
            greeter(start, 'login')
            step('logout')
            # 6
            start = guest.send('exit')
            guest.wait(rf'OK_SESSIOND event=ended id={console} ', "the console session's end", start)
            guest.wait(console_prompt('Login:'), 'the login prompt', start)
            start = guest.send(':useradd')
            guest.wait(r'Authenticate the administrator', 'the administrator prompt', start)
            guest.wait(console_prompt('Login:'), 'the login prompt', start)
            console_login(guest.send(ADMIN))
            guest.wait(console_prompt('New account name:'), 'the new account prompt', start, login_s)
            guest.send(USER)
            guest.wait(console_prompt('New password:'), 'the new password prompt', start)
            guest.send(USER_PASSWORD)
            guest.wait(console_prompt('Repeat new password:'), 'the repeat prompt', start)
            guest.send(USER_PASSWORD)
            guest.wait(r'Account created\.', 'the second account', start, enroll_s)
            guest.wait(console_prompt('oksh>'), 'the console shell', start)
            console = int(guest.wait(r'event=created id=(\d+) uid=0 leader=\d+ sid=\d+ tty=console ', 'the registration', start)[1])
            guest.ask(72, 'USERS', rf'USER uid=1001 name={USER}')
            session, desktop = login(USER, USER_PASSWORD)
            guest.ask(1001, f'TERMINATE id={console}', 'ERROR code=permission')
            guest.ask(1001, f'LOCK id={console}', 'ERROR code=permission')
            guest.ask(72, f'AUTHENTICATE user={ADMIN} secret={secret(ADMIN_PASSWORD)}', 'ERROR code=busy')
            step('second-user', session=session)
            # 7
            locked = lock(session, 1001, USER)
            start = guest.send(f'session-stand-in kill {locked["pid"]}')
            greeter(start, 'lock', session, USER)
            guest.ask(0, 'STATE', rf'STATE accounts=ready greeter=1 active={session}')
            if f'control OKCOMP1 UNLOCK id={session}' in guest.view() or not all(guest.alive(desktop['pid'], desktop['child']).values()):
                raise RuntimeError('a killed greeter changed the locked session')
            step('killed-greeter')
            # 8
            start = guest.send(f'session-stand-in kill {desktop["pid"]}')
            ended(session, start)
            gone(desktop)
            greeter(start, 'login')
            step('killed-leader')
            session, desktop = login(USER, USER_PASSWORD)
            lock(session, 1001, USER)
            compositor = int(re.findall(r'name=compositor started pid=(\d+)', guest.view())[-1])
            start = guest.send(f'session-stand-in kill {compositor}')
            guest.wait(r'OK_SESSIOND event=compositor-lost ', 'the lost compositor', start)
            ended(session, start)
            gone(desktop)
            if 'event=unlocked' in guest.view(start):
                raise RuntimeError('a dead compositor unlocked the session')
            guest.wait(r'name=compositor seat lease=pass', "the new compositor's lease", start, 120)
            greeter(start, 'login')
            step('killed-compositor')
            # 9
            session, desktop = login(USER, USER_PASSWORD)
            sessiond = int(re.findall(r'OK_SESSIOND ready pid=(\d+)', guest.view())[-1])
            start = guest.send(f'session-stand-in kill {sessiond}')
            guest.wait(r'OK_SESSIOND ready pid=\d+', 'a new sessiond', start, 120)
            greeter(start, 'login')
            # The kernel killed the session's job with sessiond's descriptor.
            limit = time.monotonic() + 10
            while time.monotonic() < limit and any(guest.alive(desktop['pid'], desktop['child']).values()):
                time.sleep(1)
            gone(desktop)
            # The new sessiond reads the accounts for one client at a time.
            guest.wait(r'name=wlgreeter reply OKSESS1 STATE accounts=ready greeter=1 active=0', "the greeter's answer", start)
            guest.ask(0, 'STATE', 'STATE accounts=ready greeter=1 active=0')
            step('killed-sessiond')
            # 10
            begun_login = len(guest.serial)
            session, desktop = login(USER, USER_PASSWORD)
            guest.wait(r'OK_SESSIOND event=ready id=\d+', 'the session on the screen', begun_login)
            guest.ask(1001, 'SHUTDOWN', 'ERROR code=permission')
            start = guest.send('touch /run/stand-in-power')
            ended(session, start)
            verdict = guest.wait(r'OK_SHUTDOWN (clean=1 action=poweroff|clean=0 failed=[^\r\n]*)', 'the shutdown verdict', start, 180)
            if verdict[1].startswith('clean=0') or SEALED not in guest.view(start):
                raise RuntimeError(f'the root was not sealed clean: {verdict[0]}')
            check_poweroff(guest.view(start).replace('\r', ''))
            guest.process.wait(timeout=60)
            if guest.process.returncode:
                raise RuntimeError(qemu_exit(guest.process.returncode))
            if args.smp > 1:
                result['smp'] = check_desktop_smp(guest.serial, args.arch, args.smp)
            step('shutdown', verdict=verdict[1], qemu_exit=guest.process.returncode)
            secrets = [word for line in re.findall(r'OK_SESSIOND [^\r\n]*', guest.view())
                       for word in (ADMIN_PASSWORD, USER_PASSWORD, secret(ADMIN_PASSWORD), secret(USER_PASSWORD)) if word in line]
            if secrets:
                raise RuntimeError('a secret is in a record of sessiond')
            result['result'] = 'PASS'
        except Exception as error:
            result.update(result='FAIL', error=f'{type(error).__name__}: {error}')
        finally:
            guest.stop(out / 'serial.log')
        fsck = subprocess.run(['e2fsck', '-fn', str(disk)], capture_output=True, text=True)
        if result['result'] == 'PASS' and fsck.returncode:
            result.update(result='FAIL', error='the root is not clean after the shutdown: ' + fsck.stdout[-400:])
    result['seconds'] = round(time.monotonic() - begun, 1)
    (out / 'result.json').write_text(json.dumps(result, indent=1) + '\n')
    print(f'{result["result"]} scope=hardware arch={args.arch} steps={len(result["steps"])} seconds={result["seconds"]}'
          + (f' error={result["error"]}' if 'error' in result else ''))
    return 0 if result['result'] == 'PASS' else 1


if __name__ == '__main__':
    raise SystemExit(main())
