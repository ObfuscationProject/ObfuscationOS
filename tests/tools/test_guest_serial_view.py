#!/usr/bin/env python3
"""The view the guest checks take of a serial log the kernel also writes to."""
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))

from test_display_input import client_view

NOTE = b"\r\nOK_NATIVE scope=hardware interrupt=preempted\r\n"


class ClientView(unittest.TestCase):
    def test_a_split_line_is_joined(self) -> None:
        self.assertEqual(client_view(b"O" + NOTE + b"K_X a=1\r\n"), b"OK_X a=1\r\n")

    def test_the_next_line_stays_apart(self) -> None:
        self.assertEqual(client_view(b"OK_X a=1" + NOTE + b"OK_Y\r\n"), b"OK_X a=1\nOK_Y\r\n")

    def test_a_last_line_is_whole(self) -> None:
        self.assertEqual(client_view(b"OK_X a=1" + NOTE), b"OK_X a=1\n")


if __name__ == "__main__":
    unittest.main()
