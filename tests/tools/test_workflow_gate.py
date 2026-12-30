#!/usr/bin/env python3
"""Hosted checks of the workflow gate's own reading of the guest
(scripts/test_desktop_workflow.py); no guest runs here."""
from __future__ import annotations

from datetime import datetime, timedelta, timezone
from pathlib import Path
import random
import sys
import types
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))

import test_desktop_apps as apps  # noqa: E402
import test_desktop_workflow as day  # noqa: E402

INTERJECTION = b"\r\nOK_NATIVE scope=hardware timer=tick\r\n"


class DesktopWorkflowTests(unittest.TestCase):
    def test_the_incremental_view_is_the_whole_view(self):
        source = random.Random(7)
        whole = b""
        for number in range(6000):
            line = f"OK_TERM row={number} text={number:040x} wide=-\r\n".encode()
            if source.random() < 0.05:
                cut = source.randrange(len(line) - 2)
                line = line[:cut] + INTERJECTION + line[cut:]
            whole += line
        guest = day.Guest.__new__(day.Guest)
        guest.serial, guest.converted, guest.converted_to = bytearray(), "", 0
        at = 0
        while at < len(whole):
            step = source.randrange(1, 9000)
            guest.serial += whole[at:at + step]
            at += step
            guest.view()
        self.assertGreater(guest.converted_to, len(whole) // 2)
        self.assertEqual(guest.view(), apps.client_view(whole).decode().replace("\r", ""))

    def test_passwords_and_terminal_keys_never_enter_the_replay(self):
        for secret in (day.INTERMEDIATE, day.CHANGED, day.RESET):
            encoded = secret.encode().hex()
            pieces = f"OK_TERM pty offset=0 hex={encoded[:4]}\nOK_TERM pty offset=2 hex={encoded[4:]}\n"
            for report in (secret, encoded, pieces, "OK_TERM key=30 mods=0 bytes=1\n"):
                with self.assertRaisesRegex(RuntimeError, "password|key codes"):
                    day.replays(types.SimpleNamespace(text=lambda: report), "boot")

    def test_offset_clock_before_network_time(self):
        for arch in ("ppc", "loongarch64"):
            guest = types.SimpleNamespace(args=types.SimpleNamespace(arch=arch), offset=timedelta(minutes=317))
            steps = []

            def step(name, action):
                steps.append(name)
                if name == "clock":
                    action(guest)

            with self.subTest(arch=arch), patch.object(day, "clock") as clock:
                day.first_session(step)
                clock.assert_called_once_with(guest, guest.offset)
                self.assertLess(steps.index("clock"), steps.index("fetch"))

    def test_the_clock_is_read_as_utc_to_two_minutes(self):
        def panel(moment: datetime):
            fields = f"{moment.month - 1}-{moment.day}-{moment.isoweekday() % 7}-{moment.hour}-{moment.minute}"
            return types.SimpleNamespace(state=lambda: f"panel 640x34 0x0 locale=0 style=0 time={fields} net=2 ")
        offset = timedelta(minutes=317)
        now = datetime.now(timezone.utc) + offset
        self.assertEqual(day.clock(panel(now), offset), f"{now:%m-%d %H:%M}")
        for wrong in (timedelta(minutes=5), timedelta(hours=-1), timedelta(days=1), -offset):
            with self.subTest(wrong=wrong), self.assertRaises(RuntimeError):
                guest = panel(now + wrong)
                guest.pump = lambda seconds: (_ for _ in ()).throw(RuntimeError("still wrong"))
                day.clock(guest, offset)

    def test_a_frame_drawn_during_the_dump_is_another_try(self):
        class Screen:
            """The second frame, with the focus, comes while the first is read."""
            text, dumps = "OK_EDIT ready\nOK_EDIT frame=1 focus=0\n", 0

            def quiet(self):
                pass

            def since(self, marker):
                return self.text[self.text.rfind(marker):]

            def picture(self, name):
                self.dumps += 1
                if self.dumps == 1 or self.endless:
                    self.text += f"OK_EDIT frame={self.dumps + 1} focus=1\n"
                return self.text.count("OK_EDIT frame=")
        screen = Screen()
        screen.endless = False
        report, shown = day.window_picture(screen, "editor", "OK_EDIT")
        self.assertEqual((report.count("OK_EDIT frame="), shown, screen.dumps), (2, 2, 2))
        screen.endless = True
        with self.assertRaisesRegex(RuntimeError, "never stopped drawing"):
            day.window_picture(screen, "editor", "OK_EDIT")

    def test_a_process_that_moves_up_is_found_again(self):
        rows, at, keys = [130, 111, 112, 100], [0], []

        def tap(guest, name, modifier=None):
            keys.append(name)
            if name == "home":
                at[0] = 0
            elif name == "down":
                at[0] = min(at[0] + 1, len(rows) - 1)
                if keys.count("down") == 2:  # a new sample: 100 is the first row now
                    rows.insert(0, rows.pop())
                    at[0] += 1
        saved = day.tasks_tap, day.tasks_state
        day.tasks_tap = tap
        day.tasks_state = lambda guest: {"selected": rows[at[0]], "shown": len(rows)}
        try:
            day.choose(None, 100)
            self.assertEqual((rows[at[0]], keys.count("home")), (100, 2))
            with self.assertRaisesRegex(RuntimeError, "process 7 cannot be selected"):
                day.choose(None, 7)
        finally:
            day.tasks_tap, day.tasks_state = saved


if __name__ == "__main__":
    unittest.main()
