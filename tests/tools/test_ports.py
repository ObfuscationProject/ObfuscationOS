import hashlib
import io
import json
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import ports  # noqa: E402


def archive(directory: Path, members: dict, *, top="demo-1") -> Path:
    path = directory / f"{top}.tar.gz"
    with tarfile.open(path, "w:gz") as stream:
        for name, data in members.items():
            info = tarfile.TarInfo(name)
            if data is None:
                info.type = tarfile.DIRTYPE
                stream.addfile(info)
            elif isinstance(data, str):
                info.type, info.linkname = tarfile.SYMTYPE, data
                stream.addfile(info)
            else:
                info.size = len(data)
                stream.addfile(info, io.BytesIO(data))
    return path


class PortsFrameworkTests(unittest.TestCase):
    def test_repository_descriptors_validate(self):
        loaded = ports.load()
        self.assertEqual(sorted(loaded), [
            "busybox", "cacert", "curl", "doctest", "e2fsprogs", "freetype", "git", "glibc", "harfbuzz", "htop", "jieba",
            "less", "libevent", "libstdcxx", "libuv", "libxkbcommon", "lua", "lua-compat-5.3", "lua51", "luv", "make",
            "mbedtls", "musl", "nano", "ncurses", "neovim", "noto-sans", "noto-sans-mono-cjk", "openssl", "pace",
            "pixman", "python", "sqlite", "tcc", "tmux", "tomlplusplus", "tree", "tree-sitter", "tree-sitter-c",
            "tree-sitter-diff", "tree-sitter-lua", "tree-sitter-markdown", "tree-sitter-query", "tree-sitter-vim",
            "tree-sitter-vimdoc", "unihan", "utf8proc", "vim", "wayland", "wayland-protocols", "xkeyboard-config",
            "zlib"])
        self.assertEqual(ports.validate(loaded), [])
        self.assertEqual(ports.order(loaded, ["vim"]), ["musl", "ncurses", "vim"])
        self.assertEqual(ports.order(loaded, ["busybox"]), ["musl", "busybox"])
        self.assertEqual(ports.order(loaded, ["e2fsprogs"]), ["musl", "e2fsprogs"])
        self.assertEqual(ports.order(loaded, ["wayland", "pixman"]), ["musl", "wayland", "pixman"])
        self.assertEqual(ports.order(loaded, ["harfbuzz", "noto-sans"]), ["musl", "harfbuzz", "noto-sans"])

    def test_system_vim_source(self):
        vim = ports.load()["vim"]
        self.assertEqual(vim["url"], "https://github.com/vim/vim/archive/refs/tags/v9.2.1617.tar.gz")
        self.assertEqual(vim["archive"], "vim-9.2.1617.tar.gz")
        self.assertEqual(vim["sha256"], "71f506d3685afd81a5a91438d5779e9ae1925655e274ffe5516d00a65e13daab")

    def test_e2fsprogs_descriptor_is_the_ledger_pin_and_planned(self):
        import json
        e2fsprogs = ports.load()["e2fsprogs"]
        ledger = json.loads((ports.ROOT / "docs/plans/contracts/ledger.json").read_text())
        reference = next(r for r in ledger["references"] if r["id"] == "e2fsprogs-secondary")
        self.assertEqual((e2fsprogs["version"], e2fsprogs["sha256"]),
                         (reference["version"], reference["archive_sha256"]))
        self.assertEqual((e2fsprogs["state"], e2fsprogs["profiles"]), ("planned", []))

    def test_musl_descriptor_is_the_ledger_pin(self):
        from musl_source import source_pin
        musl = ports.load()["musl"]
        self.assertEqual(musl["sha256"], source_pin()["archive_sha256"])
        self.assertEqual(musl["version"], source_pin()["version"])

    def test_busybox_patches_are_gpl2_and_listed(self):
        patches = ports.load()["busybox"]["build"]["patches"]
        self.assertEqual(sorted(p.relative_to(ROOT / "ports/busybox").as_posix()
                                for p in (ROOT / "ports/busybox/patches").glob("*.patch")), sorted(patches))
        for patch in patches:
            self.assertTrue((ROOT / "ports/busybox" / patch).read_text().startswith("SPDX-License-Identifier: GPL-2.0-only\n"))

    def test_busybox_fragment_leaves_the_images_own_programs_alone(self):
        requested = ports.config_lines((ROOT / "ports/busybox/busybox.config").read_text())
        names = {line.split("=", 1)[0] for line in requested}
        self.assertIn("CONFIG_ASH", names)
        self.assertIn("CONFIG_STATIC", names)
        # Decision 0001 keeps sync on okcrt; the image has its own passwd, login, getty, mount, ip and logger.
        for held in ("SYNC", "PASSWD", "LOGIN", "GETTY", "MOUNT", "IP", "LOGGER"):
            self.assertNotIn("CONFIG_" + held, names)
        # The kernel routes link, symlink, uname, sysinfo, fchownat and utimensat, and has /proc.
        for routed in ("LN", "UNAME", "UPTIME", "CHOWN", "CHGRP", "HOSTNAME", "TOUCH", "PS", "TOP", "FREE", "PIDOF", "KILL",
                       "DF", "MKFIFO", "KILLALL", "NC", "LSOF"):
            self.assertIn("CONFIG_" + routed, names)

    def test_busybox_leaves_the_commands_of_store_packages_alone(self):
        # pkg refuses a package whose command the system already has.
        import image_inputs
        requested = ports.config_lines((ROOT / "ports/busybox/busybox.config").read_text())
        applets = {line.split("=", 1)[0].removeprefix("CONFIG_").lower() for line in requested if line.endswith("=y")}
        exports = image_inputs.store_exports()
        self.assertFalse(applets & exports)
        reviewed = image_inputs.APPLETS.read_text().splitlines()
        self.assertEqual(reviewed, sorted(set(reviewed)))
        self.assertFalse({"busybox", *reviewed} & exports)
        self.assertTrue({"sqlite3", "nvim", "https-fetch", "luac", "python3", "pace-get"} <= exports)

    def test_busybox_interactive_tools(self):
        port = ports.load()["busybox"]
        self.assertEqual(set(port["profiles"]), ports.PROFILES)
        fragment = ROOT / "ports/busybox" / port["build"]["config"]
        requested = ports.config_lines(fragment.read_text())
        self.assertIn("CONFIG_FEATURE_EDITING_HISTORY=128", requested)
        self.assertIn("CONFIG_LAST_SUPPORTED_WCHAR=0", requested)
        for symbol in ("STTY", "CLEAR", "RESET", "MORE", "WATCH", "BC", "DC", "BZIP2", "ASH_JOB_CONTROL", "FEATURE_EDITING", "FEATURE_EDITING_SAVEHISTORY",
                       "FEATURE_EDITING_WINCH", "FEATURE_EDITING_FANCY_PROMPT", "FEATURE_TAB_COMPLETION",
                       "UNICODE_SUPPORT", "UNICODE_USING_LOCALE", "UNICODE_WIDE_WCHARS",
                       "UNICODE_COMBINING_WCHARS", "VI", "FEATURE_VI_8BIT", "FEATURE_VI_UNDO"):
            self.assertIn(f"CONFIG_{symbol}=y", requested)

    def test_cli_validate(self):
        result = subprocess.run([sys.executable, "-B", str(ROOT / "tools/ports.py"), "validate"],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_rejections(self):
        base = {"name": "x", "version": "1", "archive": "x.tar", "sha256": "", "license": "MIT",
                "depends": [], "profiles": [], "state": "planned", "build": {"system": "make"}}
        self.assertEqual(ports.validate({"x": dict(base)}), [])
        self.assertTrue(ports.validate({"x": dict(base, state="builds")}))          # no hash
        self.assertTrue(ports.validate({"x": dict(base, sha256="ab")}))             # bad hash
        self.assertTrue(ports.validate({"x": dict(base, license="review", state="builds", sha256="0" * 64)}))
        self.assertTrue(ports.validate({"x": dict(base, depends=["nope"])}))
        self.assertTrue(ports.validate({"x": dict(base, profiles=["sparc"])}))
        self.assertTrue(ports.validate({"x": dict(base, state="executes", sha256="0" * 64)}))  # no profiles
        self.assertTrue(ports.validate({"x": dict(base, build={"system": "kconfig", "config": "absent"})}))
        # A descriptor may raise the download budget for one large archive, bounded at 256 MiB.
        self.assertEqual(ports.validate({"x": dict(base, download_limit_bytes=128 * 1024 * 1024)}), [])
        for limit in (1, 512 * 1024 * 1024, "128", True):
            self.assertTrue(ports.validate({"x": dict(base, download_limit_bytes=limit)}), limit)
        for patch in ("../musl/port.json", "busybox.config", "patches/absent.patch"):
            self.assertTrue(ports.validate({"busybox": dict(ports.load()["busybox"], build=dict(
                ports.load()["busybox"]["build"], patches=[patch]))}), patch)
        with self.assertRaises(SystemExit):
            ports.order({"a": dict(base, name="a", depends=["b"]), "b": dict(base, name="b", depends=["a"])}, ["a"])


class KconfigRecipeTests(unittest.TestCase):
    def test_config_lines(self):
        text = "# comment\nCONFIG_A=y\n\nCONFIG_B=4\nCONFIG_C=\"/bin/busybox\"\n"
        self.assertEqual(ports.config_lines(text), ["CONFIG_A=y", "CONFIG_B=4", 'CONFIG_C="/bin/busybox"'])
        for bad in ("CONFIG_A=n", "CONFIG_A=y\nCONFIG_A=y", "CONFIG_a=y", 'CONFIG_A="x\\"y"', "A=y",
                    'CONFIG_EXTRA_CFLAGS="-O0"', "CONFIG_DEBUG=y"):
            with self.assertRaises(ValueError, msg=bad):
                ports.config_lines(bad)

    def test_unmet_config(self):
        resolved = "CONFIG_A=y\n# CONFIG_B is not set\nCONFIG_C=\"x\"\n"
        self.assertEqual(ports.unmet_config(["CONFIG_A=y", 'CONFIG_C="x"'], resolved), [])
        self.assertEqual(ports.unmet_config(["CONFIG_B=y", 'CONFIG_C="y"'], resolved), ["CONFIG_B=y", 'CONFIG_C="y"'])

    def test_resolve_config_turns_off_unrequested_defaults_but_keeps_selected(self):
        # Fake kconfig: ASH brings JOB_CONTROL (default y) and selects MATH; MATH alone is off.
        def oldconfig():
            lines = path.read_text().splitlines()
            values = {ports.config_symbol(line): line for line in lines if ports.config_symbol(line)}
            if values.get("CONFIG_ASH") == "CONFIG_ASH=y":
                values.setdefault("CONFIG_ASH_JOB_CONTROL", "CONFIG_ASH_JOB_CONTROL=y")
                values["CONFIG_MATH"] = "CONFIG_MATH=y"
            calls.append(1)
            path.write_text("".join(line + "\n" for line in values.values()))
        with tempfile.TemporaryDirectory() as scratch:
            path, calls = Path(scratch) / ".config", []
            base = "# CONFIG_ASH is not set\n# CONFIG_MATH is not set\nCONFIG_PREFIX=\"./_install\"\n"
            resolved = ports.resolve_config(path, base, ["CONFIG_ASH=y", 'CONFIG_X="v"'], oldconfig)
        self.assertEqual(resolved.splitlines(), ["CONFIG_ASH=y", "CONFIG_MATH=y", 'CONFIG_PREFIX="./_install"',
                                                 'CONFIG_X="v"', "# CONFIG_ASH_JOB_CONTROL is not set"])
        self.assertLessEqual(len(calls), 4)
        self.assertEqual(ports.merge_config("# CONFIG_A is not set\nCONFIG_B=y\n", ["CONFIG_A=y", "CONFIG_C=4"]),
                         "CONFIG_A=y\nCONFIG_B=y\nCONFIG_C=4\n")
        self.assertEqual(ports.disable_unrequested("CONFIG_A=y\nCONFIG_B=y\nCONFIG_N=3\n", ["CONFIG_A=y"]),
                         "CONFIG_A=y\n# CONFIG_B is not set\nCONFIG_N=3\n")

    def test_applet_names(self):
        self.assertEqual(ports.applet_names("/bin/sh\n/usr/bin/[\n/usr/bin/[[\n/sbin/x\n"), ["[", "[[", "sh", "x"])
        for bad in ("/bin/sh\n/bin/sh\n", "bin/sh\n", "/etc/sh\n", "/bin/busybox\n", "/bin/a b\n", ""):
            with self.assertRaises(ValueError, msg=bad):
                ports.applet_names(bad)

    def test_archive_admission(self):
        with tempfile.TemporaryDirectory() as scratch:
            directory = Path(scratch)
            good = archive(directory, {"demo-1": None, "demo-1/Makefile": b"all:\n"})
            port = {"name": "demo", "version": "1", "sha256": hashlib.sha256(good.read_bytes()).hexdigest()}
            self.assertEqual(ports.admit_archive(good, port), "demo-1")
            ports.extract(good, directory / "out")
            self.assertEqual((directory / "out/demo-1/Makefile").read_bytes(), b"all:\n")
            with self.assertRaises(ValueError):
                ports.admit_archive(good, dict(port, sha256="0" * 64))
            for members in ({"demo-1/../x": b""}, {"other/x": b""}, {"demo-1/link": "/etc/passwd"},
                            {"/demo-1/x": b""}):
                bad = archive(Path(tempfile.mkdtemp(dir=scratch)), members)
                with self.assertRaises(ValueError, msg=str(members)):
                    ports.admit_archive(bad, dict(port, sha256=hashlib.sha256(bad.read_bytes()).hexdigest()))

    def test_build_refusals(self):
        def args(**values):
            defaults = {"name": "busybox", "arch": "x86_64", "mode": "debug", "archive": Path("/nonexistent"),
                        "toolchain": Path("/nonexistent"), "out": Path("/nonexistent/out"), "musl_build": None,
                        "ppc_clang": None, "softfp_build": None, "softfp_manifest_sha256": None, "jobs": 4}
            defaults.update(values)
            return type("Args", (), defaults)
        with self.assertRaisesRegex(ValueError, "unknown port"):
            ports.build_port(args(name="toybox"))
        with self.assertRaisesRegex(ValueError, "jobs"):
            ports.build_port(args(jobs=0))
        with self.assertRaisesRegex(ValueError, "--musl-build"):
            ports.build_port(args())

    def test_admission_requires_exact_manifest(self):
        with tempfile.TemporaryDirectory() as scratch:
            build = Path(scratch)
            (build / "manifest.json").write_text(json.dumps({"schema_version": 1, "status": "build-failed"}))
            sha = hashlib.sha256((build / "manifest.json").read_bytes()).hexdigest()
            with self.assertRaisesRegex(ValueError, "hash"):
                ports.admit(build, "0" * 64, "x86_64")
            with self.assertRaisesRegex(ValueError, "finished build"):
                ports.admit(build, sha, "x86_64")


class FetchTests(unittest.TestCase):
    PAYLOAD = b"pinned archive bytes"

    def port(self, **values):
        port = {"name": "demo", "archive": "demo-1.tar.gz", "url": "https://example.invalid/demo-1.tar.gz",
                "sha256": hashlib.sha256(self.PAYLOAD).hexdigest()}
        port.update(values)
        return port

    def opener(self, payload):
        calls = []

        def open_url(url, timeout):
            calls.append(url)
            return io.BytesIO(payload)
        return open_url, calls

    def test_downloads_into_the_descriptor_name_after_the_pin_matches(self):
        with tempfile.TemporaryDirectory() as scratch:
            opener, calls = self.opener(self.PAYLOAD)
            target = ports.fetch(self.port(), Path(scratch) / "cache", opener)
            self.assertEqual(target, Path(scratch) / "cache/demo-1.tar.gz")
            self.assertEqual(target.read_bytes(), self.PAYLOAD)
            self.assertEqual(calls, ["https://example.invalid/demo-1.tar.gz"])
            # A cached archive with the pinned bytes is reused without a download.
            opener, calls = self.opener(b"")
            self.assertEqual(ports.fetch(self.port(), Path(scratch) / "cache", opener), target)
            self.assertEqual(calls, [])

    def test_mismatched_download_leaves_nothing(self):
        with tempfile.TemporaryDirectory() as scratch:
            opener, _ = self.opener(b"tampered")
            with self.assertRaisesRegex(ValueError, "differs from the descriptor pin"):
                ports.fetch(self.port(), Path(scratch), opener)
            self.assertEqual(list(Path(scratch).iterdir()), [])

    def test_existing_mismatched_file_is_refused_not_replaced(self):
        with tempfile.TemporaryDirectory() as scratch:
            (Path(scratch) / "demo-1.tar.gz").write_bytes(b"stale")
            opener, calls = self.opener(self.PAYLOAD)
            with self.assertRaisesRegex(ValueError, "exists and differs"):
                ports.fetch(self.port(), Path(scratch), opener)
            self.assertEqual(calls, [])
            self.assertEqual((Path(scratch) / "demo-1.tar.gz").read_bytes(), b"stale")

    def test_network_errors_are_retried_but_a_mismatch_is_not(self):
        import urllib.error
        with tempfile.TemporaryDirectory() as scratch:
            calls, pauses = [], []

            def flaky(url, timeout):
                calls.append(url)
                if len(calls) == 1:
                    raise urllib.error.URLError("timed out")
                return io.BytesIO(self.PAYLOAD)
            target = ports.fetch(self.port(), Path(scratch), flaky, pauses.append)
            self.assertEqual((target.read_bytes(), len(calls), pauses), (self.PAYLOAD, 2, [15]))

            def down(url, timeout):
                raise urllib.error.URLError("timed out")
            pauses.clear()
            with self.assertRaises(OSError):
                ports.fetch(self.port(archive="other.tar.gz"), Path(scratch), down, pauses.append)
            self.assertEqual(len(pauses), ports.FETCH_ATTEMPTS - 1)
            opener, calls = self.opener(b"tampered")
            with self.assertRaisesRegex(ValueError, "differs"):
                ports.fetch(self.port(archive="third.tar.gz"), Path(scratch), opener, pauses.append)
            self.assertEqual(len(calls), 1)
            self.assertEqual(sorted(p.name for p in Path(scratch).iterdir()), ["demo-1.tar.gz"])

    def test_descriptor_refusals(self):
        opener, calls = self.opener(self.PAYLOAD)
        for values, message in (({"sha256": ""}, "no pinned"), ({"url": "http://example.invalid/x"}, "https"),
                                ({"archive": "../demo.tar.gz"}, "plain file name")):
            with tempfile.TemporaryDirectory() as scratch, self.assertRaisesRegex(ValueError, message):
                ports.fetch(self.port(**values), Path(scratch), opener)
        self.assertEqual(calls, [])

    def test_repository_descriptors_have_https_urls(self):
        for name in ("musl", "busybox"):
            port = ports.load()[name]
            self.assertTrue(port["url"].startswith("https://") and port["url"].endswith("/" + port["archive"]))


if __name__ == "__main__":
    unittest.main()
