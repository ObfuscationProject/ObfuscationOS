"""Run the actual fetch client against a scripted byte stream."""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
PEER = [str(ROOT / "tests/packages/http_peer.c"), "-Wl,--wrap=socket,--wrap=connect,--wrap=send,--wrap=recv"]
URL = "http://192.0.2.1/repo"


def response(body):
    return b"HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n" % len(body) + body


class FetchOutput(unittest.TestCase):
    def test_replace_only_after_verification(self):
        with tempfile.TemporaryDirectory() as work:
            base = Path(work)
            binary = base / "fetch"
            subprocess.run(["cc", "-std=c11", "-D_GNU_SOURCE", "-Wall", "-Wextra", "-Werror",
                            "-I", ROOT / "lib/netproto/include", *sorted((ROOT / "lib/netproto/src").glob("*.c")),
                            ROOT / "apps/net/net.c", ROOT / "apps/net/download.c", ROOT / "apps/net/fetch.c",
                            *PEER, "-o", binary], check=True)
            dest = base / "previous"
            dest.write_bytes(b"old")
            for wire, ok in ((response(b"new").replace(b"200", b"404"), False), (response(b"new")[:-1], False),
                             (response(b"bad"), False), (response(b"new"), True)):
                (base / "data").write_bytes(wire)
                result = subprocess.run([binary, "-o", dest, "-s", hashlib.sha256(b"new").hexdigest(), URL + "/data"],
                                        capture_output=True, env=dict(os.environ, HTTP_PEER=work))
                self.assertEqual(result.returncode, 0 if ok else 1, result)
                self.assertEqual(dest.read_bytes(), b"new" if ok else b"old")
                self.assertEqual(set(base.iterdir()), {dest, binary, base / "data"})
            for mode in (0o755, 0o640, 0o444, None):
                if mode is None:
                    dest.unlink()
                else:
                    dest.chmod(mode)
                subprocess.run([binary, "-o", dest, URL + "/data"], env=dict(os.environ, HTTP_PEER=work),
                               umask=0o077, check=True, capture_output=True)
                self.assertEqual(dest.stat().st_mode & 0o7777, mode if mode is not None else 0o600)
                self.assertEqual(dest.read_bytes(), b"new")
                self.assertEqual(set(base.iterdir()), {dest, binary, base / "data"})

            for prefix in (240, 242, 246, 247):
                parent = base
                while prefix - len(os.fsencode(parent)) - 1 > 32:
                    parent /= "long-path"
                parent /= "p" * (prefix - len(os.fsencode(parent)) - 2)
                parent.mkdir(parents=True, exist_ok=True)
                dest = parent / "x"
                dest.write_bytes(b"old")
                result = subprocess.run([binary, "-o", dest, URL + "/data"], capture_output=True,
                                        env=dict(os.environ, HTTP_PEER=work))
                self.assertEqual(result.returncode, int(prefix > 246), result)
                self.assertEqual(dest.read_bytes(), b"old" if prefix > 246 else b"new")
                self.assertEqual(list(parent.iterdir()), [dest])
