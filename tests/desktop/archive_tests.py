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
        for i, name in enumerate(("../escape", "/absolute", "a/../../b", "a\\..\\b", "C:/outside", "a//b")):
            with zipfile.ZipFile(path(f"path{i}.zip"), "w") as z:
                z.writestr(name, b"x")
        with zipfile.ZipFile(path("link.zip"), "w") as z:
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
        for name in ("out.tar", "out.tar.gz"):
            with tarfile.open(root / name) as t:
                assert t.getmember("docs").isdir()
                assert t.extractfile("docs/data").read() == payload
                assert t.extractfile("empty").read() == b""


if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve())
