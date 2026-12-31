"""Read image and library stages from ObfuscationPorts (format 1)."""
import hashlib
import json
from pathlib import Path
import re
import stat


def read_stage(directory, manifest_sha256, *, name, version, architecture, mode, sdk_sha256,
               sources, kind="image", inspect_elf=None, expected_applets=None, store_exports=None):
    """Check a private, stationary stage against trusted release inputs and return its inventory."""
    def unique(pairs):
        result = dict(pairs)
        if len(result) != len(pairs):
            raise ValueError("duplicate stage manifest key")
        return result

    def regular(path):
        info = path.lstat()
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise ValueError(f"expected a single regular file: {path}")
        return info

    def check_pins(pins):
        if not isinstance(pins, dict) or not pins:
            raise ValueError("missing stage inputs")
        for key, value in pins.items():
            if (not re.fullmatch(r"[A-Za-z0-9._+@/-]+", key) or
                    {"", ".", ".."}.intersection(key.split("/")) or
                    not isinstance(value, str) or not re.fullmatch("[0-9a-f]{64}", value)):
                raise ValueError(f"invalid stage input: {key}")

    root = Path(directory)
    if root.is_symlink() or {p.name for p in root.iterdir()} != {"manifest.json", "stage"}:
        raise ValueError("unexpected stage directory contents")
    path = root / "manifest.json"
    regular(path)
    raw = path.read_bytes()
    if hashlib.sha256(raw).hexdigest() != manifest_sha256:
        raise ValueError("stage manifest hash mismatch")
    manifest = json.loads(raw, object_pairs_hook=unique)
    if raw != (json.dumps(manifest, sort_keys=True, indent=2) + "\n").encode():
        raise ValueError("non-canonical stage manifest")
    expected = dict(name=name, version=version, architecture=architecture, mode=mode,
                    sdk_sha256=sdk_sha256, sources=sources)
    if kind == "library":
        expected["kind"] = "library"
    elif kind != "image" or not callable(inspect_elf):
        raise ValueError("expected a library or an image with an ELF inspector")
    if (not isinstance(manifest, dict) or set(manifest) != {*expected, "schema_version", "inputs", "files"}
            or type(manifest["schema_version"]) is not int or manifest["schema_version"] != 1
            or mode not in ("debug", "release")):
        raise ValueError("invalid stage schema, kind or profile")
    for key, value in expected.items():
        if manifest[key] != value:
            raise ValueError(f"{name} stage {key} mismatch: expected {value}, got {manifest[key]}")
    check_pins(sources)
    check_pins({"sdk": sdk_sha256})
    check_pins(manifest["inputs"])
    files = manifest["files"]
    program = "stage/bin/" + name
    if not isinstance(files, dict):
        raise ValueError("invalid stage inventory")
    if kind == "library" and not any(key.startswith("stage/lib/") for key in files):
        raise ValueError("missing static archive")
    if kind == "image" and program not in files:
        raise ValueError("missing stage program")

    # Walk the actual tree without ever opening a path supplied by the manifest.
    seen = set()

    def visit(folder):
        if not stat.S_ISDIR(folder.lstat().st_mode):
            raise ValueError(f"invalid stage directory: {folder}")
        children = list(folder.iterdir())
        if not children:
            raise ValueError(f"empty stage directory: {folder}")
        for child in children:
            if not re.fullmatch(r"[A-Za-z0-9._+@-]+", child.name):
                raise ValueError(f"invalid stage path: {child}")
            if stat.S_ISDIR(child.lstat().st_mode):
                visit(child)
                continue
            info = regular(child)
            key = child.relative_to(root).as_posix()
            permissions = stat.S_IMODE(info.st_mode)
            entry = files.get(key)
            if (not isinstance(entry, dict) or type(entry.get("size")) is not int
                    or type(entry.get("mode")) is not int or permissions not in (0o644, 0o755)
                    or (key.startswith("stage/bin/") and (key != program or permissions != 0o755))):
                raise ValueError(f"unexpected stage file or mode: {key}")
            data = child.read_bytes()
            if entry != dict(size=len(data), mode=permissions, sha256=hashlib.sha256(data).hexdigest()):
                raise ValueError(f"stage file mismatch: {key}")
            if kind == "library":
                roots = ("stage/include/", "stage/generated/", "stage/share/", "stage/lib/")
                if permissions != 0o644 or not key.startswith(roots) or data.startswith(b"\x7fELF"):
                    raise ValueError(f"unexpected library file or mode: {key}")
                if key.startswith("stage/lib/") and (not key.endswith(".a") or not data.startswith(b"!<arch>\n")):
                    raise ValueError(f"expected a regular static archive: {key}")
            elif key == program:
                inspect_elf(data, architecture)
            seen.add(key)

    visit(root / "stage")
    if seen != set(files):
        raise ValueError("missing or non-canonical stage files")
    if kind == "image" and name == "busybox":
        applets = "stage/share/busybox/applets"
        if applets not in seen or not expected_applets or store_exports is None:
            raise ValueError("BusyBox requires reviewed applets and store exports")
        commands = (root / applets).read_text().splitlines()
        if (commands != sorted(set(expected_applets)) or len(commands) != len(expected_applets)
                or any(not re.fullmatch(r"\[\[?|[a-z0-9][a-z0-9_.+-]*", cmd) for cmd in commands)
                or "busybox" in commands or set(store_exports).intersection(["busybox", *commands])):
            raise ValueError("unexpected or conflicting BusyBox applets")
        manifest["applets"] = commands
    return manifest
