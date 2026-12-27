"""Compile the acceptance probe with the native headers and run a hosted node model."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import wave

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from test_audio_playback import compare_wav

INCLUDE = Path(os.environ.get("OK_TEST_KERNEL_SDK", "")) / "include"


@unittest.skipUnless((INCLUDE / "ok/uapi/audio.h").is_file(), "needs playback UAPI")
class ProbeTests(unittest.TestCase):
    flags = ["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", INCLUDE,
             "-I", ROOT / "lib/okcrt/include"]

    def test_native_headers(self):
        for abi in ("-m32", "-m64"):
            subprocess.run([*self.flags, abi, "-ffreestanding", "-fno-builtin", "-nostdinc",
                            "-I", ROOT / "sdk/include", "-fsyntax-only", ROOT / "apps/audio-probe/main.c"],
                           check=True)

    def test_probe(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "probe"
            capture = Path(directory) / "probe.pcm"
            subprocess.run([*self.flags, "-fsanitize=address,undefined", ROOT / "tests/drivers/audio_probe_tests.c",
                            "-o", binary], check=True)
            result = subprocess.run([binary, capture], capture_output=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.count(b"drain=pass release=pass"), 1)
            self.assertEqual(result.stdout.count(b"absent=pass"), 1)
            samples = capture.read_bytes()
            self.assertEqual(len(samples), 24000 * 4)
            self.assertEqual(samples[-5 * 3840:], bytes(5 * 3840))
            path = Path(directory) / "probe.wav"
            with wave.open(str(path), "wb") as wav:
                wav.setparams((2, 2, 48000, 0, "NONE", ""))
                wav.writeframes(samples)
            self.assertEqual(compare_wav(path), 0)


if __name__ == "__main__":
    unittest.main()
