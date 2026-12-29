"""Keep traced builds distinct when admitting prebuilt desktop components."""
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
INPUTS = [Path(__file__).resolve(), ROOT / "apps/lib/startup.h", ROOT / "apps/seat/seat_text.h"]


def enabled() -> bool:
    return os.environ.get("OK_STARTUP_TRACE") == "1"


def compile_flags(release: bool) -> list[str]:
    flags = ["-DOK_STARTUP_TRACE=1"] if enabled() else []
    if release:
        flags += ["-ffunction-sections", "-fdata-sections"]
    return flags


def link_flags(release: bool) -> list[str]:
    return ["-Wl,--gc-sections"] if release else []
