"""The seat0 guest harness's QEMU command and screendump checks (no guest runs here)."""

import argparse
import importlib.util
import os
import subprocess
from pathlib import Path
import sys
import tempfile
import unittest

scripts = Path(__file__).resolve().parents[2] / "scripts"
sys.path.insert(0, str(scripts))
spec = importlib.util.spec_from_file_location("display_input_harness", scripts / "test_display_input.py")
harness = importlib.util.module_from_spec(spec)
spec.loader.exec_module(harness)

ARCHES = ("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc")


class BurstTests(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "needs OK_TEST_KERNEL_SDK")
    def test_seatprobe_capacity(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "burst"
            sdk = Path(os.environ["OK_TEST_KERNEL_SDK"])
            subprocess.run(["cc", "-std=c11", "-D_GNU_SOURCE", "-Wall", "-Wextra", "-Werror", "-Wno-sign-compare",
                            "-I", sdk / "include", scripts.parent / "tests/seatprobe_burst_tests.c",
                            "-Wl,--wrap=open,--wrap=ioctl,--wrap=poll,--wrap=read", "-o", binary], check=True)
            output = subprocess.check_output([binary], text=True, timeout=10)
            self.assertIn("keys=1638 device=keyboard sequence=" + ",".join(["30:1", "30:0"] * 819) + " dropped=", output)
            self.assertIn("fail=burst-truncated", output)
            self.assertRegex(output, r"keys=2 device=keyboard sequence=30:1,30:0 dropped=3 driver_dropped=9 .*recovery=4")

    def test_sequence_limit_and_truncation(self):
        import test_input_burst as burst
        events = burst.expected(burst.event_count("1638"))
        encoded = ",".join(f"{key}:{state}" for key, state in events)
        self.assertLess(len(encoded), 8192)
        self.assertEqual(burst.sequence(1638, encoded), events)
        with self.assertRaisesRegex(RuntimeError, "truncated"):
            burst.sequence(1700, encoded)
        for value in ("0", "1639", "1700"):
            with self.assertRaises(argparse.ArgumentTypeError):
                burst.event_count(value)


class CommandTests(unittest.TestCase):
    def command(self, arch):
        return harness.guest_command(Path("/q"), arch, Path("/k.bin" if arch in ("i386", "x86_64") else "/k"),
                                     Path("/d.img"), Path("/s.sock"), arch == "ppc")

    def test_every_profile_gets_a_gpu_a_seat_keyboard_and_qmp(self):
        for arch in ARCHES:
            with self.subTest(arch=arch):
                command = self.command(arch)
                bus = "device" if arch in harness.MMIO else "pci"
                self.assertIn(f"virtio-gpu-{bus},id=gpu0,xres=640,yres=480", command)
                self.assertIn(f"virtio-keyboard-{bus},id=seatkbd,display=gpu0", command)
                self.assertEqual(command[-2:], ["-qmp", "unix:/s.sock,server=on,wait=off"])
                self.assertEqual("ramfb,id=ramfb0" in command, arch in harness.RAMFB)
                self.assertEqual("qemu-xhci,id=xhci" in command, arch in harness.USB)
                self.assertEqual("usb-kbd,bus=xhci.0,id=usbkbd,display=gpu1" in command, arch in harness.USB)
                self.assertNotIn("ramfb", command)

    def test_seat_keyboard_avoids_the_rescue_keyboard(self):
        # virtio-mmio: first -device gets the highest address, the kernel takes
        # the lowest keyboard. PCI: the kernel (LoongArch) takes the lowest slot.
        for arch in ARCHES:
            with self.subTest(arch=arch):
                command = self.command(arch)
                seat = command.index("virtio-keyboard-device,id=seatkbd,display=gpu0" if arch in harness.MMIO
                                     else "virtio-keyboard-pci,id=seatkbd,display=gpu0")
                rescue = [i for i, item in enumerate(command) if item.startswith("virtio-keyboard-") and i != seat]
                for index in rescue:
                    self.assertEqual(seat < index, arch in harness.MMIO)


class SmpTests(unittest.TestCase):
    NAMES = harness.CHECK_NAMES

    def report(self, cpus=4, sync=b"pass", **changed):
        counts = {name: 0 for name in self.NAMES}
        counts["max_lock_depth"] = 5
        counts.update(changed)
        fields = b"".join(b" %s=%d" % (name.encode(), counts[name]) for name in self.NAMES)
        return (b"OK_DRIVER_MODULE code_sync=" + sync + b" online_cpus=%d\n" % cpus +
                b"OK_SMP_KERNEL_CHECKS scope=hardware debug=1" + fields + b"\n")

    def test_smp_option_reaches_qemu(self):
        command = harness.guest_command(Path("/q"), "rv64", Path("/k"), Path("/d.img"), Path("/s.sock"), False, 4)
        self.assertEqual(command[command.index("-smp") + 1], "4")
        self.assertNotIn("-smp", harness.guest_command(Path("/q"), "rv64", Path("/k"), Path("/d.img"),
                                                       Path("/s.sock"), False))

    def test_clean_report_passes(self):
        self.assertEqual(harness.smp_checks(self.report(), 4)["checks"]["bkl_asserts"], 0)

    def test_boot_checks_cannot_stand_in_for_a_probe_report(self):
        boot = self.report()
        with self.assertRaisesRegex(RuntimeError, "after seatprobe"):
            harness.smp_checks(boot + b"oksh> ", 4, len(boot))
        with self.assertRaisesRegex(RuntimeError, "queue_asserts"):
            harness.smp_checks(boot + self.report(queue_asserts=1), 4, len(boot))

    def test_any_counter_code_sync_or_cpu_count_fails(self):
        for name in ("bkl_asserts", "lock_violations", "poll_audit_ready", "held_asserts"):
            with self.subTest(name=name), self.assertRaisesRegex(RuntimeError, name):
                harness.smp_checks(self.report(**{name: 1}), 4)
        for serial in (self.report(sync=b"fail"), self.report(cpus=3), self.report(max_lock_depth=13),
                       b"OK_DRIVER_MODULE code_sync=pass online_cpus=4\n"):
            with self.subTest(serial=serial[-40:]), self.assertRaises(RuntimeError):
                harness.smp_checks(serial, 4)


class InterjectionTests(unittest.TestCase):
    def test_a_diagnostic_inside_a_client_line_is_removed_and_the_line_rejoined(self):
        serial = (b"OK_INPUT_CLIENT ready devices=5\r\nO\r\nOK_NATIVE scope=hardware interrupt=preempted\r\n"
                  b"K_INPUT_CLIENT scope=hardware device=virtio-input0\r\n")
        self.assertEqual(harness.client_view(serial), b"OK_INPUT_CLIENT ready devices=5\r\n"
                                                      b"OK_INPUT_CLIENT scope=hardware device=virtio-input0\r\n")

    def test_a_diagnostic_between_lines_keeps_the_line_break(self):
        serial = b"OK_SEAT_CLIENT displays=2\r\nOK_NATIVE scope=hardware timer=preempted\r\nOK_INPUT_CLIENT ready\r\n"
        self.assertEqual(harness.client_view(serial), b"OK_SEAT_CLIENT displays=2\nOK_INPUT_CLIENT ready\r\n")

    def test_timer_between_sessiond_and_pid1_keeps_the_protocol_line_complete(self):
        ready = b"OK_SESSIOND ready pid=61 protocols=OKCOMP1-ready,OKSESS1-enroll-login,desktop-start-fd"
        report = b"NATIVE_PID1 scope=hardware event=simple-ready service=console\r\n"
        serial = ready + b"\r\nOK_NATIVE scope=hardware timer=preempted\r\n" + report
        self.assertEqual(harness.client_view(serial), ready + b"\n" + report)

    def test_a_long_record_is_rejoined_before_the_kernels_reports(self):
        report = b"\r\nOK_ENTRY_STACKS version=1 scope=actual-user cpu=0\r\nOK_IRQ_PLATFORM scope=hardware waits=1\r\n"
        for start, end in ((b"OK_TERM pty offset=143 hex=", b"6"), (b"OK_DESKTOP frame=1 ", b"settin")):
            head = start + b"6" * (256 - len(start) - len(end)) + end
            for tail in (b"gs", b"57463", b" wide=0,2"):
                with self.subTest(start=start, tail=tail):
                    view = harness.client_view(b"OK_A\r\n" + head + report + tail + b"\r\nOK_B\r\n")
                    self.assertEqual(view, b"OK_A\r\n" + head + tail + report + b"\r\nOK_B\r\n")
            kernel = b"OK_SMP_LOCKS scope=" + b"6" * 237
            self.assertEqual(harness.client_view(kernel + report + b"NATIVE_PID1\r\n"), kernel + report + b"NATIVE_PID1\r\n")
            # A second cut of the same record.
            serial = head + report + b"7" * 256 + report + b"8\r\nOK_B\r\n"
            self.assertTrue(harness.client_view(serial).startswith(head + b"7" * 256 + b"8\r\n"))
            self.assertEqual(len(harness.client_view(serial)), len(serial))
            for serial in (head + report + b"OK_B\r\n", head + report, head + report + b"57", head + report + b"\r\nOK_B\r\n",
                           head[:-1] + report + b"abc: done\r\n"):
                with self.subTest(start=start, serial=serial[-12:]):
                    self.assertEqual(harness.client_view(serial), serial)

    def test_pty_finishes_between_the_diagnostic_newline_and_its_header(self):
        head = b"OK_TERM pty offset=501 hex=" + b"6" * 229
        tail = b"2356561393064620d0a"
        diagnostic = b"\r\nOK_ENTRY_STACKS version=1 scope=actual-user cpu=0\r\n"
        split = head + b"\r\n" + tail + diagnostic
        self.assertEqual(harness.client_view(split), head + tail + b"\r\n" + diagnostic)
        for serial in (split[1:], split.replace(b"66", b"6", 1), split.replace(tail, b"invalid"),
                       split.replace(b"OK_ENTRY_STACKS", b"OK_TERM")):
            self.assertEqual(harness.client_view(serial), serial)

    def test_child_wait_between_terminal_chunks_keeps_both_reports(self):
        head = b"OK_TERM pty offset=501 hex=" + b"6" * 229
        tail = b"56561393064620d0a\r\n"
        wait = b"OK_NATIVE_CHILD_WAIT pid=74 tid=74 request=131 wait=131 outcome=complete result=77 live=0\r\n"
        self.assertEqual(harness.client_view(head + wait + tail), head + tail + wait)
        for data in (head[:-1] + wait + tail, head + wait + tail[:-2], head + wait + b"other\r\n"):
            self.assertEqual(harness.client_view(data), data)

    def test_service_ready_in_the_same_read_as_the_prompt(self):
        for prompt in ("oksh>", "Login:", "Password:", "New account name:", "New password:", "Repeat new password:"):
            with self.subTest(prompt=prompt):
                row = prompt.encode() + b" NATIVE_PID1 scope=hardware event=simple-ready service=console\r\n"
                pattern = harness.console_prompt(prompt)
                self.assertRegex(harness.client_view(row).decode(), pattern)
                self.assertRegex(harness.client_view(row[:len(prompt) + 1]).decode(), pattern)
                for other in (prompt, prompt + "x", prompt + "\nother", row[len(prompt):].decode()):
                    self.assertNotRegex(other, pattern)

    def test_a_report_behind_a_console_prompt_is_a_line(self):
        for prompt in (b"Login:", b"Account name:", b"Password:", b"New account name:", b"Repeat new password:", b"oksh>"):
            for report in (b"OK_GREETER ready output=640x480\r\n", b"netd: configured eth0 dhcp\r\n"):
                with self.subTest(prompt=prompt, report=report):
                    serial = b"\r\n" + prompt + b" " + report
                    self.assertEqual(harness.client_view(serial), b"\r\n" + prompt + b"\n" + report)
        for serial in (b"Login: ", b"Login: ann\r\n", b"oksh> echo OK_\r\n", b"x Login: OK_A\r\n"):
            with self.subTest(serial=serial):
                self.assertEqual(harness.client_view(serial), serial)


class ScreendumpTests(unittest.TestCase):
    def write(self, width, height, pixel):
        handle = tempfile.NamedTemporaryFile(suffix=".ppm", delete=False)
        with handle:
            handle.write(f"P6\n{width} {height}\n255\n".encode())
            for y in range(height):
                for x in range(width):
                    handle.write(bytes(pixel(x, y)))
        self.addCleanup(Path(handle.name).unlink)
        return Path(handle.name)

    def test_pattern_quadrants(self):
        def pattern(x, y):
            if y < 4:
                return (255, 0, 0) if x < 8 else (0, 255, 0)
            return (0, 0, 255) if x < 8 else (255, 255, 0)
        self.assertEqual(harness.quadrant_colours(self.write(16, 8, pattern)), harness.QUADRANTS)

    def test_other_image_differs_and_bad_header_refused(self):
        self.assertNotEqual(harness.quadrant_colours(self.write(16, 8, lambda x, y: (6, 16, 24))), harness.QUADRANTS)
        bad = self.write(2, 2, lambda x, y: (0, 0, 0))
        bad.write_bytes(b"P5\n2 2\n255\n" + bytes(4))
        with self.assertRaises(ValueError):
            harness.read_ppm(bad)


if __name__ == "__main__":
    unittest.main()
