"""Independent readers and writers for the hosted archive codec test."""
import io
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import zipfile


def check(binary):
    payload = bytes(range(251)) * 261 + bytes(range(25))
    assert len(payload) == 65536
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        fixtures = []

        def path(name):
            fixtures.append(name)
            return root / name

        with zipfile.ZipFile(path("good.zip"), "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr("docs/data", payload)
        for i, name in enumerate(("../escape", "/absolute", "a/../../b", "a//b")):
            with zipfile.ZipFile(path(f"path{i}.zip"), "w") as z:
                z.writestr(name, b"x")
        with zipfile.ZipFile(path("bad-link.zip"), "w") as z:
            link = zipfile.ZipInfo("link")
            link.external_attr = 0o120777 << 16
            z.writestr(link, "../outside")
        with zipfile.ZipFile(path("overlap.zip"), "w") as z:
            z.writestr("parent", b"")
            z.writestr("parent/file", b"x")
        raw = bytearray((root / "good.zip").read_bytes())
        for offset in (22, raw.index(b"PK\x01\x02") + 24):
            raw[offset:offset + 4] = b"\xff" * 4
        path("huge.zip").write_bytes(raw)
        for suffix, mode in ((".tar", "w"), (".tar.gz", "w:gz")):
            with tarfile.open(path("good" + suffix), mode) as t:
                info = tarfile.TarInfo("docs/data")
                info.size = len(payload)
                info.mtime = 1.5
                t.addfile(info, io.BytesIO(payload))
            for i, kind in enumerate((tarfile.SYMTYPE, tarfile.LNKTYPE, tarfile.FIFOTYPE, tarfile.REGTYPE)):
                with tarfile.open(path(f"bad{i}" + suffix), mode) as t:
                    info = tarfile.TarInfo("link")
                    info.type = kind
                    if kind == tarfile.REGTYPE:
                        info.pax_headers = {"path": "../escape"}
                    else:
                        info.linkname = "../../outside"
                    t.addfile(info)
        for name, options, member in (
            ("good-global.tar", {"pax_headers": {"comment": "commit"}}, "docs/data"),
            ("good-long.tar", {"format": tarfile.GNU_FORMAT}, "docs/" + "x" * 120),
            ("bad-long.tar", {"format": tarfile.GNU_FORMAT}, "../" + "x" * 120),
        ):
            with tarfile.open(path(name), "w", **options) as t:
                info = tarfile.TarInfo(member)
                info.size = len(payload)
                t.addfile(info, io.BytesIO(payload))
        # A name for every member has no use but to mislead.
        with tarfile.open(path("bad-global.tar"), "w", pax_headers={"path": "docs/data"}) as t:
            t.addfile(tarfile.TarInfo("other"))
        with zipfile.ZipFile(path("names.zip"), "w") as z:
            for name in ("a:b.txt", "a\\..\\b", "C:\\outside"):
                info = zipfile.ZipInfo("x")
                info.filename = name
                z.writestr(info, b"x")
        # The target of a link counts from its folder and through other links.
        for i, (good, name, target) in enumerate((
            (1, "docs/link", "../other/./file"), (1, "link", "missing"), (1, "a/b/link", "../../" + "x" * 120),
            (0, "docs/link", "../../other"), (0, "link", "/etc/passwd"), (0, "link", "docs/.."), (0, "docs/link", "a/../b"),
        )):
            for form in (tarfile.GNU_FORMAT, tarfile.PAX_FORMAT):
                with tarfile.open(path(f"{'link' if good else 'bad-link'}{i}-{form}.tar"), "w", format=form) as t:
                    info = tarfile.TarInfo(name)
                    info.type, info.linkname, info.mode = tarfile.SYMTYPE, target, 0o777
                    t.addfile(info)
            with zipfile.ZipFile(path(f"{'link' if good else 'bad-link'}{i}.zip"), "w") as z:
                info = zipfile.ZipInfo(name)
                info.external_attr = 0o120777 << 16
                z.writestr(info, target)
        huge = tarfile.TarInfo("data")
        huge.size = 1 << 32
        path("huge.tar").write_bytes(huge.tobuf() + bytes(1024))
        gzip = bytearray((root / "good.tar.gz").read_bytes())
        gzip[-4:] = b"\xff" * 4
        path("huge.tar.gz").write_bytes(gzip)
        subprocess.run([binary, *fixtures], cwd=root, check=True)
        for name, method in (("store.zip", zipfile.ZIP_STORED), ("out.zip", zipfile.ZIP_DEFLATED)):
            with zipfile.ZipFile(root / name) as z:
                assert z.getinfo("docs/data").compress_type == method
                assert z.read("docs/data") == payload and z.getinfo("docs/").is_dir()
                assert z.read("empty") == b""
                assert [z.getinfo(n).external_attr >> 16 for n in ("docs/", "docs/data", "empty", "docs/link")] == \
                    [0o40750, 0o100755, 0o100600, 0o120777]
                assert z.read("docs/link") == b"../empty"
        for name in ("out.tar", "out.tar.gz"):
            with tarfile.open(root / name) as t:
                assert t.getmember("docs").isdir()
                assert t.extractfile("docs/data").read() == payload
                assert t.extractfile("empty").read() == b""
                assert [t.getmember(n).mode for n in ("docs", "docs/data", "empty")] == [0o750, 0o755, 0o600]
                assert t.getmember("docs/link").issym() and t.getmember("docs/link").linkname == "../empty"


if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve())
