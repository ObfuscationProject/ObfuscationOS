#!/usr/bin/env python3
"""Build and run the window compositor's drawing and service models
with the host compiler. scope=model: no kernel, no guest.

  test_window_compositor_model.py --include DIR [--cxx CXX] [--sanitize]

--include is the include directory of the matching Kernel SDK; the
models take the window, display and input UAPI headers from it.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCES = ("tests/window_compositor/scene_tests.cpp", "tests/window_compositor/service_tests.cpp",
           "apps/window-compositor/scene.cpp")
C_SOURCES = ("lib/gui/canvas.c", "lib/gui/fileio.c", "apps/seat/seat_protocol.c")
MARKER = re.compile(r"^WINDOW_COMPOSITOR_MODEL_PASS checks=\d+ guest=0$", re.M)


def run(include: Path, cxx: str = "g++", sanitize: bool = False) -> str:
    if not (include / "ok/uapi/window.h").is_file():
        raise ValueError(f"no ok/uapi/window.h under {include}")
    with tempfile.TemporaryDirectory(prefix="ok-winc-model-") as directory:
        binary = Path(directory) / "scene-tests"
        flags = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"] if sanitize else []
        objects = []
        for source in C_SOURCES:
            objects.append(str(Path(directory) / f"{Path(source).stem}.o"))
            subprocess.run(["cc", "-std=c11", "-O1", *flags, "-c", str(ROOT / source), "-o", objects[-1]], check=True)
        subprocess.run([cxx, "-std=c++23", "-O1", "-g", "-Wall", "-Wextra", "-Wpedantic", "-Werror", *flags,
                        "-I", str(include), *(str(ROOT / source) for source in SOURCES), *objects, "-o", str(binary)], check=True)
        broker = Path(directory) / "broker-tests"
        subprocess.run([cxx, "-std=c++23", "-O1", "-g", "-Wall", "-Wextra", "-Wpedantic", "-Werror", *flags,
                        "-I", str(include), str(ROOT / "tests/window_compositor/broker_tests.cpp"), objects[-1],
                        "-o", str(broker)], check=True)
        subprocess.run([str(broker)], check=True, timeout=30, stdout=subprocess.DEVNULL)
        output = subprocess.run([str(binary)], cwd=directory, check=True, stdout=subprocess.PIPE, text=True, timeout=600).stdout
    # Only the ninth attempt was accepted. Earlier scenes have no frame record.
    if re.findall(r"^OK_WINDOW_COMPOSITOR frame=(\d+) ", output, re.M) != ["108"]:
        raise ValueError("unexpected frame trace during presentation retry")
    if output.count("OK_WINDOW_COMPOSITOR end=lease\n") != 15:
        raise ValueError("a lease did not end cleanly")
    found = MARKER.search(output)
    if not found:
        raise ValueError("the model did not report success")
    return found.group(0)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--include", type=Path, required=True)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    print(run(args.include.resolve(), args.cxx, args.sanitize), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
