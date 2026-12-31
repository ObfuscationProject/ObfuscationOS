#!/usr/bin/env python3
import argparse
import hashlib
import json
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

import image_inputs
import ports_set
import wayland_stage
from static_elf import ELF_PROFILES, inspect_static_elf as inspect_managed_init_elf
from service_manifest_config import snapshot as service_config_snapshot
from console_login_disk import CHECKPOINT0, SERVICES as CONSOLE_SERVICES, hosts_snapshot


APPS = (
    "init",
    "oksh",
    "posix-check",
    "udp-probe",
    "hello",
    "cat",
    "ls",
    "stat",
    "mkdir",
    "rm",
    "mv",
    "ln",
    "pwd",
    "whoami",
    "uname",
    "uptime",
    "touch",
    "settings",
    "tasks",
    "notes",
    "about",
    "sync",
    "kmodload",
    "service-ctl",
    "logd",
    "logger",
    "timed",
    "timectl",
    "mountctl",
    "resolved",
    "resolvectl",
    "chcpu",
    "seatprobe",
    "seatd",
    "seatctl",
    "seatclient",
    "devd",
    "devctl",
    "sessiond",
    "sessionctl",
    "admind",
)


# Programs that only qualify an image; the release profile omits them and
# refuses startup acceptance, which runs them.
ACCEPTANCE_APPS = ("hello", "posix-check", "udp-probe", "seatprobe", "seatclient")
# Decision 0001 keeps these on okcrt even when the musl userland has the name.
OKCRT_RESERVED = ("init", "oksh", "getty", "login", "posix-check", "sync")


def fixed_accounts() -> tuple[str, str]:
    """Stage the fixed names that login keeps when it publishes ordinary users."""
    source = Path(__file__).resolve().parents[1] / "apps/login/system_users.def"
    passwd, group = [], []
    for row in source.read_text().splitlines():
        match = re.fullmatch(r'OK_FIXED_USER\([A-Z_0-9]+, "([a-z_][a-z_0-9-]*)", (\d+), "([^"]+)"\)', row)
        if not match:
            raise ValueError(f"invalid fixed account in {source}: {row}")
        name, uid, fields = match.groups()
        passwd.append(f"{name}:x:{uid}:{uid}:{fields}\n")
        group.append(f"{name}:x:{uid}:\n")
    return "".join(passwd), "".join(group)


PASSWD, GROUP = fixed_accounts()
# The graphical session's programs, and the gate's stand-in for them.
SESSION_PROGRAMS = ("compositor", "wlgreeter", "wldesktop")
SESSION_STAND_IN = "session-stand-in"
# The native desktop is composed by another program under the same service.
COMPOSITORS = {"wayland": "compositor", "native": "window-compositor"}
USERLAND_TESTS = "usr/share/userland-tests"
USERLAND_SCRIPTS = ("sh-acceptance.sh", "busybox-suite.sh", "vim-check.sh")

# The version of the images and of the packages tools/build_release.py makes.
VERSION = "0.1.0-alpha.2"
OS_RELEASE = f"""NAME=ObfuscationOS
ID=obfuscationos
VERSION_ID={VERSION}
PRETTY_NAME="ObfuscationOS {VERSION}"
"""

# Enrollment is explicit. Images never contain an imported account or password.
ACCOUNT_DATABASE_SEED = b"OKACCOUNTS 1\nstate unconfigured\n"


def copy_admitted(build: Path, manifest: dict, relative: str, target: Path, mode: int) -> None:
    shutil.copyfile(build / relative, target)
    if hashlib.sha256(target.read_bytes()).hexdigest() != manifest["files"][relative]:
        raise SystemExit(f"file changed during staging: {relative}")
    target.chmod(mode)


def stage_userland(out: Path, build: Path, manifest: dict, *, tests: bool, project: Path) -> None:
    """Install the admitted musl multicall program as the default /bin contents."""
    name = manifest["name"]
    program = out / "bin" / name
    copy_admitted(build, manifest, f"stage/bin/{name}", program, 0o755)
    for applet in manifest["applets"]:
        (out / "bin" / applet).symlink_to(name)
    for relative, text in (("etc/passwd", PASSWD), ("etc/group", GROUP)):
        (out / relative).write_text(text, encoding="ascii")
        (out / relative).chmod(0o644)
    for database in ("services", "protocols"):
        target = out / "etc" / database
        shutil.copyfile(project / "config" / database, target)
        target.chmod(0o644)
    licenses = out / "usr/share/licenses" / name
    licenses.mkdir()
    licenses.chmod(0o755)
    for entry in ("LICENSE", "NOTICES"):
        copy_admitted(build, manifest, f"stage/share/licenses/{name}/{entry}", licenses / entry, 0o644)
    if not tests:
        return
    # The upstream suite runs from <bindir>/testsuite with <bindir>/busybox and
    # <bindir>/.config (testsuite/runtest); <bindir> is writable on the root.
    share = out / "usr/share" / name
    share.mkdir()
    share.chmod(0o755)
    prefix = f"stage/share/{name}/"
    for relative in sorted(manifest["files"]):
        if relative.startswith(prefix):
            target = share / relative.removeprefix(prefix)
            for parent in reversed(target.relative_to(share).parents):
                if not (share / parent).exists():
                    (share / parent).mkdir()
                    (share / parent).chmod(0o755)
            mode = 0o755 if (build / relative).stat().st_mode & 0o111 else 0o644
            copy_admitted(build, manifest, relative, target, manifest.get("modes", {}).get(relative, mode))
    (share / name).symlink_to("/bin/" + name)
    for script in USERLAND_SCRIPTS:
        target = out / USERLAND_TESTS / script
        shutil.copyfile(project / "tests/userland" / script, target)
        target.chmod(0o644)


def stage_vim(out: Path, build: Path, manifest: dict) -> None:
    from build_vim import LINKS
    for name in sorted(manifest["files"]):
        target = out / name.removeprefix("stage/")
        for parent in reversed(target.relative_to(out).parents):
            if not (out / parent).exists():
                (out / parent).mkdir()
                (out / parent).chmod(0o755)
        copy_admitted(build, manifest, name, target, 0o755 if name == "stage/bin/vim" else 0o644)
    for name in LINKS:
        (out / "bin" / name).symlink_to("vim")


def stage_desktop(out: Path, args, builds: dict) -> None:
    """Strip the remaining symbols from the verified desktop programs and
    stage their data under /usr/share (docs/DESKTOP_APPS.md)."""
    desktop = builds["desktop"]
    if desktop:
        for source, digest in desktop["sources"].items():
            if source.startswith("apps/gui/entries/") and source.endswith(".desktop"):
                entry = "stage/share/applications/" + Path(source).name
                if desktop["files"].get(entry) != digest:
                    raise SystemExit(f"missing or changed desktop launcher: {entry}")
        if "apps/gui/entries/help.desktop" in desktop["sources"]:
            from build_desktop import guide_pages
            for name, page in guide_pages().items():
                relative = f"stage/share/desktop-apps/{name}"
                if desktop["files"].get(relative) != hashlib.sha256(page.encode("utf-8")).hexdigest():
                    raise SystemExit(f"missing or changed desktop guide: {relative}")
    # objcopy must read the very bytes we verified, even during a concurrent rebuild.
    with tempfile.TemporaryDirectory() as directory:
        for component in ("compositor", "desktop"):
            manifest = builds[component]
            if not manifest:
                continue
            build = getattr(args, component + "_build").resolve()
            for name in ([COMPOSITORS[args.desktop_backend]] if component == "compositor" else manifest["programs"]):
                if name == "wlinstall" and not getattr(args, "setup", False):
                    continue
                source, target = Path(directory) / name, out / "bin" / name
                copy_admitted(build, manifest, f"stage/bin/{name}", source, 0o600)
                with source.open("rb") as program:
                    identity = program.read(9)
                subprocess.run([str(args.objcopy), "--strip-all", str(source), str(target)], check=True)
                with target.open("rb") as program:
                    if len(identity) != 9 or identity[7] != 3 or program.read(9) != identity:
                        raise SystemExit(f"{name}: stripping lost the Linux personality mark or ELF identity")
                target.chmod(0o755)
    # The compositor's keymap sources (/usr/share/X11/xkb, its default
    # --xkb-root), and the desktop's fonts, licences and samples.
    for name in ("compositor", "desktop"):
        if not builds[name]:
            continue
        build = getattr(args, name + "_build").resolve()
        for relative in sorted(builds[name]["files"]):
            if not relative.startswith("stage/share/"):
                continue
            target = out / "usr" / Path(relative).relative_to("stage")
            for directory in reversed(target.relative_to(out).parents):
                if directory != Path("."):
                    (out / directory).mkdir(exist_ok=True)
                    (out / directory).chmod(0o755)
            source = build / relative
            # The window compositor brings the title fonts, which are the desktop's too.
            if name == "desktop" and args.desktop_backend == "native" and \
                    builds["compositor"]["files"].get(relative) == builds[name]["files"][relative]:
                continue
            if source.is_symlink() or target.exists():
                raise SystemExit(f"invalid or duplicate desktop file: {relative}")
            copy_admitted(build, builds[name], relative, target, 0o644)


def stage_time_zone(out: Path) -> None:
    """Musl's default path. The target appears on setup or the first change."""
    (out / "etc/okgui").mkdir(exist_ok=True)
    (out / "etc/okgui").chmod(0o755)
    (out / "etc/localtime").symlink_to("okgui/localtime")


def stage_desktop_session(out: Path, project: Path, stand_in: Path | None) -> None:
    """The graphical service graph's device policy, and with a stand-in the
    programs scripts/test_desktop_services.py runs in the session's place."""
    if not stand_in:
        # An exhausted desktop volume must still boot to the account form.
        for name in ("sys", "proc"):
            (out / name).mkdir()
            (out / name).chmod(0o755)
        stage_time_zone(out)
    policy = out / "etc/devd.conf"
    policy.write_bytes((project / "config/devd-desktop.conf").read_bytes())
    policy.chmod(0o644)
    if stand_in:
        for name in SESSION_PROGRAMS + (SESSION_STAND_IN,):
            shutil.copyfile(stand_in, out / "bin" / name)
            (out / "bin" / name).chmod(0o755)


# getty shows /etc/issue on the serial console before each login.
ISSUE = """ObfuscationOS
The desktop is on the display. This is the console login.
"""
ISSUE_NO_DESKTOP = """ObfuscationOS
This image has no desktop. Log in here, on the serial console.
"""


def console_service_config(config: bytes, network: bool) -> bytes:
    """services-login.conf, with netd in an image that has it."""
    return config + (b"# netd is present because the network programs are.\nservice netd simple /bin/netd - 0 0\n" if network else b"")


def desktop_service_config(config: bytes, network: bool, backend: str = "wayland") -> bytes:
    """Select the compositor, native mixer and optional network service."""
    line = b"\nservice compositor notify /bin/compositor sessiond 71 71\n"
    if config.count(line) != 1:
        raise SystemExit("the desktop service configuration names no compositor")
    config = config.replace(line, line.replace(b"/bin/compositor", b"/bin/" + COMPOSITORS[backend].encode()))
    lines = config.split(b"\n")
    kept = [line for line in lines if network or not line.startswith(b"service netd ")]
    if len(lines) - len(kept) != (0 if network else 1):
        raise SystemExit("the desktop service configuration names no netd service")
    mixer = b"service audiod simple /bin/audiod sessiond 73 73"
    if kept.count(mixer) != 1:
        raise SystemExit("the desktop service configuration lacks the session mixer")
    if backend != "native":
        kept.remove(mixer)
    return b"\n".join(kept)


def seed_licenses(root: Path, seed: dict) -> bytes:
    """Bind each public licence to the manifest that pkg also saves at installation."""
    labels = []
    for name, item in sorted(seed["sources"]["catalogue"]["packages"].items()):
        with (root / "var/pkg/repo" / name).open("rb") as archive:
            archive.readline()
            size = int(archive.readline().split()[1])
            digest = hashlib.sha256(archive.read(size)).hexdigest()
        labels.append(f"{digest} {item['license']}\n")
    return "".join(labels).encode("ascii")


def stage_packages(out: Path, build: Path, manifest: dict, *, fixtures: bool) -> None:
    """Stage public keys and the signed seed, or full-profile gate fixtures."""
    if manifest["key"]["source"] == "public":
        from package_seed import product_keys
        product_keys(manifest["key"]["trusted"])
    elif not fixtures:
        raise SystemExit("release images require public-only package inputs")
    copy_admitted(build, manifest, "stage/bin/pkg", out / "bin/pkg", 0o755)
    for relative in ("etc/pkg", "etc/pkg/keys"):
        (out / relative).mkdir()
        (out / relative).chmod(0o755)
    if manifest["key"]["source"] == "public":
        for relative in ("var", "var/pkg", "var/pkg/repo"):
            (out / relative).mkdir(exist_ok=True)
            (out / relative).chmod(0o755)
        for name in manifest["files"]:
            if name != "stage/bin/pkg":
                copy_admitted(build, manifest, name, out / name.removeprefix("stage/"), 0o644)
        licenses = out / "etc/pkg/licenses"
        licenses.write_bytes(seed_licenses(out, manifest["seed"]))
        licenses.chmod(0o644)
        (out / "var/pkg/serial").write_text(f"{manifest['seed']['serial']}\n")
        (out / "var/pkg/serial").chmod(0o644)
        return
    key = f"etc/pkg/keys/{manifest['key']['id']}.pub"
    copy_admitted(build, manifest, f"stage/{key}", out / key, 0o644)
    (out / "srv").mkdir()
    (out / "srv").chmod(0o755)
    for repository in manifest["repositories"]:
        (out / "srv" / repository).mkdir()
        (out / "srv" / repository).chmod(0o755)
        for item in sorted((build / "stage/srv" / repository).iterdir()):
            copy_admitted(build, manifest, item.relative_to(build).as_posix(),
                          out / "srv" / repository / item.name, 0o644)


def linux_drivers(args: argparse.Namespace) -> dict[str, Path]:
    """The driver packages by their names in the boot archive, where the kernel looks for them."""
    packages = {"linux-net.okdrv": args.linux_network_driver, "linux-gpu.okdrv": args.linux_graphics_driver}
    return {name: package for name, package in packages.items() if package}


def stage_linux_drivers(args: argparse.Namespace, out: Path) -> None:
    for name, package in linux_drivers(args).items():
        shutil.copyfile(package, out / "lib/modules" / name)
        (out / "lib/modules" / name).chmod(0o644)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--apps-dir", required=True)
    parser.add_argument("--setup", action="store_true")
    parser.add_argument("--out", required=True)
    parser.add_argument("--managed-init-build", type=Path)
    parser.add_argument("--managed-init-manifest-sha256")
    parser.add_argument("--service-graph-build", type=Path)
    parser.add_argument("--service-graph-manifest-sha256")
    parser.add_argument("--arch")
    parser.add_argument("--mode", choices=("debug", "release"))
    parser.add_argument("--kernel-sdk", type=Path)
    ports_set.add_options(parser)
    image_inputs.add_options(parser)
    wayland_stage.add_options(parser)
    parser.add_argument("--console-login", action="store_true")
    parser.add_argument("--profile", choices=("full", "rescue", "product-boot", "release"), default="full",
                        help="full: every program and test; rescue: okcrt only (SimpleFS); release: no acceptance programs")
    parser.add_argument("--userland-build", type=Path, help="Explicit static musl userland port build (ports/busybox)")
    parser.add_argument("--userland-manifest-sha256")
    parser.add_argument("--vim-build", type=Path)
    parser.add_argument("--vim-manifest-sha256")
    parser.add_argument("--net-services-build", type=Path,
                        help="Explicit static musl network programs build (tools/build_net_services.py)")
    parser.add_argument("--net-services-manifest-sha256")
    parser.add_argument("--compositor-build", type=Path,
                        help="full, release: explicit compositor build (tools/build_compositor.py), staged as /bin/compositor")
    parser.add_argument("--compositor-manifest-sha256")
    parser.add_argument("--desktop-build", type=Path,
                        help="full, release: explicit desktop applications build (tools/build_desktop.py), with the compositor")
    parser.add_argument("--desktop-manifest-sha256")
    parser.add_argument("--desktop-backend", choices=("wayland", "native"), default="wayland",
                        help="which window system the compositor and desktop builds are for")
    parser.add_argument("--desktop-session", action="store_true",
                        help="full, release: boot the graphical service graph (config/services-desktop.conf) with the console login")
    parser.add_argument("--no-desktop", action="store_true",
                        help="full: the distribution image of a configuration without the desktop builds: the console "
                             "login, which says so")
    parser.add_argument("--session-stand-ins", action="store_true",
                        help="with --desktop-session: the gate's stand-ins instead of the compositor and desktop builds")
    parser.add_argument("--objcopy", type=Path, help="The profile's objcopy, to stage desktop programs without symbols")
    parser.add_argument("--shared-musl-build", type=Path,
                        help="Explicit dynamic musl loader and guest programs (tools/build_shared_musl_tests.py)")
    parser.add_argument("--shared-musl-manifest-sha256")
    parser.add_argument("--packages-build", type=Path,
                        help="Explicit package manager build (tools/build_packages.py)")
    parser.add_argument("--packages-manifest-sha256")
    parser.add_argument("--audio-probe", action="store_true", help="Stage the native playback acceptance probe")
    parser.add_argument("--acceptance", action="store_true", help="The image boots native startup acceptance")
    parser.add_argument("--driver-module", type=Path, action="append", default=[],
                        help="boot archive: a native driver module (NAME.okmod) staged as /lib/modules/NAME.okmod")
    for kind, name in (("network", "linux-net"), ("graphics", "linux-gpu")):
        parser.add_argument(f"--linux-{kind}-driver", type=Path,
                            help=f"boot archive: the {kind} driver package (.okdrv) staged as /lib/modules/{name}.okdrv, "
                                 "where a kernel with driver domains looks for it")
    args = parser.parse_args()

    try:
        external = ports_set.select(args, desktop=bool(args.compositor_build))
        stages = image_inputs.selections(args)
        staged_wayland = wayland_stage.selected(args)
        if staged_wayland and (not args.compositor_build or args.desktop_backend != "wayland"):
            raise ValueError("Wayland stage requires a Wayland compositor build")
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise SystemExit(str(error)) from error
    if stages and args.profile in ("rescue", "product-boot"):
        raise SystemExit("boot and rescue profiles cannot consume image stages")
    if args.profile == "release" and args.mode == "debug":
        raise SystemExit("release images require release mode")
    for name, (directory, pin) in stages.items():
        prefix = "userland" if name == "busybox" else name
        if getattr(args, prefix + "_build") is not None or getattr(args, prefix + "_manifest_sha256") is not None:
            raise SystemExit(f"choose only one {name} build or stage")
        setattr(args, prefix + "_build", directory)
        setattr(args, prefix + "_manifest_sha256", pin)
    if bool(args.userland_build) != bool(args.userland_manifest_sha256):
        raise SystemExit("userland build and exact manifest hash must be supplied together")
    if args.audio_probe and (args.acceptance or args.profile != "full" or args.console_login or args.desktop_session or args.no_desktop):
        raise SystemExit("the audio probe requires a full maintenance tree")
    if args.driver_module and args.profile not in ("rescue", "product-boot"):
        raise SystemExit("driver modules require the rescue or product-boot tree")
    for package in linux_drivers(args).values():
        if not args.driver_module:
            raise SystemExit("a Linux driver package requires the driver modules")
        with package.open("rb") as head:
            if head.read(4) != b"LLEX":
                raise SystemExit(f"not a driver package: {package}")
    for module in args.driver_module:
        if module.suffix != ".okmod" or not module.is_file():
            raise SystemExit(f"driver module is not an existing .okmod file: {module}")
    if args.profile == "product-boot":
        if not args.driver_module or args.acceptance:
            raise SystemExit("the product boot archive requires drivers and no startup acceptance")
        out = Path(args.out)
        if out.exists():
            shutil.rmtree(out)
        (out / "lib/modules").mkdir(parents=True)
        for directory in (out, out / "lib", out / "lib/modules"):
            directory.chmod(0o755)
        for module in args.driver_module:
            target = out / "lib/modules" / module.name
            shutil.copyfile(module, target)
            target.chmod(0o644)
        stage_linux_drivers(args, out)
        return 0
    if args.profile == "rescue" and (args.userland_build or args.vim_build):
        raise SystemExit("the rescue profile carries okcrt programs only")
    if bool(args.net_services_build) != bool(args.net_services_manifest_sha256):
        raise SystemExit("net-services build and exact manifest hash must be supplied together")
    if args.profile == "rescue" and args.net_services_build:
        raise SystemExit("the rescue profile carries okcrt programs only")
    if args.console_login and args.net_services_build:
        raise SystemExit("the console login product admits an exact program inventory without network programs")
    if bool(args.compositor_build) != bool(args.compositor_manifest_sha256) or \
            bool(args.desktop_build) != bool(args.desktop_manifest_sha256):
        raise SystemExit("compositor and desktop builds need their exact manifest hashes")
    if args.desktop_build and not args.compositor_build:
        raise SystemExit("the desktop applications are staged with the compositor they run under")
    if args.compositor_build and (args.profile == "rescue" or args.console_login or not args.arch or not args.objcopy):
        raise SystemExit("the desktop is staged in the full and release trees only, with --arch and --objcopy")
    if args.session_stand_ins and (not args.desktop_session or args.compositor_build or args.profile != "full"):
        raise SystemExit("the session stand-ins replace the desktop builds of a full tree with --desktop-session")
    if args.desktop_session and (args.profile == "rescue" or args.console_login or args.acceptance or
                                 args.managed_init_build or args.service_graph_build):
        raise SystemExit("the desktop session needs the full tree or release profile with the ordinary native PID1 and no "
                         "startup acceptance")
    if args.no_desktop and (args.desktop_session or args.desktop_build or args.compositor_build or args.profile != "full" or
                            args.console_login or args.acceptance or args.managed_init_build or args.service_graph_build):
        raise SystemExit("an image without a desktop is staged in the full tree with the ordinary native PID1, "
                         "no desktop builds and no startup acceptance")
    if args.desktop_session and not args.session_stand_ins and not (args.desktop_build and args.userland_build):
        raise SystemExit("the desktop session needs the compositor, desktop and userland builds")
    if bool(args.shared_musl_build) != bool(args.shared_musl_manifest_sha256):
        raise SystemExit("shared musl build and exact manifest hash must be supplied together")
    if args.shared_musl_build and (args.profile != "full" or args.console_login):
        raise SystemExit("the shared musl loader and its guest programs join the full profile only")
    if bool(args.packages_build) != bool(args.packages_manifest_sha256):
        raise SystemExit("packages build and exact manifest hash must be supplied together")
    if args.profile == "rescue" and args.packages_build:
        raise SystemExit("the rescue profile carries okcrt programs only")
    if args.console_login and args.packages_build:
        raise SystemExit("the console login product admits an exact program inventory without the package manager")
    if args.profile == "release" and args.acceptance:
        raise SystemExit("the release profile omits the acceptance programs that startup acceptance runs")

    if bool(args.managed_init_build) != bool(args.managed_init_manifest_sha256):
        raise SystemExit("managed init build and exact manifest hash must be supplied together")
    if bool(args.service_graph_build) != bool(args.service_graph_manifest_sha256):
        raise SystemExit("service graph build and exact manifest hash must be supplied together")
    if args.managed_init_build and args.service_graph_build:
        raise SystemExit("only one explicit production init profile may be installed")
    if args.console_login and (args.managed_init_build or args.service_graph_build):
        raise SystemExit("native console login requires the ordinary native PID1")
    project = Path(__file__).resolve().parent.parent
    service_config = service_config_snapshot(project / "config" /
        ("services-login.conf" if args.console_login or args.no_desktop else "services-desktop.conf" if args.desktop_session
         else "services.conf"))
    if args.desktop_session:
        service_config = desktop_service_config(service_config, bool(args.net_services_build), args.desktop_backend)
    if args.no_desktop:
        service_config = console_service_config(service_config, bool(args.net_services_build))
    if args.console_login and service_config != CONSOLE_SERVICES:
        raise SystemExit("native console login requires the exact selected service configuration")
    hosts = hosts_snapshot(project / "config/hosts")
    # getty and login on the console, under the PID1 that falls back to them.
    login_console = args.console_login or args.desktop_session or args.no_desktop
    apps = APPS + ("getty", "login") if login_console else APPS
    if args.audio_probe:
        apps += ("audio-probe",)
    if args.profile == "release":
        apps = tuple(app for app in apps if app not in ACCEPTANCE_APPS)
    mode = "release" if args.profile == "release" else args.mode
    if bool(args.vim_build) != bool(args.vim_manifest_sha256) or args.vim_build and not args.userland_build:
        raise SystemExit("supply the Vim build and its manifest pin together, and with the musl userland")
    library = None
    if stages or staged_wayland:
        try:
            musl_pin, tools = image_inputs.admit_sdk(args, args.kernel_sdk, VERSION)
            library = wayland_stage.admit(args)
        except (ValueError, OSError, KeyError, TypeError) as error:
            raise SystemExit(f"stage SDK or library admission failed: {error}") from error
    userland = None
    if args.userland_build:
        import build_vim
        from ports import admit as admit_port
        if not args.arch:
            raise SystemExit("userland requires an explicit architecture")
        try:
            def admit(name, build, pin, expected_mode, local):
                if name in stages:
                    return image_inputs.admit_image(name, build, pin, args.arch, expected_mode,
                                                    args.stage_app_sdk_manifest_sha256, musl_pin)
                data = local(build, pin, args.arch, expected_mode)
                if stages or library:
                    image_inputs.check_peer(data, musl_pin, tools)
                return data

            userland = admit("busybox", args.userland_build, args.userland_manifest_sha256, mode, admit_port)
            vim = args.vim_build and admit("vim", args.vim_build, args.vim_manifest_sha256,
                                           userland["mode"], build_vim.admit)
            if vim and vim["musl_manifest_sha256"] != userland.get("musl_manifest_sha256"):
                raise ValueError("Vim and BusyBox require the same musl build")
            if vim and set(userland["applets"]).intersection(("vim", *build_vim.LINKS)):
                raise ValueError("userland applets would displace Vim")
        except (ValueError, OSError, KeyError, TypeError) as error:
            raise SystemExit(f"userland admission failed: {error}") from error
        reserved = sorted(set(userland["applets"]) & set(OKCRT_RESERVED))
        if reserved:
            raise SystemExit("userland applets would displace okcrt programs kept by decision 0001: " + ", ".join(reserved))
    net_services = None
    if args.net_services_build:
        from build_net_services import admit as admit_net_services
        if not args.arch:
            raise SystemExit("net-services requires an explicit architecture")
        try:
            net_services = admit_net_services(args.net_services_build, args.net_services_manifest_sha256, args.arch, mode)
        except ValueError as error:
            raise SystemExit(str(error)) from error
        taken = sorted(set(net_services["programs"]) & (set(userland["applets"] if userland else ()) | set(APPS)))
        if taken:
            raise SystemExit("network programs would replace existing programs: " + ", ".join(taken))
    desktop = None
    if args.compositor_build:
        if args.desktop_backend == "native":
            from build_window_compositor import admit as admit_compositor
        else:
            from build_compositor import admit as admit_compositor
        from build_desktop import admit as admit_desktop
        try:
            options = {"stage_pin": library.pin} if library else {}
            compositor = admit_compositor(args.compositor_build, args.compositor_manifest_sha256, args.arch, mode, **options)
            desktop = admit_desktop(args.desktop_build, args.desktop_manifest_sha256, args.arch, mode,
                                    args.desktop_backend, **options) \
                if args.desktop_build else None
            if library:
                library.check_build(compositor, wayland_stage.SERVER + wayland_stage.CLIENT)
                if desktop:
                    library.check_build(desktop, wayland_stage.CLIENT)
        except ValueError as error:
            raise SystemExit(str(error)) from error
        programs = [COMPOSITORS[args.desktop_backend]] + (desktop["programs"] if desktop else [])
        taken = sorted(set(programs) & (set(userland["applets"] if userland else ()) | set(APPS) |
                                        set(net_services["programs"] if net_services else ())))
        if taken:
            raise SystemExit("desktop programs would replace existing programs: " + ", ".join(taken))
        lacking = {COMPOSITORS[args.desktop_backend], *SESSION_PROGRAMS[1:]} - set(programs)
        if args.desktop_session and lacking:
            raise SystemExit("the desktop build lacks a program of the session: " + ", ".join(sorted(lacking)))
        desktop = {"compositor": compositor, "desktop": desktop}
    shared_musl = None
    if args.shared_musl_build:
        from build_shared_musl_tests import admit as admit_shared_musl
        if not args.arch:
            raise SystemExit("shared musl requires an explicit architecture")
        try:
            shared_musl = admit_shared_musl(args.shared_musl_build, args.shared_musl_manifest_sha256, args.arch)
        except ValueError as error:
            raise SystemExit(str(error)) from error
    if args.profile == "release" and args.desktop_session and not args.packages_build:
        raise SystemExit("product desktop requires pkg and a signed seed")
    packages = None
    if args.packages_build:
        from build_packages import admit as admit_packages
        if not args.arch:
            raise SystemExit("packages require an explicit architecture")
        try:
            packages = admit_packages(args.packages_build, args.packages_manifest_sha256, args.arch, mode)
            if "seed" in packages:
                ports_set.check_seed(external, args.ports_set_manifest_sha256, packages["seed"]["sources"]["catalogue"])
            if "busybox" in stages:
                image_inputs.check_seed(args.packages_build, packages, userland["applets"])
            if args.profile == "release" and packages["key"]["source"] != "public":
                raise SystemExit("release images require public-only package inputs")
        except ValueError as error:
            raise SystemExit(str(error)) from error
        taken = sorted({"pkg"} & (set(userland["applets"] if userland else ()) | set(APPS) |
                                  set(net_services["programs"] if net_services else ())))
        if taken:
            raise SystemExit("the package manager would replace existing programs: " + ", ".join(taken))
    if stages or library:
        try:
            for peer in (net_services, packages, *(desktop or {}).values()):
                if peer:
                    image_inputs.check_peer(peer, musl_pin, tools)
        except ValueError as error:
            raise SystemExit(str(error)) from error
    managed_elf = None
    if args.managed_init_build:
        if not args.arch:
            raise SystemExit("managed init requires an explicit architecture")
        build = args.managed_init_build.resolve()
        manifest_path = build / "manifest.json"
        manifest_bytes = manifest_path.read_bytes()
        expected = args.managed_init_manifest_sha256
        if not re.fullmatch(r"[0-9a-f]{64}", expected) or hashlib.sha256(manifest_bytes).hexdigest() != expected:
            raise SystemExit("managed init manifest hash mismatch")
        manifest = json.loads(manifest_bytes)
        project = Path(__file__).resolve().parent.parent
        source = project / "apps/init/pid1.c"
        policy = project / "apps/init/pid1_policy.h"
        linker = project / "tests/musl/bootstrap.ld"
        dependencies = manifest.get("project_source_dependencies")
        if (manifest.get("schema_version") != 1 or manifest.get("status") != "built-not-executed" or
                manifest.get("executed") is not False or manifest.get("architecture") != args.arch or
                manifest.get("source_mode") != "debug" or manifest.get("mode") != "debug" or
                manifest.get("probe_sha256") != hashlib.sha256(source.read_bytes()).hexdigest() or
                manifest.get("linker_script_sha256") != hashlib.sha256(linker.read_bytes()).hexdigest() or
                not isinstance(manifest.get("personality"), dict) or
                manifest["personality"].get("elf_osabi") != 3 or
                dependencies != {"apps/init/pid1.c": hashlib.sha256(source.read_bytes()).hexdigest(),
                                 "apps/init/pid1_policy.h": hashlib.sha256(policy.read_bytes()).hexdigest()}):
            raise SystemExit("managed init build is not the pinned production source/architecture/musl profile")
        managed_elf = build / "bootstrap.elf"
        payload = managed_elf.read_bytes()
        if hashlib.sha256(payload).hexdigest() != manifest.get("elf_sha256"):
            raise SystemExit("managed init ELF does not match its audited build")
        try:
            identity = inspect_managed_init_elf(payload, args.arch)
        except ValueError as error:
            raise SystemExit(str(error)) from error
        if manifest.get("elf") != identity:
            raise SystemExit("managed init ELF identity differs from build manifest")

    if args.service_graph_build:
        from service_graph_build import admit
        if not args.arch: raise SystemExit("service graph requires an explicit architecture")
        try:
            managed_elf = admit(args.service_graph_build, args.service_graph_manifest_sha256,
                                args.arch, project, configuration=service_config)
        except ValueError as error:
            raise SystemExit(str(error)) from error

    if args.setup:
        if not args.desktop_session or args.session_stand_ins or "wlinstall" not in desktop["desktop"]["programs"]:
            raise SystemExit("setup requires a desktop build with wlinstall")
        apps = (*apps, "setupd")
    apps_dir = Path(args.apps_dir)

    def source(app: str) -> Path:
        # A login tree's PID1 is built with the getty fallback manifest.
        return apps_dir / ("init-login.elf" if app == "init" and login_console else f"{app}.elf")

    for app in apps:
        src = source(app)
        if not src.is_file():
            raise SystemExit(f"missing app: {src}")
    if args.desktop_session and not args.session_stand_ins:
        # The native daemons identify their protocols in the readiness record.
        display = {"wayland": "OKCOMP1-ready", "native": "windows-3"}[args.desktop_backend]
        if (desktop["compositor"].get("session_protocols") != [display, "OKSEAT1-revoked"] or
                desktop["desktop"].get("session_protocols") != ["OKSESS1-enroll-login", "desktop-start-fd"] or
                f" protocols={display},OKSESS1-enroll-login,desktop-start-fd\0".encode()
                not in source("sessiond").read_bytes() or
                b" protocols=OKSEAT1-revoked\0" not in source("seatd").read_bytes()):
            raise SystemExit("incompatible graphical session protocols: rebuild the native and graphical programs")
        mode = userland.get("mode")
        if mode not in ("debug", "release") or any(peer.get("mode") != mode for peer in desktop.values()):
            raise SystemExit("graphical session build modes differ")
    stand_in = apps_dir / f"{SESSION_STAND_IN}.elf" if args.session_stand_ins else None
    if stand_in and not stand_in.is_file():
        raise SystemExit(f"missing session stand-in: {stand_in}")
    out = Path(args.out)
    if out.exists():
        shutil.rmtree(out)

    bin_dir = out / "bin"
    etc_dir = out / "etc"
    out.mkdir(parents=True)
    out.chmod(0o755)
    # Host umask and SGID ancestry must not choose guest directory permissions.
    directories = ["bin", "etc", "boot", "home", "root", "run", "dev", "tmp", "var", "var/log"]
    if userland:
        directories += ["rescue", "usr", "usr/share", "usr/share/licenses"]
        if args.profile == "full":
            directories.append(USERLAND_TESTS)
    if args.driver_module:
        directories += ["lib", "lib/modules"]
    for relative in directories:
        directory = out / relative
        directory.mkdir()
        directory.chmod(0o1777 if relative == "tmp" else 0o700 if relative in ("root", "var/log") else 0o755)

    applets = set(userland["applets"]) if userland else set()
    for app in apps:
        src = source(app)
        # An okcrt tool whose name a musl applet takes stays reachable as rescue.
        dst = out / "init" if app == "init" else out / "rescue" / app if app in applets else bin_dir / app
        shutil.copy2(src, dst)
        dst.chmod(0o755)
    if userland:
        stage_userland(out, args.userland_build.resolve(), userland, tests=args.profile == "full", project=project)
        if vim:
            stage_vim(out, args.vim_build.resolve(), vim)

    if net_services:
        build = args.net_services_build.resolve()
        for program in net_services["programs"]:
            copy_admitted(build, net_services, f"stage/bin/{program}", bin_dir / program, 0o755)
        config = "netd-product.conf" if args.profile == "release" else "netd.conf"
        shutil.copyfile(project / "config" / config, etc_dir / "netd.conf")
        (etc_dir / "netd.conf").chmod(0o644)
        # Follow lease renewals without giving netd ownership of /etc.
        (etc_dir / "resolv.conf").symlink_to("../run/netd/resolv.conf")

    if desktop:
        stage_desktop(out, args, desktop)
    if args.desktop_session:
        stage_desktop_session(out, project, stand_in)
    elif userland or shared_musl or packages or net_services:
        # The minimal okcrt boot archive cannot encode symbolic links.
        stage_time_zone(out)
    if shared_musl:
        from build_shared_musl_tests import stage as stage_shared_musl
        stage_shared_musl(args.shared_musl_build, shared_musl, out)
    if packages:
        stage_packages(out, args.packages_build.resolve(), packages, fixtures=args.profile == "full")

    if managed_elf:
        shutil.copy2(managed_elf, out / "init")
        (out / "init").chmod(0o755)

    (etc_dir / "os-release").write_text(OS_RELEASE, encoding="utf-8")
    (etc_dir / "os-release").chmod(0o644)
    (etc_dir / "services.conf").write_bytes(service_config)
    (etc_dir / "services.conf").chmod(0o644)
    (etc_dir / "hosts").write_bytes(hosts)
    (etc_dir / "hosts").chmod(0o644)
    (etc_dir / "accounts.db").write_bytes(ACCOUNT_DATABASE_SEED)
    (etc_dir / "accounts.db").chmod(0o600)
    if args.desktop_session or args.no_desktop:
        (etc_dir / "issue").write_text(ISSUE_NO_DESKTOP if args.no_desktop else ISSUE, encoding="ascii")
        (etc_dir / "issue").chmod(0o644)
    if login_console:
        (out / "var/log/system.log").write_bytes(CHECKPOINT0)
        (out / "var/log/system.log").chmod(0o600)
    # Driver modules are loaded from the boot archive while it is the root
    # (modules/boot/driver_modules.cpp), before the disk root is mounted.
    for module in args.driver_module:
        shutil.copy2(module, out / "lib" / "modules" / module.name)
        (out / "lib" / "modules" / module.name).chmod(0o644)
    stage_linux_drivers(args, out)
    extras = [name for name, present in (("musl userland", userland), ("network programs", net_services),
                                         ("the shared musl loader", shared_musl),
                                         ("package manager", packages),
                                         ("the desktop session", args.desktop_session)) if present]
    if args.no_desktop:
        extras.append("NO DESKTOP (the console login only)")
    print(f"[rootfs] staged {args.profile} profile{' with ' + ' and '.join(extras) if extras else ''}: {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
