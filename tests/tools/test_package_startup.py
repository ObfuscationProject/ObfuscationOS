"""Login image recovery precedes service launch, with console fallback."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class PackageStartup(unittest.TestCase):
    def test_recover_before_session(self):
        with tempfile.TemporaryDirectory() as work:
            binary = Path(work) / "init"
            subprocess.run(["cc", "-std=c11", "-D_GNU_SOURCE", "-DOK_NATIVE_CONSOLE_LOGIN", "-Wall", "-Wextra",
                            "-Werror", ROOT / "apps/init/main.c", ROOT / "tests/packages/startup.c",
                            "-Wl,--wrap=open,--wrap=execve,--wrap=getpid", "-o", binary], check=True)
            for flags, expected in (({}, ["recover", "normal"]), ({"ABSENT": "1"}, ["normal"]),
                                    ({"FAILED": "1"}, ["recover", "console"])):
                output = subprocess.check_output([binary], env={**os.environ, **flags}, text=True)
                self.assertEqual([line for line in output.splitlines() if line in ("recover", "normal", "console")],
                                 expected)
