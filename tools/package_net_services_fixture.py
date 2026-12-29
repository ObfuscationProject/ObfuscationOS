#!/usr/bin/env python3
"""Package the explicit net-services fixture: the rescue root plus the static
musl network programs (/bin/netd, ip, resolve, sntp, fetch) from an admitted
tools/build_net_services.py build and /etc/netd.conf.

The programs are staged with their debug sections removed (`--objcopy`), so
the embedded boot archive stays small; the manifest records the hashes of the
admitted build and of the staged copies. The fixture keeps /etc/hosts and has
no /etc/resolv.conf, so name resolution uses the servers netd publishes.
scripts/test_net_services.py runs it.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_net_services import PROGRAMS, admit  # noqa: E402

CONFIG = ROOT / "config/netd.conf"
SUPERVISED = ROOT / "config/services-net.conf"


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def wired_echo(build: dict, out: Path, target: Path) -> dict:
    """Use the pinned network build's musl sysroot and toolchain for this fixture alone."""
    import ports
    from build_musl_probe import admit_musl_build
    musl = Path(build["musl_build"])
    if digest(musl / "manifest.json") != build["musl_manifest_sha256"]:
        raise ValueError("wired fixture musl build differs from net-services")
    arch = build["architecture"]
    manifest = admit_musl_build(musl, arch)
    toolchain = ports.fallback_toolchain(Path(build["toolchain"]["bindir"]).parent, arch)
    if toolchain["tool_sha256"] != build["toolchain"]["tool_sha256"]:
        raise ValueError("wired fixture compiler differs from net-services")
    profile = ports.driver_profile(arch, musl, manifest, toolchain, build["frontend"], [], out)
    driver = out / "wired-driver.json"
    driver.write_text(json.dumps(profile))
    source = ROOT / "tests/net/wired_echo.c"
    command = [sys.executable, "-B", str(ROOT / "tools/musl_cc.py"), str(driver), "-std=c11", "-O2",
               "-fno-stack-protector", "-Wall", "-Wextra", "-Werror", str(source), "-o", str(target)]
    subprocess.run(command, check=True)
    target.chmod(0o755)
    return {"source_sha256": digest(source), "command": command}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--mode", required=True)
    parser.add_argument("--net-services-build", type=Path, required=True)
    parser.add_argument("--net-services-manifest-sha256", required=True)
    parser.add_argument("--objcopy", type=Path, required=True)
    parser.add_argument("--rescue-root", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--supervised", action="store_true",
                        help="install config/services-net.conf as /etc/services.conf: PID1 supervises netd")
    parser.add_argument("--wired-echo", action="store_true", help="add the PCI NIC test listener")
    args = parser.parse_args()
    build = admit(args.net_services_build, args.net_services_manifest_sha256, args.arch, args.mode)
    if not args.objcopy.is_file():
        raise SystemExit(f"missing objcopy: {args.objcopy}")
    if not (args.rescue_root / "init").is_file():
        raise SystemExit(f"rescue root is not staged: {args.rescue_root}")
    if args.out.exists():
        shutil.rmtree(args.out)
    root = args.out / "root"
    shutil.copytree(args.rescue_root, root, symlinks=True)
    staged = {}
    for program in PROGRAMS:
        target = root / "bin" / program
        if target.exists():
            raise SystemExit(f"rescue root already has {target.name}")
        subprocess.run([str(args.objcopy), "--strip-debug", str(args.net_services_build / "stage/bin" / program),
                        str(target)], check=True)
        if target.read_bytes()[7] != 3:
            raise SystemExit(f"{program}: stripping lost the Linux personality mark")
        target.chmod(0o755)
        staged[f"/bin/{program}"] = digest(target)
    if args.wired_echo:
        listener = root / "bin/wired-echo"
        echo = wired_echo(build, args.out, listener)
        staged["/bin/wired-echo"] = digest(listener)
    if (root / "etc/resolv.conf").exists():
        raise SystemExit("the fixture must not carry /etc/resolv.conf")
    shutil.copyfile(CONFIG, root / "etc/netd.conf")
    (root / "etc/netd.conf").chmod(0o644)
    if args.supervised:
        sys.path.insert(0, str(ROOT / "tools"))
        from service_manifest_config import snapshot as service_config_snapshot  # noqa: E402
        service_config_snapshot(SUPERVISED)  # the staging validator refuses a malformed manifest
        shutil.copyfile(SUPERVISED, root / "etc/services.conf")
        (root / "etc/services.conf").chmod(0o644)
    archive = args.out / "boot.okar"
    subprocess.run([sys.executable, "-B", str(ROOT / "tools/mkarchive.py"), "--root", str(root), "--out", str(archive)],
                   check=True)
    manifest = {"schema": 1, "fixture": "net-services", "architecture": args.arch, "mode": args.mode,
                "net_services_manifest_sha256": args.net_services_manifest_sha256,
                "admitted_files": build["files"], "staged": staged, "netd_conf_sha256": digest(CONFIG),
                "services": "netd" if args.supervised else None,
                "services_conf_sha256": digest(SUPERVISED) if args.supervised else None,
                "objcopy_sha256": digest(args.objcopy), "archive_sha256": digest(archive)}
    if args.wired_echo:
        manifest["wired_echo"] = echo
    (args.out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"[net-services] packaged {args.arch} programs into {archive}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
