"""The verdict of scripts/test_linux_graphics.py on recorded output; no guest runs."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from test_linux_graphics import STEPS, judge, judge_mesa

PROBE = Path(__file__).resolve().parents[1] / "musl/graphics_static.c"
BOOT = b"OK_LIBLINUX graphics=attached\r\nOK_LIBLINUX package=loaded\r\noksh> /root/graphics\r\n"
RAN = b"".join(b"GRAPHICS_STEP %s ms=12\r\n" % step.encode() for step in STEPS)
GOOD = BOOT + RAN + b"OK_SMP_LOCKS violations=0\r\nGRAPHICS_PASS checks=812\r\n"


class LinuxGraphicsRunnerTests(unittest.TestCase):
    def test_only_a_complete_pass_on_one_driver_is_good(self):
        self.assertIsNone(judge(GOOD))
        for bad, reason in ((GOOD.replace(b"package=loaded", b"package=refused"), "not loaded"),
                            (BOOT + RAN, "0 verdicts"), (GOOD + GOOD, "2 verdicts"),
                            (GOOD.replace(b"_STEP waits", b"_STEP other"), "steps"),
                            (GOOD.replace(b"PASS checks=812", b"FAIL step=waits line=3 errno=5"), "step=waits"),
                            (BOOT + b"OK_LIBLINUX graphics_end=fault calls=9\r\n" + GOOD[len(BOOT):], "ended"),
                            (GOOD.replace(b"violations=0", b"violations=1"), "lock violations")):
            with self.subTest(reason=reason):
                self.assertIn(reason, judge(bad))

    def test_mesa_must_draw_with_the_host(self):
        self.assertIsNone(judge_mesa(BOOT + b"GL_RENDERER=virgl (host) PASS\r\noksh> "))
        for line, reason in ((b"GL_RENDERER=softpipe PASS", "softpipe"),
                             (b"GL_RENDERER=virgl (host) FAIL wrong pixel", "wrong pixel"), (b"killed", "no answer")):
            with self.subTest(reason=reason):
                self.assertIn(reason, judge_mesa(BOOT + line + b"\r\n"))
        self.assertIn("ended", judge_mesa(BOOT + b"GL_RENDERER=virgl PASS\r\nOK_LIBLINUX graphics_end=fault calls=9\r\n"))

    def test_the_probe_has_the_steps_the_runner_expects(self):
        listed = PROBE.read_text().split("} steps[] = {", 1)[1].split("};", 1)[0]
        self.assertEqual(tuple(part.split('"')[1] for part in listed.split("},")), STEPS)


if __name__ == "__main__":
    unittest.main()
