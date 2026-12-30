"""Sanitized screenshot models and an independent RGB PNG reader."""
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[2]


class ScreenshotTests(unittest.TestCase):
    def decode(self, path, width, height):
        data = path.read_bytes()
        self.assertEqual(data[:8], b"\x89PNG\r\n\x1a\n")
        pos = 8
        chunks = {}
        while pos < len(data):
            length, kind = struct.unpack_from(">I4s", data, pos)
            end = pos + 8 + length
            self.assertEqual(zlib.crc32(data[pos + 4:end]), struct.unpack_from(">I", data, end)[0])
            chunks[kind] = data[pos + 8:end]
            pos = end + 4
        self.assertEqual(list(chunks), [b"IHDR", b"IDAT", b"IEND"])
        self.assertEqual(struct.unpack(">IIBBBBB", chunks[b"IHDR"]), (width, height, 8, 2, 0, 0, 0))
        packed = chunks[b"IDAT"]
        self.assertEqual(packed[2] & 7, 3)  # final fixed Huffman block
        raw = zlib.decompress(packed)
        self.assertEqual(len(raw), height * (width * 3 + 1))
        rgb = bytearray()
        for y in range(height):
            first = y * (1 + width * 3)
            self.assertEqual(raw[first], 1)
            row = bytearray(raw[first + 1:first + width * 3 + 1])
            for i in range(3, len(row)):
                row[i] = (row[i] + row[i - 3]) & 255
            rgb.extend(row)
        return rgb

    @unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "needs OK_TEST_KERNEL_SDK")
    def test_private_stream(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "stream"
            subprocess.run(["g++", "-std=c++23", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                            "-I", Path(os.environ["OK_TEST_KERNEL_SDK"]) / "include",
                            "tests/window_compositor/screenshot_tests.cpp", "apps/window-compositor/scene.cpp",
                            "-o", binary], cwd=ROOT, check=True)
            subprocess.run([binary], cwd=tmp, check=True)

    def test_png_and_selection(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            binary = work / "shot"
            subprocess.run(["cc", "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O1", "-g", "-Wall", "-Wextra",
                            "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                            "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections", "-Ilib/gui",
                            "tests/desktop/screenshot_tests.c", "lib/image/png_encode.c", "apps/gui/screenshot/save.c",
                            "apps/gui/screenshot/view.c", "lib/gui/fileio.c", "lib/gui/widget.c", "lib/gui/keymap.c", "lib/gui/utf8.c",
                            "lib/gui/secret.c", "lib/gui/edit.c", "lib/gui/preedit.c", "-o", binary], cwd=ROOT, check=True)
            subprocess.run([binary, work], cwd=work, env=dict(os.environ, TZ="EST5"), check=True)
            pictures = work / "saved"
            self.assertEqual(pictures.stat().st_mode & 0o777, 0o700)
            first = pictures / "2023-12-31_19-00-00.png"
            self.assertEqual(first.stat().st_mode & 0o777, 0o600)
            self.assertEqual(first.read_bytes(), (pictures / "2023-12-31_19-00-00-2.png").read_bytes())
            self.assertTrue((pictures / "2023-12-31_19-00-00-1.png").is_symlink())
            self.assertEqual(len(list(pictures.iterdir())), 4)
            self.assertEqual(self.decode(pictures / "2023-12-31_19-00-00-3.png", 1, 1), bytes(3))
            rgb = self.decode(first, 531, 51)
            expected = bytearray()
            for y in range(51):
                for x in range(1, 532):
                    i = y * 533 + x
                    colour = ((i * 123456789) ^ (i >> 2)) if y % 3 else 0
                    expected.extend((colour & 0xffffff).to_bytes(3, "big"))
            self.assertEqual(rgb, expected)
            self.assertLess(first.stat().st_size, len(rgb))


if __name__ == "__main__":
    unittest.main()
