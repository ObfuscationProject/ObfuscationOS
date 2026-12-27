"""Device arguments, guest evidence and sample comparison without launching QEMU."""
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch
import wave

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import test_audio_playback as gate


class GuestTests(unittest.TestCase):
    def test_frozen_clock_and_stuck_exit(self):
        with tempfile.TemporaryDirectory() as directory:
            args = gate.argparse.Namespace(timeout=1, out=Path(directory))
            proc = Mock()
            proc.communicate.return_value = (b"tail", None)
            with patch.object(gate.subprocess, "Popen", return_value=proc), \
                 patch.object(gate.time, "monotonic", return_value=1), \
                 patch.object(gate.select, "select", side_effect=[([], [], [])] * 8):
                with self.assertRaisesRegex(RuntimeError, "timeout"):
                    gate.run(["unused"], args)
            self.assertEqual((args.out / "serial.log").read_bytes(), b"tail")

            proc.communicate.side_effect = [gate.subprocess.TimeoutExpired("unused", 15), (b"done", None)]
            with patch.object(gate.subprocess, "Popen", return_value=proc), \
                 patch.object(gate.select, "select", return_value=([proc.stdout], [], [])), \
                 patch.object(gate.os, "read", return_value=b""):
                with self.assertRaisesRegex(RuntimeError, "shut down"):
                    gate.run(["unused"], args)
            proc.kill.assert_called_once()
            self.assertGreater(proc.communicate.call_args.kwargs["timeout"], 0)

    def test_boot_arguments(self):
        for arch in ("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32", "loongarch64", "mips", "mips64", "ppc"):
            for backend in ("none", "wav", "absent"):
                cpus = 2 if arch in ("x86_64", "aarch64", "rv64") else 1
                command = gate.guest_command(Path("q"), arch, Path("k.bin"), Path("d"), backend, Path("out"), cpus)
                self.assertIn("file=d,format=raw,if=none,id=fsdisk,snapshot=on", command)
                self.assertIn("none", command)
                self.assertNotIn("-netdev", command)
                if cpus == 2:
                    self.assertEqual(command[command.index("-smp") + 1], "2")
                self.assertEqual("-audiodev" in command, backend != "absent")
                if backend == "wav":
                    self.assertIn("path=out/playback.wav,", command[command.index("-audiodev") + 1])
        with self.assertRaises(ValueError):
            gate.guest_command(Path("q"), "ppc", Path("k"), Path("d"), "wav", Path("out"), 2)

    boot = (b"OK_DRIVER_MODULE name=virtio-snd state=loaded\r\n"
            b"OK_AUDIO device=virtio-snd0 attached=pass\r\n"
            b"OK_DRIVER_MODULE code_sync=pass online_cpus=1\r\n"
            b"OK_DISTRIBUTION boot=complete\r\noksh> ")
    probe = b"/bin/audio-probe\r\n" + gate.PLAYED + b"\r\n"
    irq = b"OK_IRQ_EVENTS scope=hardware console=1:1:1:0 audio=1:17:14:0 wakes=thread:5\n"
    activity = b"OK_MODULE_LOG module=virtio-snd queue_irq=2:14 watchdog=3 recovered=0\n"
    line = b"OK_MODULE_LOG module=virtio-snd irq=00007\n"
    counts = b"OK_IRQ_PLATFORM scope=hardware waits=12 controller_errors=0 lines=4:50,7:16,9:1\n"
    prompt = b"oksh> "

    def test_initial_report_omits_polled_audio(self):
        early = self.boot.replace(b"oksh>", b"OK_IRQ_EVENTS scope=hardware console=1:1:1:0\noksh>")
        baseline = self.irq.replace(b"1:17:14:0", b"0:0:0:7")
        after = self.probe + baseline.replace(b":7", b":80") + self.prompt
        with tempfile.TemporaryDirectory() as directory:
            args = gate.argparse.Namespace(timeout=5, out=Path(directory), backend="wav")
            proc = Mock()
            proc.communicate.return_value = (b"", None)
            replies = [early, b"hello from ObfuscationOS userland\n" + baseline + self.prompt, after]
            with patch.object(gate.subprocess, "Popen", return_value=proc), \
                 patch.object(gate.select, "select", return_value=([proc.stdout], [], [])), \
                 patch.object(gate.os, "read", side_effect=replies):
                serial, start = gate.run(["unused"], args)
            self.assertEqual(proc.stdin.write.call_args_list[0].args, (b"/bin/hello\n",))
            self.assertEqual(gate.verify(serial, start, "wav", "poll", 1), "poll")
        for before in (early, early + self.irq, early + baseline.replace(b":7", b":80")):
            with self.assertRaises(RuntimeError):
                gate.verify(before + after, len(before), "wav", "poll", 1)

    def test_mode_requires_fresh_counters(self):
        raw = self.boot + self.probe
        self.assertEqual(gate.verify(raw + self.prompt, len(self.boot), "wav", "auto", 1), "unreported")
        boot = self.line + self.boot + self.irq.replace(b"17:14", b"1:1") + self.counts.replace(b"7:16", b"7:1")
        post = self.activity + self.probe + self.counts + self.irq + self.prompt
        self.assertEqual(gate.verify(boot + post, len(boot), "wav", "irq", 1), "irq")
        fallback = post.replace(b"recovered=0", b"recovered=1")
        self.assertEqual(gate.verify(boot + fallback, len(boot), "wav", "auto", 1), "recovered")
        for invalid in (fallback, post.replace(self.activity, b""), post.replace(b"2:14", b"2:2"),
                        post.replace(b"17:14", b"1:1"), post.replace(b"17:14", b"17:1"),
                        post.replace(self.counts, b""), post.replace(b"7:16", b"7:1"),
                        post.replace(b"7:16", b"17:16"), post.replace(b"errors=0", b"errors=1")):
            with self.assertRaises(RuntimeError):
                gate.verify(boot + invalid, len(boot), "wav", "irq", 1)
        with self.assertRaises(RuntimeError):
            gate.verify(self.boot + post, len(self.boot), "wav", "irq", 1)
        poll = self.irq.replace(b"1:17:14:0", b"0:0:0:859")
        polled_boot = self.boot + poll.replace(b":859", b":12")
        self.assertEqual(gate.verify(polled_boot + self.probe + poll + self.prompt, len(polled_boot), "none", "poll", 1), "poll")
        for response in (self.irq, b"OK_AUDIO unavailable\n" + self.probe + self.irq, self.probe, self.irq + self.probe, self.probe + poll,
                         self.probe + self.irq.replace(b"17:14", b"17:0"),
                         self.probe + self.irq + b"OK_SMP_KERNEL_ASSERT cpu=1\n"):
            with self.assertRaises(RuntimeError):
                gate.verify(self.boot + response + self.prompt, len(self.boot), "wav", "irq", 1)

    def test_absence_requires_both_guest_and_boot(self):
        boot = self.boot.replace(gate.ATTACHED, b"").replace(b"loaded", b"absent")
        missing = boot
        boot = b"OK_MODULE_LOG module=virtio-snd discovery=absent\n" + boot
        response = gate.ABSENT + b"\n" + self.prompt
        self.assertEqual(gate.verify(boot + response, len(boot), "absent", "auto", 1), "absent")
        for control in (missing, self.boot, self.boot.replace(b"loaded", b"absent"), boot.replace(b"absent", b"failed")):
            with self.assertRaises(RuntimeError):
                gate.verify(control + response, len(control), "absent", "auto", 1)


class WaveTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.path = Path(work.name) / "playback.wav"
        self.tone = b"".join(struct.pack("<hh", *gate.expected(i)) for i in range(19200))

    def check(self, data, rate=48000, channels=2):
        with wave.open(str(self.path), "wb") as wav:
            wav.setnchannels(channels)
            wav.setsampwidth(2)
            wav.setframerate(rate)
            wav.writeframes(data)
        return gate.compare_wav(self.path)

    def test_silence_and_rounding(self):
        self.assertEqual(self.check(bytes(84) + self.tone + bytes(160)), 21)
        self.assertEqual(self.check(struct.pack("<hh", -7199, -6401) + self.tone[4:]), 0)

    def test_format_swaps_signedness_short_and_repeated_periods(self):
        with self.assertRaises(ValueError):
            self.check(self.tone, rate=44100)
        with self.assertRaises(ValueError):
            self.check(self.tone, channels=1)
        for damaged in (b"", bytes(len(self.tone)), self.tone[:-4], self.tone[4:],
                        self.tone[:3840] + self.tone[:3840] + self.tone[7680:],
                        self.tone + self.tone[:4], self.tone[:1000] + bytes(4) + self.tone[1000:],
                        struct.pack("<hh", -6400, -7200) + self.tone[4:],
                        struct.pack(">hh", -7200, -6400) + self.tone[4:],
                        struct.pack("<HH", 32768-7200, 32768-6400) + self.tone[4:]):
            with self.assertRaises(ValueError):
                self.check(damaged)


if __name__ == "__main__":
    unittest.main()
