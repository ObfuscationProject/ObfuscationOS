#!/usr/bin/env python3
"""Build and admit the pinned e2fsprogs 1.47.2 host tools.

  e2fsprogs.py build --archive FILE --out DIR [--jobs N]
  e2fsprogs.py admit --build DIR --manifest-sha256 HEX

`build` checks the archive against ports/e2fsprogs/port.json (which must equal
the ledger's `e2fsprogs-secondary` pin), extracts it with a member allowlist,
configures and builds it out of tree with a cleaned environment, and copies
mke2fs, e2fsck, tune2fs, debugfs and dumpe2fs plus the generated mke2fs.conf
into DIR/bin and DIR/etc. DIR/manifest.json records the archive, the commands
with log hashes, every program hash and its version line. The output directory
must be new; a failed build keeps its logs and is labelled build-failed.

`admit` re-hashes a build against its manifest (whose own SHA-256 is the
explicit input) and returns the program paths. Image tools (tools/mkext4.py)
take a build only through admit. These are host tools for making images; the
guest-side port (ports/e2fsprogs) stays planned until the configure recipe and
a guest run exist.
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path, PurePosixPath

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ports/e2fsprogs/port.json"
LEDGER = ROOT / "docs/plans/contracts/ledger.json"
PROGRAMS = {"mke2fs": "misc/mke2fs", "e2fsck": "e2fsck/e2fsck", "tune2fs": "misc/tune2fs",
            "debugfs": "debugfs/debugfs", "dumpe2fs": "misc/dumpe2fs"}
CONFIGURE = ["--disable-nls", "--disable-fsck", "--disable-uuidd", "--disable-fuse2fs",
             "--disable-e2initrd-helper", "--disable-imager", "--disable-defrag", "--without-libarchive"]


def sha(path: Path) -> str:
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def need(condition, message):
    if not condition:
        raise ValueError(message)


def pin() -> dict:
    port = json.loads(PORT.read_text())
    ledger = json.loads(LEDGER.read_text())
    matches = [r for r in ledger["references"] if r.get("id") == "e2fsprogs-secondary"]
    need(len(matches) == 1, "ledger must name exactly one e2fsprogs-secondary reference")
    reference = matches[0]
    need(port["name"] == "e2fsprogs" and port["version"] == reference["version"] == "1.47.2",
         "e2fsprogs port and ledger must both pin 1.47.2")
    need(port["sha256"] == reference["archive_sha256"], "e2fsprogs port and ledger archive pins differ")
    need(port["archive"] == "e2fsprogs-1.47.2.tar.xz", "unexpected e2fsprogs archive name")
    return port


def extract(archive: Path, directory: Path, prefix: str) -> Path:
    with tarfile.open(archive, "r:xz") as stream:
        members = stream.getmembers()
        for member in members:
            name = PurePosixPath(member.name)
            need(name.parts and name.parts[0] == prefix and not name.is_absolute() and ".." not in name.parts,
                 "e2fsprogs archive member outside its prefix: " + member.name)
            need(member.isfile() or member.isdir() or
                 (member.issym() and member.name == prefix + "/RELEASE-NOTES"),
                 "unexpected e2fsprogs archive member type: " + member.name)
        stream.extractall(directory, filter="data")
    return directory / prefix


def clean_env() -> dict:
    env = {"PATH": "/usr/bin:/bin", "LC_ALL": "C", "TZ": "UTC", "SOURCE_DATE_EPOCH": "1732838400",
           "HOME": os.environ.get("HOME", "/nonexistent")}
    return env


def build(args) -> int:
    port = pin()
    archive = Path(args.archive).resolve()
    need(archive.is_file() and sha(archive) == port["sha256"], "e2fsprogs archive differs from its pin")
    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=False)
    manifest = {"schema": 1, "name": "e2fsprogs", "version": port["version"], "status": "building",
                "archive": port["archive"], "archive_sha256": port["sha256"], "configure": CONFIGURE,
                "commands": [], "programs": {}, "host_tool": True}
    path = out / "manifest.json"

    def save():
        path.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")

    save()
    try:
        source = extract(archive, out / "source", "e2fsprogs-" + port["version"])
        work = out / "build"
        work.mkdir()
        compiler = shutil.which("gcc")
        need(compiler, "host gcc required")
        manifest["compiler"] = {"path": str(Path(compiler).resolve()),
                                "version": subprocess.check_output([compiler, "--version"], text=True).splitlines()[0]}
        env = clean_env()
        env["CC"] = manifest["compiler"]["path"]

        def run(label, argv):
            log = out / (label + ".log")
            with log.open("xb") as stream:
                result = subprocess.run([str(a) for a in argv], cwd=work, env=env, stdin=subprocess.DEVNULL,
                                        stdout=stream, stderr=subprocess.STDOUT)
            manifest["commands"].append({"label": label, "argv": [str(a) for a in argv],
                                         "exit_code": result.returncode, "log_sha256": sha(log)})
            save()
            need(result.returncode == 0, f"e2fsprogs {label} failed (see {log})")

        run("configure", [source / "configure", "--prefix=" + str(out / "unused-prefix"), *CONFIGURE])
        run("make", ["make", f"-j{args.jobs}"])
        (out / "bin").mkdir()
        (out / "etc").mkdir()
        for name, relative in PROGRAMS.items():
            target = out / "bin" / name
            shutil.copy2(work / relative, target)
            version = subprocess.run([str(target), "-V"], capture_output=True, text=True, env=env)
            line = (version.stdout + version.stderr).splitlines()[0] if (version.stdout + version.stderr) else ""
            need(port["version"] in line, f"{name} does not report e2fsprogs {port['version']}: {line!r}")
            manifest["programs"][name] = {"path": "bin/" + name, "sha256": sha(target), "version": line}
        shutil.copy2(work / "misc/mke2fs.conf", out / "etc/mke2fs.conf")
        manifest["mke2fs_conf_sha256"] = sha(out / "etc/mke2fs.conf")
        manifest["status"] = "built"
        save()
    except BaseException as error:
        manifest["status"] = "build-failed"
        manifest["error"] = str(error)
        save()
        raise
    print(f"e2fsprogs {port['version']} host tools in {out}; manifest sha256 {sha(path)}")
    return 0


def admit(build_dir: Path, manifest_sha256: str) -> dict:
    """Returns {program: absolute path, 'mke2fs.conf': path} after re-hashing."""
    build_dir = Path(build_dir).resolve()
    manifest_path = build_dir / "manifest.json"
    need(manifest_path.is_file() and sha(manifest_path) == manifest_sha256,
         "e2fsprogs manifest differs from its explicit SHA-256")
    manifest = json.loads(manifest_path.read_text())
    port = pin()
    need(manifest.get("status") == "built" and manifest.get("version") == port["version"] and
         manifest.get("archive_sha256") == port["sha256"], "e2fsprogs build is not the pinned release")
    need(set(manifest.get("programs", {})) == set(PROGRAMS), "e2fsprogs build lacks a required program")
    result = {}
    for name, entry in manifest["programs"].items():
        program = build_dir / entry["path"]
        need(program.is_file() and not program.is_symlink() and sha(program) == entry["sha256"],
             f"e2fsprogs {name} differs from its manifest")
        result[name] = str(program)
    conf = build_dir / "etc/mke2fs.conf"
    need(conf.is_file() and sha(conf) == manifest["mke2fs_conf_sha256"], "e2fsprogs mke2fs.conf differs")
    result["mke2fs.conf"] = str(conf)
    result["version"] = manifest["version"]
    return result


def main(argv) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    b = sub.add_parser("build")
    b.add_argument("--archive", required=True)
    b.add_argument("--out", required=True)
    b.add_argument("--jobs", type=int, default=4)
    a = sub.add_parser("admit")
    a.add_argument("--build", required=True)
    a.add_argument("--manifest-sha256", required=True)
    args = parser.parse_args(argv)
    if args.command == "build":
        return build(args)
    print(json.dumps(admit(Path(args.build), args.manifest_sha256), indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
