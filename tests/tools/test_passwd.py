"""Hosted desktop password changes with the real worker, KDF and store transactions."""
import hashlib
import os
import pty
import select
import signal
import termios
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_native_accounts import configured
from test_native_user_registry import ROOT, flags, record, registry

SDK = os.environ.get("OK_TEST_KERNEL_SDK")
SALT = bytes(range(16))
BOB = record(b"bob", 1002)


def verifier(password, salt=SALT):
    return hashlib.pbkdf2_hmac("sha256", password, salt, 600000)


def change(new, current=b"before"):
    return b"PASSWD current=" + current.hex().encode() + b" new=" + new.hex().encode()


@unittest.skipUnless(SDK, "OK_TEST_KERNEL_SDK names no SDK")
class PasswordWorker(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(build.cleanup)
        out = Path(build.name)
        cls.worker = out / "worker"
        cc = flags() + ["-Ilib/okcrt/include", "-idirafter", "sdk/include", "-I" + str(Path(SDK) / "include")]
        seams = ["-D" + name + "=account_test_" + name for name in
                 ("open", "openat", "fstat", "fstatat", "read", "write", "close", "renameat")]
        objects = []
        for source in ("store", "users_store"):
            objects.append(out / (source + ".o"))
            subprocess.run([*cc, *seams, "-c", f"apps/login/{source}.c", "-o", objects[-1]], check=True, cwd=ROOT)
        subprocess.run([*cc, "-D_GNU_SOURCE", "-DOK_SDK_MAX_PROCESS_FDS=128", "-Wno-unused-parameter",
                        "-ffunction-sections", "-Wl,--gc-sections,--wrap=fork,--wrap=clock_nanosleep",
                        "-Wl,--wrap=ok_password_verify,--wrap=getrandom", "tests/tools/passwd_worker.c",
                        "tests/tools/account_store_host.c", "apps/admind/protocol.c", "apps/admind/change.c",
                        "apps/seat/seat_transport.c", "apps/seat/seat_protocol.c", "apps/login/users.c", "apps/login/accounts.c",
                        "apps/login/system_users.c", "apps/login/password.c", *objects, "-o", cls.worker],
                       check=True, cwd=ROOT)
        cls.original = registry(record(verifier=verifier(b"before")), BOB)
        cls.administrator = configured(name=b"chief")

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        (self.root / "root").mkdir(mode=0o700)
        self.etc = self.root / "etc"
        self.etc.mkdir()
        self.users = self.etc / "users.db"
        self.admin = self.etc / "accounts.db"
        self.put(self.users, self.original)
        self.put(self.admin, self.administrator)

    def put(self, path, data):
        path.write_bytes(data)
        path.chmod(0o600)

    def request(self, uid, line, error=None, scenario=""):
        result = subprocess.run([self.worker, str(uid), scenario], cwd=self.root, capture_output=True,
                                input=b"OKADMIN1 " + line + b"\n", check=True, timeout=30)
        reply = "ERROR code=" + error if error else "OK"
        audit = ""
        if line.startswith(b"CONTROL ") and error != "invalid":
            outcome = "denied" if error == "denied" else "ok"
            audit = f"OK_ADMIN event=authenticate uid={uid} result={outcome}\n"
        self.assertEqual(result.stdout, (audit + "OKADMIN1 " + reply + "\n").encode())
        self.assertFalse(result.stderr)

    def test_service_authority(self):
        command = b" OK_INIT_CONTROL 1 STOP timed"
        self.request(1000, b"CONTROL secret=-" + command, "invalid")
        self.request(0, b"CONTROL secret=61" + command, "invalid")
        self.request(0, b"CONTROL secret=- OK_INIT_CONTROL 1 POWEROFF", "failed")
        self.request(0, b"CONTROL secret=-" + command, scenario="service")
        self.put(self.admin, self.administrator.replace(bytes(range(32)).hex().encode(), verifier(b"abc").hex().encode()))
        self.request(1000, b"CONTROL secret=61" + command, "denied")
        self.request(1000, b"CONTROL secret=616263" + command, scenario="service")

    def test_required_services(self):
        prefix = b"CONTROL secret=- OK_INIT_CONTROL 1 "
        for name in (b"admind", b"sessiond", b"seatd", b"devd", b"compositor", b"console", b"init", b"pid1"):
            with self.subTest(name=name):
                self.request(0, prefix + b"STOP " + name, "required", "protected")
        self.request(0, prefix + b"START admind", scenario="start")
        self.put(self.admin, self.administrator.replace(bytes(range(32)).hex().encode(), verifier(b"abc").hex().encode()))
        self.request(1000, b"CONTROL secret=616263 OK_INIT_CONTROL 1 STOP admind", "required", "protected")

    def test_bounded_log_snapshots(self):
        log = self.root / "var/log"
        log.mkdir(parents=True, mode=0o700)
        current = log / "system.log"
        previous = log / "system.prev"
        self.put(current, b"x" * 8192)
        self.put(previous, b"old")
        prefix = b"CONTROL secret=- LOG "
        for target in (b"", b"CURRENT ", b"CURRENT /etc/accounts.db", b"../users.db",
                       b"PREVIOUS.2", b"CURRENT 8193", b"current"):
            self.request(0, prefix + target, "failed")
        self.request(1000, prefix + b"CURRENT", "invalid")
        self.request(0, prefix + b"CURRENT", "failed", "closed")
        self.put(self.admin, self.administrator.replace(bytes(range(32)).hex().encode(), verifier(b"abc").hex().encode()))
        self.request(1000, b"CONTROL secret=61 LOG CURRENT", "denied")
        for which, path in ((b"CURRENT", current), (b"PREVIOUS", previous)):
            data = path.read_bytes()
            reply = subprocess.run([self.worker, "1000", ""], cwd=self.root, check=True, capture_output=True,
                                   input=b"OKADMIN1 CONTROL secret=616263 LOG " + which + b"\n", timeout=30)
            self.assertEqual(reply.stdout, b"OK_ADMIN event=authenticate uid=1000 result=ok\nLOG1"
                             + len(data).to_bytes(2, "big") + data)
        self.put(current, b"x" * 8193)
        self.request(0, prefix + b"CURRENT", "log")
        current.unlink()
        current.symlink_to(previous)
        self.request(0, prefix + b"CURRENT", "log")
        current.unlink()
        os.link(previous, current)
        self.request(0, prefix + b"PREVIOUS", "log")
        current.unlink()
        os.mkfifo(current)
        self.request(0, prefix + b"CURRENT", "log")
        previous.chmod(0o644)
        self.request(0, prefix + b"PREVIOUS", "log")

    def test_abandoned_control(self):
        self.request(0, b"CONTROL secret=- OK_INIT_CONTROL 1 STOP timed", "failed", "closed")

    def test_missing_control_reply(self):
        for command in (b"OK_INIT_CONTROL 1 STOP timed", b"OKN1 DHCP"):
            with self.subTest(command=command):
                self.request(0, b"CONTROL secret=- " + command, "failed", "reject")
                self.request(0, b"CONTROL secret=- " + command, "uncertain", "lost")
        self.request(0, b"CONTROL secret=- OKN1 DHCP", scenario="accept")

    def test_self_and_denials(self):
        for uid, current in ((1000, b"wrong"), (1001, b"before")):
            self.request(uid, change(b"after", current), "denied", "deny")
        self.assertEqual(self.users.read_bytes(), self.original)
        new = b" ~" * 64
        self.request(1000, change(new))
        salt = bytes.fromhex(self.users.read_text().splitlines()[4].split()[4])
        self.assertNotEqual(salt, SALT)
        self.assertEqual(self.users.read_bytes(), registry(record(salt=salt, verifier=verifier(new, salt)), BOB))
        self.assertEqual(self.admin.read_bytes(), self.administrator)
        self.request(1000, change(b"again"), "denied", "deny")

    def test_peer_and_policy(self):
        self.request(1000, b"RESET name=bob new=62", "permission")
        self.request(1000, b"RESET name=chief new=62", "permission")
        self.request(71, change(b"after"), "permission")
        self.request(0, b"RESET name=alice new=62", "permission", "no-peer")
        self.request(0, b"RESET name=missing new=62", "unknown")
        self.request(0, b"AUTH secret=61", "invalid")
        for new in (b"\0", b"\x1f", b"\x7f", b"\x80"):
            self.request(1000, change(new), "policy")
        self.request(0, b"RESET name=bob new=00", "policy")
        self.request(1000, change(b"after"), "accounts", "no-entropy")
        self.assertEqual(self.users.read_bytes(), self.original)
        self.assertEqual(self.admin.read_bytes(), self.administrator)

    def test_root_self_still_needs_current_password(self):
        admin = self.administrator.replace(bytes(range(32)).hex().encode(), verifier(b"before").hex().encode())
        self.put(self.admin, admin)
        self.request(0, change(b"after", b"wrong"), "denied", "deny")
        self.assertEqual(self.admin.read_bytes(), admin)
        self.request(0, change(b"after"))
        lines = self.admin.read_bytes().splitlines()
        salt = bytes.fromhex(lines[-2].split()[1].decode())
        self.assertEqual(lines[-1], b"verifier " + verifier(b"after", salt).hex().encode())
        self.assertEqual(self.users.read_bytes(), self.original)

    def test_root_resets_named_principal(self):
        self.request(0, b"RESET name=bob new=62")
        users = self.users.read_bytes()
        self.assertEqual(users.splitlines()[4], self.original.splitlines()[4])
        self.assertNotEqual(users, self.original)
        self.request(0, b"RESET name=chief new=63")
        self.assertEqual(self.users.read_bytes(), users)
        lines = self.admin.read_bytes().splitlines()
        self.assertEqual(lines[:-2], self.administrator.splitlines()[:-2])
        salt = bytes.fromhex(lines[-2].split()[1].decode())
        self.assertEqual(lines[-1], b"verifier " + verifier(b"c", salt).hex().encode())

    def test_concurrent_change_wins(self):
        winner = registry(record(), BOB)
        self.put(self.root / "winner", winner)
        self.request(1000, change(b"after"), "accounts", "race")
        self.assertEqual(self.users.read_bytes(), winner)

    def test_interrupted_rotation_is_left_for_login(self):
        self.request(1000, change(b"after"), "uncertain", "interrupted")
        self.assertEqual(self.users.read_bytes(), self.original)
        stage = self.etc / ".users.next"
        pending = stage.read_bytes()
        salt = bytes.fromhex(pending.splitlines()[4].split()[4].decode())
        self.assertEqual(pending, registry(record(salt=salt, verifier=verifier(b"after", salt)), BOB))
        self.request(1000, change(b"another"), "interrupted")
        self.request(0, b"RESET name=alice new=62", "interrupted")
        self.assertEqual(stage.read_bytes(), pending)
        self.assertEqual(self.users.read_bytes(), self.original)

    def test_interrupted_admin_and_addition(self):
        stage = self.etc / ".users.next"
        self.put(stage, registry(record(verifier=verifier(b"before")), BOB, record(b"eve", 1003)))
        self.request(1000, change(b"after"), "interrupted")
        stage.unlink()
        self.request(0, b"RESET name=chief new=62", "uncertain", "interrupted")
        self.assertEqual(self.admin.read_bytes(), self.administrator)
        self.request(1000, change(b"after"), "interrupted")
        self.assertTrue((self.etc / ".accounts.next").exists())
        self.assertEqual(self.users.read_bytes(), self.original)


class PasswordClients(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(build.cleanup)
        cls.program = Path(build.name) / "passwd"
        cls.cc = ["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                  "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=0", "-Wno-unused-parameter", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                  "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Ilib/gui",
                  "-Wl,--wrap=socket,--wrap=connect,--wrap=getsockopt,--wrap=send,--wrap=recv,--wrap=geteuid",
                  "tests/tools/passwd_peer.c", "apps/passwd/client.c", "apps/admind/protocol.c",
                  "lib/gui/secret.c", "lib/gui/names.c", "lib/gui/fileio.c"]
        subprocess.run([*cls.cc, "apps/passwd/main.c", "-o", cls.program], cwd=ROOT, check=True)

    def test_settings(self):
        for flags in ([], ["-DOK_GUI_NATIVE", "-DOK_GUI_SERVER_FRAME"]):
            model = self.program.with_name("settings")
            subprocess.run([*self.cc, *flags, "tests/desktop/password_tests.c", "apps/gui/settings/prefs.c",
                            "lib/gui/widget.c", "lib/gui/keymap.c", "lib/gui/preedit.c", "lib/gui/utf8.c", "lib/gui/edit.c",
                            "lib/gui/wallpaper.c", "-o", model], cwd=ROOT, check=True)
            subprocess.run([model], cwd=model.parent, check=True, timeout=10)

    def test_admin_keeps_the_outer_prompt_hidden(self):
        self.program = self.program.with_name("admin")
        subprocess.run([*self.cc, "apps/admin/main.c", "apps/admind/command.c", "-o", self.program],
                       check=True, cwd=ROOT)
        self.start("passwd", "bob", TEST_RELAY="1")
        self.prompt("Administrator's password:", b"old\n")
        self.result(0)

    def start(self, *args, **env):
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        self.master, self.slave = master, slave
        self.before = termios.tcgetattr(slave)
        self.process = subprocess.Popen([self.program, *args], stdin=slave, stdout=slave, stderr=slave,
                                        env={"ASAN_OPTIONS": "detect_leaks=0", "OKGUI_SETTINGS": "/dev/null",
                                             "USER": "chief", "LOGNAME": "bob", **env})
        self.addCleanup(self.process.wait)
        self.addCleanup(self.process.kill)

    def prompt(self, prompt, line):
        output = b""
        while prompt.encode() not in output:
            self.assertTrue(select.select([self.master], [], [], 5)[0])
            output += os.read(self.master, 4096)
        self.assertNotIn(b"old", output)
        self.assertNotIn(b"new\r\n", output)
        flags = termios.tcgetattr(self.slave)[3]
        self.assertTrue(flags & termios.ICANON and not flags & termios.ECHO)
        if line:
            os.write(self.master, line)

    def result(self, status, message=None):
        self.assertEqual(self.process.wait(10), status)
        self.assertEqual(termios.tcgetattr(self.slave), self.before)
        if message:
            text = b""  # The terminal may hand the output over in pieces.
            while message.encode() not in text and select.select([self.master], [], [], 5)[0]:
                text += os.read(self.master, 4096)
            self.assertIn(message.encode(), text)
            self.assertNotIn(b"new\r\n", text)

    def test_cli(self):
        for reply, result, message in (("OKADMIN1 OK\n", 0, "Password changed."),
                                       ("OKADMIN1 ERROR code=denied\n", 1, "Wrong current"),
                                       ("OKADMIN1 OK", 1, "unconfirmed"),
                                       ("OKADMIN1 ERROR code=uncertain\n", 1, "unconfirmed")):
            self.start(TEST_REPLY=reply)
            self.prompt("Current password:", b"old\n")
            self.prompt("New password:", b"new\n")
            self.prompt("Repeat new password:", b"new\n")
            self.result(result, message)

    def test_root_and_chinese(self):
        self.start("bob")
        self.result(2, "admin passwd NAME")
        self.start("bob", TEST_ROOT="1", LANG="zh_CN.UTF-8")
        self.prompt("新口令：", b"new\n")
        self.prompt("再次输入新口令：", b"new\n")
        self.result(0, "口令已更改。")

    def test_cancel_and_refusals(self):
        for line in (b"\x03", b"\x04", b"x" * 129 + b"\n", None):
            self.start()
            self.prompt("Current password:", line)
            if not line:
                self.process.terminate()
            self.result(1 if line else -signal.SIGTERM)
        for line, message in ((b"other\n", "differ"), (b"new\n", "Cannot change")):
            self.start(TEST_USER_SERVER="1")
            self.prompt("Current password:", b"old\n")
            self.prompt("New password:", b"new\n")
            self.prompt("Repeat new password:", line)
            self.result(1, message)


if __name__ == "__main__":
    unittest.main()
