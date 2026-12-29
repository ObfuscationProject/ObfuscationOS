"""Real mixer and clients over connected UNIX streams with a model output."""
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import unittest
import wave

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from compare_mixer import compare, expected

SDK = Path(os.environ.get("OK_TEST_KERNEL_SDK", "")) / "include"


@unittest.skipUnless((SDK / "ok/uapi/audio.h").is_file(), "needs playback UAPI")
class Mixer(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.work = Path(temp.name)
        cls.cc = ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", SDK]
        model = [*cls.cc, "-include", "tests/audio/model.h", "-fsanitize=undefined,address",
                 "-fno-sanitize-recover=all", "-no-pie"]
        subprocess.run([*model, "tests/audio/model.c", "apps/audiod/mixer.c", "apps/audiod/store.c",
                        "-pthread", "-o", cls.work / "model"], check=True, cwd=ROOT)
        for name in ("wavplay", "audioctl"):
            subprocess.run([*model, f"apps/{name}/main.c", "lib/audio/client.c", "tests/audio/transport.c",
                            "-Wl,--wrap=socket,--wrap=connect", "-o", cls.work / name], check=True, cwd=ROOT)
        cls.file = cls.work / "example.wav"
        subprocess.run([cls.work / "wavplay", "--example", cls.file], check=True, cwd=cls.work)

    def test_model(self):
        subprocess.run([self.work / "model"], check=True, timeout=10, cwd=self.work)

    def test_session(self):
        subprocess.run([*self.cc, "-Ilib/okcrt/include", "tests/audio/session.c", "apps/login/system_users.c",
                        "-o", self.work / "session"], check=True, cwd=ROOT)
        session = subprocess.run([self.work / "session"], check=True, cwd=self.work, timeout=10,
                                 stderr=subprocess.PIPE)
        self.assertEqual(session.stderr, b"")

    def test_rates(self):
        subprocess.run([*self.cc, "-fsanitize=undefined", "-fno-sanitize-recover=all", "tests/audio/rates.c",
                        "-o", self.work / "rates"], check=True, cwd=ROOT)
        subprocess.run([self.work / "rates"], check=True, cwd=self.work, timeout=15)

    def test_desktop(self):
        flags = [*self.cc, "-D_POSIX_C_SOURCE=200809L", "-DOK_GUI_NATIVE", "-DOK_GUI_SERVER_FRAME",
                 "-Ilib/gui", "-Iapps/gui/session", "-Wno-unused-parameter"]
        subprocess.run([*flags, "-fsyntax-only", "apps/gui/desktop/main.c", "apps/gui/settings/wlsettings.c",
                        "lib/gui/native/input.c"], check=True, cwd=ROOT)
        gui = ["names", "fileio", "wallpaper", "widget", "keymap", "utf8", "preedit", "edit", "secret", "report"]
        subprocess.run([*flags, "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
                        "tests/audio/controls.c", "apps/audiod/mixer.c", "apps/gui/desktop/panel.c",
                        "apps/gui/desktop/popups.c", "apps/gui/settings/prefs.c", "apps/passwd/client.c",
                        *[f"lib/gui/{name}.c" for name in gui], "-o", self.work / "controls"], check=True, cwd=ROOT)
        subprocess.run([self.work / "controls"], check=True, cwd=self.work, timeout=10)

    def test_headers(self):
        for abi in ("-m32", "-m64"):
            subprocess.run([*self.cc, abi, "-ffreestanding", "-fno-builtin", "-nostdinc",
                            "-Ilib/okcrt/include", "-Isdk/include", "-Iapps/lib", "-DSESSIOND_NATIVE",
                            "-DOK_SDK_MAX_PROCESS_FDS=128", "-fsyntax-only", "apps/sessiond/audio.c",
                            "apps/sessiond/main.c", "apps/sessiond/process.c", "apps/audiod/mixer.c"],
                           check=True, cwd=ROOT)
        subprocess.run([*self.cc, "-O2", "-D_POSIX_C_SOURCE=200809L", *sorted(ROOT.glob("apps/audiod/*.c")),
                        "-pthread", "-o", self.work / "audiod"], check=True, cwd=ROOT)

    def client(self, command, token=b"example grant v1", ok=True):
        with tempfile.TemporaryFile(dir=self.work) as grant:
            grant.write(token)
            grant.flush()
            client, service = socket.socketpair()
            with client, service, subprocess.Popen([self.work / "model", str(service.fileno())],
                                                  pass_fds=(service.fileno(),), cwd=self.work) as model:
                service.close()
                try:
                    env = dict(os.environ, OK_AUDIO_FD=str(grant.fileno()), TEST_SOCKET=str(client.fileno()))
                    run = subprocess.run([self.work / command[0], *command[1:]], capture_output=True, env=env,
                                         timeout=10, pass_fds=(client.fileno(), grant.fileno()), cwd=self.work)
                    self.assertEqual(run.returncode, 0 if ok else 1, run.stderr)
                    self.assertIsNone(model.poll())
                    return run.stdout
                finally:
                    model.terminate()
                    model.wait(timeout=5)

    def test_credential(self):
        self.client(["audioctl"], b"previous login!!", False)
        self.assertIn(b"master 95%", self.client(["audioctl", "95"]))

    def test_capture(self):
        self.client(["wavplay", self.file])
        pcm = (self.work / "capture").read_bytes()
        self.assertEqual(pcm[:3840 * 4], bytes(3840 * 4))
        reference = b"".join(struct.pack("<hh", *expected(i)) for i in range(19200))
        self.assertEqual(pcm[3840 * 4:3840 * 24], reference)
        path = self.work / "capture.wav"
        for bad in (None, reference[4:], reference[:800] + reference[796:], reference[:400] + bytes(4) + reference[404:],
                    reference + reference, reference[:-4]):
            with wave.open(str(path), "wb") as capture:
                capture.setparams((2, 2, 48000, 0, "NONE", ""))
                capture.writeframes(pcm if bad is None else bad)
            if bad is None:
                self.assertEqual(compare(path), 3840)
            else:
                with self.assertRaises(ValueError):
                    compare(path)

    def test_wave(self):
        file = self.work / "invalid.wav"
        raw = self.file.read_bytes()
        for index, replacement in ((0, b"RF64"), (4, bytes(4)), (20, b"\x03"), (22, b"\x03"),
                                   (24, bytes(4)), (34, b"\x08"), (40, b"\xff" * 4)):
            file.write_bytes(raw[:index] + replacement + raw[index + len(replacement):])
            result = subprocess.run([self.work / "wavplay", file], cwd=self.work, capture_output=True)
            self.assertEqual(result.returncode, 1)
            self.assertIn(b"Invalid argument", result.stderr)


if __name__ == "__main__":
    unittest.main()
