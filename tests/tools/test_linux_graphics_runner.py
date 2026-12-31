"""The verdicts of the Linux graphics driver's scripts on recorded output; no guest runs."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from test_linux_desktop import judge_domains, own_line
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
        listed = PROBE.read_text().split("struct step steps[] = {", 1)[1].split("};", 1)[0]
        self.assertEqual(tuple(part.split('"')[1] for part in listed.split("},")), STEPS)

    def test_a_desktop_run_accepts_only_the_ends_it_asked_for(self):
        up, down = "OK_LIBLINUX graphics=attached\n", 'OK_LIBLINUX graphics=inject-fault\nOK_LIBLINUX graphics_end=fault calls=9 text=""\n'
        good = "OK_LIBLINUX net=attached\n" + up + "OK_LIBLINUX screen=offered\n" + (down + up) * 2 + "OK_SMP_LOCKS violations=0\n"
        self.assertIsNone(judge_domains(good, 2, True))
        for bad, reason in ((good.replace("screen=offered", "screen="), "no display"), (good + down, "ended 3 times"),
                            (good.replace("OK_LIBLINUX graphics=inject-fault\n", "", 1), "ended 2 times"),
                            (good.replace("end=fault", "end=watchdog"), "watchdog"), (good[:-len(up) - 26], "come back"),
                            (good + "OK_LIBLINUX net_end=fault calls=9\n", "network"),
                            (good.replace("violations=0", "violations=2"), "lock violations [2]")):
            with self.subTest(reason=reason):
                self.assertIn(reason, judge_domains(bad, 2, True))
        self.assertIsNone(judge_domains(good.replace("net=attached", ""), 2, False))

    def test_the_network_card_has_its_slot_and_its_interrupt_line_alone(self):
        line = ["-device", "virtio-gpu-pci,id=gpu0", "-device", "virtio-net-pci,netdev=net0", "-device", "virtio-tablet-pci"]
        self.assertEqual(own_line(line)[1::2], ["virtio-gpu-pci,id=gpu0,addr=0x3", "virtio-net-pci,netdev=net0,addr=0x8,romfile=",
                                                "virtio-tablet-pci,addr=0x5"])
        slots = [int(word.rsplit("addr=", 1)[1], 16) for word in own_line(["virtio-rng-pci"] * 12)]
        self.assertTrue(len(set(slots)) == 12 and all(slot % 4 for slot in slots))


if __name__ == "__main__":
    unittest.main()
