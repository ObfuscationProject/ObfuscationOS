"""The public, static C surface of an application SDK."""
from __future__ import annotations

import json
from pathlib import Path
import re
import subprocess

import app_sdk
import okpkg

INCLUDE = app_sdk.USR + "include/"
LIB = app_sdk.USR + "lib/"


def declarations(text: str) -> set[str]:
    # Keep complete structs, macro values and prototypes. Ignore comments and wrapping.
    text = re.sub(r"/\*.*?\*/|//[^\n]*", " ", text.replace("\\\n", " "), flags=re.S)
    directives = re.findall(r"^\s*#.*$", text, re.M)
    body = re.sub(r"^\s*#.*$", "", text, flags=re.M)
    body = re.sub(r'extern\s+"C"\s*\{', "", body)
    parts, depth, start = [], 0, 0
    aggregate = False
    for index, char in enumerate(body):
        if char == "{":
            if not depth:
                # An aggregate and its trailing declarators form one declaration.
                prefix = body[start:index].strip()
                aggregate = not prefix.endswith(")") or prefix.startswith("typedef")
            depth += 1
        elif char == "}":
            depth = max(0, depth - 1)
        if not depth and (char == ";" or (char == "}" and not aggregate)):
            parts.append(body[start:index + 1])
            start = index + 1
            aggregate = False
    return {" ".join(line.split()) for line in [*directives, *parts, body[start:]] if line.strip()}


def symbols(nm: str, archive: Path) -> set[str]:
    table = subprocess.check_output([nm, "-P", "-g", "--defined-only", archive], text=True)
    return {line.split()[0] for line in table.splitlines() if len(line.split()) >= 3 and not line.endswith(":")}


def generate(root: Path, sdk: dict, nm: str) -> None:
    headers = sorted(p.relative_to(root / INCLUDE).as_posix() for p in (root / INCLUDE).rglob("*")
                     if p.is_file() and not p.is_relative_to(root / INCLUDE / "c++"))
    cxx = root / INCLUDE / "c++"
    cxx_headers = sorted(p.name for p in cxx.glob("*/*") if p.is_file())
    names = set()
    for header in headers:
        source = (root / INCLUDE / header).read_text()
        names.update(re.findall(r"\b\w+\b", re.sub(r"/\*.*?\*/|//[^\n]*", " ", source, flags=re.S)))
    public, private = {}, set()
    for lib in ("libc.a", *app_sdk.GUI_LIBS, "libimage.a"):
        defined = symbols(nm, root / LIB / lib)
        if lib in app_sdk.GUI_LIBS[1:]:
            private.update(defined)
            continue
        visible = defined & names
        public[lib] = sorted(visible)
        if lib != "libc.a":
            private.update(defined - visible)
    record = {
        "interface": sdk["interface"], "headers": headers, "cxx_headers": cxx_headers,
        "symbols": public, "private": sorted(private),
        "files": sorted(app_sdk.required_files(sdk["arch"], sdk["cxx"])),
        "launcher": {"required": ["ID", "EXEC", "NAME_EN", "NAME_ZH", "ORDER"], "optional": ["APP_ID", "ICON"],
                     "directory": "share/applications", "extension": ".desktop", "encoding": "UTF-8",
                     "bytes": 4096, "icon_bytes": 32768, "icon_side": 64, "export": "/usr/pkg/bin/"},
        "package": {"magic": okpkg.MAGIC.decode(), "extension": okpkg.EXTENSION, "index": okpkg.INDEX_MAGIC,
                    "manifest": ["name", "version", "arch", "layout", "summary?", "dir|file|symlink*", "export*", "end"],
                    "row": "pkg name version layout filename size sha256", "signature": "ed25519 key-id signature",
                    "producer": ["sha256", "build_roots"], "layout": "store", "entries": okpkg.FILES_MAX,
                    "app_sdk": sorted(app_sdk.package_target(sdk)),
                    "payload": okpkg.PAYLOAD_MAX, "component": okpkg.COMPONENT_MAX, "path": okpkg.PATH_MAX,
                    "manifest_bytes": okpkg.MANIFEST_MAX, "rows": okpkg.ROWS_MAX, "index_bytes": okpkg.INDEX_MAX}
    }
    (root / "interface.json").write_bytes(app_sdk.encoded(record))


def load(root: Path):
    manifest = json.loads((root / "manifest.json").read_bytes())
    if app_sdk.inventory(root) != manifest["files"]:
        raise ValueError(f"SDK inventory mismatch: {root}")
    return manifest, json.loads((root / "interface.json").read_bytes())


def compare(old: Path, new: Path) -> list[str]:
    before, a = load(old)
    after, b = load(new)
    changes = []
    for field in ("arch", "mode", "backend", "interface", "package_format"):
        if before[field] != after.get(field):
            changes.append(f"{field}: {before[field]} -> {after.get(field)}")
    for field in ("abi_flags", "elf_abi_version", "defines", "user_base", "ldflags"):
        if before["driver"][field] != after["driver"].get(field):
            changes.append("driver." + field)
    old_frontend, new_frontend = before["driver"].get("frontend"), after["driver"].get("frontend")
    if (old_frontend is None) != (new_frontend is None):
        changes.append("driver.frontend")
    elif old_frontend is not None:
        for field in ("target", "flags"):
            if old_frontend[field] != new_frontend.get(field):
                changes.append("driver.frontend." + field)
    if before["kernel_sdk"]["window_version"] != after["kernel_sdk"]["window_version"]:
        changes.append("window version")
    for name in sorted(set(a["files"]) - (set(b["files"]) & set(after["files"]))):
        changes.append("removed file " + name)
    for name in a["headers"]:
        path = INCLUDE + name
        if path not in before["files"]:
            raise ValueError(f"missing baseline header {name}")
        if name not in b["headers"] or path not in after["files"]:
            changes.append("removed header " + name)
        elif before["files"][path] != after["files"][path]:
            lost = declarations((old / path).read_text()) - declarations((new / path).read_text())
            for item in sorted(lost):
                changes.append(f"changed header {name}: {item[:160]}")
    for lib, names in a["symbols"].items():
        for name in sorted(set(names) - set(b["symbols"].get(lib, []))):
            changes.append(f"removed symbol {lib}: {name}")
    for section in ("launcher", "package"):
        for key, value in a[section].items():
            other = b[section].get(key)
            if section == "launcher" and key == "optional" and set(value) <= set(other or []):
                continue
            if other != value:
                changes.append(f"{section}.{key}: {value} -> {other}")
    return changes
