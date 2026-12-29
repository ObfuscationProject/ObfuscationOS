#!/usr/bin/env python3
"""Check the desktop wavplay --example capture at unity gain."""
import argparse
from pathlib import Path
import struct
import wave


def source(frame):
    period = frame // 882
    return ((25 - abs(frame % 100 - 50)) * (300 + period),
            (31 - abs(frame % 126 - 63)) * (220 - period))


def expected(frame):
    index, phase = divmod(frame * 147, 160)
    return tuple(int((a * (160 - phase) + b * phase) / 160)
                 for a, b in zip(source(index), source(min(index + 1, 17639))))


def compare(path):
    start = None
    count = 0
    with wave.open(str(path), 'rb') as capture:
        if (capture.getframerate(), capture.getnchannels(), capture.getsampwidth(),
                capture.getcomptype()) != (48000, 2, 2, "NONE"):
            raise ValueError(f"expected stereo 48 kHz S16LE, got {capture.getparams()}")
        while data := capture.readframes(4096):
            if len(data) % 4:
                raise ValueError("partial frame")
            for pair in struct.iter_unpack("<hh", data):
                if start is None and pair != (0, 0):
                    start = count
                if start is not None:
                    index = count - start
                    reference = expected(index) if index < 19200 else (0, 0)
                    if any(abs(x - y) > 1 for x, y in zip(pair, reference)):
                        raise ValueError(f"frame {index} expected {reference}, got {pair}")
                count += 1
        if count != capture.getnframes() or start is None or count - start < 19200:
            raise ValueError("empty or truncated playback")
    return start


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    print(f"PASS frames=19200 leading={compare(parser.parse_args().capture)}")
