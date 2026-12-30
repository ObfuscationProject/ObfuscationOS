#!/usr/bin/env python3
"""Run the direct playback probe on the desktop machine with a maintenance root."""
from __future__ import annotations

import argparse
import math
import os
from pathlib import Path
import re
import select
import struct
import subprocess
import time
import wave

from qemu_desktop import desktop_command
from qemu_distro import SMP_PROFILES, normalize_arch, require_sound_version
from test_display_input import client_view, smp_checks

PLAYED = b"OK_AUDIO_PROBE device=virtio-snd0 frames=24000 drain=pass release=pass"
ABSENT = b"OK_AUDIO_PROBE absent=pass"
DISCOVERY_MISS = b"OK_MODULE_LOG module=virtio-snd discovery=absent"
ATTACHED = b"OK_AUDIO device=virtio-snd0 attached=pass"
EVENTS = re.compile(rb"OK_IRQ_EVENTS scope=hardware [^\r\n]*\baudio=(\d+):(\d+):(\d+):(\d+)\b")
BINDING = re.compile(rb"OK_MODULE_LOG module=virtio-snd irq=(\d+)\b")
ACTIVITY = re.compile(rb"OK_MODULE_LOG module=virtio-snd queue_irq=(\d+):(\d+) watchdog=(\d+) recovered=(\d+)\b")
PLATFORM = re.compile(rb"OK_IRQ_PLATFORM scope=hardware [^\r\n]*\bcontroller_errors=(\d+) lines=([0-9:,]*)")
TONE_FRAMES = 20 * 960


def expected(frame: int) -> tuple[int, int]:
    period, index = divmod(frame, 960)
    left = (24 - abs(index % 96 - 48)) * (300 + period)
    right = (16 - abs(index % 64 - 32)) * (400 - period)
    return left, right


def compare_wav(path: Path, gain: float = 1) -> int:
    """Compare every tone frame. The host can insert silence at either end."""
    with wave.open(str(path), "rb") as wav:
        if (wav.getframerate(), wav.getnchannels(), wav.getsampwidth(), wav.getcomptype()) != (48000, 2, 2, "NONE"):
            raise ValueError(f"expected stereo S16LE at 48 kHz, got {wav.getparams()}")
        start = None
        offset = 0
        while chunk := wav.readframes(4096):
            if len(chunk) % 4:
                raise ValueError("incomplete stereo frame")
            for left, right in struct.iter_unpack("<hh", chunk):
                if start is None and (left or right):
                    start = offset
                if start is not None:
                    index = offset - start
                    lref, rref = expected(index) if index < TONE_FRAMES else (0, 0)
                    lref, rref = lref * gain, rref * gain
                    # A host mixer can round once through floating point.
                    if abs(left - lref) > 1 or abs(right - rref) > 1:
                        raise ValueError(f"frame {index}: got {(left, right)}, expected {(lref, rref)}")
                offset += 1
        if offset != wav.getnframes() or start is None or offset - start < TONE_FRAMES:
            raise ValueError("missing or truncated playback")
        return start


def guest_command(qemu: Path, arch: str, kernel: Path, disk: Path, backend: str,
                  out: Path, cpus: int = 1) -> list[str]:
    if cpus != 1 and arch not in SMP_PROFILES:
        raise ValueError(f"{arch} does not start secondary CPUs")
    if backend not in ("absent", "none", "wav"):
        raise ValueError("unknown sound test backend")
    command = desktop_command(qemu, arch, kernel, disk, cpus=cpus, network=None,
                              sound="none" if backend == "none" else None,
                              sound_wav=out / "playback.wav" if backend == "wav" else None)
    # Keep the caller's maintenance image intact across both boots.
    at = command.index(f"file={disk},format=raw,if=none,id=fsdisk")
    command[at] += ",snapshot=on"
    return command


def delivered(report: bytes, line: int) -> int:
    counts = {int(key): int(value) for key, value in re.findall(rb"(\d+):(\d+)", report)}
    if line not in counts:
        raise RuntimeError(f"missing delivery count for IRQ {line}")
    return counts[line]


def verify(serial: bytes, start: int, backend: str, expect: str, cpus: int) -> str:
    boot, probe = serial[:start], client_view(serial[start:]).replace(b"\r", b"")
    absent = backend == "absent"
    state = b"absent" if absent else b"loaded"
    reports = re.findall(rb"OK_DRIVER_MODULE name=virtio-snd state=(\S+)", boot)
    if reports != [state] or (ATTACHED in boot) == absent or boot.splitlines().count(DISCOVERY_MISS) != int(absent):
        raise RuntimeError("unexpected playback module or attachment state")
    if b"OK_DISTRIBUTION boot=complete" not in boot or b"OK_DRIVER_MODULE code_sync=pass" not in boot:
        raise RuntimeError("missing boot or module synchronization report")
    if any(marker in serial for marker in (b"OK_TEST_FAIL ", b"state=failed", b"OK_AUDIO_PROBE fail",
                                            b"OK_AUDIO unavailable",
                                            b"OK_SMP_KERNEL_VIOLATION", b"OK_SMP_KERNEL_ASSERT")):
        raise RuntimeError("guest reported a failure")
    marker = ABSENT if absent else PLAYED
    if marker not in probe.splitlines() or b"oksh> " not in probe.split(marker, 1)[1]:
        raise RuntimeError("missing probe result or shell return")
    if cpus > 1:
        smp_checks(serial, cpus)
    if absent:
        return "absent"
    after = probe.split(marker, 1)[1]
    platform = PLATFORM.findall(after)
    if any(int(errors) for errors, _ in platform):
        raise RuntimeError("platform interrupt controller errors")
    events = EVENTS.findall(after)
    if not events:
        if expect != "auto":
            raise RuntimeError("require an SDK with native_exit_reports=y for IRQ accounting")
        return "unreported"
    baseline = EVENTS.findall(boot)
    if not baseline:
        raise RuntimeError("missing pre-probe audio counters")
    old_mode, old_posts, old_served, old_polls = map(int, baseline[-1])
    driven, posted, served, polled = map(int, events[-1])
    if old_mode != driven or (driven and old_polls) or (not driven and (old_posts or old_served)):
        raise RuntimeError("inconsistent pre-probe audio counters")
    samples = ACTIVITY.findall(probe.split(marker, 1)[0])
    binding = BINDING.findall(boot)
    if driven == 1 and posted > old_posts and served > old_served and not polled:
        if len(samples) > 1 or not samples and expect != "auto":
            raise RuntimeError("missing or ambiguous playback interrupt sample")
        # Only a driver built with OK_NATIVE_EXIT_REPORTS counts its queue interrupts.
        first, last, ticks, recovered = map(int, samples[0]) if samples else (0, 1, 0, 0)
        if recovered > ticks:
            raise RuntimeError("inconsistent watchdog recovery count")
        before = PLATFORM.findall(boot)
        if len(binding) != 1 or not before or not platform:
            raise RuntimeError("missing sound IRQ binding or platform reports")
        line = int(binding[0])
        if recovered:
            actual = "recovered"
        elif last > first and delivered(platform[-1][1], line) > delivered(before[-1][1], line):
            actual = "irq"
        else:
            raise RuntimeError(f"no new sound queue interrupt on IRQ {line}")
    elif driven == 0 and polled > old_polls and not posted and not served and not binding and not samples:
        actual = "poll"
    else:
        raise RuntimeError(f"inconsistent audio event counters: {events[-1]}")
    if expect not in ("auto", actual):
        raise RuntimeError(f"expected {expect}, got {actual}")
    return actual


def run(command: list[str], args: argparse.Namespace, played: bytes = PLAYED) -> tuple[bytes, int]:
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        raise ValueError("timeout must be positive and finite")
    previous = time.monotonic()
    deadline = previous + args.timeout
    idle_polls = math.ceil(args.timeout / 0.2)
    stalled = 0
    serial = bytearray()
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    assert process.stdin and process.stdout

    def receive(begin: int, marker: bytes) -> None:
        nonlocal previous, idle_polls, stalled
        while True:
            now = time.monotonic()
            # Bound a frozen clock even with a continuously readable pipe.
            stalled = stalled + 1 if now == previous else 0
            if now < previous or now >= deadline or not idle_polls or stalled >= 4096:
                raise RuntimeError(f"timeout waiting for {marker!r}")
            previous = now
            if not select.select([process.stdout], [], [], 0.2)[0]:
                idle_polls -= 1
                continue
            chunk = os.read(process.stdout.fileno(), 8192)
            if not chunk:
                raise RuntimeError("emulator exited before the probe completed")
            serial.extend(chunk)
            view = client_view(bytes(serial[begin:]))
            if b"OK_TEST_FAIL " in view or b"OK_AUDIO_PROBE fail" in view:
                raise RuntimeError("guest failure")
            if marker in view and b"oksh> " in view.split(marker, 1)[1]:
                return

    try:
        receive(0, b"OK_DISTRIBUTION boot=complete")
        absent = args.backend == "absent"
        if not absent and not EVENTS.search(serial):
            # An undriven device has no field before the first service pass.
            begin = len(serial)
            process.stdin.write(b"/bin/hello\n")
            process.stdin.flush()
            receive(begin, b"hello from ObfuscationOS userland")
        start = len(serial)
        process.stdin.write(b"/bin/audio-probe --absent\n" if absent else b"/bin/audio-probe\n")
        process.stdin.flush()
        receive(start, ABSENT if absent else played)
    finally:
        # QEMU finalizes the WAV lengths on orderly termination.
        tail = b""
        process.terminate()
        try:
            tail, _ = process.communicate(timeout=15)
        except subprocess.TimeoutExpired:
            process.kill()
            try:
                tail, _ = process.communicate(timeout=15)
            except subprocess.TimeoutExpired as exc:
                tail = exc.output or b""
            raise RuntimeError("emulator did not shut down cleanly") from None
        finally:
            serial.extend(tail)
            (args.out / "serial.log").write_bytes(serial)
    return bytes(serial), start


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True, type=normalize_arch)
    parser.add_argument("--qemu", required=True, type=Path)
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--rootfs", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path, help="New directory in ObfuscationEvidence")
    parser.add_argument("--backend", choices=("wav", "none", "absent"), default="wav")
    parser.add_argument("--expect", choices=("auto", "irq", "poll"), default="auto")
    parser.add_argument("--smp", type=int, default=1)
    parser.add_argument("--timeout", type=float, default=240)
    args = parser.parse_args()
    if args.backend == "absent" and args.expect != "auto":
        parser.error("an absent device has no IRQ mode")
    args.out = args.out.resolve()
    try:
        command = guest_command(args.qemu.resolve(), args.arch, args.kernel.resolve(), args.rootfs.resolve(),
                                args.backend, args.out, args.smp)
        if args.backend != "absent":
            require_sound_version(args.qemu.resolve())
        args.out.mkdir(parents=True, exist_ok=False)
        serial, start = run(command, args)
        mode = verify(serial, start, args.backend, args.expect, args.smp)
        result = f"arch={args.arch} smp={args.smp} backend={args.backend} events={mode}"
        samples = ACTIVITY.findall(serial[start:])
        if samples:
            first, last, ticks, recovered = map(int, samples[0])
            result += f" queue_irq={first}:{last} watchdog={ticks} recovered={recovered}"
        if args.backend == "wav":
            offset = compare_wav(args.out / "playback.wav")
            result += f" tone_frames={TONE_FRAMES} offset={offset}"
        print("PASS scope=guest", result)
        return 0
    except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired, wave.Error, EOFError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    raise SystemExit(main())
