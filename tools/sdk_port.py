"""Build trusted local projects and pinned release archives without target execution."""
from __future__ import annotations

import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tarfile

import app_build
import app_sdk
import musl_cc
import okpkg
from static_elf import inspect_static_elf


def unpack(port: dict, archives: Path, work: Path) -> Path:
    name = port["archive"]
    if Path(name).name != name or name in ("", ".."):
        raise ValueError(f"invalid archive name: {name}")
    top = port.get("source_dir", port["name"] + "-" + port["version"])
    if not top or Path(top).name != top or top == ".." or "\\" in top:
        raise ValueError(f"invalid source directory: {top}")
    archive = work / name
    with (archives / name).open("rb") as source, archive.open("xb") as output:
        shutil.copyfileobj(source, output)
    if app_sdk.digest(archive) != port["sha256"]:
        raise ValueError(f"archive checksum mismatch: {name}")
    if port.get("kind") == "file":
        os.utime(archive, (app_build.SOURCE_DATE_EPOCH,) * 2)
        return archive
    dest = work / "source"
    total = 0
    with tarfile.open(archive) as stream:
        for index, item in enumerate(stream):
            path = Path(item.name)
            total += item.size
            if (not path.parts or path.parts[0] != top or ".." in path.parts or "\\" in item.name or
                    not (item.isfile() or item.isdir()) or index >= 20000 or total > 256 * 1024 * 1024):
                raise ValueError(f"invalid archive member: {item.name}")
            target = dest / path
            if item.isdir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                with stream.extractfile(item) as source, target.open("xb") as output:
                    shutil.copyfileobj(source, output)
                target.chmod(item.mode & 0o755)
                # Compilers can read source mtimes for __TIMESTAMP__.
                os.utime(target, (app_build.SOURCE_DATE_EPOCH,) * 2)
    if not (dest / top).is_dir():
        raise ValueError(f"missing source tree: {top}")
    return dest / top


class Builder:
    def __init__(self, root, sdk, driver, out):
        self.sdk_root = root
        self.out = out
        self.linux_target = sdk["toolchain"]["linux_target"]
        self.flags = ["-std=gnu11", "-O2", "-ffunction-sections", "-fdata-sections"]
        if sdk["mode"] == "debug":
            self.flags.append("-g")
        profile = out / "driver.json"
        profile.write_bytes(app_sdk.encoded({**driver, "cxx": sdk["cxx"]}))
        self.commands = out / "commands.jsonl"
        self.commands.touch()
        self.env = {k: os.environ[k] for k in ("TMPDIR", "LC_ALL", "TZ", "SOURCE_DATE_EPOCH") if k in os.environ}
        self.env.update(PATH=f'{root}/bin:{os.environ["PATH"]}', OK_APP_DRIVER=str(profile),
                        OK_APP_COMMANDS=str(self.commands), PKG_CONFIG_LIBDIR=str(root / "cross/pkgconfig"),
                        HOME=str(out), MAKEFLAGS="-j1")

    def run(self, command, cwd):
        subprocess.run(command, cwd=cwd, env=self.env, check=True, stdin=subprocess.DEVNULL)

    def compile(self, source, flags):
        obj = self.out / (source.stem + ".o")
        if obj.exists():
            raise ValueError(f"duplicate object: {obj}")
        self.run(["ok-cc", *self.flags, *flags, "-c", source, "-o", obj], self.out)
        return obj

    def library(self, name, objects):
        path = self.out / name
        self.run(["ok-ar", "rcsD", path, *objects], self.out)
        self.run(["ok-strip", "--strip-debug", "--enable-deterministic-archives", path], self.out)
        return path

    def program(self, name, inputs):
        path = self.out / name
        self.run(["ok-cc", "-static", "-Wl,--gc-sections", *inputs, "-o", path], self.out)
        return path


def build(root, sdk, driver, work, project, archives, commands):
    b = Builder(root, sdk, driver, work)
    system = project["system"]
    if system == "recipe":
        sources = {p["name"]: unpack(p, archives, work) for p in project["archives"]}
        files = runpy.run_path("recipe.py")["build"](b, **sources)
        for port in sources:
            if not any(path.startswith(f"share/licenses/{port}/") for path in files):
                raise ValueError(f"missing licence for {port}")
    else:
        source = Path("upstream").resolve()
        if not source.is_dir() or work.is_relative_to(source):
            raise ValueError("put the existing project in upstream/ and build outside it")
        target = work / "target"
        variables = ["CC=ok-cc", "CXX=ok-c++", "AR=ok-ar", "RANLIB=ok-ranlib", "STRIP=ok-strip"]
        options = project.get("options", [])
        if system == "cmake":
            b.run(["cmake", "-S", source, "-B", target, "-DCMAKE_TOOLCHAIN_FILE=" + str(root / "cross/toolchain.cmake"),
                   *options], work)
            b.run(["cmake", "--build", target, "-j1"], work)
        else:
            shutil.copytree(source, target, symlinks=True)
            if system == "autoconf":
                # Without --build, configure can try running a target probe.
                host = subprocess.check_output(["cc", "-dumpmachine"], env=b.env, text=True).strip()
                b.run(["env", *variables, "./configure", "--host=" + b.linux_target, "--build=" + host, "--disable-shared",
                       "--enable-static", *options], target)
                options = []
            b.run(["make", "-j1", *variables, *options], target)
        files = {"bin/" + project["name"]: target / project["program"]}
    commands.extend(json.loads(line) for line in b.commands.read_text().splitlines())
    for export in project["exports"]:
        path = files["bin/" + export]
        if not path.resolve().is_relative_to(work) or path.is_symlink():
            raise ValueError("expected a built executable inside the port work directory")
        inspect_static_elf(path.read_bytes(), sdk["arch"])
        shutil.copyfile(path, work / (export + ".debug"))
        b.run(["ok-strip", path], work)
        musl_cc.mark_linux(path, driver)
        app_build.check(path, sdk["arch"], c_only=not project.get("cxx"))
    return files
