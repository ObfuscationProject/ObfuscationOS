# Python

CPython 3.15.3 runs on ObfuscationOS without a patch. It is not part of the
image: it is the package `python`, installed from a repository.

```sh
admin pkg install python
python3 -c 'print("hello")'
```

The package holds the interpreter, one static program with every extension
module built in, and the library as one ZIP file with sources (for tracebacks
and `inspect`) and byte code. Installed it takes about 16 MB.

## What is not in it

- `ssl`, `sqlite3`, `ctypes`, `curses`, `readline`, `bz2`, `lzma`, `zstd`,
  `dbm` and `tkinter` are omitted from this build. `decimal` uses the slower
  implementation in Python. Installing the [standalone tools](STORE.md)
  does not enable these modules or HTTPS in Python.
- `pip` and `venv`: `pip` needs `ssl`. A package's pure Python files work
  from `~/.local/lib/python3.15/site-packages` or `PYTHONPATH`.
- Extension modules as files: the system has no loader for shared objects.
- `test`, `idlelib`, `turtledemo` and the sampling profiler.

## Building

[tools/build_python.py](../tools/build_python.py) builds it from two pinned
archives, `ports/python` and `ports/zlib`. The build machine first needs the
same Python version for itself; one such build serves all ten profiles.

```sh
for name in python zlib; do python3 -B tools/ports.py fetch --name $name --dir ARCHIVES; done
python3 -B tools/build_python.py host --archives ARCHIVES --out HOST
python3 -B tools/build_python.py package --arch x86_64 --mode release --archives ARCHIVES \
    --host-python HOST --musl-build MUSL --toolchain TOOLCHAIN --out OUT
```

`OUT/packages/python-3.15.3.okpkg` goes into a repository like every other
package. Keep `OUT/manifest.json` private and use `package.producer` in the
[signing catalogue](PACKAGES.md#product-seed). It records the Python, zlib
and musl inputs, notice hashes and producer paths. ppc also needs `--ppc-clang` and mips64 the
soft-float runtime, as for the other ports.

mips, ppc and rv32 have no 64-bit atomic operation and their bare-metal
compilers no libatomic, and the MIPS64 one has no usable `__popcountdi2`;
[ports/python/runtime.c](../ports/python/runtime.c) has these functions.

## Checks

[scripts/test_python_package.py](../scripts/test_python_package.py) signs a
repository with the package, boots a guest, installs it and runs
[tests/python/checks.py](../tests/python/checks.py): files, processes, threads,
signals, mappings, sockets, an HTTP server and `asyncio`. After a power cut it
finds the interpreter again, verifies its files and removes it.
`tests/tools/test_build_python.py` checks the tool and the support functions on
the host.
