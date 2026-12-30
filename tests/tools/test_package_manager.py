"""Hosted tests of the WT3.4 package format and manager (scope=model: no
guest, the host file system stands in for the durable root).

- tools/okpkg.py: Ed25519 against RFC 8032 vectors (and the `cryptography`
  module when present), package and index round trips, malformed inputs;
- lib/okpkg in C (tests/packages/okpkg_cli.c, ASan and UBSan): SHA-512 and
  Ed25519 against the Python reference, the same accept/refuse decisions on
  packages, manifests, indexes, versions and paths;
- apps/pkg built for the host: install, upgrade, rollback, remove, verify,
  every refusal (signature, hash, untrusted key, architecture, replayed
  serial, export conflict, downgrade), a fault at every transaction step
  followed by `recover` with the store invariants checked, and `bootstrap`.

Guest execution is scripts/test_packages.py and scripts/test_installer.py
(docs/qualification/PACKAGES.md).
"""
import hashlib
import os
import random
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import okpkg  # noqa: E402
from test_fetch_output import PEER, URL, response  # noqa: E402

LIBRARY = sorted(str(p) for p in (ROOT / "lib/okpkg/src").glob("*.c")) + [str(ROOT / "lib/netproto/src/sha256.c")]
FLAGS = ["-std=c11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wconversion",
         "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer",
         "-I" + str(ROOT / "lib/okpkg/include"), "-I" + str(ROOT / "lib/netproto/include")]
ARCH = "x86_64"

# RFC 8032 section 7.1, tests 1-3: secret, public, message, signature.
RFC8032 = [
    ("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
     "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
     "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"),
    ("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
     "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
     "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"),
    ("c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
     "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
     "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"),
]


def make_tree(base: Path, files: dict[str, bytes | str], links: dict[str, str] = None) -> Path:
    base.mkdir(parents=True)
    base.chmod(0o755)
    for relative, data in files.items():
        path = base / relative
        for parent in reversed(path.relative_to(base).parents[:-1]):
            (base / parent).mkdir(exist_ok=True)
            (base / parent).chmod(0o755)
        path.write_bytes(data.encode() if isinstance(data, str) else data)
        path.chmod(0o755 if relative.startswith("bin/") else 0o644)
    for relative, target in (links or {}).items():
        (base / relative).symlink_to(target)
    return base


class PythonFormat(unittest.TestCase):
    def test_rfc8032_vectors(self):
        for secret, public, message, signature in RFC8032:
            secret, message = bytes.fromhex(secret), bytes.fromhex(message)
            self.assertEqual(okpkg.public_key(secret).hex(), public)
            self.assertEqual(okpkg.sign(secret, message).hex(), signature)
            self.assertTrue(okpkg.verify(bytes.fromhex(public), message, bytes.fromhex(signature)))
            self.assertFalse(okpkg.verify(bytes.fromhex(public), message + b"x", bytes.fromhex(signature)))

    def test_against_cryptography_module(self):
        try:
            from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
        except ImportError:
            self.skipTest("cryptography module not installed")
        rng = random.Random(5)
        for size in (0, 1, 63, 64, 200, 1000):
            secret = bytes(rng.randrange(256) for _ in range(32))
            message = bytes(rng.randrange(256) for _ in range(size))
            self.assertEqual(okpkg.sign(secret, message), Ed25519PrivateKey.from_private_bytes(secret).sign(message))

    def test_non_canonical_s_is_refused(self):
        secret, public, message, signature = RFC8032[1]
        signature = bytes.fromhex(signature)
        s = int.from_bytes(signature[32:], "little") + okpkg._L
        forged = signature[:32] + s.to_bytes(32, "little")
        self.assertFalse(okpkg.verify(bytes.fromhex(public), bytes.fromhex(message), forged))

    def test_package_round_trip(self):
        with tempfile.TemporaryDirectory() as temp:
            tree = make_tree(Path(temp) / "t", {"bin/tool": "x", "share/tool/data": "y" * 5000},
                             {"bin/alias": "tool"})
            blob = okpkg.pack("tool", "1.2.3-4", ARCH, "store", tree, ["bin/tool", "bin/alias"], "a tool")
            info = okpkg.parse(blob)
            self.assertEqual((info["name"], info["version"], info["summary"]), ("tool", "1.2.3-4", "a tool"))
            self.assertEqual(info["exports"], ["bin/tool", "bin/alias"])
            self.assertEqual([e["path"] for e in info["entries"]],
                             ["bin", "bin/alias", "bin/tool", "share", "share/tool", "share/tool/data"])

    def test_launcher_admission(self):
        import struct
        import zlib

        def chunk(kind, data):
            return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

        def png(side):
            return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", side, 1, 8, 2, 0, 0, 0))
                    + chunk(b"IDAT", zlib.compress(b"\0" + b"RGB" * side)) + chunk(b"IEND", b""))

        with tempfile.TemporaryDirectory() as temp:
            path = "share/applications/paint.desktop"
            text = "ID=paint\nNAME_EN=Paint\nNAME_ZH=画图\nEXEC=/usr/pkg/bin/draw -v\nORDER=9\n"
            tree = make_tree(Path(temp) / "t", {"bin/draw": "x", path: text, "share/icons/paint.png": png(64)})

            def pack():
                return okpkg.pack("paint", "1", ARCH, "store", tree, ["bin/draw"])

            self.assertEqual(okpkg.parse(pack())["exports"], ["bin/draw"])
            for bad in (text.replace("paint", "files"), text.replace("/usr/pkg/bin/draw", "/bin/sh"),
                        text.replace("draw", "draw2"), text.replace("NAME_ZH=画图", "NAME_KEY=pkg"),
                        text.replace("Paint", ""), text.replace("9", "1000"), text + "NAME_KEY=files",
                        text + "ID=paint", text + "ICON=missing", text + "ICON=../paint.png",
                        text + "ICON=share/icons/absent.png", text.replace(" -v", "  -v"),
                        text.replace(" -v", " -v" * 15), text + "#" * 4096):
                (tree / path).write_text(bad)
                with self.subTest(bad=bad[:100]), self.assertRaisesRegex(ValueError, "launcher"):
                    pack()
            entry = tree / path
            entry.write_bytes(text.encode().replace(b"Paint", b"\xed\xa0\x80"))
            with self.assertRaises(ValueError):
                pack()
            entry.write_text(text + "ICON=share/icons/paint.png")
            pack()
            for bad in (png(65), png(1)[:-5], bytes(32769)):
                (tree / "share/icons/paint.png").write_bytes(bad)
                with self.assertRaisesRegex(ValueError, "launcher"):
                    pack()
            entry.unlink()
            entry.symlink_to("../../bin/draw")
            with self.assertRaises(ValueError):
                pack()

    def test_pack_refusals(self):
        with tempfile.TemporaryDirectory() as temp:
            tree = make_tree(Path(temp) / "t", {"bin/tool": "x"}, {"bin/out": "../../etc"})
            with self.assertRaisesRegex(ValueError, "stay inside"):
                okpkg.pack("tool", "1.0", ARCH, "store", tree, [])
            os.unlink(tree / "bin/out")
            (tree / "bin/tool").chmod(0o4755)
            with self.assertRaisesRegex(ValueError, "file mode"):
                okpkg.pack("tool", "1.0", ARCH, "store", tree, [])
            (tree / "bin/tool").chmod(0o755)
            for name, version, export in (("Tool", "1.0", []), ("tool", "1.x", []), ("tool", "1.0", ["share/x"])):
                with self.assertRaises(ValueError):
                    okpkg.pack(name, version, ARCH, "store", tree, export)
            with self.assertRaises(ValueError):
                okpkg.pack("tool", "1.0", ARCH, "system", tree, ["bin/tool"])
            (tree / ("x" * 32)).write_text("long")
            with self.assertRaisesRegex(ValueError, "component"):
                okpkg.pack("tool", "1.0", ARCH, "store", tree, [])

    def test_guest_bounds_before_signing(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as temp:
            repo = Path(temp)
            cmd = "bin/" + "x" * 25
            tree = make_tree(repo / "tree", {cmd: "x"})
            for name, version, exports in (("a" * 24, "1", []), ("a", "1", [cmd]),
                                            ("a", "12345.12345.12345.12345-1", [])):
                with self.assertRaises(ValueError):
                    okpkg.pack(name, version, ARCH, "store", tree, exports)
            path = repo / "a-1.okpkg"
            path.write_bytes(okpkg.pack("a", "1", ARCH, "store", tree, []))
            with patch.object(okpkg, "admit_bytes", side_effect=ValueError("guest rejection")), \
                    patch.object(okpkg, "sign") as sign:
                with self.assertRaisesRegex(ValueError, "guest rejection"):
                    okpkg.write_index(repo, ARCH, 1, bytes(32))
                sign.assert_not_called()
            with (tree / cmd).open("wb") as f:
                f.truncate(okpkg.PAYLOAD_MAX + 1024 * 1024)
            with self.assertRaisesRegex(ValueError, "payload"):
                okpkg.pack("a", "1", ARCH, "store", tree, [])
            for i in range(128):
                (repo / f"p{i}-1.okpkg").touch()
            with self.assertRaisesRegex(ValueError, "rows"):
                okpkg.write_index(repo, ARCH, 1, bytes(32))
            self.assertFalse((repo / "INDEX.sig").exists())

    def test_version_order(self):
        ordered = ["0.9", "1.0", "1.0-1", "1.0.1", "1.2", "1.10", "2", "2.0.0.1", "10.0"]
        for a, b in zip(ordered, ordered[1:]):
            self.assertLess(okpkg.version_key(a), okpkg.version_key(b), (a, b))
        self.assertEqual(okpkg.version_key("1.0"), okpkg.version_key("1.0.0"))


def build_repo(base: Path, secret: bytes, serial: int, versions: dict[str, dict], name: str = "greet",
               arch: str = ARCH) -> Path:
    repo = base
    repo.mkdir(parents=True)
    for version, spec in versions.items():
        tree = make_tree(base.parent / f"tree-{repo.name}-{name}-{version}", spec["files"], spec.get("links"))
        blob = okpkg.pack(name, version, arch, spec.get("layout", "store"), tree, spec.get("exports", []))
        (repo / okpkg.package_filename(name, version)).write_bytes(blob)
    okpkg.write_index(repo, arch, serial, secret)
    return repo


GREET = {
    "1.0": {"files": {"bin/greet": "#!/bin/sh\necho greet 1.0\n", "share/greet/VERSION": "1.0\n"},
            "exports": ["bin/greet"]},
    "2.0": {"files": {"bin/greet": "#!/bin/sh\necho greet 2.0\n", "share/greet/VERSION": "2.0\n"},
            "links": {"bin/greet-extra": "greet"}, "exports": ["bin/greet", "bin/greet-extra"]},
}


@unittest.skipUnless(shutil.which("cc"), "host C compiler required")
class HostedPackages(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="okpkg-")
        base = Path(cls.temp.name)
        cls.cli_path = base / "okpkg_cli"
        cls.pkg = base / "pkg"
        subprocess.run(["cc", *FLAGS, *LIBRARY, str(ROOT / "tests/packages/okpkg_cli.c"), "-o", str(cls.cli_path)],
                       check=True)
        import build_packages
        subprocess.run(["cc", *FLAGS, f'-DOKPKG_ARCH="{ARCH}"', *build_packages.library_sources(), *PEER, "-U_FORTIFY_SOURCE", str(ROOT / "apps/pkg/pkg.c"),
                        str(ROOT / "tests/packages/io_faults.c"), str(ROOT / "tests/packages/cuts.c"),
                        "-Wl,--wrap=clock_gettime,--wrap=execve,--wrap=flock,--wrap=open,--wrap=mkdtemp,--wrap=mkdir,--wrap=unlink,--wrap=rmdir,--wrap=symlink,--wrap=link,--wrap=rename",
                        "-Wl,--wrap=lstat,--wrap=fsync,--wrap=readdir,--wrap=statvfs,--wrap=write", "-o", str(cls.pkg)], check=True)
        cls.secret = bytes(range(32))
        cls.public = okpkg.public_key(cls.secret)
        cls.keys = base / "keys"
        cls.keys.mkdir()
        (cls.keys / f"{okpkg.key_id(cls.public)}.pub").write_text(cls.public.hex() + "\n")
        cls.repo1 = build_repo(base / "repo1", cls.secret, 1, {"1.0": GREET["1.0"]})
        cls.repo2 = build_repo(base / "repo2", cls.secret, 2, GREET)
        cls.repo3 = build_repo(base / "repo3", cls.secret, 3, {**GREET, "3.0": GREET["1.0"]})

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        self.work = Path(tempfile.mkdtemp(dir=self.temp.name))
        self.root = self.work / "root"
        self.root.mkdir()

    def cli(self, *args) -> str:
        return subprocess.run([str(self.cli_path), *map(str, args)], capture_output=True, text=True,
                              check=True).stdout.strip()

    def run_pkg(self, *args, repo: Path = None, ok: bool = True, keys: Path = None, records: bool = True,
                **env):
        command = [str(self.pkg), "-R", str(self.root), "-K", str(keys or self.keys)]
        if records:
            command.append("--records")
        if repo:
            command += ["-r", str(repo)]
        result = subprocess.run(command + list(map(str, args)), capture_output=True, text=True,
                                env={**os.environ, **env}, timeout=120)
        if ok and result.returncode:
            self.fail(f"pkg {args} failed: {result.stdout}{result.stderr}")
        if ok is False and result.returncode == 0:
            self.fail(f"pkg {args} unexpectedly succeeded: {result.stdout}")
        return result

    def state(self, name: str = "greet") -> tuple:
        store = self.root / "var/pkg/store" / name

        def target(link):
            return os.readlink(store / link) if (store / link).is_symlink() else None
        exports = sorted(p.name for p in (self.root / "usr/pkg/bin").iterdir()) if (self.root / "usr/pkg/bin").exists() else []
        versions = sorted(p.name for p in store.iterdir() if not p.is_symlink()) if store.exists() else []
        return target("cur"), target("prev"), exports, versions

    def greet(self) -> str:
        return (self.root / "usr/pkg/bin/greet").read_text().split()[-1]

    def pending(self):
        path = self.root / "var/pkg/txn"
        return path.exists() and not path.read_bytes().startswith(b"OKPKGTXN 2\n-")

    def assert_consistent(self):
        """No transaction left, no staging trees, verify passes, exports follow cur."""
        self.assertFalse(self.pending())
        cur, prev, exports, versions = self.state()
        self.assertFalse([v for v in versions if not okpkg.VERSION.fullmatch(v)], versions)
        self.assertEqual(sorted(v for v in (cur, prev) if v), versions)
        if cur:
            expected = sorted(e[4:] for e in GREET[cur]["exports"]) if cur in GREET else ["greet"]
            self.assertEqual(exports, expected)
            for name in exports:
                self.assertEqual(os.readlink(self.root / "usr/pkg/bin" / name),
                                 f"../../../var/pkg/store/greet/cur/files/bin/{name}")
            self.assertIn("result=ok", self.run_pkg("verify").stdout)

    # lib/okpkg -------------------------------------------------------------------

    def test_sha512_matches_hashlib(self):
        rng = random.Random(1)
        for size in (0, 1, 111, 112, 127, 128, 129, 255, 1000, 70000):
            data = bytes(rng.randrange(256) for _ in range(size))
            path = self.work / f"d{size}"
            path.write_bytes(data)
            self.assertEqual(self.cli("sha512", path), hashlib.sha512(data).hexdigest(), size)

    def test_ed25519_matches_reference(self):
        rng = random.Random(2)
        for _, public, message, signature in RFC8032:
            path = self.work / "m"
            path.write_bytes(bytes.fromhex(message))
            self.assertEqual(self.cli("verify", public, signature, path), "valid")
        for size in (0, 5, 100, 4096):
            secret = bytes(rng.randrange(256) for _ in range(32))
            message = bytes(rng.randrange(256) for _ in range(size))
            public, signature = okpkg.public_key(secret), okpkg.sign(secret, message)
            path = self.work / "m"
            path.write_bytes(message)
            self.assertEqual(self.cli("verify", public.hex(), signature.hex(), path), "valid")
            for flip in (0, 31, 32, 63):
                bad = bytearray(signature)
                bad[flip] ^= 0x40
                self.assertEqual(self.cli("verify", public.hex(), bytes(bad).hex(), path), "invalid")
            if size:
                path.write_bytes(message[:-1] + bytes([message[-1] ^ 1]))
                self.assertEqual(self.cli("verify", public.hex(), signature.hex(), path), "invalid")
            s = int.from_bytes(signature[32:], "little") + okpkg._L
            if s < 2 ** 256:
                path.write_bytes(message)
                forged = signature[:32] + s.to_bytes(32, "little")
                self.assertEqual(self.cli("verify", public.hex(), forged.hex(), path), "invalid")

    def test_exports_resolve_inside_manifest(self):
        for i, (target, mode, valid) in enumerate((
                ("real", 0o644, False), ("real", 0o700, False), ("absent", 0o755, False),
                ("../bin", 0o755, False), ("alias", 0o755, False), ("real/../real", 0o755, False),
                ("../link/real", 0o555, True), ("../top/../bin/real", 0o755, False),
                ("step01", 0o755, True), ("step00", 0o755, False))):
            links = {"bin/alias": target, "link": "bin", "top": "."}
            if target.startswith("step"):
                links.update({f"bin/step{n:02}": f"step{n+1:02}" if n < 37 else "real" for n in range(38)})
            tree = make_tree(self.work / str(i), {"bin/real": "#!/bin/sh\necho real\n"}, links)
            (tree / "bin/real").chmod(mode)
            args = ("tool", "1", ARCH, "store", tree)
            raw = okpkg.pack(*args, [])
            _, _, rest = raw.split(b"\n", 2)
            text, payload = rest.split(b"end\n", 1)
            text += b"export bin/alias\nend\n"
            blob = okpkg.MAGIC + f"manifest {len(text)}\n".encode() + text + payload
            path = self.work / "tool-1.okpkg"
            path.write_bytes(blob)
            if valid:
                self.assertEqual(okpkg.pack(*args, ["bin/alias"]), blob)
                self.assertEqual(okpkg.parse(blob)["exports"], ["bin/alias"])
            else:
                with self.assertRaises(ValueError):
                    okpkg.pack(*args, ["bin/alias"])
                with self.assertRaises(ValueError):
                    okpkg.parse(blob)
            self.assertEqual(self.cli("package", path).startswith("ok "), valid, (target, mode))

    def test_parsers_agree_with_reference(self):
        good = (self.repo2 / "greet-2.0.okpkg").read_bytes()
        self.assertEqual(self.cli("package", self.repo2 / "greet-2.0.okpkg"), "ok greet 2.0 6 2")
        manifest_end = good.index(b"end\n") + 4
        header = good.index(b"\n", len(okpkg.MAGIC)) + 1
        text = good[header:manifest_end].decode()

        def variant(new_text: str, payload: bytes = None) -> bytes:
            body = new_text.encode()
            return okpkg.MAGIC + f"manifest {len(body)}\n".encode() + body + (good[manifest_end:] if payload is None else payload)
        cases = {
            "truncated payload": variant(text, good[manifest_end:-1]),
            "extra payload": variant(text, good[manifest_end:] + b"x"),
            "flipped payload": variant(text, good[manifest_end:-1] + bytes([good[-1] ^ 1])),
            "unsorted": variant(text.replace("dir bin 0755\n", "").replace("dir share 0755\n", "dir share 0755\ndir bin 0755\n")),
            "dot-dot": variant(text.replace("share/greet/VERSION", "share/../VERSION")),
            "escaping symlink": variant(text.replace("symlink bin/greet-extra greet", "symlink bin/greet-extra ../../x")),
            "setuid": variant(text.replace("0755 ", "4755 ", 1).replace("file bin/greet 0755", "file bin/greet 4755")),
            "export outside bin": variant(text.replace("export bin/greet-extra", "export share/greet/VERSION")),
            "entry after export": variant(text.replace("end\n", "dir zz 0755\nend\n")),
            "no end": variant(text.replace("end\n", "")),
            "duplicate": variant(text.replace("dir share 0755\n", "dir share 0755\ndir share 0755\n")),
            "missing parent": variant(text.replace("dir share/greet 0755\n", "")),
            "bad magic": b"OKPKG 2\n" + good[len(okpkg.MAGIC):],
        }
        for label, blob in cases.items():
            path = self.work / "bad.okpkg"
            path.write_bytes(blob)
            with self.assertRaises(ValueError, msg=label):
                okpkg.parse(blob)
            self.assertTrue(self.cli("package", path).startswith("error "), label)
        index = (self.repo2 / "INDEX").read_text()
        (self.work / "INDEX").write_text(index)
        self.assertEqual(self.cli("index", self.work / "INDEX"), f"ok {ARCH} 2 2")
        for label, bad in {"serial 0": index.replace("serial 2", "serial 0"),
                           "file name": index.replace("greet-2.0.okpkg", "other.okpkg"),
                           "duplicate": index.replace("end\n", index.splitlines()[3] + "\nend\n"),
                           "no end": index.replace("end\n", "")}.items():
            (self.work / "INDEX").write_text(bad)
            self.assertTrue(self.cli("index", self.work / "INDEX").startswith("error "), label)

    def test_versions_paths_names(self):
        ordered = ["0.9", "1.0", "1.0-1", "1.0.1", "1.2", "1.10", "2", "2.0.0.1", "10.0"]
        for a, b in zip(ordered, ordered[1:]):
            self.assertEqual(self.cli("vercmp", a, b), "-1")
            self.assertEqual(self.cli("vercmp", b, a), "1")
        self.assertEqual(self.cli("vercmp", "1.0", "1.0.0"), "0")
        for version in ("1", "1.2.3.4-5", "99999.0"):
            self.assertEqual(self.cli("check-version", version), "valid")
            self.assertTrue(okpkg.VERSION.fullmatch(version))
        for version in ("", "1.", ".1", "1.2.3.4.5", "1-", "a", "123456", "1-12345"):
            self.assertEqual(self.cli("check-version", version), "invalid", version)
            self.assertFalse(okpkg.VERSION.fullmatch(version))
        for path in ("a", "a/b.c", "x" * 31):
            self.assertEqual(self.cli("check-path", path), "valid")
        for path in ("/a", "a/", "a//b", "a/./b", "../a", "x" * 32, "a b", "a\\b"):
            self.assertEqual(self.cli("check-path", path), "invalid", path)
            with self.assertRaises(ValueError):
                okpkg.check_path(path)
        self.assertEqual(self.cli("check-name", "lib-c++_2"), "valid")
        for name in ("", "Upper", "-x", "x" * 25):
            self.assertEqual(self.cli("check-name", name), "invalid")

    def test_cleanup_without_allocated_blocks(self):
        files = {f"large/{i:031}": "x" for i in range(110)}
        repo = build_repo(self.work / "wide", self.secret, 1, {"1": {"files": files}})
        cut = self.run_pkg("--fault", "extracted", "install", "greet", repo=repo, ok=False)
        self.assertEqual(cut.returncode, 99)
        large = self.root / "var/pkg/store/greet/1/files/large"
        (large / "link").symlink_to(self.keys)
        self.run_pkg("recover", PKG_NO_BLOCKS="/files/large")
        self.assertFalse(large.exists())
        self.run_pkg("install", "greet", repo=repo)
        self.run_pkg("remove", "greet", PKG_NO_BLOCKS="/files/large/")
        self.assertFalse(large.exists())

    def test_export_preflight_for_every_transaction(self):
        repo = build_repo(self.work / "data", self.secret, 2, {"1": {"files": {"data": "one"}}}, name="data")
        self.run_pkg("install", "greet", repo=self.repo1)
        directory = self.root / "usr/pkg/bin"
        for path in (directory, directory.parent, directory.parent.parent):
            saved = path.with_suffix(".saved")
            path.rename(saved)
            path.touch()
            for command in (("install", "data"), ("remove", "greet")):
                result = self.run_pkg("--fault", "journal", *command, repo=repo, ok=False)
                self.assertEqual(result.returncode, 1)
                self.assertFalse(self.pending())
            path.unlink()
            saved.rename(path)
        self.assert_consistent()
        self.run_pkg("remove", "greet")
        directory.rmdir()
        self.run_pkg("install", "data", repo=repo)
        self.run_pkg("remove", "data")

    def test_duplicate_links_before_rollback(self):
        self.run_pkg("install", "greet", repo=self.repo2)
        store = self.root / "var/pkg/store/greet"
        (store / "prev").symlink_to("2.0")
        for command in (("rollback", "greet"), ("upgrade",)):
            result = self.run_pkg("--fault", "journal", *command, repo=self.repo3, ok=False)
            self.assertEqual(result.returncode, 1)
            self.assertFalse(self.pending())
        self.run_pkg("recover")
        self.run_pkg("remove", "greet")

    def test_legacy_removal(self):
        for cut in ("journal", "unlinked"):
            self.root = self.work / cut
            self.root.mkdir()
            self.run_pkg("install", "greet", repo=self.repo1)
            self.run_pkg("upgrade", repo=self.repo2)
            store = self.root / "var/pkg/store/greet"
            txn = self.root / "var/pkg/txn"
            record = ("OKPKGTXN 1\nop remove\nname greet\nfrom 2.0\nto -\n"
                      "prev-before -\nprev-after -\nfresh 0\nend\n")
            txn.write_bytes(record.replace("TXN 1\n", "TXN 2\n+").encode().ljust(256, b"\0"))
            self.run_pkg("recover", ok=False)
            txn.write_text(record)
            if cut == "unlinked":
                (store / "cur").unlink()
            (store / "prev").unlink()
            (store / "prev").symlink_to("3.0")
            self.run_pkg("recover", ok=False)
            (store / "prev").unlink()
            (store / "prev").symlink_to("1.0")
            self.run_pkg("recover", PKG_DENY="B1")
            self.assertEqual(self.state(), (None, None, [], []))

    def test_verify_private_file(self):
        tree = make_tree(self.work / "tree", {"private": "hidden", "visible": "ok"})
        (tree / "private").chmod(0o600)
        repo = self.work / "repo"
        repo.mkdir()
        (repo / "tool-1.okpkg").write_bytes(okpkg.pack("tool", "1", ARCH, "store", tree, []))
        okpkg.write_index(repo, ARCH, 1, self.secret)
        self.run_pkg("install", "tool", repo=repo)
        self.run_pkg("verify", "tool")
        for args, records in ((("tool",), False), ((), True)):
            result = self.run_pkg("verify", *args, ok=False, records=records, PKG_UNREADABLE="/files/private")
            self.assertEqual(result.returncode, 3)
            self.assertIn("unreadable", result.stdout)
            self.assertIn("unreadable file", result.stderr)
            self.assertIn("admin pkg verify tool", result.stderr)
            self.assertNotIn("changed", result.stderr)
            self.assertNotIn("differ", result.stderr)
            if records:
                self.assertIn("checked=1 result=unreadable", result.stdout)
        # An ordinary user reads without the lock of the package state.
        for records in (False, True):
            result = self.run_pkg("verify", ok=False, records=records, PKG_UNREADABLE="/files/private",
                                  PKG_UNPRIVILEGED="1")
            self.assertEqual(result.returncode, 3)
            self.assertIn("unreadable", result.stdout)
        (self.root / "var/pkg/store/tool/1/files/visible").write_text("no")
        result = self.run_pkg("verify", ok=False, PKG_UNREADABLE="/files/private")
        self.assertEqual(result.returncode, 1)
        self.assertIn("changed file", result.stderr)
        self.assertIn("admin pkg verify tool", result.stderr)

    def test_legacy_admin_command(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        generation = self.root / "var/pkg/store/greet/1.0"
        info = generation / "info"
        info.write_bytes(info.read_bytes().replace(b"file bin/greet 0755", b"file bin/greet 0700"))
        (generation / "files/bin/greet").chmod(0o700)
        self.run_pkg("info", "greet")
        self.run_pkg("verify", ok=False)
        result = self.run_pkg("--fault", "journal", "upgrade", repo=self.repo2, ok=False)
        self.assertEqual(result.returncode, 99)
        txn = self.root / "var/pkg/txn"
        txn.write_bytes(txn.read_bytes().rstrip(b"\0").replace(b"TXN 2\n+", b"TXN 1\n"))
        self.run_pkg("recover", PKG_DENY="B1")
        self.assertEqual(self.greet(), "1.0")
        self.run_pkg("upgrade", repo=self.repo2)
        self.run_pkg("rollback", "greet", ok=False)
        self.assertEqual(self.greet(), "2.0")

    def test_export_needs_literal_entry(self):
        tree = make_tree(self.work / "tree", {"tools/cmd": "cmd"}, {"bin": "tools"})
        (tree / "tools/cmd").chmod(0o755)
        args = ("tool", "1", ARCH, "store", tree)
        raw = okpkg.pack(*args, [])
        _, _, rest = raw.split(b"\n", 2)
        text, payload = rest.split(b"end\n", 1)
        text += b"export bin/cmd\nend\n"
        blob = okpkg.MAGIC + f"manifest {len(text)}\n".encode() + text + payload
        with self.assertRaises(ValueError):
            okpkg.pack(*args, ["bin/cmd"])
        with self.assertRaises(ValueError):
            okpkg.parse(blob)
        path = self.work / "tool-1.okpkg"
        path.write_bytes(blob)
        self.assertIn("error", self.cli("package", path))

    def test_searchable_command_chain(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        for relative in ("usr", "usr/pkg", "usr/pkg/bin", "var", "var/pkg", "var/pkg/store",
                         "var/pkg/store/greet", "var/pkg/store/greet/1.0", "var/pkg/store/greet/1.0/files"):
            directory = self.root / relative
            for mode in (0o700, 0o777, 0o1777):
                directory.chmod(mode)
                self.run_pkg("verify", "greet", ok=False)
                self.run_pkg("install", "greet", repo=self.repo1, ok=False)
                directory.chmod(0o755)
        self.run_pkg("--fault", "flip", "upgrade", repo=self.repo2, ok=False)
        directory = self.root / "usr/pkg/bin"
        directory.rename(self.root / "redirected")
        directory.symlink_to("../../redirected")
        self.run_pkg("recover", ok=False)
        directory.unlink()
        (self.root / "redirected").rename(directory)
        self.run_pkg("recover")
        self.assert_consistent()

    def test_offline_archive_across_local_advance(self):
        peer = self.work / "peer"
        peer.mkdir()
        for path in self.repo2.iterdir():
            (peer / path.name).write_bytes(response(path.read_bytes()))
        self.run_pkg("install", "greet=2.0", repo=URL, HTTP_PEER=str(peer))
        self.run_pkg("remove", "greet")
        cut = self.run_pkg("--fault", "serial", "install", "greet=1.0", repo=self.repo3, ok=False)
        self.assertEqual(cut.returncode, 99)
        self.run_pkg("recover", PKG_DENY="B1")
        for path in self.repo3.iterdir():
            if path.name.startswith("INDEX"):
                (peer / path.name).write_bytes(response(path.read_bytes()))
        self.run_pkg("update", repo=URL, HTTP_PEER=str(peer))
        self.run_pkg("install", "greet=2.0")
        self.assertEqual(self.greet(), "2.0")

    def test_newer_local_media_after_downloads(self):
        peer = self.work / "peer"
        peer.mkdir()
        for path in self.repo2.iterdir():
            (peer / path.name).write_bytes(response(path.read_bytes()))
        self.run_pkg("install", "greet=2.0", repo=URL, HTTP_PEER=str(peer))
        seed = self.root / "var/pkg/repo"
        shutil.copytree(self.repo3, seed)
        self.run_pkg("upgrade", repo=seed)
        self.assertEqual(self.greet(), "1.0")  # 3.0 carries the files of 1.0.
        self.run_pkg("remove", "greet")
        # Serial 3 has archives in the cache, but its metadata is in the local directory.
        self.assertIn("serial=3", self.run_pkg("search").stdout)
        self.run_pkg("install", "greet")
        self.assertIn("first update needs", self.run_pkg("update", ok=False).stderr)
        self.assertEqual(self.state()[0], "3.0")

    def test_reclaim_before_extract(self):
        peer = self.work / "peer"
        peer.mkdir()
        for repo in (self.repo1, self.repo2):
            for path in repo.iterdir():
                (peer / path.name).write_bytes(response(path.read_bytes()))
            if repo == self.repo1:
                self.run_pkg("install", "greet", repo=URL, HTTP_PEER=str(peer))
        cache = self.root / "var/pkg/cache"
        self.run_pkg("upgrade", repo=URL, HTTP_PEER=str(peer),
                     PKG_OBSOLETE=str(cache / "1"), PKG_SELECTED=str(cache / "2"))
        self.assertEqual(self.greet(), "2.0")
        self.assertFalse((cache / "1").exists())

    def test_remove_without_room_to_journal(self):
        for denial in ("I1", "B1"):
            self.run_pkg("install", "greet", repo=self.repo2)
            journal = self.root / "var/pkg/txn"
            inode = journal.stat().st_ino
            self.run_pkg("remove", "greet", PKG_DENY=denial, PKG_SYNC="unsupported")
            self.assertEqual(journal.stat().st_ino, inode)
            self.assertFalse(self.pending())
            self.assertEqual(self.state(), (None, None, [], []))

    def test_damaged_program_does_not_hold_up_recovery(self):
        # A cut before the commit point keeps 1.0, a later one publishes 2.0.
        for step, live in (("prev", "1.0"), ("flip", "2.0")):
            for damage in ("mode", "file", "info", "command"):
                self.root = self.work / f"{step}-{damage}"
                self.root.mkdir()
                self.run_pkg("install", "greet", repo=self.repo1)
                self.run_pkg("--fault", step, "upgrade", repo=self.repo2, ok=False)
                generation = self.root / "var/pkg/store/greet" / live
                command = self.root / "usr/pkg/bin/greet"
                if damage == "mode":
                    (generation / "files/bin/greet").chmod(0o644)
                elif damage == "file":
                    (generation / "files/bin/greet").unlink()
                elif damage == "info":
                    (generation / "info").write_bytes(b"")
                else:
                    command.unlink()
                    command.write_text("foreign")
                self.run_pkg("recover", PKG_DENY="B1")
                self.assertFalse(self.pending())
                self.assertEqual(self.state()[0], live)
                self.run_pkg("verify", ok=False)
                if step == "flip" and damage in ("mode", "file"):
                    self.run_pkg("rollback", "greet")
                    self.assert_consistent()
                self.run_pkg("remove", "greet")
                self.assertEqual(self.state()[2], ["greet"] if damage == "command" else [])

    def test_directory_entry_model(self):
        from package_cuts import explore_entries
        explore_entries(self)

    def test_refused_switch_leaves_nothing_pending(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        before = self.state()
        for denial in range(1, 100):
            refused = self.run_pkg("upgrade", repo=self.repo2, ok=None, PKG_DENY=f"B{denial}")
            if not refused.returncode:
                break
            self.assertIn("result=ok", self.run_pkg("verify").stdout)
            self.assertEqual(self.state(), before)
        self.assertGreater(denial, 20)
        self.assertEqual(self.state()[:2], ("2.0", "1.0"))
        self.assert_consistent()

    def test_unnamed_trees_never_block(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        self.run_pkg("upgrade", repo=self.repo2)
        state = self.root / "var/pkg"
        store = state / "store/greet"

        def clutter():
            # Directories stand where the manager writes. Nobody can empty stuck.
            for path in (store / "cur.tmp", store / "prev.tmp", store / "_", store / "9", state / "cache/7",
                         state / "txn.tmp", state / "serial.tmp"):
                (path / "child").mkdir(parents=True)
            for path in (state / "cache/stuck/deep", store / "stuck/deep"):
                path.mkdir(parents=True)
                path.parent.chmod(0o500)

        def release():
            for path in (state / "cache/stuck", store / "stuck"):
                if path.exists():
                    path.chmod(0o700)
                    shutil.rmtree(path)

        for command, step, expected in (
                (("rollback", "greet"), "prev", ("2.0", "1.0")), (("rollback", "greet"), "flip", ("1.0", "2.0")),
                (("remove", "greet"), "journal", (None, None))):
            self.run_pkg("--fault", step, *command, ok=False)
            moved = store / "prev.tmp"
            prepared = os.readlink(moved) if moved.is_symlink() else None
            moved.unlink(missing_ok=True)
            clutter()
            if prepared:
                shutil.rmtree(moved)
                moved.symlink_to(prepared)
            self.run_pkg("recover")
            self.assertFalse(self.pending())
            self.assertEqual(self.state()[:2], expected)
            self.assertFalse((state / "cache/7").exists())
            if expected[0]:
                # A new switch needs the names, so it refuses before it records anything.
                self.assertEqual(self.run_pkg("--fault", "journal", "rollback", "greet", ok=False).returncode, 1)
                self.assertFalse(self.pending())
            release()
        self.assertEqual({p.name for p in store.iterdir()} if store.exists() else set(), set())
        clutter()
        release()
        self.run_pkg("install", "greet", repo=self.repo2)
        self.assert_consistent()

    def test_version_left_without_a_link_is_replaced(self):
        # The tree is incomplete, and prev outlived cur.
        for lost in (("cur",), ("cur", "prev")):
            self.root = self.work / lost[-1]
            self.root.mkdir()
            self.run_pkg("install", "greet", repo=self.repo1)
            self.run_pkg("upgrade", repo=self.repo2)
            store = self.root / "var/pkg/store/greet"
            for link in lost:
                (store / link).unlink()
            (store / "2.0/info").unlink()
            self.run_pkg("install", "greet", repo=self.repo2)
            self.assertEqual(self.state()[:2], ("2.0", None))
            self.assert_consistent()

    def test_export_cleanup_without_stat(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        directory = self.root / "usr/pkg/bin"
        (directory / "other").symlink_to("x" * 600)
        self.run_pkg("remove", "greet", PKG_NO_BLOCKS="/usr/pkg/bin")
        self.assertEqual([p.name for p in directory.iterdir()], ["other"])
        self.run_pkg("install", "greet", repo=self.repo2)
        for path in (directory, self.root / "var/pkg/store"):
            path.chmod(0o777)
        self.run_pkg("verify", ok=False)
        self.run_pkg("remove", "greet")
        self.assertEqual([p.name for p in directory.iterdir()], ["other"])

    def test_users_can_read_package_state(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        self.run_pkg("upgrade", repo=self.repo2)
        state = self.root / "var/pkg"
        for path in state.rglob("*"):
            if not path.is_symlink() and path not in (state / ".commit", state / ".lock"):
                self.assertTrue(path.stat().st_mode & 0o004, path)

    def test_formatter(self):
        self.assertEqual(self.cli("format"), "abcdef- 12 text|x|-42|0|4294967295|18446744073709551615|7|%|%q")

    def test_format_lock_survives_manager(self):
        import fcntl
        import select
        device = self.work / "disk"
        device.touch()
        self.assertIn("does not accept -R", self.run_pkg("format", device, ok=False).stderr)
        command = [self.pkg, "format", device]
        with device.open() as fd:
            fcntl.flock(fd, fcntl.LOCK_EX)
            held = subprocess.run(command, capture_output=True, text=True)
            self.assertIn("lock device", held.stderr)
        for program in ("/bin/mke2fs", "/bin/e2fsck"):
            with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  env=dict(os.environ, PKG_FORMAT_CHILD=program)) as manager:
                try:
                    self.assertTrue(select.select([manager.stdout], [], [], 10)[0])
                    self.assertEqual(manager.stdout.readline(), b"ready\n")
                    manager.kill()
                    manager.wait(timeout=10)
                    other = subprocess.run(command, capture_output=True, text=True)
                    self.assertIn("lock device", other.stderr)
                finally:
                    manager.stdin.close()
                    self.assertTrue(select.select([manager.stdout], [], [], 10)[0])
                    self.assertEqual(manager.stdout.read(), b"")

    def test_reader_discards_output_if_a_writer_passes(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        read, write = os.pipe()
        command = [self.pkg, "-R", self.root, "--records", "list"]
        env = dict(os.environ, PKG_UNPRIVILEGED="1", PKG_EVENTS=str(write))
        with os.fdopen(read, "rb") as pipe, subprocess.Popen(
                command, env=env, pass_fds=(write,), stdin=subprocess.PIPE,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE) as reader:
            os.close(write)
            self.assertEqual(pipe.read(1), b"L")
            self.run_pkg("upgrade", repo=self.repo2)
            out, err = reader.communicate(b"+", timeout=10)
            self.assertNotEqual(reader.returncode, 0, err)
            self.assertFalse(out)
        for args in (("list",), ("info", "greet"), ("search",), ("verify",)):
            self.run_pkg(*args, repo=self.repo2, PKG_UNPRIVILEGED="1")

    def test_package_lock(self):
        import fcntl
        fd = os.open(self.root, os.O_RDONLY)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX)
            self.run_pkg("list")
            self.run_pkg("recover")
        finally:
            os.close(fd)
        state = self.root / "var/pkg"
        lock = state / ".lock"
        self.assertEqual(lock.stat().st_mode & 0o777, 0o600)
        with lock.open("rb") as stream:
            for held in (fcntl.LOCK_SH, fcntl.LOCK_EX):
                fcntl.flock(stream, held)
                for cmd in (("recover",), ("install", "greet"), ("upgrade",), ("remove", "greet"),
                            ("rollback", "greet")):
                    self.assertIn("lock package", self.run_pkg(*cmd, repo=self.repo1, ok=False).stderr)
                self.run_pkg("list", ok=held == fcntl.LOCK_SH)
        # A public reader cannot prevent the next change.
        with (state / ".readers").open("rb") as stream:
            fcntl.flock(stream, fcntl.LOCK_EX)
            self.run_pkg("recover")
        self.run_pkg("list", PKG_UNPRIVILEGED="1")
        self.run_pkg("--fault", "journal", "install", "greet", repo=self.repo1, ok=False)
        self.assertIn("recover", self.run_pkg("list", ok=False).stderr)
        self.run_pkg("recover")

    def test_sync_errors(self):
        for mode in ("io", "marker"):
            result = self.run_pkg("install", "greet", repo=self.repo1, ok=False, PKG_SYNC=mode)
            self.assertIn("durability uncertain", result.stderr)
            self.assertTrue((self.root / "var/pkg/.commit").is_file())
            self.run_pkg("recover")
        self.run_pkg("install", "greet", repo=self.repo1, PKG_SYNC="unsupported")
        self.assert_consistent()

    def test_serial_before_publication(self):
        for step in ("serial", "flip", "cleanup"):
            self.root = self.work / step
            self.root.mkdir()
            self.run_pkg("install", "greet", repo=self.repo1)
            cut = self.run_pkg("--fault", step, "upgrade", repo=self.repo2, ok=False)
            self.assertEqual(cut.returncode, 99)
            self.run_pkg("recover")
            self.assertEqual(self.state()[0], "1.0" if step == "serial" else "2.0")
            self.assertEqual((self.root / "var/pkg/serial").read_bytes(), b"2\n")
            self.run_pkg("remove", "greet")
            self.run_pkg("install", "greet", repo=self.repo1, ok=False)

    def test_bad_serial(self):
        serial = self.root / "var/pkg/serial"
        serial.parent.mkdir(parents=True)
        for value in (b"", b"1", b"0\n", b"01\n", b"1x\n", b"1\0\n", b"4294967296\n", b"7" * 40):
            serial.write_bytes(value)
            self.run_pkg("install", "greet", repo=self.repo2, ok=False)
        serial.unlink()
        serial.mkdir()
        self.run_pkg("install", "greet", repo=self.repo2, ok=False)
        serial.rmdir()
        serial.symlink_to("missing")
        self.run_pkg("install", "greet", repo=self.repo2, ok=False)

    def test_private_command_transitions(self):
        for public in ("1", "2"):
            self.root = self.work / public
            self.root.mkdir()
            versions = {v: {"files": {"bin/helper": f"#!/bin/sh\necho {v}\n"},
                            "exports": ["bin/helper"] if v == public else []} for v in ("1", "2")}
            repo = build_repo(self.work / ("transition" + public), self.secret, 1, versions)
            self.run_pkg("install", "greet=1", repo=repo)
            result = self.run_pkg("--fault", "exports", "upgrade", repo=repo, ok=False)
            self.assertIn("private", result.stderr)
            self.assertEqual(self.state()[:2], ("1", None))
            self.assertFalse(self.pending())
            helper = self.root / "usr/pkg/bin/helper"
            if public == "1":
                self.assertEqual(subprocess.check_output([helper]), b"1\n")
            else:
                self.assertFalse(helper.is_symlink())
            self.run_pkg("verify")

    def test_shadowed_command(self):
        (self.root / "bin").mkdir()
        (self.root / "bin/greet").write_text("system")
        self.run_pkg("install", "greet", repo=self.repo1, ok=False)
        spec = {"files": {"bin/cd": "builtin"}, "exports": ["bin/cd"]}
        repo = build_repo(self.work / "builtin", self.secret, 1, {"1": spec})
        self.run_pkg("install", "greet", repo=repo, ok=False)
        self.assertEqual(self.state()[2], [])

    def test_export_names_do_not_collide(self):
        spec = {"files": {"bin/greet.tmp": "mine", "bin/.hidden": "also mine"},
                "exports": ["bin/greet.tmp", "bin/.hidden"]}
        other = build_repo(self.work / "other", self.secret, 1, {"1": spec}, name="other")
        self.run_pkg("install", "other", repo=other)
        self.run_pkg("install", "greet=1.0", repo=self.repo2)
        self.run_pkg("remove", "greet")
        self.assertEqual((self.root / "usr/pkg/bin/greet.tmp").read_text(), "mine")
        self.run_pkg("verify", "other")
        self.run_pkg("remove", "other")
        self.assertEqual(self.state()[2], [])

    def test_live_directory_cursor(self):
        files = {f"bin/tool{i:04}": "x" for i in range(200)}
        repo = build_repo(self.work / "large", self.secret, 1, {"1": {"files": files, "exports": list(files)}})
        self.run_pkg("install", "greet", repo=repo)
        self.run_pkg("remove", "greet", PKG_LIVE_CURSOR="1")
        self.assertEqual(self.state(), (None, None, [], []))

    def test_large_catalogue_and_read_errors(self):
        for i in range(130):
            name = f"p{i:03}"
            store = self.root / "var/pkg/store" / name
            (store / "1/files/bin").mkdir(parents=True)
            (store / "cur").symlink_to("1")
            (store / "1/info").write_text(f"name {name}\nversion 1\narch {ARCH}\nlayout store\ndir bin 0755\nend\n")
        for cmd in ("list", "verify", "upgrade"):
            self.run_pkg(cmd, repo=self.repo1, ok=False, PKG_READ_ERROR="1")
        self.assertFalse((self.root / "var/pkg/serial").exists())
        for cmd in ("list", "verify"):
            self.assertEqual(len(self.run_pkg(cmd).stdout.splitlines()), 130)
        repo = build_repo(self.work / "last", self.secret, 2, {"2": GREET["1.0"]}, name="p129")
        self.assertIn("name=p129", self.run_pkg("upgrade", repo=repo).stdout)

    def test_recovery_checks_links_before_cleanup(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        self.run_pkg("--fault", "prev", "upgrade", repo=self.repo2, ok=False)
        directory = self.root / "var/pkg/store/greet"
        for link in ("cur", "prev"):
            path = directory / link
            path.unlink()
            path.write_text("oops")
            self.run_pkg("recover", ok=False)
            path.unlink()
            path.symlink_to("9")
            self.run_pkg("recover", ok=False)
            self.assertTrue((directory / "2.0/info").exists())
            path.unlink()
            path.symlink_to("1.0")
        self.run_pkg("recover")
        self.assert_consistent()
        (directory / "cur").unlink()
        (directory / "cur").touch()
        self.run_pkg("list", ok=False)
        self.run_pkg("remove", "greet", ok=False)

    def test_full_disk_rollback_cuts(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        self.run_pkg("upgrade", repo=self.repo2)
        self.run_pkg("rollback", "greet")
        store = self.root / "var/pkg/store/greet"
        for step in ("prev", "flip"):
            cut = self.run_pkg("--fault", step, "rollback", "greet", ok=False)
            self.assertEqual(cut.returncode, 99)
            self.assertEqual(self.state()[:2], ("1.0" if step == "prev" else "2.0", "2.0"))
            self.assertEqual(os.readlink(store / "prev.tmp"), "1.0")
            self.run_pkg("recover", PKG_DENY="B1", PKG_SYNC="unsupported")
            self.assertEqual(self.state()[:2], ("1.0", "2.0") if step == "prev" else ("2.0", "1.0"))
            self.assert_consistent()

    def test_full_disk_switch(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        self.run_pkg("upgrade", repo=self.repo2)
        for step in ("prev", "flip"):
            cut = self.run_pkg("--fault", step, "upgrade", repo=self.repo3, ok=False)
            self.assertEqual(cut.returncode, 99)
            self.run_pkg("recover", PKG_DENY="B1")
            self.assertEqual(self.state()[:2], ("2.0", "1.0") if step == "prev" else ("3.0", "2.0"))
            self.assert_consistent()

    def test_recovery_path_budget(self):
        name = "x" * 23
        # Vary the effective root prefix but hold the final path at the guest limit.
        base = self.root / "var/pkg/store" / name / "1/files"
        length = min(200, 255 - len(os.fsencode(base)) - 1)
        if length == 200:
            self.root = self.root / ("r" * (255 - len(os.fsencode(base)) - 202))
            self.root.mkdir(exist_ok=True)
        path = "a" * length
        path = "/".join(path[i:i+15] for i in range(0, length, 16))
        path += "a" * (length - len(path))
        self.assertEqual(len(os.fsencode(self.root / "var/pkg/store" / name / "1/files" / path)), 255)
        repo = build_repo(self.work / "long", self.secret, 1, {"1": {"files": {path: "yes"}}}, name=name)
        self.run_pkg("install", name, repo=repo, PKG_PATH_LIMIT="1")
        self.run_pkg("verify", name, PKG_PATH_LIMIT="1")
        self.run_pkg("remove", name, PKG_PATH_LIMIT="1")
        self.root = self.root / "deeper"
        self.root.mkdir()
        result = self.run_pkg("--fault", "journal", "install", name, repo=repo, ok=False)
        self.assertIn("255", result.stderr)
        self.assertFalse(self.pending())

    def test_preflight_and_short_write(self):
        for limit in ("PKG_BLOCKS", "PKG_INODES", "PKG_FULL"):
            result = self.run_pkg("install", "greet", repo=self.repo1, ok=False, **{limit: "1"})
            self.assertIn("write" if limit == "PKG_FULL" else "free blocks", result.stderr)
            self.assert_consistent()
            self.assertEqual(self.state(), (None, None, [], []))
            self.run_pkg("recover")
            self.assert_consistent()

    def test_unreadable_current_before_journal(self):
        for damage in ("missing", "short", "wrong"):
            self.root = self.work / damage
            self.root.mkdir()
            self.run_pkg("install", "greet", repo=self.repo1)
            self.run_pkg("upgrade", repo=self.repo2)
            info = self.root / "var/pkg/store/greet/2.0/info"
            if damage == "missing":
                info.unlink()
            elif damage == "short":
                info.write_bytes(info.read_bytes()[:-4])
            else:
                info.write_bytes((info.parents[1] / "1.0/info").read_bytes())
            for cmd in (("upgrade",), ("rollback", "greet")):
                refused = self.run_pkg("--fault", "journal", *cmd, repo=self.repo3, ok=False)
                self.assertEqual(refused.returncode, 1)
                self.assertFalse(self.pending())
                self.assertEqual(self.state()[:2], ("2.0", "1.0"))
            self.run_pkg("remove", "greet")
            self.assert_consistent()

    def test_retained_damage(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        self.run_pkg("upgrade", repo=self.repo2)
        self.run_pkg("rollback", "greet")
        tree = self.root / "var/pkg/store/greet/2.0/files/bin"
        tool = tree / "greet"
        for damage in ("mode", "hash", "size", "type", "link"):
            data = tool.read_bytes()
            if damage == "mode":
                tool.chmod(0o644)
            elif damage in ("hash", "size"):
                tool.write_bytes(b"!" * len(data) if damage == "hash" else b"!")
            elif damage == "type":
                tool.rename(tree / "real")
                tool.symlink_to("real")
            else:
                (tree / "greet-extra").unlink()
                (tree / "greet-extra").symlink_to("missing")
            self.run_pkg("rollback", "greet", ok=False)
            self.run_pkg("upgrade", repo=self.repo2, ok=False)
            self.assert_consistent()
            self.assertEqual(self.state()[:2], ("1.0", "2.0"))
            if damage == "type":
                (tree / "real").unlink()
            if damage == "link":
                (tree / "greet-extra").unlink()
                (tree / "greet-extra").symlink_to("greet")
            tool.unlink()
            tool.write_bytes(data)
            tool.chmod(0o755)

    def test_extra_generation_entries(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        self.run_pkg("upgrade", repo=self.repo2)
        tree = self.root / "var/pkg/store/greet/2.0/files"
        for directory in (tree, tree / "bin"):
            extra = directory / ".unlisted"
            extra.write_bytes(b"extra")
            self.run_pkg("verify", ok=False)
            self.run_pkg("rollback", "greet")
            self.run_pkg("rollback", "greet", ok=False)
            self.run_pkg("upgrade", repo=self.repo2, ok=False)
            self.assert_consistent()
            extra.unlink()
            self.run_pkg("upgrade", repo=self.repo2)
            self.assert_consistent()
        tree.rename(tree.parent / "other")
        tree.symlink_to("other")
        self.run_pkg("verify", ok=False)

    def test_sticky_and_exact_modes(self):
        tree = make_tree(self.work / "tree", {"bin/mode": "test"})
        (tree / "bin").chmod(0o1777)
        system = okpkg.pack("mode", "1", ARCH, "system", tree, [])
        self.assertEqual(okpkg.parse(system)["entries"][0]["mode"], 0o1777)
        with self.assertRaises(ValueError):
            okpkg.pack("mode", "1", ARCH, "store", tree, [])
        (tree / "bin").chmod(0o755)
        bad = okpkg.pack("mode", "1", ARCH, "store", tree, []).replace(b"dir bin 0755", b"dir bin 1777")
        with self.assertRaises(ValueError):
            okpkg.parse(bad)
        archive = self.work / "mode-1.okpkg"
        archive.write_bytes(bad)
        self.assertIn("error", self.cli("package", archive))

    def test_legacy_writable_generation(self):
        cut = self.run_pkg("--fault", "flip", "install", "greet", repo=self.repo1, ok=False)
        self.assertEqual(cut.returncode, 99)
        txn = self.root / "var/pkg/txn"
        txn.write_bytes(txn.read_bytes().rstrip(b"\0").replace(b"TXN 2\n+", b"TXN 1\n"))
        generation = self.root / "var/pkg/store/greet/1.0"
        info = generation / "info"
        info.write_bytes(info.read_bytes().replace(b"dir share 0755", b"dir share 1777"))
        scratch = generation / "files/share"
        scratch.chmod(0o1777)
        (scratch / "state").touch()
        self.run_pkg("recover", PKG_DENY="B1")
        self.run_pkg("verify", ok=False)
        self.run_pkg("upgrade", repo=self.repo2)
        self.run_pkg("rollback", "greet", ok=False)
        self.run_pkg("remove", "greet")

    def test_cut_and_contention_model(self):
        from package_cuts import explore
        explore(self)

    def test_two_managers_in_both_orders(self):
        from package_cuts import explore_pairs
        explore_pairs(self)

    def test_unchanged_checks_selected_archive(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        peer = self.work / "peer"
        peer.mkdir()
        changed = build_repo(self.work / "changed", self.secret, 4, {"1.0": GREET["2.0"]})
        for repo in (self.repo2, changed):
            for path in repo.iterdir():
                if repo == changed or path.suffix != ".okpkg":
                    (peer / path.name).write_bytes(response(path.read_bytes()))
            self.run_pkg("install", "greet=1.0", repo=URL, HTTP_PEER=str(peer), ok=False)
            self.assertEqual((self.root / "var/pkg/serial").read_bytes(), b"1\n")
            self.assertFalse(list((self.root / "var/pkg/cache").iterdir()))
        self.run_pkg("upgrade", "greet", repo=changed, ok=False)
        self.assert_consistent()

    def test_redirected_export_directory(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        directory = self.root / "usr/pkg/bin"
        directory.rename(self.root / "redirected")
        directory.symlink_to("../../redirected")
        self.run_pkg("install", "greet", repo=self.repo1, ok=False)
        self.run_pkg("upgrade", repo=self.repo2, ok=False)

    def test_unchanged_checks_exports(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        tool = self.root / "usr/pkg/bin/greet"
        tool.unlink()
        self.run_pkg("install", "greet", repo=self.repo1, PKG_SYNC="io", ok=False)
        tool.unlink(missing_ok=True)
        self.run_pkg("install", "greet", repo=self.repo1)
        self.assertEqual(subprocess.check_output([tool]), b"greet 1.0\n")
        tool.unlink()
        tool.symlink_to("other")
        self.run_pkg("install", "greet=1.0", repo=self.repo2, ok=False)
        self.assertEqual(os.readlink(tool), "other")
        self.assertEqual((self.root / "var/pkg/serial").read_bytes(), b"1\n")

    def test_download_progress_and_limits(self):
        peer = self.work / "peer"
        peer.mkdir()
        for path in self.repo1.iterdir():
            (peer / path.name).write_bytes(response(path.read_bytes()))
        self.run_pkg("update", repo=URL, HTTP_PEER=str(peer))
        for limit in (dict(HTTP_DELAY="10", HTTP_STALL="1"), dict(HTTP_DELAY="60"), dict(HTTP_DELAY="55")):
            result = self.run_pkg("install", "greet", HTTP_PEER=str(peer), ok=False, **limit)
            self.assertIn("transfer failed", result.stderr)
        self.run_pkg("install", "greet", HTTP_PEER=str(peer), HTTP_DELAY="10")
        self.assertEqual(self.greet(), "1.0")
        # At one KiB/s only the size allowance carries this past ten minutes.
        large = {"files": {"bin/greet": "#!/bin/sh\necho greet 2.0\n", "share/data": "x" * 700000},
                 "exports": ["bin/greet"]}
        repo = build_repo(self.work / "slow", self.secret, 2, {"2.0": large})
        for path in repo.iterdir():
            (peer / path.name).write_bytes(response(path.read_bytes()))
        self.run_pkg("upgrade", repo=URL, HTTP_PEER=str(peer), HTTP_DELAY="1", HTTP_KIB="1")
        self.assertEqual(self.greet(), "2.0")

    def test_remote_update_and_offline_reuse(self):
        peer = self.work / "peer"
        peer.mkdir()

        def serve(repo):
            for path in repo.iterdir():
                (peer / path.name).write_bytes(response(path.read_bytes()))

        serve(self.repo1)
        self.run_pkg("update", repo=URL, HTTP_PEER=str(peer))
        self.assertIn("version=1.0", self.run_pkg("search", "ree").stdout)
        self.run_pkg("install", "greet", HTTP_PEER=str(peer))
        self.run_pkg("remove", "greet")
        self.run_pkg("install", "greet")
        serve(self.repo2)
        archive = peer / "greet-2.0.okpkg"
        for payload in (b"short", b"x" * 5000, bytes((self.repo2 / archive.name).stat().st_size)):
            archive.write_bytes(response(payload))
            self.run_pkg("upgrade", repo=URL, HTTP_PEER=str(peer), ok=False)
            self.assertEqual(self.greet(), "1.0")
            self.assertNotIn("version=2.0", self.run_pkg("search").stdout)
        serve(self.repo2)
        self.run_pkg("update", HTTP_PEER=str(peer))
        self.run_pkg("upgrade", HTTP_PEER=str(peer))
        self.assertEqual(self.greet(), "2.0")
        serve(self.repo1)
        self.run_pkg("update", repo=URL, HTTP_PEER=str(peer), ok=False)
        self.assertIn("version=2.0", self.run_pkg("search").stdout)
        self.run_pkg("rollback", "greet")
        self.assertEqual(self.greet(), "1.0")

    def test_remote_refusals_and_cut(self):
        peer = self.work / "peer"
        peer.mkdir()
        for path in self.repo1.iterdir():
            (peer / path.name).write_bytes(response(path.read_bytes()))
        self.run_pkg("update", repo=URL, HTTP_PEER=str(peer))
        for path in self.repo2.iterdir():
            (peer / path.name).write_bytes(response(path.read_bytes()))
        self.run_pkg("update", repo=URL, HTTP_PEER=str(peer), keys=self.work, ok=False)
        result = self.run_pkg("--fault", "snapshot", "update", repo=URL, HTTP_PEER=str(peer), ok=False)
        self.assertEqual(result.returncode, 99)
        self.run_pkg("recover")
        self.assertNotIn("version=2.0", self.run_pkg("search").stdout)
        for name, data in (("INDEX.sig", b"bad"), ("INDEX", b"x" * 32769)):
            (peer / name).write_bytes(response(data))
            self.run_pkg("update", repo=URL, HTTP_PEER=str(peer), ok=False)
            self.assertEqual([p.name for p in (self.root / "var/pkg/cache").iterdir()], ["1"])

    def test_snapshot_cut_model(self):
        from package_cuts import explore_update
        explore_update(self)

    def test_download_cut_model(self):
        from package_cuts import explore_download
        explore_download(self)

    def test_update_preserves_matching_archives(self):
        peer = self.work / "peer"
        peer.mkdir()
        for repo in (self.repo1, self.repo2):
            for path in repo.iterdir():
                (peer / path.name).write_bytes(response(path.read_bytes()))
            self.run_pkg("update", repo=URL, HTTP_PEER=str(peer))
            if repo == self.repo1:
                self.run_pkg("install", "greet", HTTP_PEER=str(peer))
                self.run_pkg("remove", "greet")
                legacy = self.root / "var/pkg/cache/1/greet-1.0.okpkg"
                copy = legacy.stat().st_ino
                legacy.chmod(0o600)
        self.run_pkg("install", "greet=1.0")
        self.assertEqual(self.greet(), "1.0")
        from package_cuts import image, restore
        cache = self.root / "var/pkg/cache"
        self.assertEqual((cache / "2/greet-1.0.okpkg").stat().st_ino, copy)  # No room for two copies needed.
        self.assertFalse((cache / "1").exists())
        archive = cache / "2/greet-1.0.okpkg"
        self.assertEqual(archive.stat().st_mode & 0o777, 0o644)
        # Stat can fail on fragmented files. A damaged download is only a lost copy.
        for damage in (None, "data", "directory"):
            before = image(self.root)
            if damage:
                data = archive.read_bytes()
                archive.unlink()
                archive.mkdir() if damage == "directory" else archive.write_bytes(b"x" * len(data))
            for path in self.repo3.iterdir():
                (peer / path.name).write_bytes(response(path.read_bytes()))
            self.run_pkg("update", HTTP_PEER=str(peer), PKG_NO_BLOCKS=archive.name)
            self.assertEqual((cache / "3" / archive.name).exists(), not damage)
            restore(self.root, before)

    def test_equal_serial_changes_mirror_and_signer(self):
        peer = self.work / "peer"
        peer.mkdir()
        keys = self.work / "keys"
        shutil.copytree(self.keys, keys)
        for path in self.repo1.iterdir():
            (peer / path.name).write_bytes(response(path.read_bytes()))
        self.run_pkg("update", repo=URL, HTTP_PEER=str(peer))
        mirror = URL.replace("192.0.2.1", "192.0.2.2")
        rotated = bytes(range(1, 33))
        public = okpkg.public_key(rotated)
        (keys / f"{okpkg.key_id(public)}.pub").write_text(public.hex() + "\n")
        other = self.work / "other"
        shutil.copytree(self.repo1, other)
        okpkg.write_index(other, ARCH, 1, rotated)
        signature = (other / "INDEX.sig").read_bytes()
        (peer / "INDEX.sig").write_bytes(response(signature))
        self.run_pkg("update", repo=mirror, keys=keys, HTTP_PEER=str(peer), PKG_SYNC="io", ok=False)
        self.run_pkg("update", repo=mirror, keys=keys, HTTP_PEER=str(peer))
        snapshot = self.root / "var/pkg/cache/1"
        self.assertEqual((snapshot / "origin").read_text(), mirror)
        self.assertEqual((snapshot / "INDEX.sig").read_bytes(), signature)
        (keys / f"{okpkg.key_id(self.public)}.pub").unlink()
        self.run_pkg("install", "greet", keys=keys, HTTP_PEER=str(peer))

    def test_local_to_http_identity(self):
        seed = self.root / "var/pkg/repo"
        shutil.copytree(self.repo1, seed)
        (seed.parent / "serial").write_text("1\n")
        self.run_pkg("install", "greet", repo=self.repo2)
        peer = self.work / "peer"
        peer.mkdir()
        conflict = build_repo(self.work / "conflict", self.secret, 2, {"2.0": GREET["2.0"]})
        self.run_pkg("install", "greet", repo=conflict, ok=False)
        for repo in (conflict, self.repo2):
            for path in repo.iterdir():
                (peer / path.name).write_bytes(response(path.read_bytes()))
            result = self.run_pkg("update", repo=URL, HTTP_PEER=str(peer), ok=repo == self.repo2)
            if repo == conflict:
                self.assertIn("different index", result.stderr)
        self.assertIn("version=2.0", self.run_pkg("search").stdout)

    def test_remote_seed_handoff(self):
        seed = self.root / "var/pkg/repo"
        shutil.copytree(self.repo1, seed)
        (seed.parent / "serial").write_text("1\n")
        peer = self.work / "peer"
        peer.mkdir()
        for path in self.repo1.iterdir():
            (peer / path.name).write_bytes(response(path.read_bytes()))
        self.run_pkg("update", repo=URL, HTTP_PEER=str(peer))
        self.run_pkg("install", "greet")  # No peer, read the matching seed archive.
        self.run_pkg("remove", "greet")
        for path in self.repo2.iterdir():
            (peer / path.name).write_bytes(response(path.read_bytes()))
        self.run_pkg("update", HTTP_PEER=str(peer))
        self.run_pkg("install", "greet", HTTP_PEER=str(peer))
        self.run_pkg("remove", "greet")
        cached = self.root / "var/pkg/cache/2/greet-2.0.okpkg"
        cached.write_bytes(b"damaged")
        self.run_pkg("install", "greet", HTTP_PEER=str(peer))
        self.assertEqual(cached.read_bytes(), (self.repo2 / cached.name).read_bytes())
        self.assertEqual(self.greet(), "2.0")
        conflict = build_repo(self.work / "different", self.secret, 2, {"1.0": GREET["1.0"]})
        for path in conflict.iterdir():
            (peer / path.name).write_bytes(response(path.read_bytes()))
        result = self.run_pkg("update", HTTP_PEER=str(peer), ok=False)
        self.assertIn("different index", result.stderr)

    def test_uncertain_flush_stops_extraction(self):
        for number in ("3", "4", "5"):
            result = self.run_pkg("install", "greet", repo=self.repo1, PKG_FAIL_AT=number, ok=False)
            self.assertIn("recover", result.stderr)
            self.assertTrue(self.pending())
            self.run_pkg("recover")
            self.assert_consistent()

    def test_recovery_refuses_inconsistent_metadata(self):
        self.run_pkg("install", "greet", repo=self.repo1)
        store = self.root / "var/pkg/store/greet"
        txn = self.root / "var/pkg/txn"
        txn.unlink()
        txn.symlink_to("gone")
        self.run_pkg("recover", ok=False)
        txn.unlink()
        (store / "prev").symlink_to("9")
        self.run_pkg("list", ok=False)
        self.run_pkg("remove", "greet", ok=False)
        (store / "prev").unlink()
        self.run_pkg("--fault", "flip", "upgrade", repo=self.repo2, ok=False)
        (self.root / "usr/pkg/bin/greet").unlink()
        self.run_pkg("recover")
        self.assert_consistent()

    # apps/pkg ----------------------------------------------------------------------

    def test_results_are_sentences_without_records(self):
        for args, repo, words in (
                (("install", "greet"), self.repo1, "Installed greet 1.0."),
                (("install", "greet"), self.repo1, "greet 1.0 is already installed."),
                (("upgrade",), self.repo2, "Changed greet from 1.0 to 2.0."),
                (("upgrade",), self.repo2, "Everything is up to date."),
                (("search",), self.repo2, "greet 1.0\ngreet 2.0"),
                (("verify",), None, "greet 2.0: ok"),
                (("rollback", "greet"), None, "Changed greet from 2.0 back to 1.0."),
                (("list",), None, "greet 1.0 (previous version 2.0)"),
                (("recover",), None, "Nothing to recover."),
                (("remove", "greet"), None, "Removed greet 1.0.")):
            with self.subTest(args=args):
                self.assertEqual(self.run_pkg(*args, repo=repo, records=False).stdout, words + "\n")

    def launcher_repo(self, *packages):
        from unittest.mock import patch

        repo = self.work / "launchers"
        repo.mkdir()
        for name, version, *ids in packages:
            files = {f"bin/{name}": version}
            for entry in ids:
                files[f"share/applications/{entry}.desktop"] = (
                    f"ID={entry}\nEXEC=/usr/pkg/bin/{name}\nNAME_EN=My app\nNAME_ZH=应用\nORDER=45\n")
            legacy = name == "legacy" and version == "1"
            if legacy:
                files["share/applications/draw.desktop"] = "[Desktop Entry]\nType=Application\nExec=draw %F\n"
                files["share/applications/bad.desktop"] = "ID=bad\n"
            tree = make_tree(self.work / (name + version), files)
            args = (name, version, ARCH, "store", tree, [f"bin/{name}"])
            if legacy:
                with self.assertRaisesRegex(ValueError, "launcher"):
                    okpkg.pack(*args)
                # Model an archive from before the packer's launcher checks.
                with patch.object(okpkg, "admit_bytes"):
                    blob = okpkg.pack(*args)
            else:
                blob = okpkg.pack(*args)
            (repo / okpkg.package_filename(name, version)).write_bytes(blob)
        okpkg.write_index(repo, ARCH, 1, self.secret)
        return repo

    def test_upstream_desktop_files(self):
        repo = self.launcher_repo(("legacy", "1", "valid"), ("legacy", "2"), ("paint", "1", "draw", "bad"),
                                  ("other", "1", "valid"), ("zlib", "1"), ("zlib", "2"))
        self.run_pkg("install", "legacy=1", repo=repo)
        self.run_pkg("install", "paint", repo=repo)
        self.assertIn("already belongs to package legacy",
                      self.run_pkg("install", "other", repo=repo, ok=False).stderr)
        self.run_pkg("install", "zlib=1", repo=repo)
        listing = self.run_pkg("catalog", repo=repo).stdout
        self.assertNotIn("OK_PKG_ERROR", listing)
        self.assertIn("kind=upgrade name=legacy", listing)
        self.run_pkg("upgrade", repo=repo)
        self.assertEqual(self.state("zlib")[0], "2")
        self.run_pkg("rollback", "legacy")
        self.run_pkg("verify")
        self.assertIn("already belongs to package legacy",
                      self.run_pkg("install", "other", repo=repo, ok=False).stderr)

    def test_damaged_launcher_neighbours(self):
        repo = self.launcher_repo(("broken", "1", "draw"), ("broken", "2"), ("dangling", "1"),
                                  ("paint", "1", "draw"), ("paint", "2", "brush"))
        for name in ("broken", "dangling"):
            self.run_pkg("install", name + "=1", repo=repo)
        store = self.root / "var/pkg/store"
        (store / "broken/1/info").write_text("damaged")
        (store / "dangling/cur").unlink()
        (store / "dangling/cur").symlink_to("9")
        self.run_pkg("install", "paint=1", repo=repo)
        self.run_pkg("upgrade", "paint", repo=repo)
        self.run_pkg("rollback", "paint")
        system = self.root / "var/pkg/system"
        system.mkdir(exist_ok=True)
        (system / "base").write_text("damaged")
        (store / "paint/prev").unlink()
        (store / "paint/prev").symlink_to("9")
        listing = self.run_pkg("catalog", repo=repo).stdout
        self.assertIn("reason=manifest", listing)
        self.assertIn("kind=installed name=paint", listing)
        self.assertIn("kind=upgrade name=paint", listing)
        self.assertNotIn("kind=install name=dangling", listing)
        self.assertTrue(listing.endswith("OK_PKG_END state=complete\n"))
        (store / "paint/prev").unlink()
        self.run_pkg("upgrade", repo=repo, ok=False)
        self.assertEqual(self.state("paint")[0], "2")
        self.assertFalse(self.pending())

    def test_image_gains_installed_names(self):
        repo = self.launcher_repo(("paint", "1", "draw"), ("sketch", "1", "edit"),
                                  ("sketch", "2", "edit", "more"), ("zlib", "1"), ("zlib", "2"))
        for name in ("paint", "sketch", "zlib"):
            self.run_pkg("install", name + "=1", repo=repo)
        image = self.root / "usr/share/applications"
        image.mkdir(parents=True)
        for entry in ("draw", "edit", "more"):
            (image / (entry + ".desktop")).write_text(f"ID={entry}\n")
        self.run_pkg("install", "paint", repo=repo)
        refused = self.run_pkg("upgrade", "sketch", repo=repo, ok=False)
        self.assertIn("launcher more.desktop conflicts", refused.stderr)
        (image / "more.desktop").unlink()
        (self.root / "bin").mkdir()
        for name in ("paint", "sketch"):
            (self.root / "bin" / name).write_text("system")
        self.run_pkg("upgrade", repo=repo)
        self.assertEqual(self.state("zlib")[0], "2")
        self.assertEqual(self.state("sketch")[0], "2")
        self.run_pkg("rollback", "sketch")

    def test_upgrade_continues_after_conflict(self):
        repo = self.launcher_repo(("paint", "1"), ("paint", "2", "draw"), ("viewer", "1"), ("viewer", "2"))
        for name in ("paint", "viewer"):
            self.run_pkg("install", name + "=1", repo=repo)
        listing = self.run_pkg("catalog", repo=repo).stdout
        tokens = [line.split("token=")[1].split()[0] for line in listing.splitlines() if "kind=upgrade " in line]
        image = self.root / "usr/share/applications/draw.desktop"
        image.parent.mkdir(parents=True)
        image.touch()
        result = self.run_pkg("apply", "upgrade", *tokens, repo=repo, ok=False)
        self.assertIn("reason=launcher", result.stdout)
        self.assertEqual(self.state("viewer")[0], "2")
        self.run_pkg("rollback", "viewer")
        image.unlink()
        export = self.root / "usr/pkg/bin/paint"
        export.unlink()
        export.write_text("foreign")
        result = self.run_pkg("upgrade", repo=repo, ok=False)
        self.assertIn("not a package export", result.stderr)
        self.assertEqual(self.state("paint")[0], "1")
        self.assertEqual(self.state("viewer")[0], "2")
        self.assertEqual(export.read_text(), "foreign")
        self.assertFalse(self.pending())

    def test_upgrade_batch_flush_failure(self):
        repo = self.launcher_repo(("paint", "1"), ("paint", "2"), ("viewer", "1"), ("viewer", "2"))
        for name in ("paint", "viewer"):
            self.run_pkg("install", name + "=1", repo=repo)
        result = self.run_pkg("upgrade", repo=repo, ok=False, PKG_FAIL_AT="1")
        self.assertIn("durability uncertain", result.stderr)
        self.assertEqual(self.state("viewer")[0], "1")
        self.run_pkg("recover")
        self.run_pkg("upgrade", repo=repo)
        self.assertEqual(self.state("viewer")[0], "2")

    def test_launcher_collisions(self):
        def spec(name, entry):
            text = (f"ID={entry}\nEXEC=/usr/pkg/bin/{name}\nNAME_EN=My app\nNAME_ZH=应用\n"
                    "ICON=editor\nORDER=45\n")
            return {"files": {f"bin/{name}": "run", f"share/applications/{entry}.desktop": text},
                    "exports": [f"bin/{name}"]}

        first = build_repo(self.work / "first", self.secret, 1,
                           {"1": spec("paint", "draw"), "2": spec("paint", "brush")}, "paint")
        second = build_repo(self.work / "second", self.secret, 2, {"1": spec("sketch", "draw")}, "sketch")
        image = self.root / "usr/share/applications/draw.desktop"
        image.parent.mkdir(parents=True)
        image.write_text("ID=draw\n")
        refused = self.run_pkg("install", "paint=1", repo=first, ok=False)
        self.assertIn("launcher draw.desktop conflicts with the system image", refused.stderr)
        self.assertFalse(self.pending())
        image.unlink()
        self.run_pkg("install", "paint=1", repo=first)
        refused = self.run_pkg("install", "sketch", repo=second, ok=False)
        self.assertIn("launcher draw.desktop already belongs to package paint", refused.stderr)
        self.assertFalse(self.pending())
        self.run_pkg("upgrade", "paint", repo=first)
        self.run_pkg("install", "sketch", repo=second)
        refused = self.run_pkg("rollback", "paint", ok=False)
        self.assertIn("launcher draw.desktop already belongs to package sketch", refused.stderr)
        self.assertFalse(self.pending())
        self.run_pkg("remove", "sketch")
        self.run_pkg("rollback", "paint")
        self.run_pkg("verify", "paint")

    def test_desktop_catalog_and_review(self):
        def item(repo, kind):
            listing = self.run_pkg("catalog", repo=repo, PKG_UNPRIVILEGED="1").stdout
            self.assertTrue(listing.endswith("OK_PKG_END state=complete\n"))
            self.assertIn("OK_PKG_ADD command=greet\n", listing)
            line, = [line for line in listing.splitlines() if line.startswith(f"OK_PKG_ITEM kind={kind} ")]
            return dict(field.split("=", 1) for field in line.split()[1:])

        archive = (self.repo1 / "greet-1.0.okpkg").read_bytes()
        _, header, rest = archive.split(b"\n", 2)
        digest = hashlib.sha256(rest[:int(header.split()[1])]).hexdigest()
        labels = self.root / "etc/pkg/licenses"
        labels.parent.mkdir(parents=True)
        labels.write_text(f"{digest} Test License\n")
        first = item(self.repo1, "install")
        self.assertEqual(bytes.fromhex(first["license"]), b"Test License")
        self.assertEqual((int(first["size"]), first["download"]), (len(archive), "0"))
        for repo, reason, env in ((self.repo2, "changed", {}), (self.repo1, "space", {"PKG_BLOCKS": "1"})):
            result = self.run_pkg("apply", "install", first["token"], repo=repo, ok=False, **env)
            self.assertIn("reason=" + reason, result.stdout)
        self.run_pkg("apply", "install", first["token"], repo=self.repo1)
        self.assertEqual(item(self.repo2, "installed")["license"], first["license"])
        update = item(self.repo2, "upgrade")
        self.assertEqual((update["version"], update["license"]), ("2.0", "-"))
        cmd = [self.pkg, "-R", self.root, "-K", self.keys, "-r", self.repo2, "--records", "apply", "upgrade", update["token"]]
        stopped = subprocess.run(cmd, input=b"q\n", capture_output=True)
        self.assertIn(b"reason=cancel", stopped.stdout)
        self.assertEqual(self.greet(), "1.0")
        result = self.run_pkg("apply", "upgrade", update["token"], repo=self.repo2)
        self.assertIn("phase=commit", result.stdout)
        self.assertIn("reason=newer", self.run_pkg("apply", "upgrade", update["token"], repo=self.repo2,
                                                   ok=False).stdout)
        self.assertIn("reason=changed", self.run_pkg("apply", "remove", "greet=1.0", ok=False).stdout)
        self.assertEqual(self.greet(), "2.0")
        bad = self.work / "bad"
        bad.mkdir()
        (bad / "INDEX").write_bytes(b"bad")
        self.assertIn("reason=signature", self.run_pkg("catalog", repo=bad).stdout)
        self.run_pkg("apply", "remove", item(bad, "installed")["token"])
        self.assertIsNone(self.state()[0])

    def test_desktop_update_batch(self):
        repo = self.work / "batch"
        repo.mkdir()
        for name in ("edit", "viewer", "tools"):
            for version in ("1", "2"):
                tree = make_tree(self.work / (name + version), {"bin/" + name: version, "share/licenses/NOTICE": "text"})
                blob = okpkg.pack(name, version, ARCH, "store", tree, ["bin/" + name], "Tool = " + name)
                (repo / okpkg.package_filename(name, version)).write_bytes(blob)
        okpkg.write_index(repo, ARCH, 1, self.secret)
        for name in ("edit", "viewer"):
            self.run_pkg("install", name + "=1", repo=repo)
        catalog = self.run_pkg("catalog", repo=repo).stdout
        self.assertIn("summary=" + b"Tool = edit".hex(), catalog)
        self.assertIn("OK_PKG_ADD notice=share/licenses/NOTICE", catalog)
        tokens = [line.split("token=")[1].split()[0] for line in catalog.splitlines() if "kind=upgrade " in line]
        self.assertEqual(len(tokens), 2)
        self.run_pkg("install", "tools=1", repo=repo)
        changed = self.run_pkg("apply", "upgrade", *tokens, repo=repo)
        self.assertEqual(changed.stdout.count("OK_PKG op=upgrade "), 2)
        self.assertEqual([self.state(name)[0] for name in ("edit", "viewer", "tools")], ["2", "2", "1"])

    def test_desktop_download(self):
        peer = self.work / "peer"
        peer.mkdir()
        for path in self.repo1.iterdir():
            (peer / path.name).write_bytes(response(path.read_bytes()))
        self.run_pkg("update", repo=URL, HTTP_PEER=str(peer))
        listing = self.run_pkg("catalog").stdout
        self.assertIn("OK_PKG_SOURCE download=33280 space=66560", listing)
        refreshed = self.run_pkg("apply", "update", "index", HTTP_PEER=str(peer))
        self.assertIn("OK_PKG op=update serial=1", refreshed.stdout)
        self.assertIn(f"download={(self.repo1 / 'greet-1.0.okpkg').stat().st_size}", listing)
        token = listing.split("token=")[1].split()[0]
        failed = self.run_pkg("apply", "install", token, HTTP_PEER=str(peer), HTTP_DELAY="60", ok=False)
        self.assertIn("reason=network", failed.stdout)
        self.run_pkg("apply", "install", token, HTTP_PEER=str(peer))
        self.run_pkg("apply", "remove", "greet=1.0")
        cached = self.run_pkg("catalog", PKG_UNPRIVILEGED="1").stdout
        self.assertIn("download=0", cached)
        self.assertIn("OK_PKG_ADD command=greet", cached)
        archive = self.root / "var/pkg/cache/1/greet-1.0.okpkg"
        archive.chmod(0o600)
        self.run_pkg("catalog")
        self.assertEqual(archive.stat().st_mode & 0o777, 0o600)
        for env in ({}, {"PKG_NO_BLOCKS": archive.name}):
            archive.chmod(0o600)
            self.run_pkg("update", HTTP_PEER=str(peer), **env)
            self.assertEqual(archive.stat().st_mode & 0o777, 0o644)
            self.assertIn("download=0", self.run_pkg("catalog", PKG_UNPRIVILEGED="1").stdout)
        archive.chmod(0o600)
        self.run_pkg("install", "greet")
        self.assertEqual(archive.stat().st_mode & 0o777, 0o644)
        self.run_pkg("remove", "greet")
        good = archive.read_bytes()
        archive.chmod(0o600)
        archive.write_bytes(b"x" * len(good))
        self.run_pkg("update", HTTP_PEER=str(peer))
        self.assertEqual(archive.stat().st_mode & 0o777, 0o600)
        archive.write_bytes(good)
        newer = build_repo(self.work / "newer", self.secret, 2, {"1.0": GREET["1.0"]})
        for path in newer.iterdir():
            (peer / path.name).write_bytes(response(path.read_bytes()))
        self.run_pkg("update", HTTP_PEER=str(peer))
        cached = self.run_pkg("catalog", PKG_UNPRIVILEGED="1").stdout
        self.assertIn("download=0", cached)
        self.assertIn("OK_PKG_ADD command=greet", cached)
        (self.root / "var/pkg/cache/2/greet-1.0.okpkg").unlink()
        refused = self.run_pkg("apply", "install", cached.split("token=")[1].split()[0], HTTP_PEER=str(peer), ok=False)
        self.assertIn("reason=changed", refused.stdout)

    def test_install_upgrade_rollback_remove(self):
        self.assertIn("version=1.0 from=- serial=1", self.run_pkg("install", "greet", repo=self.repo1).stdout)
        self.assertEqual(self.greet(), "1.0")
        self.assertEqual(self.state(), ("1.0", None, ["greet"], ["1.0"]))
        self.assert_consistent()
        self.assertIn("state=unchanged", self.run_pkg("install", "greet", repo=self.repo1).stdout)
        self.assertIn("version=2.0 from=1.0 serial=2", self.run_pkg("upgrade", repo=self.repo2).stdout)
        self.assertEqual(self.state(), ("2.0", "1.0", ["greet", "greet-extra"], ["1.0", "2.0"]))
        self.assertEqual((self.root / "usr/pkg/bin/greet-extra").read_text().split()[-1], "2.0")
        self.assert_consistent()
        self.assertIn("state=current", self.run_pkg("upgrade", repo=self.repo2).stdout)
        self.assertIn("version=1.0 from=2.0", self.run_pkg("rollback", "greet").stdout)
        self.assertEqual(self.state(), ("1.0", "2.0", ["greet"], ["1.0", "2.0"]))
        self.assert_consistent()
        self.assertIn("version=2.0 from=1.0", self.run_pkg("rollback", "greet").stdout)
        self.assert_consistent()
        # Upgrading past two versions keeps only cur and prev unpacked.
        self.run_pkg("upgrade", repo=self.repo3)
        self.assertEqual(self.state(), ("3.0", "2.0", ["greet"], ["2.0", "3.0"]))
        self.assert_consistent()
        listing = self.run_pkg("list").stdout
        self.assertIn("OK_PKG_LIST name=greet version=3.0 previous=2.0 layout=store", listing)
        self.assertEqual(self.run_pkg("list", records=False).stdout, "greet 3.0 (previous version 2.0)\n")
        self.assertIn("previous 2.0", self.run_pkg("info", "greet").stdout)
        self.assertIn("op=remove name=greet version=3.0", self.run_pkg("remove", "greet").stdout)
        self.assertEqual(self.state(), (None, None, [], []))
        self.assertEqual((self.root / "var/pkg/serial").read_text(), "3\n")

    def test_refusals(self):
        def refused(*args, repo=None, keys=None, message=""):
            result = self.run_pkg(*args, repo=repo, ok=False, keys=keys)
            self.assertIn(message, result.stderr)
        bad_sig = self.work / "badsig"
        shutil.copytree(self.repo2, bad_sig)
        (bad_sig / "INDEX").write_text((bad_sig / "INDEX").read_text().replace("serial 2", "serial 9"))
        refused("install", "greet", repo=bad_sig, message="index signature does not verify")
        bad_hash = self.work / "badhash"
        shutil.copytree(self.repo2, bad_hash)
        blob = bytearray((bad_hash / "greet-2.0.okpkg").read_bytes())
        blob[-1] ^= 1
        (bad_hash / "greet-2.0.okpkg").write_bytes(bytes(blob))
        refused("install", "greet=2.0", repo=bad_hash, message="differs from the signed index")
        other = self.work / "otherkeys"
        other.mkdir()
        refused("install", "greet", repo=self.repo1, keys=other, message="untrusted key")
        wrong_arch = build_repo(self.work / "arch", self.secret, 1, {"1.0": GREET["1.0"]}, arch="arm32")
        refused("install", "greet", repo=wrong_arch, message="index is for arm32")
        refused("install", "missing", repo=self.repo1, message="is not in the repository")
        self.run_pkg("install", "greet=1.0", repo=self.repo2)
        refused("upgrade", repo=self.repo1, message="older than the accepted serial 2")
        self.run_pkg("upgrade", repo=self.repo2)
        refused("install", "greet=1.0", repo=self.repo2, message="use rollback")
        self.run_pkg("rollback", "greet")
        self.run_pkg("remove", "greet")
        refused("rollback", "greet", message="is not installed")
        self.run_pkg("install", "greet=1.0", repo=self.repo2)
        refused("rollback", "greet", message="no previous version")
        # An export name taken by a foreign file or another package.
        (self.root / "usr/pkg/bin/greet-extra").write_text("foreign")
        refused("upgrade", repo=self.repo2, message="is not a package export")
        self.assertEqual(self.state()[0], "1.0")
        self.assert_consistent_after_foreign()
        squatter = build_repo(self.work / "squat", self.secret, 3, {"1.0": GREET["1.0"]}, name="other")
        refused("install", "other", repo=squatter, message="is exported by greet")

    def assert_consistent_after_foreign(self):
        self.assertFalse(self.pending())
        self.assertIn("result=ok", self.run_pkg("verify").stdout)

    def test_fault_at_every_step_recovers(self):
        """A fault before the commit point (the rename of cur) is undone by
        recover, one after it is completed; the operation then repeats."""
        operations = {
            "install": ([], ("install", "greet"), self.repo1, (None, None), ("1.0", None)),
            "upgrade": ([(("install", "greet=1.0"), self.repo1)], ("upgrade",), self.repo2,
                        ("1.0", None), ("2.0", "1.0")),
            "rollback": ([(("install", "greet=1.0"), self.repo1), (("upgrade",), self.repo2)],
                         ("rollback", "greet"), None, ("2.0", "1.0"), ("1.0", "2.0")),
        }
        for label, (setup, args, repo, before, after) in operations.items():
            for step in ("staging", "extracted", "journal", "exports", "prev", "flip", "cleanup"):
                if label == "rollback" and step in ("staging", "extracted"):
                    continue  # rollback unpacks nothing
                with self.subTest(operation=label, step=step):
                    shutil.rmtree(self.root)
                    self.root.mkdir()
                    for setup_args, setup_repo in setup:
                        self.run_pkg(*setup_args, repo=setup_repo)
                    self.assertEqual(self.state()[:2], before)
                    result = self.run_pkg("--fault", step, *args, repo=repo, ok=False)
                    self.assertIn(f"OK_PKG_FAULT step={step}", result.stdout)
                    self.assertTrue((self.root / "var/pkg/txn").exists())
                    recovered = self.run_pkg("recover").stdout
                    committed = step in ("flip", "cleanup")
                    expected = "action=forward" if committed else "action=back"
                    self.assertIn(expected, recovered)
                    self.assertEqual(self.state()[:2], after if committed else before)
                    self.assert_consistent()
                    if not committed:
                        self.run_pkg(*args, repo=repo)
                    self.assertEqual(self.state()[:2], after)
                    self.assert_consistent()

    def test_installer_from_recovery_tree(self):
        """What the recovery image does, on the host: bootstrap the base
        system package from the recovery repository, then a store package."""
        import recovery_repo
        secret = bytes(range(2, 34))
        build, pin = fake_packages_build(self.work / "fake", secret)
        rescue = make_tree(self.work / "rescue", {"init": "init", "bin/oksh": "sh", "etc/accounts.db": "x"})
        (rescue / "etc/accounts.db").chmod(0o600)
        (rescue / "tmp").mkdir()
        (rescue / "tmp").chmod(0o1777)
        tree = self.work / "recovery"
        recovery_repo.stage(ARCH, build, pin, rescue, tree, mode="debug")
        keys = tree / "etc/pkg/keys"
        self.assertIn("OK_PKG op=bootstrap name=base version=0.1.0",
                      self.run_pkg("bootstrap", repo=tree / "srv/recovery", keys=keys).stdout)
        self.assertIn("version=2.0 from=- serial=1",
                      self.run_pkg("install", "greet", repo=tree / "srv/recovery", keys=keys).stdout)
        self.assertEqual((self.root / "init").read_text(), "init")
        self.assertEqual((self.root / "tmp").stat().st_mode & 0o7777, 0o1777)
        self.assertEqual((self.root / "etc/accounts.db").stat().st_mode & 0o777, 0o600)
        self.assertEqual((self.root / "bin/pkg").read_bytes(), (build / "stage/bin/pkg").read_bytes())
        self.assertTrue((self.root / f"etc/pkg/keys/{okpkg.key_id(okpkg.public_key(secret))}.pub").is_file())
        self.assertFalse((self.root / "srv").exists())
        listing = self.run_pkg("list").stdout
        self.assertIn("name=base version=0.1.0 previous=- layout=system", listing)
        self.assertIn("name=greet version=2.0 previous=- layout=store", listing)
        self.assertIn("result=ok", self.run_pkg("verify").stdout)

    def test_bootstrap_refuses_existing_entries_before_writing(self):
        from package_cuts import image, restore
        tree = make_tree(self.work / "base", {"bin/tool": "tool", "init": "init"})
        (tree / "tmp").mkdir()
        (tree / "tmp").chmod(0o1777)
        repo = self.work / "system"
        repo.mkdir()
        (repo / "base-1.okpkg").write_bytes(okpkg.pack("base", "1", ARCH, "system", tree, []))
        okpkg.write_index(repo, ARCH, 1, self.secret)
        for entry in ("unrelated", "init", "tmp", "link", "nonempty", "mode", "read"):
            restore(self.root, ())
            lost = self.root / "lost+found"
            if entry == "link":
                lost.symlink_to(tree)
            elif entry == "nonempty":
                lost.mkdir(mode=0o700)
                (lost / "saved").touch()
            elif entry == "mode":
                lost.mkdir()
                lost.chmod(0o755)
            elif entry == "tmp":
                (self.root / "tmp").mkdir(mode=0o755)
            elif entry != "read":
                (self.root / entry).touch()
            before = image(self.root)
            faults = {"PKG_READ_ERROR": "1"} if entry == "read" else {}
            self.run_pkg("bootstrap", repo=repo, ok=False, **faults)
            self.assertEqual(image(self.root), before)

    def test_bootstrap_lays_down_system_packages(self):
        tree = {"init": "init", "bin/sh": "shell", "etc/os-release": "NAME=test\n"}
        system = build_repo(self.work / "system", self.secret, 4,
                            {"0.1.0": {"files": tree, "layout": "system"}}, name="base")
        greet = system / "greet-1.0.okpkg"
        shutil.copyfile(self.repo1 / "greet-1.0.okpkg", greet)
        okpkg.write_index(system, ARCH, 4, self.secret)
        self.run_pkg("install", "greet", repo=system, ok=True)  # store packages still install normally
        shutil.rmtree(self.root)
        self.root.mkdir()
        (self.root / "lost+found").mkdir(mode=0o700)
        output = self.run_pkg("bootstrap", repo=system).stdout
        self.assertIn("OK_PKG op=bootstrap name=base version=0.1.0", output)
        self.assertEqual((self.root / "etc/os-release").read_text(), "NAME=test\n")
        self.assertIn("OK_PKG_LIST name=base version=0.1.0 previous=- layout=system", self.run_pkg("list").stdout)
        self.assertEqual((self.root / "var/pkg/serial").read_text(), "4\n")
        self.run_pkg("bootstrap", repo=system, ok=False)
        self.run_pkg("install", "greet", repo=system)
        self.assertEqual(self.greet(), "1.0")
        fresh = self.work / "fresh"
        fresh.mkdir()
        (fresh / "init").write_text("existing")
        result = subprocess.run([str(self.pkg), "-R", str(fresh), "-K", str(self.keys), "-r", str(system),
                                 "bootstrap"], capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("fresh root", result.stderr)
        self.assertEqual(list(fresh.iterdir()), [fresh / "init"])
        self.assertEqual((fresh / "init").read_text(), "existing")


def fake_packages_build(base: Path, secret: bytes) -> tuple[Path, str]:
    """A tools/build_packages.py output with a stand-in pkg (an ELF header
    marked Linux): enough for admit() and the recovery tree, never executed."""
    import json
    import build_packages
    build = base / "packages"
    (build / "stage/bin").mkdir(parents=True)
    (build / "stage/etc/pkg/keys").mkdir(parents=True)
    (build / "packages").mkdir()
    (build / "key").mkdir()
    (build / "key/signing.key").write_text(secret.hex() + "\n")
    public = okpkg.public_key(secret)
    from musl_source import inspect_elf
    (build / "stage/bin/pkg").write_bytes(minimal_exec())
    (build / f"stage/etc/pkg/keys/{okpkg.key_id(public)}.pub").write_text(public.hex() + "\n")
    packages = {}
    for version, spec in GREET.items():
        tree = make_tree(base / f"greet-{version}", spec["files"], spec.get("links"))
        path = build / "packages" / okpkg.package_filename("greet", version)
        path.write_bytes(okpkg.pack("greet", version, ARCH, "store", tree, spec["exports"]))
        packages[f"greet-{version}"] = {"sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
                                        "exports": spec["exports"]}
    files = {p.relative_to(build).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
             for p in (build / "stage").rglob("*") if p.is_file()}
    manifest = {**build_packages.build_inputs(), "schema_version": 1, "name": "packages", "architecture": ARCH, "mode": "debug",
                "elf": {"pkg": inspect_elf(build / "stage/bin/pkg", ARCH)},
                "status": "built-not-executed", "personality": {"elf_osabi": 3, "name": "linux"},
                "key": {"id": okpkg.key_id(public), "public": public.hex(), "source": "generated"},
                "repositories": [], "packages": packages, "files": files}
    (build / "manifest.json").write_text(json.dumps(manifest))
    return build, hashlib.sha256((build / "manifest.json").read_bytes()).hexdigest()


def minimal_exec(osabi: int = 3, arch: str = ARCH) -> bytes:
    """Profile-specific ET_EXEC header with one PT_LOAD, never executed."""
    import struct
    machine = {"i386": 3, "x86_64": 62, "aarch64": 183, "arm32": 40, "rv64": 243,
               "rv32": 243, "loongarch64": 258, "mips": 8, "mips64": 8, "ppc": 20}[arch]
    wide = arch in ("x86_64", "aarch64", "rv64", "loongarch64", "mips64")
    big = arch in ("mips", "mips64", "ppc")
    endian = ">" if big else "<"
    header = b"\x7fELF" + bytes((2 if wide else 1, 2 if big else 1, 1, osabi, int(arch in ("mips", "mips64")))) + bytes(7)
    if wide:
        header += struct.pack(endian + "HHIQQQIHHHHHH", 2, machine, 1, 0x400000, 64, 0, 0, 64, 56, 1, 64, 0, 0)
        return header + struct.pack(endian + "IIQQQQQQ", 1, 5, 0, 0x400000, 0x400000, 120, 120, 0x1000)
    header += struct.pack(endian + "HHIIIIIHHHHHH", 2, machine, 1, 0x400000, 52, 0, 0, 52, 32, 1, 40, 0, 0)
    return header + struct.pack(endian + "IIIIIIII", 1, 0, 0x400000, 0x400000, 84, 84, 5, 0x1000)


def fake_e2fsprogs_build(base: Path) -> tuple[Path, str]:
    """A tools/ports.py configure build of ports/e2fsprogs with stand-in programs."""
    import json
    sys.path.insert(0, str(ROOT / "tools"))
    import ports
    from musl_source import inspect_elf
    port = ports.load()["e2fsprogs"]
    build = base / "e2fsprogs"
    (build / "stage/bin").mkdir(parents=True)
    (build / "stage/share/licenses/e2fsprogs").mkdir(parents=True)
    (build / "stage/share/licenses/e2fsprogs/NOTICE").write_text("notice\n")
    elf = {}
    for program in sorted(port["build"]["programs"]):
        (build / "stage/bin" / program).write_bytes(minimal_exec())
        elf[program] = inspect_elf(build / "stage/bin" / program, ARCH)
    files = {p.relative_to(build).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
             for p in (build / "stage").rglob("*") if p.is_file()}
    manifest = {**ports.configure_inputs(port), "schema_version": 1, "name": "e2fsprogs", "version": port["version"], "archive_sha256": port["sha256"],
                "architecture": ARCH, "mode": "debug", "status": "built-not-executed", "executed": False,
                "programs": sorted(port["build"]["programs"]), "elf": elf, "files": files}
    (build / "manifest.json").write_text(json.dumps(manifest))
    return build, hashlib.sha256((build / "manifest.json").read_bytes()).hexdigest()


class RecoveryTree(unittest.TestCase):
    """tools/recovery_repo.py and tools/build_packages.admit on a stand-in build."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="okpkg-recovery-")
        self.base = Path(self.temp.name)
        self.secret = bytes(range(1, 33))
        self.build, self.pin = fake_packages_build(self.base, self.secret)
        self.rescue = make_tree(self.base / "rescue", {"init": "init", "bin/oksh": "sh", "etc/os-release": "ID=x\n"})
        (self.rescue / "init").chmod(0o755)
        for name, mode in (("tmp", 0o1777), ("root", 0o700), ("run", 0o755)):
            (self.rescue / name).mkdir()
            (self.rescue / name).chmod(mode)

    def tearDown(self):
        self.temp.cleanup()

    def test_admit_checks_pin_and_inventory(self):
        import build_packages
        build_packages.admit(self.build, self.pin, ARCH)
        with self.assertRaisesRegex(ValueError, "pinned"):
            build_packages.admit(self.build, "0" * 64, ARCH)
        with self.assertRaisesRegex(ValueError, "profile"):
            build_packages.admit(self.build, self.pin, "arm32")
        link = self.build / "stage/link"
        link.symlink_to("etc")
        with self.assertRaisesRegex(ValueError, "symlink"):
            build_packages.admit(self.build, self.pin, ARCH)
        link.unlink()
        (self.build / "stage/extra").write_text("x")
        with self.assertRaisesRegex(ValueError, "inventory"):
            build_packages.admit(self.build, self.pin, ARCH)

    def test_recovery_tree_and_repository(self):
        import recovery_repo
        out = self.base / "recovery"
        result = recovery_repo.stage(ARCH, self.build, self.pin, self.rescue, out, mode="debug")
        self.assertGreater(result["base_bytes"], 0)
        for relative in ("init", "bin/oksh", "bin/pkg", f"etc/pkg/keys/{okpkg.key_id(okpkg.public_key(self.secret))}.pub"):
            self.assertTrue((out / relative).is_file(), relative)
        self.assertTrue((out / "target").is_dir())
        self.assertEqual((out / "tmp").stat().st_mode & 0o7777, 0o1777)
        rows = okpkg.verify_repo(out / "srv/recovery", okpkg.public_key(self.secret))
        self.assertEqual(sorted((r["name"], r["version"], r["layout"]) for r in rows),
                         [("base", "0.1.0", "system"), ("greet", "1.0", "store"), ("greet", "2.0", "store")])
        base = okpkg.parse((out / "srv/recovery/base-0.1.0.okpkg").read_bytes())
        paths = {e["path"]: e for e in base["entries"]}
        self.assertEqual(paths["tmp"]["mode"], 0o1777)
        self.assertEqual(paths["root"]["mode"], 0o700)
        self.assertIn("bin/pkg", paths)
        self.assertNotIn("srv", paths)
        self.assertNotIn("target", paths)
        # The archive packer accepts the tree (regular files and directories).
        import mkarchive
        mkarchive.pack(out)

    def test_recovery_tree_with_guest_e2fsprogs(self):
        import ports
        import recovery_repo
        e2fs, e2fs_pin = fake_e2fsprogs_build(self.base)
        self.assertEqual(ports.admit_programs(e2fs, e2fs_pin, ARCH, "e2fsprogs")["programs"], ["e2fsck", "mke2fs"])
        out = self.base / "recovery"
        recovery_repo.stage(ARCH, self.build, self.pin, self.rescue, out, e2fs, e2fs_pin, mode="debug")
        for relative in ("bin/mke2fs", "bin/e2fsck", "share/licenses/e2fsprogs/NOTICE"):
            self.assertTrue((out / relative).is_file(), relative)
        self.assertTrue((out / "disk").is_dir())
        base = okpkg.parse((out / "srv/recovery/base-0.1.0.okpkg").read_bytes())
        self.assertNotIn("bin/mke2fs", {e["path"] for e in base["entries"]})
        with self.assertRaisesRegex(ValueError, "together"):
            recovery_repo.stage(ARCH, self.build, self.pin, self.rescue, self.base / "r2", e2fs, None, mode="debug")
        (e2fs / "stage/bin/mke2fs").write_bytes(minimal_exec(osabi=0))
        with self.assertRaisesRegex(ValueError, "mismatch"):
            ports.admit_programs(e2fs, e2fs_pin, ARCH, "e2fsprogs")

    def test_recovery_uses_package_extension(self):
        from unittest.mock import patch
        import recovery_repo
        with patch.object(okpkg, "EXTENSION", ".pkg"):
            build, pin = fake_packages_build(self.base / "other", self.secret)
            out = self.base / "recovery"
            # Only exercise staging. The compiled index parser requires the real suffix.
            with patch.object(okpkg, "write_index", return_value={"index_sha256": "", "key_id": ""}), \
                    patch.object(okpkg, "verify_repo"):
                recovery_repo.stage(ARCH, build, pin, self.rescue, out, mode="debug")
            self.assertEqual({p.name for p in (out / "srv/recovery").glob("*.pkg")},
                             {"base-0.1.0.pkg", *(f"greet-{v}.pkg" for v in GREET)})

    def test_live_programs_carry_no_debug_information(self):
        import recovery_repo
        source = self.base / "probe.c"
        source.write_text("int main(void) { return 0; }\n")
        subprocess.run(["gcc", "-g", source, "-o", self.base / "probe"], check=True)
        tree = self.base / "live"
        (tree / "bin").mkdir(parents=True)
        shutil.copy(self.base / "probe", tree / "bin/probe")
        (tree / "bin/probe").chmod(0o4755)
        (tree / "bin/script").write_text("echo\n")
        recovery_repo.strip_programs(tree, Path(shutil.which("objcopy")))
        self.assertIn(b".debug_info", (self.base / "probe").read_bytes())
        self.assertNotIn(b".debug_info", (tree / "bin/probe").read_bytes())
        self.assertEqual((tree / "bin/probe").stat().st_mode & 0o7777, 0o4755)
        self.assertEqual((tree / "bin/script").read_text(), "echo\n")

    def test_mode_and_configure_inputs(self):
        import json
        import ports
        import recovery_repo
        with self.assertRaisesRegex(ValueError, "profile"):
            recovery_repo.stage(ARCH, self.build, self.pin, self.rescue, self.base / "r", mode="release")
        build, pin = fake_e2fsprogs_build(self.base)
        with self.assertRaisesRegex(ValueError, "profile"):
            recovery_repo.add_e2fsprogs(self.rescue, build, pin, ARCH, "release")
        extra = build / "stage/extra"
        extra.touch()
        with self.assertRaisesRegex(ValueError, "inventory"):
            ports.admit_programs(build, pin, ARCH, "e2fsprogs", "debug")
        extra.unlink()
        path = build / "manifest.json"
        manifest = json.loads(path.read_text())
        for key in ("patches", "shims", "driver_sha256", "descriptor_sha256", "linker_script_sha256"):
            path.write_text(json.dumps({**manifest, key: "stale"}))
            with self.assertRaisesRegex(ValueError, key):
                ports.admit_programs(build, hashlib.sha256(path.read_bytes()).hexdigest(), ARCH, "e2fsprogs", "debug")

    def test_unsigned_snapshot_and_public_only_builder(self):
        import build_packages
        from unittest.mock import patch
        from test_package_seed import approved_keys, producer
        import json
        approved_keys(self, self.base, self.secret)
        repo = self.build / "packages"
        catalogue = self.base / "catalogue.json"
        catalogue.write_text(json.dumps({"packages": {p.name: producer(p)
                                                       for p in repo.glob("*.okpkg")}}))
        okpkg.unsigned_index(repo, ARCH, 1)
        self.assertFalse((repo / "INDEX.sig").exists())
        key = self.build / "key/signing.key"
        with self.assertRaisesRegex(ValueError, "outside"):
            okpkg.sign_index(repo, repo / "secret", catalogue)
        okpkg.sign_index(repo, key, catalogue)
        self.assertEqual(len(okpkg.verify_repo(repo, okpkg.public_key(self.secret))), 2)
        out = self.base / "product"
        directory = out / "stage/etc/pkg/keys"
        directory.mkdir(parents=True)
        public = self.base / "public"
        public.write_text(okpkg.public_text(okpkg.public_key(self.secret)))
        other = self.base / "rotation"
        other.write_text(okpkg.public_text(okpkg.public_key(bytes(32))))
        with patch.object(okpkg, "read_secret", side_effect=AssertionError):
            trust, secret = build_packages.trust(out, public, other)
            build_packages.stage_keys(out, trust["trusted"])
        self.assertIsNone(secret)
        self.assertEqual(len(trust["trusted"]), 2)
        self.assertEqual(len(list(directory.glob("*.pub"))), 2)
        self.assertFalse((out / "key").exists())

    def test_signing_key_must_match(self):
        import recovery_repo
        (self.build / "key/signing.key").write_text(bytes(32).hex() + "\n")
        with self.assertRaisesRegex(ValueError, "signing key"):
            recovery_repo.stage(ARCH, self.build, self.pin, self.rescue, self.base / "recovery", mode="debug")


if __name__ == "__main__":
    unittest.main()
