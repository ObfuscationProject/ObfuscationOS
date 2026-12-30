"""Rootfs profiles (full, rescue, release) and musl userland staging."""
import hashlib
import importlib.util
import json
import os
import shutil
import stat
import subprocess
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_vim  # noqa: E402
from static_elf import inspect_static_elf
import ports  # noqa: E402

spec = importlib.util.spec_from_file_location("stage_rootfs_profiles", ROOT / "tools/stage_rootfs.py")
stage = importlib.util.module_from_spec(spec)
spec.loader.exec_module(stage)


def static_elf() -> bytes:
    """Minimal x86_64 ET_EXEC with one PT_LOAD, marked with the Linux personality."""
    header = bytearray(64 + 56)
    header[:9] = b"\x7fELF\x02\x01\x01\x03\x00"
    struct.pack_into("<HHIQQQIHHHHHH", header, 16, 2, 62, 1, 0x40000078, 64, 0, 0, 64, 56, 1, 64, 0, 0)
    struct.pack_into("<IIQQQQQQ", header, 64, 1, 5, 0, 0x40000000, 0x40000000, len(header) + 1, len(header) + 1, 4096)
    return bytes(header) + b"\x00"


def userland_build(directory: Path, applets=("cat", "ls", "sh", "["), mode="release") -> tuple[Path, str]:
    from musl_source import inspect_elf
    busybox = ports.load()["busybox"]
    build = directory / "busybox-build"
    (build / "stage/bin").mkdir(parents=True)
    program = build / "stage/bin/busybox"
    program.write_bytes(static_elf())
    share = build / "stage/share/busybox"
    (share / "testsuite").mkdir(parents=True)
    (share / "testsuite/runtest").write_text("#!/bin/sh\n")
    (share / "testsuite/runtest").chmod(0o755)
    (share / ".config").write_text("CONFIG_ASH=y\n")
    (build / "stage/share/licenses/busybox").mkdir(parents=True)
    (build / "stage/share/licenses/busybox/NOTICES").write_bytes((ROOT / "ports/busybox/NOTICES").read_bytes())
    (build / "stage/share/licenses/busybox/LICENSE").write_text("GPL-2.0-only\n")
    files = {path.relative_to(build).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
             for path in sorted(build.rglob("*")) if path.is_file()}
    manifest = {**ports.kconfig_inputs(busybox), "schema_version": 1, "name": "busybox", "version": busybox["version"],
                "archive_sha256": busybox["sha256"], "architecture": "x86_64", "mode": mode,
                "musl_manifest_sha256": "a" * 64, "status": "built-not-executed", "executed": False, "applets": sorted(applets),
                "elf": inspect_elf(program, "x86_64"), "elf_sha256": files["stage/bin/busybox"], "files": files}
    (build / "manifest.json").write_text(json.dumps(manifest))
    return build, hashlib.sha256((build / "manifest.json").read_bytes()).hexdigest()


def vim_build(directory, mode="release"):
    build = directory / "vim-build"
    files = {}
    for name in build_vim.inventory():
        target = build / name
        target.parent.mkdir(parents=True, exist_ok=True)
        data = static_elf() if name == "stage/bin/vim" else name.encode()
        if target.name == "vimrc":
            data = (build_vim.PORT / "vimrc").read_bytes()
        target.write_bytes(data)
        files[name] = ports.digest(target)
    manifest = {**build_vim.build_inputs(), "schema_version": 1, "name": "vim",
                "version": ports.load()["vim"]["version"], "architecture": "x86_64", "mode": mode,
                "musl_manifest_sha256": "a" * 64, "status": "built-not-executed", "executed": False,
                "elf": {"vim": inspect_static_elf(static_elf(), "x86_64")}, "files": files}
    (build / "manifest.json").write_text(json.dumps(manifest))
    return build, ports.digest(build / "manifest.json")


class RootfsProfileTests(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        work = Path(self.scratch.name)
        self.project = work / "project"
        (self.project / "config").mkdir(parents=True)
        (self.project / "config/services.conf").write_bytes(b"OK_SERVICE_MANIFEST 1\nservice console simple /bin/oksh -\n")
        (self.project / "config/hosts").write_bytes(b"127.0.0.1 localhost\n")
        for name in ("services", "protocols"):
            (self.project / "config" / name).write_bytes((ROOT / "config" / name).read_bytes())
        (self.project / "tests/userland").mkdir(parents=True)
        for script in stage.USERLAND_SCRIPTS:
            (self.project / "tests/userland" / script).write_text("echo " + script + "\n")
        self.apps = work / "apps"
        self.apps.mkdir()
        for app in stage.APPS:
            (self.apps / (app + ".elf")).write_bytes(b"okcrt " + app.encode())
        self.work = work

    def tearDown(self):
        self.scratch.cleanup()

    def run_stage(self, name, *extra, with_vim=True):
        if with_vim and "--userland-build" in extra and "--vim-build" not in extra:
            vim, pin = vim_build(self.work)
            extra = (*extra, "--vim-build", str(vim), "--vim-manifest-sha256", pin)
        out = self.work / name
        argv = ["stage_rootfs", "--apps-dir", str(self.apps), "--out", str(out), *extra]
        with patch.object(stage, "__file__", str(self.project / "tools/stage_rootfs.py")), patch.object(sys, "argv", argv):
            stage.main()
        return out

    def test_rescue_and_full_without_userland_carry_every_okcrt_program(self):
        for profile in ("rescue", "full"):
            out = self.run_stage(profile, "--profile", profile)
            self.assertEqual(sorted(os.listdir(out / "bin")), sorted(app for app in stage.APPS if app != "init"))
            self.assertFalse((out / "rescue").exists())
            for name in ("passwd", "services", "protocols"):
                self.assertFalse((out / "etc" / name).exists())
            self.assertTrue((out / "bin/notes").is_file())
            self.assertFalse((out / "usr/share/vim").exists())

    def test_desktop_session_boots_the_graphical_graph_with_the_console_login(self):
        (self.project / "config/services-desktop.conf").write_bytes((ROOT / "config/services-desktop.conf").read_bytes())
        (self.project / "config/devd-desktop.conf").write_bytes((ROOT / "config/devd-desktop.conf").read_bytes())
        for app in ("getty", "login", "init-login", "session-stand-in"):
            (self.apps / (app + ".elf")).write_bytes(b"okcrt " + app.encode())
        with self.assertRaisesRegex(SystemExit, "compositor, desktop and userland"):
            self.run_stage("bare", "--desktop-session")
        with self.assertRaisesRegex(SystemExit, "--desktop-session"):
            self.run_stage("no-session", "--session-stand-ins")
        for refused in (("--profile", "release"), ("--console-login",), ("--acceptance",)):
            with self.assertRaisesRegex(SystemExit, "full tree"):
                self.run_stage("refused", "--desktop-session", "--session-stand-ins", *refused)
        out = self.run_stage("desktop", "--desktop-session", "--session-stand-ins")
        self.assertEqual((out / "init").read_bytes(), b"okcrt init-login")
        self.assertEqual((out / "bin/getty").read_bytes(), b"okcrt getty")
        for name in ("compositor", "wlgreeter", "wldesktop", "session-stand-in"):
            self.assertEqual((out / "bin" / name).read_bytes(), b"okcrt session-stand-in")
            self.assertEqual(stat.S_IMODE((out / "bin" / name).stat().st_mode), 0o755)
        services = (out / "etc/services.conf").read_bytes()
        # Stand-ins supply neither the network tools nor the native mixer.
        self.assertNotIn(b"service audiod", services)
        self.assertNotIn(b"service netd", services)
        self.assertFalse((out / "etc/resolv.conf").is_symlink())
        self.assertIn(b"service compositor notify /bin/compositor sessiond 71 71\n", services)
        self.assertEqual(len(services.splitlines()), len((ROOT / "config/services-desktop.conf").read_bytes().splitlines()) - 2)
        self.assertEqual((out / "etc/devd.conf").read_bytes(), (ROOT / "config/devd-desktop.conf").read_bytes())
        self.assertEqual(stat.S_IMODE((out / "var/log/system.log").stat().st_mode), 0o600)
        self.assertIn("The desktop is on the display", (out / "etc/issue").read_text())
        # A tree without the option is the maintenance tree.
        plain = self.run_stage("plain")
        self.assertFalse((plain / "etc/devd.conf").exists())
        self.assertFalse((plain / "bin/session-stand-in").exists())

    def test_session_protocols_before_staging(self):
        for name in ("services-desktop.conf", "devd-desktop.conf"):
            (self.project / "config" / name).write_bytes((ROOT / "config" / name).read_bytes())
        for app in ("getty", "login", "init-login"):
            (self.apps / (app + ".elf")).write_bytes(b"okcrt " + app.encode())
        args = ["--desktop-session", "--arch", "x86_64", "--objcopy", "unused"]
        for component in ("userland", "vim", "desktop", "compositor"):
            args.extend([f"--{component}-build", "unused", f"--{component}-manifest-sha256", "0" * 64])
        compositor = {"mode": "debug", "session_protocols": ["OKCOMP1-ready", "OKSEAT1-revoked"]}
        desktop = {"mode": "debug", "programs": ["wlgreeter", "wldesktop"],
                   "session_protocols": ["OKSESS1-enroll-login", "desktop-start-fd"]}
        native = {"sessiond": b" protocols=OKCOMP1-ready,OKSESS1-enroll-login,desktop-start-fd",
                  "seatd": b" protocols=OKSEAT1-revoked"}
        with patch("ports.admit", return_value={"applets": [], "mode": "debug", "musl_manifest_sha256": "a" * 64}), \
             patch("build_vim.admit", return_value={"musl_manifest_sha256": "a" * 64}), patch.object(stage, "stage_vim"), \
             patch("build_compositor.admit", return_value=compositor), \
             patch("build_desktop.admit", return_value=desktop), \
             patch.object(stage, "stage_userland"), patch.object(stage, "stage_desktop"):
            for app, marker in native.items():
                (self.apps / (app + ".elf")).write_bytes(marker + b"\0")
            for component in (compositor, desktop):
                capabilities = component.pop("session_protocols")
                with self.assertRaisesRegex(SystemExit, "session protocols"):
                    self.run_stage("mixed", *args)
                component["session_protocols"] = capabilities
            for app, marker in native.items():
                path = self.apps / (app + ".elf")
                path.write_bytes(b"old")
                with self.assertRaisesRegex(SystemExit, "session protocols"):
                    self.run_stage("mixed", *args)
                path.write_bytes(marker + b"\0")
            desktop["mode"] = "release"
            with self.assertRaisesRegex(SystemExit, "build modes"):
                self.run_stage("mixed", *args)
            desktop["mode"] = "debug"
            self.assertFalse((self.work / "mixed").exists())
            matched = self.run_stage("matched", *args)
            self.assertTrue((matched / "bin/sessiond").is_file())
            self.assertFalse((matched / "bin/setupd").exists())
            with self.assertRaisesRegex(SystemExit, "wlinstall"):
                self.run_stage("old-desktop", *args, "--setup")
            desktop["programs"].append("wlinstall")
            (self.apps / "setupd.elf").write_bytes(b"native helper")
            self.assertEqual((self.run_stage("setup", *args, "--setup") / "bin/setupd").read_bytes(), b"native helper")

    def test_a_tree_without_the_desktop_says_so_at_its_console_login(self):
        (self.project / "config/services-login.conf").write_bytes((ROOT / "config/services-login.conf").read_bytes())
        for app in ("getty", "login", "init-login"):
            (self.apps / (app + ".elf")).write_bytes(b"okcrt " + app.encode())
        for refused in (("--profile", "release"), ("--console-login",), ("--acceptance",), ("--desktop-session",)):
            with self.assertRaises(SystemExit):
                self.run_stage("refused", "--no-desktop", *refused)
        out = self.run_stage("console", "--no-desktop")
        self.assertEqual((out / "init").read_bytes(), b"okcrt init-login")
        self.assertEqual((out / "etc/services.conf").read_bytes(), (ROOT / "config/services-login.conf").read_bytes())
        self.assertIn("This image has no desktop.", (out / "etc/issue").read_text())
        self.assertLessEqual((out / "etc/issue").stat().st_size, 256)  # what getty reads
        self.assertFalse((out / "bin/compositor").exists())
        self.assertFalse((out / "etc/devd.conf").exists())
        self.assertFalse((out / "boot/modules").exists())
        self.assertFalse((self.run_stage("plain") / "etc/issue").exists())

    def test_release_omits_acceptance_programs_and_refuses_acceptance(self):
        out = self.run_stage("release", "--profile", "release")
        for app in stage.ACCEPTANCE_APPS:
            self.assertFalse((out / "bin" / app).exists(), app)
        self.assertTrue((out / "bin/oksh").is_file())
        with self.assertRaisesRegex(SystemExit, "acceptance"):
            self.run_stage("release-acceptance", "--profile", "release", "--acceptance")

    def test_vim_requires_both_builds_and_matching_sysroots(self):
        build, sha = userland_build(self.work)
        vim, pin = vim_build(self.work)
        args = ("--arch", "x86_64", "--userland-build", str(build), "--userland-manifest-sha256", sha)
        with self.assertRaisesRegex(SystemExit, "together"):
            self.run_stage("missing", *args, "--vim-build", str(vim))
        with self.assertRaisesRegex(SystemExit, "together"):
            self.run_stage("alone", "--vim-build", str(vim), "--vim-manifest-sha256", pin)
        path = vim / "manifest.json"
        original = json.loads(path.read_bytes())
        for field, value, reason in (("musl_manifest_sha256", "b" * 64, "same musl"),
                                     ("mode", "debug", "profile"), ("sources", {}, "stale"),
                                     ("architecture", "rv64", "profile"), ("executed", True, "profile"),
                                     ("files", {}, "inventory")):
            path.write_text(json.dumps(original | {field: value}))
            with self.subTest(field=field), self.assertRaisesRegex(SystemExit, reason):
                self.run_stage("wrong", *args, "--vim-build", str(vim), "--vim-manifest-sha256", ports.digest(path))
        path.write_text(json.dumps(original))
        with self.assertRaisesRegex(SystemExit, "manifest hash"):
            self.run_stage("hash", *args, "--vim-build", str(vim), "--vim-manifest-sha256", "0" * 64)
        (vim / "stage/usr/share/vim/defaults.vim").write_text("replacement")
        with self.assertRaisesRegex(SystemExit, "artifact mismatch"):
            self.run_stage("changed", *args, "--vim-build", str(vim), "--vim-manifest-sha256", pin)
        old, old_pin = userland_build(self.work / "old", applets=("sh", "view"))
        with self.assertRaisesRegex(SystemExit, "displace Vim"):
            self.run_stage("conflict", "--arch", "x86_64", "--userland-build", str(old),
                           "--userland-manifest-sha256", old_pin)

    def test_vi_is_busybox_with_and_without_vim(self):
        build, sha = userland_build(self.work, applets=("sh", "vi"))
        args = ("--profile", "release", "--arch", "x86_64", "--userland-build", str(build),
                "--userland-manifest-sha256", sha)
        small = self.run_stage("small", *args, with_vim=False)
        self.assertEqual(os.readlink(small / "bin/vi"), "busybox")
        for name in ("bin/vim", "bin/view", "usr/share/vim"):
            self.assertFalse((small / name).exists())
        default = self.run_stage("default", *args)
        self.check_vim(default)
        self.assertEqual(os.readlink(default / "bin/vi"), "busybox")

    def check_vim(self, out):
        self.assertEqual((out / "bin/vim").read_bytes(), static_elf())
        self.assertEqual(stat.S_IMODE((out / "bin/vim").stat().st_mode), 0o755)
        for link in ("view", "vimdiff"):
            self.assertEqual(os.readlink(out / "bin" / link), "vim")
        for name in ("vim/vimrc", "vim/doc/tags", "vim/defaults.vim", "vim/syntax/python.vim", "terminfo/v/vt100",
                     "terminfo/x/xterm", "terminfo/x/xterm-256color", "terminfo/w/wlterm-256color",
                     "licenses/vim/LICENSE", "licenses/ncurses/COPYING"):
            self.assertEqual(stat.S_IMODE((out / "usr/share" / name).stat().st_mode), 0o644, name)
        self.assertFalse((out / "usr/share/vim/plugin/netrwPlugin.vim").exists())

    def check_network_databases(self, out):
        for name, expected in (
            ("services", {"ssh": {"22/tcp"}, "www": {"80/tcp"}, "domain": {"53/tcp", "53/udp"},
                          "ntp": {"123/udp"}, "https": {"443/tcp", "443/udp"}, "submission": {"587/tcp"}}),
            ("protocols", {"icmp": {"1"}, "tcp": {"6"}, "udp": {"17"}, "ipv6": {"41"},
                           "ipv6-icmp": {"58"}, "icmpv6": {"58"}, "sctp": {"132"}}),
        ):
            path = out / "etc" / name
            self.assertEqual(path.stat().st_mode, stat.S_IFREG | 0o644)
            self.assertEqual(path.read_bytes(), (ROOT / "config" / name).read_bytes())
            entries = {}
            for line in path.read_text(encoding="ascii").splitlines():
                if not line or line.startswith("#"):
                    continue
                primary, value, *aliases = line.split()
                self.assertRegex(value, r"^[0-9]+/(tcp|udp)$" if name == "services" else r"^[0-9]+$")
                for key in (primary, *aliases):
                    entries.setdefault(key, set()).add(value)
            for key, values in expected.items():
                self.assertEqual(entries[key], values)

    def test_full_profile_makes_musl_applets_the_default_bin(self):
        build, sha = userland_build(self.work)
        out = self.run_stage("full-userland", "--userland-build", str(build), "--userland-manifest-sha256", sha,
                             "--arch", "x86_64")
        self.check_vim(out)
        self.check_network_databases(out)
        self.assertEqual((out / "bin/busybox").read_bytes(), static_elf())
        self.assertEqual(stat.S_IMODE((out / "bin/busybox").stat().st_mode), 0o755)
        for applet in ("cat", "ls", "sh", "["):
            self.assertEqual(os.readlink(out / "bin" / applet), "busybox", applet)
        # Displaced okcrt tools stay reachable; others keep their /bin entry.
        self.assertEqual((out / "rescue/cat").read_bytes(), b"okcrt cat")
        self.assertEqual((out / "rescue/ls").read_bytes(), b"okcrt ls")
        self.assertEqual((out / "bin/oksh").read_bytes(), b"okcrt oksh")
        self.assertEqual((out / "bin/stat").read_bytes(), b"okcrt stat")
        self.assertEqual((out / "etc/passwd").read_text(), stage.PASSWD)
        self.assertNotIn(":$", (out / "etc/passwd").read_text())
        self.assertEqual(os.readlink(out / "usr/share/busybox/busybox"), "/bin/busybox")
        self.assertEqual(stat.S_IMODE((out / "usr/share/busybox/testsuite/runtest").stat().st_mode), 0o755)
        self.assertEqual(sorted(os.listdir(out / "usr/share/userland-tests")), sorted(stage.USERLAND_SCRIPTS))
        for script in stage.USERLAND_SCRIPTS:
            self.assertTrue((ROOT / "tests/userland" / script).is_file(), script)
        self.assertTrue((out / "usr/share/licenses/busybox/LICENSE").is_file())

    def test_release_rejects_debug_artifacts_and_unaudited_licences(self):
        for kind, (build, pin) in (("userland", userland_build(self.work, mode="debug")),
                                   ("net-services", self.net_services_build(mode="debug"))):
            with self.assertRaisesRegex(SystemExit, "profile"):
                self.run_stage(kind, "--profile", "release", "--arch", "x86_64", f"--{kind}-build", str(build),
                               f"--{kind}-manifest-sha256", pin)
        build, pin = userland_build(self.work / "extra")
        (build / "stage/share/licenses/busybox/backup").touch()
        with self.assertRaisesRegex(SystemExit, "unexpected"):
            self.run_stage("extra-file", "--profile", "release", "--arch", "x86_64", "--userland-build", str(build),
                           "--userland-manifest-sha256", pin)

    def test_product_boot_archive_only_carries_drivers(self):
        import mkarchive
        modules = []
        targets = (ROOT / "xmake/targets.lua").read_text()
        for name in ("virtio-blk", "nvme", "ahci"):
            self.assertIn(f'["{name}"] = {{', targets)
            self.assertIn(f'lib_modules_{name}.okmod', targets)
            module = self.work / f"{name}.okmod"
            module.write_bytes(b"driver")
            modules.extend(("--driver-module", str(module)))
        product = self.run_stage("boot", "--profile", "product-boot", *modules)
        paths = [f"lib/modules/{name}.okmod" for name in ("ahci", "nvme", "virtio-blk")]
        self.assertEqual(sorted(p.relative_to(product).as_posix() for p in product.rglob("*") if p.is_file()), paths)
        packed = mkarchive.pack(product)
        rescue = mkarchive.pack(self.run_stage("rescue", "--profile", "rescue", *modules))
        for path in paths:
            self.assertIn(("/" + path).encode(), packed)
            self.assertIn(("/" + path).encode(), rescue)
        for name in (*stage.ACCEPTANCE_APPS, "oksh"):
            self.assertNotIn(f"/bin/{name}".encode(), packed)
            self.assertIn(f"/bin/{name}".encode(), rescue)

    def test_wired_modules_follow_boot_selection(self):
        import mkarchive
        import mksimplefs
        modules = []
        for name in ("e1000", "e1000e", "igb", "rtl8168"):
            path = self.work / (name + ".okmod")
            path.write_bytes(name.encode())
            modules.extend(("--driver-module", str(path)))
        for profile in ("rescue", "product-boot"):
            root = self.run_stage(profile, "--profile", profile, *modules)
            packed = mkarchive.pack(root)
            for name in modules[1::2]:
                self.assertIn(b"/lib/modules/" + Path(name).name.encode(), packed)
            if profile == "product-boot":
                omit = frozenset("lib_modules_" + Path(name).name for name in modules[1::2])
                self.assertFalse(mksimplefs.collect_files(root, omit))
        single = self.run_stage("single", "--profile", "product-boot", *modules[:2])
        self.assertEqual([path.name for path in (single / "lib/modules").iterdir()], ["e1000.okmod"])

    def test_product_dependencies_and_root_policy(self):
        targets = (ROOT / "xmake/targets.lua").read_text()
        product = targets.split('target("rootfs-product")')[1].split("target_end()")[0]
        self.assertIn('add_deps("apps", "distro_image")', product)
        self.assertIn("e2fsprogs_args()", product)
        for condition in ('get_config("journal_root") == "durable"', 'not get_config("net_probe")',
                          'not get_config("virtio_polling")'):
            self.assertIn("assert(" + condition, product)
        self.assertIn('"build_release.py"', product)
        self.assertIn('release and "product-boot-archive" or "boot-archive"', targets)
        self.assertIn('if release then add_defines("OS_PRODUCT_ROOT=1")', targets)
        storage = (ROOT / "modules/boot/storage.cpp").read_text()
        self.assertIn('try_stat_absolute("/init"', storage)

    @unittest.skipUnless(shutil.which("g++"), "host C++ compiler required")
    def test_boot_boundary_never_returns_unsupported_for_a_product(self):
        storage = (ROOT / "modules/boot/storage.cpp").read_text()
        start = storage.index('extern "C" ok::Status ok_boot_filesystem(')
        boundary = storage[start:storage.index("\n}", start) + 2]
        model = r'''
#include <cassert>
#include <optional>
#include <string>
#include <string_view>
namespace ok {
using u32 = unsigned;
struct Status {
    unsigned value;
    std::string_view reason;
    bool ok() const { return value == 0; }
    operator bool() const { return ok(); }
    unsigned code() const { return value; }
    std::string_view message() const { return reason; }
    static Status fault(std::string_view why) { return {11, why}; }
};
namespace fs {
enum class FinalComponent { no_follow };
enum class NodeType { regular };
struct Stat { NodeType type; unsigned mode; };
struct Result : std::optional<Stat> {
    Status status() const { return {7, "directory read failed"}; }
};
struct Lookup { Result result; };
struct Owner { unsigned uid, gid; };
struct VirtualFileSystem {
    Status status;
    Lookup init;
    Lookup try_stat_absolute(const char*, Owner, FinalComponent) { return init; }
};
}
}
std::string log_text;
void report(const char* text) { log_text += text; }
void report_unsigned(unsigned value) { log_text += std::to_string(value); }
void ok_platform_console_write_char(char c) { log_text += c; }
ok::Status mount_boot_root(ok::fs::VirtualFileSystem& fs) { return fs.status; }
bool durable_root = true;
unsigned media_attached = 0;
ok::Status ensure_runtime_mountpoint(ok::fs::VirtualFileSystem&, int, std::string_view path) {
    assert(path == "/media");
    return {};
}
namespace os::boot::media {
bool available() { return true; }
void attach(ok::fs::VirtualFileSystem&) { ++media_attached; }
}
''' + boundary + r'''
int main() {
    ok::fs::VirtualFileSystem fs{};
    for (unsigned code : {3, 7, 16}) {
        fs.status = {code, "disk reason"};
        log_text.clear();
        auto result = ok_boot_filesystem(fs);
        assert(!media_attached);
#ifdef OS_PRODUCT_ROOT
        assert(!result && result.code() != 7 && result.message() == "disk reason");
        assert(log_text.contains("disk reason") && log_text.contains("disk.img"));
#else
        assert(result.code() == code && log_text.empty());
#endif
    }
#ifdef OS_PRODUCT_ROOT
    fs.status = {};
    assert(!ok_boot_filesystem(fs) && log_text.contains("/init"));
    assert(log_text.contains("directory read failed"));
    fs.init.result.emplace(ok::fs::NodeType::regular, 0644);
    assert(!ok_boot_filesystem(fs) && log_text.contains("executable"));
    fs.init.result->mode = 0755;
    log_text.clear();
    media_attached = 0;
    assert(ok_boot_filesystem(fs) && log_text.empty() && media_attached == 1);
#endif
}
'''
        for flags in ([], ["-DOS_PRODUCT_ROOT"]):
            out = self.work / "boot"
            subprocess.run(["g++", "-std=c++23", "-x", "c++", *flags, "-", "-o", str(out)],
                           input=model, text=True, check=True)
            subprocess.run([str(out)], check=True)

    def test_release_profile_ships_userland_without_tests(self):
        build, sha = userland_build(self.work)
        out = self.run_stage("release-userland", "--profile", "release", "--userland-build", str(build),
                             "--userland-manifest-sha256", sha, "--arch", "x86_64")
        self.assertEqual(os.readlink(out / "bin/sh"), "busybox")
        self.assertTrue((out / "usr/share/licenses/busybox/LICENSE").is_file())
        self.assertEqual((out / "usr/share/licenses/busybox/NOTICES").read_bytes(),
                         (ROOT / "ports/busybox/NOTICES").read_bytes())
        self.check_vim(out)
        self.check_network_databases(out)
        self.assertFalse((out / "usr/share/busybox").exists())
        self.assertFalse((out / "usr/share/userland-tests").exists())

    def test_busybox_recipe_inputs_must_still_match(self):
        build, _ = userland_build(self.work)
        path = build / "manifest.json"
        original = json.loads(path.read_bytes())
        for field in ("descriptor_sha256", "config_fragment_sha256", "patches", "driver_sha256",
                      "linker_script_sha256", "sources"):
            path.write_text(json.dumps(original | {field: {}}))
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, field):
                ports.admit(build, ports.digest(path), "x86_64")

    def test_replaced_program_after_admission_is_not_staged(self):
        import build_net_services
        for kind, module, program, (build, pin) in (
                ("userland", ports, "busybox", userland_build(self.work)),
                ("net-services", build_net_services, "netd", self.net_services_build())):
            manifest = module.admit(build, pin, "x86_64")
            (build / "stage/bin" / program).write_bytes(b"replacement")
            with patch.object(module, "admit", return_value=manifest), self.assertRaisesRegex(SystemExit, "changed"):
                self.run_stage(kind, "--profile", "release", "--arch", "x86_64", f"--{kind}-build", str(build),
                               f"--{kind}-manifest-sha256", pin)

    def test_userland_refusals(self):
        build, sha = userland_build(self.work)
        with self.assertRaisesRegex(SystemExit, "rescue"):
            self.run_stage("r", "--profile", "rescue", "--userland-build", str(build),
                           "--userland-manifest-sha256", sha, "--arch", "x86_64")
        with self.assertRaisesRegex(SystemExit, "together"):
            self.run_stage("p", "--userland-build", str(build))
        with self.assertRaisesRegex(SystemExit, "hash"):
            self.run_stage("h", "--userland-build", str(build), "--userland-manifest-sha256", "0" * 64, "--arch", "x86_64")
        with self.assertRaisesRegex(SystemExit, "finished build"):
            self.run_stage("a", "--userland-build", str(build), "--userland-manifest-sha256", sha, "--arch", "arm32")
        reserved, reserved_sha = userland_build(self.work / "reserved", applets=("cat", "sync"))
        with self.assertRaisesRegex(SystemExit, "decision 0001"):
            self.run_stage("s", "--userland-build", str(reserved), "--userland-manifest-sha256", reserved_sha,
                           "--arch", "x86_64")
        (build / "stage/share/busybox/.config").write_text("CONFIG_ASH=n\n")
        with self.assertRaisesRegex(SystemExit, "artifact mismatch"):
            self.run_stage("t", "--userland-build", str(build), "--userland-manifest-sha256", sha, "--arch", "x86_64")

    def net_services_build(self, programs=None, mode="release") -> tuple[Path, str]:
        import build_net_services
        build = self.work / "net-services-build"
        (build / "stage/bin").mkdir(parents=True)
        files = {}
        for program in programs or build_net_services.PROGRAMS:
            (build / "stage/bin" / program).write_bytes(static_elf() + program.encode())
            files[f"stage/bin/{program}"] = hashlib.sha256((build / "stage/bin" / program).read_bytes()).hexdigest()
        manifest = {**build_net_services.build_inputs(), "schema_version": 1, "name": "net-services", "architecture": "x86_64", "mode": mode,
                    "programs": list(build_net_services.PROGRAMS), "status": "built-not-executed",
                    "personality": {"elf_osabi": 3, "name": "linux"}, "files": files}
        (build / "manifest.json").write_text(json.dumps(manifest))
        for name in ("netd.conf", "netd-product.conf"):
            (self.project / "config" / name).write_bytes((ROOT / "config" / name).read_bytes())
        return build, hashlib.sha256((build / "manifest.json").read_bytes()).hexdigest()

    def test_network_programs_join_full_and_release_bin(self):
        build, sha = self.net_services_build()
        userland, userland_sha = userland_build(self.work)
        for profile in ("full", "release"):
            out = self.run_stage("net-" + profile, "--profile", profile, "--net-services-build", str(build),
                                 "--net-services-manifest-sha256", sha, "--userland-build", str(userland),
                                 "--userland-manifest-sha256", userland_sha, "--arch", "x86_64")
            for program in ("netd", "ip", "resolve", "sntp", "fetch"):
                self.assertEqual((out / "bin" / program).read_bytes(), static_elf() + program.encode(), program)
                self.assertEqual(stat.S_IMODE((out / "bin" / program).stat().st_mode), 0o755)
            config = (out / "etc/netd.conf").read_text()
            self.assertIn("dhcp yes", config)
            self.assertEqual("192.0.2." in config, profile == "full")
            if profile == "release":
                self.assertNotIn("pool.ntp.org", config)
                self.assertNotRegex(config, r"(?m)^ntp ")
                self.assertIn("fallback none", config)
            self.assertEqual(stat.S_IMODE((out / "etc/netd.conf").stat().st_mode), 0o644)
            resolver = out / "etc/resolv.conf"
            self.assertEqual(os.readlink(resolver), "../run/netd/resolv.conf")
            state = out / "run/netd"
            state.mkdir(exist_ok=True)
            for address in ("192.0.2.1", "192.0.2.2"):
                text = f"nameserver {address}\n"
                (state / "resolv.conf.new").write_text(text)
                (state / "resolv.conf.new").replace(state / "resolv.conf")
                self.assertEqual(resolver.read_text(), text)
            resolver.unlink()
            resolver.write_text("nameserver 192.0.2.3\n")
            self.assertNotEqual(resolver.read_bytes(), (state / "resolv.conf").read_bytes())
            self.assertEqual((out / "bin/resolved").read_bytes(), b"okcrt resolved")

    def test_network_program_refusals(self):
        build, sha = self.net_services_build()
        with self.assertRaisesRegex(SystemExit, "rescue"):
            self.run_stage("r", "--profile", "rescue", "--net-services-build", str(build),
                           "--net-services-manifest-sha256", sha, "--arch", "x86_64")
        with self.assertRaisesRegex(SystemExit, "together"):
            self.run_stage("p", "--net-services-build", str(build))
        with self.assertRaisesRegex(SystemExit, "pinned"):
            self.run_stage("h", "--net-services-build", str(build), "--net-services-manifest-sha256", "0" * 64,
                           "--arch", "x86_64")
        with self.assertRaisesRegex(SystemExit, "profile"):
            self.run_stage("a", "--net-services-build", str(build), "--net-services-manifest-sha256", sha,
                           "--arch", "arm32")
        with self.assertRaisesRegex(SystemExit, "console login"):
            self.run_stage("l", "--console-login", "--net-services-build", str(build),
                           "--net-services-manifest-sha256", sha, "--arch", "x86_64")
        userland, userland_sha = userland_build(self.work / "ip", applets=("ip", "sh"))
        with self.assertRaisesRegex(SystemExit, "replace existing programs: ip"):
            self.run_stage("c", "--net-services-build", str(build), "--net-services-manifest-sha256", sha,
                           "--userland-build", str(userland), "--userland-manifest-sha256", userland_sha,
                           "--arch", "x86_64")
        (build / "stage/bin/fetch").write_bytes(b"changed")
        with self.assertRaisesRegex(SystemExit, "artifact mismatch"):
            self.run_stage("t", "--net-services-build", str(build), "--net-services-manifest-sha256", sha,
                           "--arch", "x86_64")

    def test_xmake_profiles_stage_separate_trees(self):
        targets = (ROOT / "xmake/targets.lua").read_text()
        for name, profile, tree in (("rootfs-stage", "full", "rootfs"),
                                    ("rootfs-rescue-stage", "rescue", "rootfs-rescue"),
                                    ("product-boot-archive", "product-boot", "product-boot")):
            target = targets.split(f'target("{name}")')[1].split("target_end()")[0]
            self.assertIn(f'stage_rootfs(batchcmds, "{profile}", "{tree}")', target)
            self.assertEqual('add_deps("app-audio-probe")' in target, profile == "full")
        self.assertNotIn('os.audio', targets)
        contracts = (ROOT / "xmake/contracts.lua").read_text()
        self.assertIn('task("audio-contract-test")', contracts)
        self.assertIn('"virtio_sound", "audio_probe", "audio_playback_harness"', contracts)
        self.assertNotIn('OS_AUDIO_PLAYBACK', (ROOT / 'modules/boot/driver_modules.cpp').read_text())
        self.assertIn('profile == "full" and maintenance and not login and session == nil', targets)
        self.assertEqual(targets.count('["virtio-snd"] = {"drivers/audio/virtio_sound.cpp"}'), 1)
        self.assertIn('for name in pairs(driver_module_sources)', targets)
        self.assertIn('if not fixture_modules[name] then', targets)
        self.assertIn('stage_rootfs(batchcmds, "release", "rootfs-release")', targets)
        simplefs = targets[targets.index('target("rootfs-simplefs")'):targets.index('target("boot-archive")')]
        self.assertIn('add_deps("rootfs-rescue-stage")', simplefs)
        self.assertIn('lib_modules_virtio-snd.okmod', targets.split('local simplefs_omit =')[1].split('target(')[0])
        # Only the journalled product image packs the login tree; with
        # native_console_login unset (auto) every other tree keeps the
        # maintenance console, and only y puts login on all of them.
        self.assertIn('stage_rootfs(batchcmds, "full", "rootfs-login", true)', targets)
        self.assertIn('if login or login_everywhere then table.insert(args, "--console-login") end', targets)
        self.assertIn('local login_everywhere = get_config("native_console_login") == true', targets)
        journalled = targets[targets.index('target("rootfs-ext4-journalled")'):]
        journalled = journalled[:journalled.index('target_end()')]
        self.assertIn('add_deps(login_product and "rootfs-login-stage" or "rootfs-stage")', journalled)
        self.assertIn('path.join(build, login_product and "rootfs-login" or "rootfs")', journalled)
        self.assertEqual(targets.count('"rootfs-login"'), 2)


if __name__ == "__main__":
    unittest.main()


class SharedMuslStagingTests(unittest.TestCase):
    """The dynamic musl loader and guest programs join the full profile only."""
    setUp = RootfsProfileTests.setUp
    tearDown = RootfsProfileTests.tearDown
    run_stage = RootfsProfileTests.run_stage

    def shared_build(self):
        from test_shared_musl_tests import StagingTests
        build = self.work / "shared"
        build.mkdir()
        return build, StagingTests.build(None, build)

    def test_full_profile_carries_loader_and_programs_alongside_the_userland(self):
        build, sha = self.shared_build()
        userland, userland_sha = userland_build(self.work)
        out = self.run_stage("shared-root", "--shared-musl-build", str(build), "--shared-musl-manifest-sha256", sha,
                             "--userland-build", str(userland), "--userland-manifest-sha256", userland_sha,
                             "--arch", "x86_64")
        self.assertEqual(os.readlink(out / "lib/ld-musl-x86_64.so.1"), "../usr/lib/libc.so")
        self.assertTrue((out / "usr/lib/libc.so").is_file())
        self.assertTrue((out / "usr/libexec/shared-musl-tests/dyn-dlopen").is_file())
        self.assertTrue((out / "bin/cat").exists())

    def test_shared_musl_refusals(self):
        build, sha = self.shared_build()
        for name, extra, message in (("r", ("--profile", "rescue"), "full profile only"),
                                     ("e", ("--profile", "release"), "full profile only"),
                                     ("l", ("--console-login",), "full profile only")):
            with self.assertRaisesRegex(SystemExit, message):
                self.run_stage(name, *extra, "--shared-musl-build", str(build),
                               "--shared-musl-manifest-sha256", sha, "--arch", "x86_64")
        with self.assertRaisesRegex(SystemExit, "together"):
            self.run_stage("p", "--shared-musl-build", str(build))
        with self.assertRaisesRegex(SystemExit, "pinned"):
            self.run_stage("h", "--shared-musl-build", str(build), "--shared-musl-manifest-sha256", "0" * 64,
                           "--arch", "x86_64")
        with self.assertRaisesRegex(SystemExit, "profile"):
            self.run_stage("a", "--shared-musl-build", str(build), "--shared-musl-manifest-sha256", sha,
                           "--arch", "arm32")
