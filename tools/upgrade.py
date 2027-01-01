"""Offline release disk import. Also the entry point of the packaged upgrade.pyz."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile

from rootfs_policy import Ext4, require

OLD = "0.1.0-alpha.2"
NEW = "0.1.0-alpha.3"
ROOTS = ("/init", "/bin", "/rescue", "/usr/share")
DATABASES = {"accounts.db", "users.db", "passwd", "group"}
# Do not pass arbitrary guest names to the debugfs command interpreter.
TOKEN = re.compile(r"[a-zA-Z0-9_+@./:\[\]-]+")
CUTS = ("copied", "edited", "disk", "files", "directory", "renamed", "published")


def encode(value):
    return (json.dumps(value, sort_keys=True, indent=2) + "\n").encode()


def sha(data):
    return hashlib.sha256(data).hexdigest()


def regular(path):
    require(stat.S_ISREG(path.lstat().st_mode), f"expected ordinary file {path}")
    return path


def digest(path):
    h = hashlib.sha256()
    with regular(path).open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


class Tree:
    """Read only the system and named records, never recurse into user data."""

    def __init__(self, data):
        self.disk = data if isinstance(data, Path) else None
        self.fs = Ext4(regular(data).read_bytes() if self.disk else data, journalled=True)
        self.nodes = {"/": 2}
        for path in ("/", "/usr", "/etc", "/var", "/var/pkg"):
            self.directory(path)
        self.system = {}
        for path in ROOTS:
            self.visit(path)

    def directory(self, path):
        number = self.nodes[path]
        info = self.fs.metadata(number)
        require(stat.S_ISDIR(info["mode"]) and not (info["mode"] & 0o022 or info["uid"] or info["gid"]),
                f"unsafe system directory {path}")
        children = []
        for name, (child, _) in self.fs.children(number).items():
            if name not in (".", ".."):
                full = path.rstrip("/") + "/" + name
                self.nodes[full] = child
                children.append(full)
        return children

    def visit(self, path):
        require(TOKEN.fullmatch(path) and len(path) < 256, f"unsupported system name {path!r}")
        item = self.entry(path)
        require(item and not (item["uid"] or item["gid"]), f"missing or unowned {path}")
        self.system[path] = item
        if stat.S_ISDIR(item["mode"]):
            for child in self.directory(path):
                self.visit(child)

    def contents(self, path):
        number = self.nodes[path]
        info = self.fs.metadata(number)
        # Replacing large programs on a used volume can require an extent tree.
        # Leave the fresh-image reader strict. Let libext2fs follow the tree by inode.
        if self.disk and stat.S_ISREG(info["mode"]) and self.fs.u16(self.fs.inode(number) + 46):
            require(info["size"] <= len(self.fs.data), f"oversize file {path}")
            result = subprocess.run(["debugfs", "-R", f"cat <{number}>", str(self.disk)],
                                    capture_output=True, check=True)
            require(len(result.stdout) == info["size"] and not result.stderr.splitlines()[1:],
                    f"cannot read {path}")
            return result.stdout
        return self.fs.contents(number)

    def entry(self, path):
        if path not in self.nodes:
            return None
        info = self.fs.metadata(self.nodes[path])
        item = {key: info[key] for key in ("mode", "uid", "gid")}
        if not stat.S_ISDIR(info["mode"]):
            require(info["links"] == 1, f"aliased file {path}")
            item["sha256"] = sha(self.contents(path))
        return item

    def defaults(self):
        result = {}
        for path in self.nodes:
            parent, _, name = path.rpartition("/")
            if parent == "/etc" and name not in DATABASES and name not in ("okgui", "pkg"):
                item = self.entry(path)
                require(TOKEN.fullmatch(path) and not stat.S_ISDIR(item["mode"]) and not (item["uid"] or item["gid"]),
                        f"unclassified configuration {path}")
                result[path] = item
        return result

    def records(self):
        # Offline edits cannot race journal replay, even when the superblock looks clean.
        journal = self.fs.contents(self.fs.u32(1024 + 224))
        require(self.fs.u16(1024 + 58) == 1 and journal[:4] == bytes.fromhex("c03b3998")
                and journal[28:32] == bytes(4), "boot and shut down alpha 2 cleanly first")
        if "/etc/os-release" in self.nodes:
            versions = [line for line in self.contents("/etc/os-release").splitlines()
                        if line.startswith(b"VERSION_ID=")]
            require(not versions or versions == [f"VERSION_ID={OLD}".encode()], "wrong source version")
        for name, header in (("accounts", b"OKACCOUNTS 1\n"), ("users", b"OKUSERS 1\n")):
            path = f"/etc/{name}.db"
            require(f"/etc/.{name}.next" not in self.nodes, "finish account recovery in alpha 2")
            if name == "users" and path not in self.nodes:
                continue
            item = self.entry(path)
            require(item and item["mode"] == 0o100600 and not (item["uid"] or item["gid"])
                    and self.contents(path).startswith(header), f"unsupported {name} record")
        if "/var/pkg/txn" in self.nodes:
            txn = self.contents("/var/pkg/txn")
            require(len(txn) == 256 and txn.startswith(b"OAPTXN 2\n-"), "run pkg recover in alpha 2")
        require("/var/pkg/system" not in self.nodes, "system packages require a separate migration")


def release_tree(data, version):
    tree = Tree(data)
    allowed = {"/", *ROOTS, "/usr", "/usr/pkg", "/boot", "/etc", "/var", "/dev",
               "/lost+found", "/root", "/home", "/run", "/tmp", "/sys", "/proc"}
    for path in tree.nodes:
        if path.rpartition("/")[0] in ("", "/usr"):
            require(path in allowed, f"unclassified release path {path}")
    require(f"VERSION_ID={version}".encode() in tree.contents("/etc/os-release").splitlines(),
            "unexpected release version")
    return tree


def baseline(data):
    tree = release_tree(data, OLD)
    return {"version": OLD, "system_sha256": sha(encode(tree.system)), "defaults": tree.defaults()}


def manifest(arch, base, images, data):
    require(sha(data) == images["disk.img"], "product disk hash mismatch")
    tree = release_tree(data, NEW)
    return encode({"schema": 1, "arch": arch, "base": base, "version": NEW, "images": images,
                   "system": tree.system, "defaults": tree.defaults()})


def plan(old, spec):
    """Return removals, destination -> source writes and expected configuration after the edits."""
    base = spec["base"]
    require(sha(encode(old.system)) == base["system_sha256"], "wrong profile or modified alpha 2 system")
    old.records()
    remove, write, expected = set(), {}, {}
    for path in old.system.keys() | spec["system"].keys():
        before, after = old.system.get(path), spec["system"].get(path)
        if before != after:
            if before:
                remove.add(path)
            if after:
                write[path] = path
    for path in base["defaults"].keys() | spec["defaults"].keys():
        before, after, local = base["defaults"].get(path), spec["defaults"].get(path), old.entry(path)
        expected[path] = local
        if local == after:
            continue
        if local == before:
            if before:
                remove.add(path)
            if after:
                write[path] = path
            expected[path] = after
        elif after:
            side = path + ".new"
            require(side not in old.nodes and side not in spec["defaults"], f"configuration conflict at {side}")
            write[side] = path
            expected[side] = after
    return remove, write, expected


def edit(disk, old, new, spec):
    remove, write, expected = plan(old, spec)
    commands = []
    for path in sorted(remove, reverse=True):
        item = old.system.get(path) or old.entry(path)
        commands.append(("rmdir " if stat.S_ISDIR(item["mode"]) else "rm ") + path)
    with tempfile.TemporaryDirectory(dir=disk.parent) as tmp:
        for index, (dest, source) in enumerate(sorted(write.items())):
            mode = new.fs.metadata(new.nodes[source])["mode"]
            if stat.S_ISDIR(mode):
                commands.append(f"mkdir {dest}")
            elif stat.S_ISLNK(mode):
                target = new.contents(source).decode("ascii")
                require(TOKEN.fullmatch(target), f"unsupported symlink target at {source}")
                commands.append(f"symlink {dest} {target}")
            else:
                (Path(tmp) / str(index)).write_bytes(new.contents(source))
                commands.append(f"write {index} {dest}")
            commands.extend([f"set_inode_field {dest} uid 0", f"set_inode_field {dest} gid 0",
                             f"set_inode_field {dest} mode 0{mode:o}"])
        result = subprocess.run(["debugfs", "-w", "-f", "-", str(disk.resolve())], cwd=tmp,
                                input=("\n".join(commands) + "\n").encode(), capture_output=True, check=True)
        # debugfs can return success after a failed command.
        require(not result.stderr.splitlines()[1:], result.stderr.decode(errors="replace")[-512:])
    return expected


def check(disk):
    subprocess.run(["e2fsck", "-fn", str(disk)], check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def sync(path):
    fd = os.open(path, os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def verify(tree, spec, expected):
    require(tree.system == spec["system"], "installed system hash mismatch")
    for path, item in expected.items():
        require(tree.entry(path) == item, f"configuration mismatch at {path}")


def prepare(folder, arch, pin, checkpoint=lambda name: None):
    import fcntl

    payload = regular(folder / "SYSTEM.json").read_bytes()
    require(sha(payload) == pin, "SYSTEM.json hash mismatch")
    spec = json.loads(payload)
    require(spec["schema"] == 1 and spec["arch"] == arch and spec["version"] == NEW
            and spec["base"]["arch"] == arch and spec["base"]["version"] == OLD, "unsupported upgrade")
    active = folder / "upgraded"
    source = folder / "alpha2.img"
    kernel, factory = folder / "kernel.bin", folder / "disk.img"
    with regular(kernel).open("rb") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        if os.path.lexists(active):
            require(stat.S_ISDIR(active.lstat().st_mode), "invalid upgraded directory")
            require(digest(active / "kernel.bin") == spec["images"]["kernel.bin"], "installed kernel hash mismatch")
            # The disk belongs to its user now. The guest replays its journal and may have changed any file.
            regular(active / "disk.img")
            sync(folder)
            return active

        require(digest(kernel) == spec["images"]["kernel.bin"], "kernel hash mismatch")
        data = regular(factory).read_bytes()
        require(sha(data) == spec["images"]["disk.img"], "use a fresh alpha 3 folder")
        require(regular(source).stat().st_size == len(data), "wrong alpha 2 disk size")
        new = release_tree(data, NEW)
        del data
        require(new.system == spec["system"] and new.defaults() == spec["defaults"], "wrong system inventory")
        with tempfile.TemporaryDirectory(dir=folder, prefix=".import-") as directory:
            stage = Path(directory)
            disk = stage / "disk.img"
            shutil.copyfile(source, disk)
            shutil.copyfile(kernel, stage / "kernel.bin")
            original = digest(source)
            require(digest(disk) == original, "alpha 2 copy mismatch")
            checkpoint("copied")
            check(disk)
            old = Tree(disk)
            expected = edit(disk, old, new, spec)
            del old, new
            checkpoint("edited")
            sync(disk)
            checkpoint("disk")
            sync(stage / "kernel.bin")
            checkpoint("files")
            check(disk)
            verify(Tree(disk), spec, expected)
            require(digest(stage / "kernel.bin") == spec["images"]["kernel.bin"] and digest(source) == original,
                    "source changed during import")
            sync(stage)
            checkpoint("directory")
            os.rename(stage, active)
            checkpoint("renamed")
            sync(folder)
            checkpoint("published")
    return active


def main():
    try:
        if not os.path.lexists("upgraded"):
            print("Upgrading a copy. Keep your alpha 2 folder. 正在升级副本，请保留原来的 alpha 2 文件夹。", flush=True)
        prepare(Path.cwd(), *sys.argv[1:])
        print("Starting the upgraded disk. 正在启动升级后的磁盘。", flush=True)
    except (KeyError, OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"Upgrade stopped. Keep the old disk. 升级已停止，请保留旧磁盘。\n{error}")


if __name__ == "__main__":
    main()
