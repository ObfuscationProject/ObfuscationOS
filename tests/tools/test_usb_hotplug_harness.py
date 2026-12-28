"""The USB hotplug guest harness's QEMU command and event checks (no guest runs here)."""

from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import test_usb_hotplug_guest as harness  # noqa: E402


def key(number, code, pressed, mods=0):
    return (f"OK_COMPOSITOR input=key code={code} state={min(pressed, 1)} focus=1 sym=0x0 mods=0x{mods:x}\n"
            f"OK_EDIT ev={number} key={code} mods={mods} pressed={pressed}\n")


class Guest(harness.UsbGuest):
    """A session's text without QEMU."""

    def __init__(self, text=""):
        self.text, self.ids, self.sent = text, {}, []
        self.reply = lambda text: text

    def view(self):
        return self.text

    def until(self, predicate, what):
        if not predicate():
            raise RuntimeError(f"timeout waiting for {what}")

    def type(self, text, client):
        self.text += self.reply(text)


def typed(text):
    return "".join(key(1, harness.ds.EVDEV[c], 1) + key(2, harness.ds.EVDEV[c], 0) for c in text)


class CommandTests(unittest.TestCase):
    def test_only_usb_devices_are_bound_to_a_console(self):
        for arch in sorted(harness.USB):
            for devices in {devices for _, devices in harness.CASES.values()}:
                with self.subTest(arch=arch, devices=devices):
                    command = harness.usb_command(Path("/q"), arch, Path("/k.bin"), Path("/d.img"), Path("/s.sock"),
                                                  arch == "ppc", devices)
                    bound = [item.split(",")[0] for item in command if "display=" in item]
                    self.assertEqual(bound, list(devices))
                    self.assertIn("qemu-xhci,id=xhci,p2=5", command)
                    self.assertEqual(command[-2:], ["-qmp", "unix:/s.sock,server=on,wait=off"])


class EventTests(unittest.TestCase):
    def test_text_has_shifted_and_repeated_keys(self):
        text = key(1, 30, 1, 1) + key(2, 30, 0, 1) + key(3, 17, 1) + key(4, 17, 2) + key(5, 17, 2) + key(6, 17, 0)
        self.assertEqual(harness.typed_text(text), "Awww")

    def test_an_unreleased_key_or_button_is_down(self):
        self.assertEqual(harness.still_down(key(1, 17, 1) + key(2, 17, 0)), [])
        self.assertEqual(harness.still_down(key(1, 17, 1) + key(2, 17, 2)), ["client:17", "seat:17"])
        button = "OK_COMPOSITOR input=button code=272 state=1 focus=1 x=3 y=4\n"
        self.assertEqual(harness.still_down(button), ["seat:272"])

    def test_expected_text_accepts_only_late_probes_before_it(self):
        guest = Guest(typed("k"))
        guest.reply = lambda text: typed("k" + text)
        guest.expect_text("one")
        for reply in (typed("xone"), typed("onex"), typed("on"), ""):
            with self.subTest(reply=reply), self.assertRaises(RuntimeError):
                guest = Guest(typed("k"))
                guest.reply = lambda text, reply=reply: reply
                guest.expect_text("one")

    def test_a_cancelled_press_is_not_down(self):
        press = ("OK_COMPOSITOR input=button code=272 state=1 focus=1 x=3 y=4\n"
                 "OK_EDIT ev=1 button=272 pressed=1 x=3 y=4\n")
        self.assertEqual(harness.still_down(press), ["client:272", "seat:272"])
        loss = "OK_COMPOSITOR input=loss device=usb-tablet0 driver_dropped=0 seat_dropped=1\n"
        self.assertRegex(loss, harness.LOSS)
        self.assertEqual(harness.still_down(press + loss + "OK_EDIT ev=2 cancel\n"), [])
        self.assertEqual(harness.still_down(loss + "OK_EDIT ev=2 cancel\n" + press),
                         ["client:272", "seat:272"])

    def test_a_lost_keyboard_holds_no_key(self):
        loss = "OK_COMPOSITOR input=loss device=usb-keyboard0 driver_dropped=1 seat_dropped=0\n"
        button = "OK_COMPOSITOR input=button code=272 state=1 focus=1 x=3 y=4\n"
        self.assertEqual(harness.still_down(key(1, 17, 1) + button + loss), ["seat:272"])
        self.assertEqual(harness.still_down(loss + key(1, 17, 1)), ["client:17", "seat:17"])
        self.assertNotRegex(loss, harness.KEY_LOSS)
        self.assertRegex(loss + "OK_COMPOSITOR text_input=leave surface=1\nOK_COMPOSITOR focus=keyboard surface=1\n",
                         harness.KEY_LOSS)

    def test_memory_that_does_not_come_back_is_a_leak(self):
        for before, after, error in (
                ((3000, 5000, 5000), (4990,), None), ((5000, 3000, 4990), (2990, 3000, 4990), None),
                # The high level still rises.
                ((3000, 5000, 3500, 5500, 3500, 5500), (5500,), None),
                ((3000,) * harness.MEMORY_SESSIONS, (3000,), None),
                ((3000, 5000, 5000), (3000, 4000) * (harness.MEMORY_SESSIONS // 2), "before 20 rounds"),
                # Both readings low and a leak of 1 MiB: the high level shows it is not comparable.
                ((3000,) * harness.MEMORY_SESSIONS, (4000,), "inconclusive")):
            readings = iter((*before, *after))
            guest = mock.Mock(free_kib=lambda: next(readings), close=dict)
            with self.subTest(before=before, after=after):
                if error is None:
                    self.assertEqual(harness.case_rounds(guest)["free_kib"],
                                     {"before": list(before), "after": list(after)})
                else:
                    with self.assertRaisesRegex(RuntimeError, error):
                        harness.case_rounds(guest)
                self.assertEqual(list(readings), [])

    def test_no_event_is_sent_for_a_missing_device(self):
        with self.assertRaisesRegex(RuntimeError, "not plugged in"):
            Guest().key("a", True)


class QmpTests(unittest.TestCase):
    """A QEMU that stands still must not hold the test."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "qmp.sock"
        self.server = socket.socket(socket.AF_UNIX)
        self.addCleanup(self.server.close)
        self.server.bind(str(self.path))
        self.server.listen(1)

    def test_a_missing_answer_ends_the_wait(self):
        answers = b'{"QMP": {}}\n{"return": {}}\n'
        for sent, use in ((b"", lambda qmp: None), (answers, lambda qmp: qmp.command("qom-list"))):
            with self.subTest(sent=sent), mock.patch.object(harness.desk.Qmp, "GRACE_SECONDS", 0.2):
                held = []

                def serve():
                    held.append(self.server.accept()[0])
                    held[0].sendall(sent)
                thread = threading.Thread(target=serve)
                thread.start()
                with self.assertRaisesRegex(RuntimeError, "does not answer"):
                    use(harness.desk.Qmp(self.path, harness.time.monotonic() + 0.5))
                thread.join()
                held[0].close()

    def test_a_guest_without_qmp_is_stopped(self):
        started = []
        real = subprocess.Popen

        def start(command, **arguments):
            started.append(real(["sleep", "600"], **arguments))
            return started[-1]
        args = mock.Mock(timeout=0.3)
        with mock.patch.object(harness.UsbGuest, "machine", lambda *_: ([], ())), \
                mock.patch.object(harness.desk.subprocess, "Popen", start), \
                mock.patch.object(harness.desk.Qmp, "GRACE_SECONDS", 0.2), self.assertRaises(RuntimeError):
            harness.UsbGuest(args, Path("/d"), self.path, self.path.parent, "stuck", ())
        self.assertIsNotNone(started[0].poll())
        started[0].stdin.close()
        started[0].stdout.close()


if __name__ == "__main__":
    unittest.main()
