"""Run in a private directory with host libc or a stock pinned x86_64 musl build."""
from datetime import datetime, timedelta, timezone
import io
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from zoneinfo import ZoneInfo

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import musl_source


class ZoneTests(unittest.TestCase):
    def run_model(self, musl=None):
        with tempfile.TemporaryDirectory() as scratch:
            work = Path(scratch)
            program = work / "zone"
            (work / "okgui").mkdir()
            (work / "localtime").symlink_to("okgui/localtime")
            cc = ["cc", "-std=c11", "-O2", '-DTS_ZONE_DIR="okgui"']
            link = []
            if musl:
                archive = musl / f"musl-{musl_source.VERSION}.tar.gz"
                self.assertEqual(musl_source.digest(archive), musl_source.source_pin()["archive_sha256"])
                lib = musl / "sysroot/usr/lib"
                cc += ["-nostdinc", "-I" + str(lib.parent / "include"),
                       "-nostdlib", "-static", "-no-pie", lib / "crt1.o", lib / "crti.o"]
                link = [lib / "libc.a", "-lgcc", lib / "crtn.o"]
            subprocess.run([*cc, "-Wall", "-Wextra", "-Werror", ROOT / "tests/time_zone_tests.c",
                            ROOT / "apps/setupd/protocol.c", *link, "-o", program], check=True)
            path = ":" + str(work / "localtime")

            # Redirect libc's default path into the private root. Each new
            # process uses plain localtime_r, without the GUI refresh helper.
            def stock(case):
                subprocess.run([program, case], cwd=work, timeout=5, check=True,
                               env=dict(os.environ, TZ=path))

            stock("missing")
            records = io.BytesIO(subprocess.check_output(
                [program], cwd=work, timeout=15, env=dict(os.environ, TEST_LOCALTIME=path)))
            stock("fixed")

            # Parse every footer with an independent TZif implementation.
            count = 0
            while length := records.read(1):
                data = records.read(length[0])
                zone = ZoneInfo.from_file(io.BytesIO(data))
                standard = int.from_bytes(data[44:48], "big", signed=True)
                offsets = [datetime(2026, month, 1, tzinfo=timezone.utc).astimezone(zone).utcoffset().total_seconds()
                           for month in (1, 7)]
                self.assertEqual(list(map(int, records.readline().split())), offsets, data)
                expected = {standard, standard + 3600} if b"," in data.split(b"\n")[-2] else {standard}
                self.assertEqual(set(offsets), expected, data)
                count += 1
            self.assertGreater(count, 50)
            with (work / "london").open("rb") as stream:
                london = ZoneInfo.from_file(stream)
            with (work / "localtime").open("rb") as stream:
                fixed = ZoneInfo.from_file(stream)
            for month, hours in ((1, 0), (7, 1)):
                utc = datetime(2026, month, 1, tzinfo=timezone.utc)
                self.assertEqual(utc.astimezone(london).utcoffset(), timedelta(hours=hours))
                self.assertEqual(utc.astimezone(fixed).utcoffset(), timedelta(minutes=345))

            (work / "london").replace(work / "okgui/localtime")
            stock("london")

    def test_rules_and_publication(self):
        self.run_model()

    @unittest.skipUnless(os.environ.get("OK_TEST_HOST_MUSL"), "needs a local x86_64 musl build")
    def test_stock_musl(self):
        self.run_model(Path(os.environ["OK_TEST_HOST_MUSL"]).resolve())


if __name__ == "__main__":
    unittest.main()
