#!/usr/bin/env python3
"""ObfuscationOS package format (decision 0005, docs/PACKAGES.md): host side.

  okpkg.py keygen  --out DIR                         new Ed25519 signing key pair
  okpkg.py pack    --name N --version V --arch A --layout store|system --root DIR
                   [--export PATH]... [--summary TEXT] --out FILE
                   [--record FILE [--build-root DIR]...]
  okpkg.py index   --repo DIR --arch A --serial N   write unsigned INDEX
  okpkg.py sign    --repo DIR --key FILE --catalogue FILE   recheck and sign INDEX separately
  okpkg.py verify  --repo DIR --pub FILE             check the signature, sizes and hashes
  okpkg.py inspect FILE                              print the manifest
  okpkg.py extension                                 print the archive suffix

A package is the format line, `manifest <length>\\n`, the manifest text and the
file payloads in manifest order. The repository index lists every package
with its size and SHA-256 and is signed with Ed25519 (RFC 8032); the guest
tool `pkg` (apps/pkg) trusts a package only through a verified index. This
module never executes target code.

A store tree may include share/applications/ID.desktop. Give ID, NAME_EN,
NAME_ZH, ORDER and EXEC=/usr/pkg/bin/CMD (export bin/CMD). Optional APP_ID
and ICON select a window ID and a built-in icon or share/icons/FILE.png
(up to 64x64, 32768 bytes). See docs/PACKAGES.md.
"""
from __future__ import annotations

import argparse
import atexit
from contextlib import contextmanager
import fcntl
import functools
import hashlib
import json
import os
import re
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

if __name__ == "__main__":
    # Isolated Python (-I) omits the script directory. Keep the SDK read-only.
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(Path(__file__).resolve().parent))

_header = Path(__file__).resolve().parents[1] / "lib/okpkg/include/okpkg/okpkg.h"
_format = dict(re.findall(r'^#define OKPKG_(\w+) "([^"]+)"$', _header.read_text(), re.M))
FORMAT = int(_format["FORMAT_VERSION"])
EXTENSION = _format["EXTENSION"]
FORMAT_NAME = _format["FORMAT_NAME"]
MAGIC = f"{FORMAT_NAME} {FORMAT}\n".encode("ascii")
INDEX_MAGIC = f"{FORMAT_NAME}INDEX {FORMAT}"
LAYOUTS = ("store", "system")
# OKPKG 1 limits mirror lib/okpkg/include/okpkg/okpkg.h.
COMPONENT_MAX = 31
PATH_MAX = 200
NAME = re.compile(r"[a-z0-9][a-z0-9+_-]{0,23}")
VERSION = re.compile(r"[0-9]{1,5}(\.[0-9]{1,5}){0,3}(-[0-9]{1,4})?")
ARCHES = ("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc")
FILE_MODES = (0o755, 0o644, 0o700, 0o600, 0o555, 0o444)
DIR_MODES = {"store": (0o755, 0o700), "system": (0o755, 0o700, 0o1777)}
MANIFEST_MAX = 64 * 1024
FILES_MAX = 256
PAYLOAD_MAX = 32 * 1024 * 1024
INDEX_MAX = 32768
ROWS_MAX = 128


@functools.cache
def hosted_parser(launchers: bool = False) -> Path:
    root = Path(__file__).resolve().parents[1]
    work = tempfile.TemporaryDirectory(prefix="okpkg-parser-")
    atexit.register(work.cleanup)
    cli = Path(work.name) / "okpkg"
    images = ["-DOKPKG_HOST_ICONS", *[root / "lib/image" / (name + ".c") for name in
              ("image", "probe", "png", "inflate", "jpeg", "gif")]] if launchers else []
    subprocess.run(["cc", "-std=c11", *images, "-I", root / "lib/okpkg/include", "-I", root / "lib/netproto/include",
                    *sorted((root / "lib/okpkg/src").glob("*.c")), root / "lib/netproto/src/sha256.c",
                    root / "tests/packages/okpkg_cli.c", "-o", cli], check=True)
    return cli


def admit_bytes(kind: str, data: bytes) -> None:
    """Run the guest parser on the exact bytes about to be indexed or signed."""
    with tempfile.NamedTemporaryFile() as file:
        file.write(data)
        file.flush()
        result = subprocess.check_output([hosted_parser(kind == "launcher"), kind, file.name])
    if not result.startswith(b"ok "):
        raise ValueError(f"guest rejected {kind}: {result!r}")


# --------------------------------------------------------------------------
# Ed25519 (RFC 8032 section 5.1), pure Python so the host tools need no
# third-party module. Signing runs on the host only; the guest verifies in C.

_P = 2 ** 255 - 19
_L = 2 ** 252 + 27742317777372353535851937790883648493
_D = -121665 * pow(121666, _P - 2, _P) % _P
_I = pow(2, (_P - 1) // 4, _P)


def _recover_x(y: int, sign: int) -> int | None:
    if y >= _P:
        return None
    x2 = (y * y - 1) * pow(_D * y * y + 1, _P - 2, _P)
    if x2 == 0:
        return None if sign else 0
    x = pow(x2, (_P + 3) // 8, _P)
    if (x * x - x2) % _P:
        x = x * _I % _P
    if (x * x - x2) % _P:
        return None
    if (x & 1) != sign:
        x = _P - x
    return x


_GY = 4 * pow(5, _P - 2, _P) % _P
_G = (_recover_x(_GY, 0), _GY, 1, _recover_x(_GY, 0) * _GY % _P)


def _add(a, b):
    A = (a[1] - a[0]) * (b[1] - b[0]) % _P
    B = (a[1] + a[0]) * (b[1] + b[0]) % _P
    C = 2 * a[3] * b[3] * _D % _P
    D = 2 * a[2] * b[2] % _P
    E, F, G, H = B - A, D - C, D + C, B + A
    return (E * F % _P, G * H % _P, F * G % _P, E * H % _P)


def _mul(s: int, point):
    q = (0, 1, 1, 0)
    while s:
        if s & 1:
            q = _add(q, point)
        point = _add(point, point)
        s >>= 1
    return q


def _equal(a, b) -> bool:
    return (a[0] * b[2] - b[0] * a[2]) % _P == 0 and (a[1] * b[2] - b[1] * a[2]) % _P == 0


def _compress(point) -> bytes:
    zinv = pow(point[2], _P - 2, _P)
    x, y = point[0] * zinv % _P, point[1] * zinv % _P
    return int.to_bytes(y | ((x & 1) << 255), 32, "little")


def _decompress(data: bytes):
    if len(data) != 32:
        return None
    y = int.from_bytes(data, "little")
    sign = y >> 255
    y &= (1 << 255) - 1
    x = _recover_x(y, sign)
    return None if x is None else (x, y, 1, x * y % _P)


def _expand(secret: bytes) -> tuple[int, bytes]:
    if len(secret) != 32:
        raise ValueError("an Ed25519 secret key is 32 bytes")
    h = hashlib.sha512(secret).digest()
    a = int.from_bytes(h[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a, h[32:]


def public_key(secret: bytes) -> bytes:
    a, _ = _expand(secret)
    return _compress(_mul(a, _G))


def sign(secret: bytes, message: bytes) -> bytes:
    a, prefix = _expand(secret)
    public = _compress(_mul(a, _G))
    r = int.from_bytes(hashlib.sha512(prefix + message).digest(), "little") % _L
    big_r = _compress(_mul(r, _G))
    h = int.from_bytes(hashlib.sha512(big_r + public + message).digest(), "little") % _L
    return big_r + int.to_bytes((r + h * a) % _L, 32, "little")


def verify(public: bytes, message: bytes, signature: bytes) -> bool:
    if len(public) != 32 or len(signature) != 64:
        return False
    a = _decompress(public)
    r = _decompress(signature[:32])
    s = int.from_bytes(signature[32:], "little")
    if a is None or r is None or s >= _L:
        return False
    h = int.from_bytes(hashlib.sha512(signature[:32] + public + message).digest(), "little") % _L
    return _equal(_mul(s, _G), _add(r, _mul(h, a)))


def key_id(public: bytes) -> str:
    """The first 8 bytes of the public key's SHA-256, as 16 hex digits."""
    return hashlib.sha256(public).hexdigest()[:16]


# --------------------------------------------------------------------------
# Package format


def check_path(path: str) -> None:
    if not path or len(path) > PATH_MAX or path.startswith("/") or path.endswith("/"):
        raise ValueError(f"invalid package path: {path!r}")
    for part in path.split("/"):
        if part in ("", ".", "..") or len(part) > COMPONENT_MAX or not re.fullmatch(r"[A-Za-z0-9._+-]+", part):
            raise ValueError(f"invalid package path component in {path!r}")


def check_identity(name: str, version: str, arch: str, layout: str) -> None:
    if not NAME.fullmatch(name):
        raise ValueError(f"invalid package name: {name!r}")
    if len(version) > 23 or not VERSION.fullmatch(version):
        raise ValueError(f"invalid package version: {version!r}")
    if arch not in ARCHES:
        raise ValueError(f"unknown architecture: {arch!r}")
    if layout not in LAYOUTS:
        raise ValueError(f"unknown layout: {layout!r}")


def version_key(version: str) -> tuple:
    if len(version) > 23 or not VERSION.fullmatch(version):
        raise ValueError(f"invalid package version: {version!r}")
    base, _, release = version.partition("-")
    parts = [int(p) for p in base.split(".")]
    return tuple(parts + [0] * (4 - len(parts))) + (int(release or 0),)


def _check_export(path: str, entries: dict) -> None:
    if path not in entries:
        raise ValueError(f"missing export entry: {path}")
    pending = path.split("/")
    resolved = []
    links = 2  # The public link and cur.
    while pending:
        part = pending.pop(0)
        if part == ".":
            continue
        if part == "..":
            if not resolved:
                break
            resolved.pop()
            continue
        entry = entries.get("/".join([*resolved, part]))
        if not entry:
            break
        if entry["kind"] == "symlink":
            links += 1
            pending = entry["target"].split("/") + pending
            if links > 40 or len("/".join(pending)) > 255:
                break
        elif not entry["mode"] & 0o001:
            break
        elif entry["kind"] == "file":
            if not pending:
                return
            break
        else:
            resolved.append(part)
    raise ValueError(f"export must resolve to an executable file: {path}")


def pack(name: str, version: str, arch: str, layout: str, root: Path, exports: list[str],
         summary: str = "") -> bytes:
    """Build a package from a staged tree. Directories, regular files and
    relative symlinks inside the tree are recorded; anything else is refused."""
    check_identity(name, version, arch, layout)
    package_filename(name, version)
    if not re.fullmatch(r"[ -~]{0,120}", summary):
        raise ValueError("summary must be one line of at most 120 characters")
    root = root.resolve()
    if not root.is_dir():
        raise ValueError(f"package root is not a directory: {root}")
    lines = [f"name {name}", f"version {version}", f"arch {arch}", f"layout {layout}"]
    if summary:
        lines.append(f"summary {summary}")
    payload = bytearray()
    entries = sorted(root.rglob("*"), key=lambda p: p.relative_to(root).as_posix())
    if len(entries) > FILES_MAX:
        raise ValueError("package holds too many entries")
    nodes = {}
    for entry in entries:
        relative = entry.relative_to(root).as_posix()
        check_path(relative)
        mode = entry.lstat().st_mode
        if stat.S_ISLNK(mode):
            target = os.readlink(entry)
            if not _contained(relative, target):
                raise ValueError(f"package symlinks must be relative and stay inside the package: {relative}")
            lines.append(f"symlink {relative} {target}")
            nodes[relative] = {"kind": "symlink", "target": target}
        elif stat.S_ISDIR(mode):
            if stat.S_IMODE(mode) not in DIR_MODES[layout]:
                raise ValueError(f"unsupported directory mode {stat.S_IMODE(mode):o}: {relative}")
            lines.append(f"dir {relative} {stat.S_IMODE(mode):04o}")
            nodes[relative] = {"kind": "dir", "mode": stat.S_IMODE(mode)}
        elif stat.S_ISREG(mode):
            if entry.stat().st_size > PAYLOAD_MAX - len(payload):
                raise ValueError("package payload exceeds 32 MiB")
            data = entry.read_bytes()
            if len(data) > PAYLOAD_MAX - len(payload):
                raise ValueError("package payload exceeds 32 MiB")
            file_mode = stat.S_IMODE(mode)
            if file_mode not in FILE_MODES:
                raise ValueError(f"unsupported file mode {file_mode:o}: {relative}")
            lines.append(f"file {relative} {file_mode:04o} {len(data)} {hashlib.sha256(data).hexdigest()}")
            payload.extend(data)
            nodes[relative] = {"kind": "file", "mode": file_mode}
        else:
            raise ValueError(f"unsupported package entry: {relative}")
    if layout == "system" and exports:
        raise ValueError("system packages have no exports")
    for export in exports:
        check_path(export)
        if len(export[4:]) > 24 or exports.count(export) != 1:
            raise ValueError(f"long or duplicate export: {export}")
        if not export.startswith("bin/") or export.count("/") != 1:
            raise ValueError(f"exports name a bin/<command> file of the package: {export}")
        _check_export(export, nodes)
        lines.append(f"export {export}")
    lines.append("end")
    manifest = ("\n".join(lines) + "\n").encode("ascii")
    if len(manifest) > MANIFEST_MAX:
        raise ValueError("package manifest is too large")
    blob = MAGIC + f"manifest {len(manifest)}\n".encode() + manifest + bytes(payload)
    if layout == "store" and any(re.fullmatch(r"share/applications/[^/]*\.desktop", path) for path in nodes):
        admit_bytes("launcher", blob)
    return blob


def _mode(text: str) -> int:
    return int(text, 8) if re.fullmatch(r"[0-7]{4}", text) else -1


def _contained(path: str, target: str) -> bool:
    """A relative symlink target that stays inside the package tree."""
    if not target or target.startswith("/") or len(target) > PATH_MAX:
        return False
    depth = path.count("/")
    for part in target.split("/"):
        if part == "":
            return False
        if part == "..":
            depth -= 1
            if depth < 0:
                return False
        elif part != ".":
            if not re.fullmatch(r"[A-Za-z0-9._+-]+", part):
                return False
            depth += 1
    return True


def parse(blob: bytes) -> dict:
    """Parse and check a package; the same rules as apps/pkg/format.c."""
    if not blob.startswith(MAGIC):
        raise ValueError(f"not an {FORMAT_NAME} {FORMAT} package")
    rest = blob[len(MAGIC):]
    header, sep, rest = rest.partition(b"\n")
    match = re.fullmatch(rb"manifest ([1-9][0-9]{0,5})", header)
    if not sep or not match or int(match[1]) > MANIFEST_MAX or int(match[1]) > len(rest):
        raise ValueError("bad package manifest header")
    size = int(match[1])
    text = rest[:size].decode("ascii")
    payload = rest[size:]
    if len(payload) > PAYLOAD_MAX or "\0" in text:
        raise ValueError("invalid payload or manifest")
    if not text.endswith("end\n"):
        raise ValueError("package manifest is not terminated")
    info: dict = {"entries": [], "exports": [], "summary": ""}
    offset = 0
    seen = {}
    ended = False
    for number, line in enumerate(text.splitlines()):
        if ended:
            raise ValueError("data after the manifest end")
        key, _, value = line.partition(" ")
        if number < 4:
            if key != ("name", "version", "arch", "layout")[number]:
                raise ValueError("manifest must start with name, version, arch, layout")
            info[key] = value
            if number == 3:
                check_identity(info["name"], info["version"], info["arch"], info["layout"])
            continue
        if key == "summary" and number == 4:
            if len(value) > 120:
                raise ValueError("summary too long")
            info["summary"] = value
            continue
        fields = value.split(" ")
        if key in ("dir", "file", "symlink"):
            path = fields[0]
            check_path(path)
            if path in seen:
                raise ValueError(f"duplicate package path: {path}")
            parent = path.rpartition("/")[0]
            if parent and seen.get(parent, {}).get("kind") != "dir":
                raise ValueError(f"package path precedes its directory: {path}")
            if info["entries"] and path <= info["entries"][-1]["path"]:
                raise ValueError("package entries are not sorted")
        if key in ("dir", "file", "symlink") and info["exports"]:
            raise ValueError("entries follow the exports")
        if key == "dir" and len(fields) == 2 and _mode(fields[1]) in DIR_MODES[info["layout"]]:
            info["entries"].append({"kind": "dir", "path": fields[0], "mode": int(fields[1], 8)})
        elif key == "file" and len(fields) == 4 and _mode(fields[1]) in FILE_MODES and re.fullmatch(
                r"0|[1-9][0-9]{0,9}", fields[2]) and re.fullmatch(r"[0-9a-f]{64}", fields[3]):
            length = int(fields[2])
            data = payload[offset:offset + length]
            if len(data) != length or hashlib.sha256(data).hexdigest() != fields[3]:
                raise ValueError(f"package payload mismatch: {fields[0]}")
            info["entries"].append({"kind": "file", "path": fields[0], "mode": int(fields[1], 8), "size": length,
                                    "sha256": fields[3], "data": data})
            offset += length
        elif key == "symlink" and len(fields) == 2 and _contained(fields[0], fields[1]):
            info["entries"].append({"kind": "symlink", "path": fields[0], "target": fields[1]})
        elif key == "export" and len(fields) == 1:
            if info["layout"] != "store" or \
                    not fields[0].startswith("bin/") or fields[0].count("/") != 1:
                raise ValueError(f"bad export: {fields[0]}")
            if len(fields[0][4:]) > 24 or fields[0] in info["exports"]:
                raise ValueError("long or duplicate export")
            _check_export(fields[0], seen)
            info["exports"].append(fields[0])
            continue
        elif key == "end" and not value:
            ended = True
            continue
        else:
            raise ValueError(f"bad manifest line: {line!r}")
        seen[fields[0]] = info["entries"][-1]
    if not ended or offset != len(payload):
        raise ValueError("package payload length differs from its manifest")
    if len(info["entries"]) > FILES_MAX:
        raise ValueError("package holds too many entries")
    return info


def package_filename(name: str, version: str) -> str:
    filename = f"{name}-{version}{EXTENSION}"
    if len(filename) > COMPONENT_MAX:
        raise ValueError(f"package filename exceeds {COMPONENT_MAX} bytes")
    return filename


def producer_record(blob: bytes, roots) -> dict:
    return {"sha256": hashlib.sha256(blob).hexdigest(),
            "build_roots": sorted({str(Path(path).resolve()) for path in roots})}


def check_producer(name: str, blob: bytes, record: dict) -> None:
    from release_paths import check_paths
    roots = record.get("build_roots") if isinstance(record, dict) else None
    if not isinstance(roots, list) or not roots or any(
            not isinstance(root, str) or not Path(root).is_absolute() or root == "/" or
            str(Path(root)) != root or ".." in Path(root).parts or "\0" in root for root in roots):
        raise ValueError(f"missing or invalid producer build roots for {name}")
    if record.get("sha256") != hashlib.sha256(blob).hexdigest():
        raise ValueError(f"producer hash differs for {name}")
    # The exported application SDK carries this module without the product recipes.
    if (Path(__file__).resolve().parent / "package_seed.py").is_file():
        from package_seed import check_embedded_recipe
        check_embedded_recipe(name, blob, record)
    try:
        check_paths(name, blob, roots)
    except SystemExit as error:
        raise ValueError(str(error)) from error


def index_text(repo: Path, arch: str, serial: int, producers: dict | None = None) -> str:
    if not 1 <= serial <= 0xFFFFFFFF:
        raise ValueError("index serial must be a positive 32-bit integer")
    lines = [INDEX_MAGIC, f"arch {arch}", f"serial {serial}"]
    packages = sorted(repo.glob("*" + EXTENSION))
    if len(packages) > ROWS_MAX:
        raise ValueError("too many index rows")
    if not packages:
        raise ValueError(f"repository holds no packages: {repo}")
    if producers is not None and (not isinstance(producers, dict) or set(producers) != {p.name for p in packages}):
        raise ValueError("producer source inventory differs from repository")
    seen = set()
    for path in packages:
        if path.is_symlink() or not path.is_file() or path.stat().st_size > PAYLOAD_MAX + MANIFEST_MAX + 64:
            raise ValueError(f"invalid package file: {path.name}")
        blob = path.read_bytes()
        if producers is not None:
            check_producer(path.name, blob, producers[path.name])
        admit_bytes("package", blob)
        info = parse(blob)
        if info["arch"] != arch:
            raise ValueError(f"{path.name}: architecture {info['arch']} differs from the repository's {arch}")
        if path.name != package_filename(info["name"], info["version"]):
            raise ValueError(f"{path.name}: file name differs from its manifest identity")
        if (info["name"], info["version"]) in seen:
            raise ValueError(f"duplicate package {info['name']} {info['version']}")
        seen.add((info["name"], info["version"]))
        lines.append(f"pkg {info['name']} {info['version']} {info['layout']} {path.name} {len(blob)} "
                     f"{hashlib.sha256(blob).hexdigest()}")
    lines.append("end")
    text = "\n".join(lines) + "\n"
    if len(text) > INDEX_MAX:
        raise ValueError("index too large")
    admit_bytes("index", text.encode("ascii"))
    return text


def signature_text(secret: bytes, message: bytes) -> str:
    public = public_key(secret)
    return f"ed25519 {key_id(public)} {sign(secret, message).hex()}\n"


def read_secret(path: Path) -> bytes:
    text = path.read_text().strip()
    if not re.fullmatch(r"[0-9a-f]{64}", text):
        raise ValueError(f"not an okpkg signing key: {path}")
    return bytes.fromhex(text)


def public_text(public: bytes) -> str:
    return f"okpkg-ed25519-public {public.hex()}\n"


def read_public(path: Path) -> bytes:
    match = re.fullmatch(rb"okpkg-ed25519-public ([0-9a-f]{64})\n", path.read_bytes())
    if not match:
        raise ValueError(f"not a tagged okpkg public key: {path}")
    return bytes.fromhex(match[1].decode())


@contextmanager
def repository_lock(repo: Path):
    # The directory stays in place across package replacements.
    fd = os.open(repo, os.O_RDONLY | os.O_DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        yield
    finally:
        os.close(fd)


def unsigned_index(repo: Path, arch: str, serial: int) -> None:
    with repository_lock(repo):
        text = index_text(repo, arch, serial)
        with (repo / "INDEX").open("x", encoding="ascii") as file:
            file.write(text)


def sign_index(repo: Path, key: Path, catalogue: Path, *, sdk: dict | None = None) -> None:
    if key.resolve().is_relative_to(repo.resolve()):
        raise ValueError("keep the signing key outside the repository")
    if catalogue.resolve().is_relative_to(repo.resolve()):
        raise ValueError("keep the producer catalogue outside the repository")
    records = json.loads(catalogue.read_bytes())
    producers = records.get("packages") if isinstance(records, dict) else None
    if not isinstance(producers, dict) or not producers:
        raise ValueError("missing package producers")
    if sdk is not None:
        import app_sdk
        for filename, producer in producers.items():
            app_sdk.check_target(filename, producer, sdk)
    text = (repo / "INDEX").read_bytes()
    admit_bytes("index", text)
    lines = text.decode("ascii").splitlines()
    if sdk is not None and lines[1] != "arch " + sdk["arch"]:
        raise ValueError("The repository architecture differs from the application SDK.")
    if text != index_text(repo, lines[1][5:], int(lines[2][7:]), producers).encode("ascii"):
        raise ValueError("unsigned index differs from repository")
    signature = signature_text(read_secret(key), text)
    with (repo / "INDEX.sig").open("x", encoding="ascii") as file:
        file.write(signature)


def write_index(repo: Path, arch: str, serial: int, secret: bytes) -> dict:
    """Disposable qualification fixtures only. Product signing requires sign_index."""
    text = index_text(repo, arch, serial).encode("ascii")
    (repo / "INDEX").write_bytes(text)
    (repo / "INDEX.sig").write_text(signature_text(secret, text))
    return {"index_sha256": hashlib.sha256(text).hexdigest(), "key_id": key_id(public_key(secret))}


def verify_repo(repo: Path, public: bytes, producers: dict | None = None) -> list[dict]:
    text = (repo / "INDEX").read_bytes()
    sig = re.fullmatch(rb"ed25519 ([a-f0-9]{16}) ([a-f0-9]{128})\n", (repo / "INDEX.sig").read_bytes())
    if (not sig or sig[1].decode() != key_id(public) or len(text) > INDEX_MAX
            or not verify(public, text, bytes.fromhex(sig[2].decode()))):
        raise ValueError("repository index signature does not verify")
    admit_bytes("index", text)
    lines = text.decode("ascii").splitlines()
    if text != index_text(repo, lines[1][5:], int(lines[2][7:]), producers).encode("ascii"):
        raise ValueError("signed index differs from repository")
    rows = []
    for line in lines[3:-1]:
        _, name, version, layout, filename, size, sha = line.split(" ")
        blob = (repo / filename).read_bytes()
        if len(blob) != int(size) or hashlib.sha256(blob).hexdigest() != sha:
            raise ValueError(f"{filename}: differs from the index")
        parse(blob)
        rows.append({"name": name, "version": version, "layout": layout, "file": filename})
    return rows


def keygen(out: Path) -> bytes:
    out.mkdir(parents=True, exist_ok=False)
    secret = os.urandom(32)
    with os.fdopen(os.open(out / "signing.key", os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as file:
        file.write(secret.hex() + "\n")
    public = public_key(secret)
    (out / "signing.pub").write_bytes(public_text(public).encode("ascii"))
    return public


def main(sdk: dict | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("extension")
    p = sub.add_parser("keygen")
    p.add_argument("--out", type=Path, required=True)
    p = sub.add_parser("pack", description=(
        "Store launchers use share/applications/ID.desktop with ID, NAME_EN, NAME_ZH, "
        "ORDER and EXEC=/usr/pkg/bin/CMD. Export bin/CMD. See docs/PACKAGES.md."))
    p.add_argument("--name", required=True)
    p.add_argument("--version", required=True)
    p.add_argument("--arch", required=True, choices=ARCHES)
    p.add_argument("--layout", required=True, choices=LAYOUTS)
    p.add_argument("--root", type=Path, required=True)
    p.add_argument("--export", action="append", default=[])
    p.add_argument("--summary", default="")
    p.add_argument("--record", type=Path)
    p.add_argument("--build-root", action="append", type=Path, default=[])
    p.add_argument("--out", type=Path, required=True)
    p = sub.add_parser("index")
    p.add_argument("--repo", type=Path, required=True)
    p.add_argument("--arch", required=True, choices=ARCHES)
    p.add_argument("--serial", type=int, required=True)
    p = sub.add_parser("sign")
    p.add_argument("--repo", type=Path, required=True)
    p.add_argument("--key", type=Path, required=True)
    p.add_argument("--catalogue", type=Path, required=True)
    p = sub.add_parser("verify")
    p.add_argument("--repo", type=Path, required=True)
    p.add_argument("--pub", type=Path, required=True)
    p = sub.add_parser("inspect")
    p.add_argument("package", type=Path)
    args = parser.parse_args()
    try:
        if args.command == "extension":
            print(EXTENSION)
        elif args.command == "keygen":
            public = keygen(args.out)
            print(f"[okpkg] key {key_id(public)} SHA-256 {hashlib.sha256(public).hexdigest()}: {args.out}")
        elif args.command == "pack":
            if sdk is not None and sdk["arch"] != args.arch:
                raise ValueError("The package architecture differs from the application SDK.")
            blob = pack(args.name, args.version, args.arch, args.layout, args.root, args.export, args.summary)
            if args.out.exists():
                raise ValueError(f"output exists: {args.out}")
            if args.build_root and not args.record:
                raise ValueError("--build-root requires --record")
            if args.record:
                record = producer_record(blob, [Path.cwd(), args.root, args.out.parent, *args.build_root])
                if sdk is not None:
                    import app_sdk
                    record["app_sdk"] = app_sdk.package_target(sdk)
                with args.record.open("x") as file:
                    json.dump(record, file, indent=2)
            with args.out.open("xb") as file:
                file.write(blob)
            print(f"[okpkg] {args.out.name}: {len(blob)} bytes {hashlib.sha256(blob).hexdigest()}")
        elif args.command == "index":
            unsigned_index(args.repo, args.arch, args.serial)
        elif args.command == "sign":
            sign_index(args.repo, args.key, args.catalogue, sdk=sdk)
        elif args.command == "verify":
            rows = verify_repo(args.repo, read_public(args.pub))
            print(f"[okpkg] {len(rows)} packages verified")
        else:
            info = parse(args.package.read_bytes())
            print(f"{info['name']} {info['version']} {info['arch']} {info['layout']}")
            for entry in info["entries"]:
                print(f"  {entry['kind']} {entry['path']}")
    except (ValueError, OSError) as error:
        print(f"okpkg: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
