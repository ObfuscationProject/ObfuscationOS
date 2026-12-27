"""The USB hotplug guest harness's QEMU command and event checks (no guest runs here)."""

from pathlib import Path
import sys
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

    def test_memory_that_does_not_come_back_is_a_leak(self):
        for after, passes in (((900, 700, 998), True), ((900,) * 7, False)):
            readings = iter((800, 1000, *after))
            guest = mock.Mock(free_kib=lambda: next(readings), close=dict)
            with self.subTest(after=after):
                if passes:
                    self.assertEqual(harness.case_rounds(guest)["free_kib"], [800, 1000, *after])
                else:
                    with self.assertRaisesRegex(RuntimeError, "free memory"):
                        harness.case_rounds(guest)

    def test_no_event_is_sent_for_a_missing_device(self):
        with self.assertRaisesRegex(RuntimeError, "not plugged in"):
            Guest().key("a", True)


if __name__ == "__main__":
    unittest.main()
