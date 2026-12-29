#!/usr/bin/env python3
"""The Python package's tool and its compiler support functions, on the host (scope=model)."""
from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import build_python  # noqa: E402
import ports  # noqa: E402

ATOMICS = r'''
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>

/* The functions under the library's names, not the compiler's own code. */
unsigned long long load_8(const volatile void*, int) __asm__("__atomic_load_8");
void store_8(volatile void*, unsigned long long, int) __asm__("__atomic_store_8");
_Bool cas_8(volatile void*, void*, unsigned long long, _Bool, int, int) __asm__("__atomic_compare_exchange_8");
unsigned long long swap_8(volatile void*, unsigned long long, int) __asm__("__atomic_exchange_8");
unsigned long long add_8(volatile void*, unsigned long long, int) __asm__("__atomic_fetch_add_8");
unsigned long long sub_8(volatile void*, unsigned long long, int) __asm__("__atomic_fetch_sub_8");
unsigned long long and_8(volatile void*, unsigned long long, int) __asm__("__atomic_fetch_and_8");
unsigned long long or_8(volatile void*, unsigned long long, int) __asm__("__atomic_fetch_or_8");
unsigned long long xor_8(volatile void*, unsigned long long, int) __asm__("__atomic_fetch_xor_8");
void load_any(size_t, const void*, void*, int) __asm__("__atomic_load");
void store_any(size_t, void*, const void*, int) __asm__("__atomic_store");

static unsigned long long counter, swapped;

static void* work(void* unused)
{
    for (int i = 0; i < 20000; ++i)
    {
        add_8(&counter, 0x100000001ull, 5);
        unsigned long long old = load_8(&swapped, 5);
        while (!cas_8(&swapped, &old, old + 0x100000001ull, 1, 5, 5))
        {
        }
    }
    return unused;
}

int main(void)
{
    pthread_t threads[4];
    for (int i = 0; i < 4; ++i)
    {
        pthread_create(&threads[i], 0, work, 0);
    }
    for (int i = 0; i < 4; ++i)
    {
        pthread_join(threads[i], 0);
    }
    const unsigned long long want = 80000 * 0x100000001ull;
    if (counter != want || swapped != want)
    {
        return 1;
    }
    unsigned long long value = 0, wrong = 7, copy = 0;
    store_8(&value, 0xf0f0f0f0f0ull, 5);
    if (or_8(&value, 0xf, 5) != 0xf0f0f0f0f0ull || and_8(&value, 0xff, 5) != 0xf0f0f0f0ffull || value != 0xff ||
        sub_8(&value, 0x100, 5) != 0xff || value != ~0ull || swap_8(&value, 5, 5) != ~0ull || value != 5)
    {
        return 2;
    }
    if (cas_8(&value, &wrong, 9, 0, 5, 5) || wrong != 5 || value != 5)
    {
        return 3;
    }
    load_any(sizeof value, &value, &copy, 5);
    copy += 1;
    store_any(sizeof value, &value, &copy, 5);
    return xor_8(&value, 0x100000003ull, 5) == 6 && value == 0x100000005ull ? 0 : 4;
}
'''


class RuntimeTests(unittest.TestCase):
    def program(self, source: str, *flags: str) -> int:
        with tempfile.TemporaryDirectory() as directory:
            main, program = Path(directory) / "main.c", Path(directory) / "main"
            main.write_text(source)
            subprocess.run(["gcc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", *flags, str(main),
                            str(build_python.RUNTIME), "-pthread", "-o", str(program)], check=True)
            return subprocess.run([str(program)]).returncode

    def test_atomics(self):
        self.assertEqual(self.program(ATOMICS), 0)

    def test_popcount(self):
        source = """int __popcountdi2(unsigned long);
int main(void)
{
    for (unsigned bit = 0; bit < 64; ++bit)
    {
        if (__popcountdi2(1ul << bit) != 1 || __popcountdi2(~(1ul << bit)) != 63) return 1;
    }
    return __popcountdi2(0) != 0 || __popcountdi2(~0ul) != 64;
}
"""
        self.assertEqual(self.program(source, "-D__mips64"), 0)


class ToolTests(unittest.TestCase):
    def test_descriptors(self):
        for name in ("python", "zlib"):
            self.assertEqual(ports.load()[name]["build"], {"system": "sources", "builder": "tools/build_python.py"})

    def test_library_leaves_parts_out_and_hides_build_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            source, build = work / "source", work / "build"
            for name in ("os.py", "test/a.py", "json/test/b.py", "json/__init__.py", "profiling/sampling/c.py",
                         "profiling/tracing/d.py", "json/__pycache__/e.pyc"):
                path = source / "Lib" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("x = 1\n")
            data = build / "lib"
            data.mkdir(parents=True)
            (build / "pybuilddir.txt").write_text("lib")
            (data / "_sysconfigdata_x.py").write_text(f"build_time_vars = {{'CC': '{work}/driver/cc'}}\n")
            log = build_python.Log(work / "log", [], ports.clean_env())
            library = work / "library.zip"
            # Any interpreter can compile these; the version does not matter here.
            count = build_python.write_library(source, build, work / "compiled", library, Path(sys.executable), log,
                                               {str(work): "/usr/src/python"})
            with zipfile.ZipFile(library) as archive:
                names = set(archive.namelist())
                self.assertIn(b"/usr/src/python/driver/cc", archive.read("_sysconfigdata_x.py"))
                for name in names:
                    self.assertNotIn(str(work).encode(), archive.read(name), name)
                    self.assertEqual(archive.getinfo(name).date_time, build_python.ZIP_TIME)
            sources = {"os.py", "json/test/b.py", "json/__init__.py", "profiling/tracing/d.py", "_sysconfigdata_x.py"}
            self.assertEqual(names, sources | {f"{name}c" for name in sources})
            self.assertEqual(count, len(sources))


if __name__ == "__main__":
    unittest.main()
