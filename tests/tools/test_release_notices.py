"""Compare the reviewed file notices with the pinned sources. Set RELEASE_ARCHIVES for the archive check."""
import hashlib
import json
import os
from pathlib import Path
import re
import tarfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
# Count distinct blocks and their source occurrences, including shared notices.
REVIEWED = {"busybox": (24, 36), "musl": (54, 132), "freetype": (22, 23), "harfbuzz": (109, 253),
            "pixman": (26, 36), "wayland": (8, 16), "libxkbcommon": (38, 82), "xkeyboard-config": (3, 3)}


class NoticeTests(unittest.TestCase):
    def notices(self, component):
        directory = ROOT / "ports" / component
        pin = json.loads((directory / "port.json").read_bytes())
        header, *blocks = re.split(rb"^== (.+) ==\n", (directory / "NOTICES").read_bytes(), flags=re.M)
        self.assertEqual(header, f"{pin['archive']}\nSHA256 {pin['sha256']}\n\n".encode())
        expected = {}
        for index in range(0, len(blocks), 2):
            block = blocks[index + 1]
            if index + 2 < len(blocks):
                block = block.removesuffix(b"\n")
            for source in blocks[index].decode().split():
                name, lines = source.split(":")
                first, last = map(int, lines.split("-"))
                self.assertNotIn((name, first, last), expected)
                self.assertEqual(len(block.splitlines()), last - first + 1)
                expected[name, first, last] = block
        self.assertEqual((len(set(expected.values())), len(expected)), REVIEWED[component])
        return pin, expected

    def test_pins_and_inventory(self):
        for component in REVIEWED:
            with self.subTest(component=component):
                self.notices(component)

    @unittest.skipUnless(os.environ.get("RELEASE_ARCHIVES"), "set RELEASE_ARCHIVES to the pinned archive directory")
    def test_upstream_bytes(self):
        for component in REVIEWED:
            with self.subTest(component=component):
                pin, expected = self.notices(component)
                path = Path(os.environ["RELEASE_ARCHIVES"]) / pin["archive"]
                self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(), pin["sha256"])
                with tarfile.open(path) as tree:
                    files = {m.name.partition("/")[2]: m for m in tree if m.isfile()}
                    for (name, first, last), block in expected.items():
                        lines = tree.extractfile(files[name]).readlines()
                        self.assertEqual(block, b"".join(lines[first - 1:last]), name)


if __name__ == "__main__":
    unittest.main()
