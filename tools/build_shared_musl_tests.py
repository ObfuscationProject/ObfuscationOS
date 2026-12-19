#!/usr/bin/env python3
"""Build the dynamic musl guest programs against one admitted shared musl build.

The input is an exact `xmake musl-shared-build` output (manifest hash pinned).
The output is a new directory with a `root/` tree for the full rootfs profile:

  /usr/lib/libc.so                     the shared musl libc and loader
  /lib/ld-musl-<ARCH>.so.1             relative symlink to ../usr/lib/libc.so
  /usr/libexec/shared-musl-tests/      dyn-hello, dyn-dlopen, dyn-pthread and
                                       dyn-missing (PT_INTERP names no file)
  /usr/lib/shared-musl-tests/          libdlprobe.so, loaded with dlopen

Programs are PIEs with EI_OSABI marked Linux, the kernel's personality
selector. Every ELF is checked for its interpreter, W^X loads and the absence
of text relocations. No target code is executed here.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

from build_shared_musl import PROFILES
from musl_source import ARCH_TRIPLES, digest, validate_build_path

SOURCES = Path(__file__).resolve().parents[1] / 'tests/musl/shared'
PROGRAMS = {'dyn-hello': 'dyn_hello.c', 'dyn-dlopen': 'dyn_dlopen.c', 'dyn-pthread': 'dyn_pthread.c'}
MISSING_INTERPRETER = '/lib/ld-musl-missing.so.1'
TEST_BIN = 'usr/libexec/shared-musl-tests'
TEST_LIB = 'usr/lib/shared-musl-tests'


def admit_shared(directory: Path, expected: str, arch: str, mode: str) -> dict:
    manifest_path = directory / 'manifest.json'
    if digest(manifest_path) != expected:
        raise ValueError('shared musl manifest checksum mismatch')
    manifest = json.loads(manifest_path.read_text())
    if (manifest.get('schema') != 1 or manifest.get('architecture') != arch or manifest.get('mode') != mode or
            manifest.get('status') != 'built-not-executed' or manifest.get('version') != '1.2.5' or
            not str(manifest.get('loader_path', '')).startswith('/lib/ld-musl-')):
        raise ValueError('shared musl build identity does not match the requested profile and mode')
    for name in ('sysroot/usr/lib/libc.so', 'sysroot/usr/lib/Scrt1.o', 'sysroot/usr/lib/crti.o',
                 'sysroot/usr/lib/crtn.o', 'sysroot/usr/include/dlfcn.h', 'sysroot/usr/include/pthread.h'):
        if manifest.get('files', {}).get(name) != digest(directory / name):
            raise ValueError('shared musl file differs from its manifest: ' + name)
    configure = [c for c in manifest['commands'] if c['log'] == 'configure.log']
    libcc = [a.removeprefix('LIBCC=') for a in configure[0]['argv'] if a.startswith('LIBCC=')] if configure else []
    if len(libcc) != 1 or not libcc[0]:
        raise ValueError('shared musl build records no explicit compiler runtime')
    runtimes = libcc[0].split()
    for runtime in runtimes:
        relative = str(Path(runtime).relative_to(directory))
        if manifest['files'].get(relative) != digest(Path(runtime)):
            raise ValueError('retained compiler runtime differs from its manifest: ' + relative)
    manifest['_runtimes'] = runtimes
    return manifest


def elf_check(data: bytes, arch: str, interpreter: str | None, shared_object: bool, elf_type: int = 3) -> dict:
    """Header, program and dynamic-table checks of one produced ELF (ET_DYN unless told ET_EXEC)."""
    elf_class, order, machine = PROFILES[arch]
    endian = '<' if order == 1 else '>'
    word = 'I' if elf_class == 1 else 'Q'
    if data[:6] != b'\x7fELF' + bytes((elf_class, order)) or \
            struct.unpack_from(endian + 'HH', data, 16) != (elf_type, machine):
        raise ValueError('produced ELF is not an ' + ('ET_DYN' if elf_type == 3 else 'ET_EXEC') + ' for the profile')
    if elf_class == 1:
        phoff, = struct.unpack_from(endian + 'I', data, 28)
        phentsize, phnum = struct.unpack_from(endian + 'HH', data, 42)
    else:
        phoff, = struct.unpack_from(endian + 'Q', data, 32)
        phentsize, phnum = struct.unpack_from(endian + 'HH', data, 54)
    found_interp, dynamic, stack = None, None, None
    for index in range(phnum):
        at = phoff + index * phentsize
        if elf_class == 1:
            kind, offset, address, _, size, memory, flags, _ = struct.unpack_from(endian + 'IIIIIIII', data, at)
        else:
            kind, flags, offset, address, _, size, memory, _ = struct.unpack_from(endian + 'IIQQQQQQ', data, at)
        if kind == 1 and flags & 3 == 3:
            raise ValueError('produced ELF has a writable executable load')
        if kind == 3:
            found_interp = data[offset:offset + size].rstrip(b'\0').decode()
        elif kind == 2:
            dynamic = (offset, size)
        elif kind == 0x6474e551:
            stack = flags
    if found_interp != interpreter:
        raise ValueError(f'produced ELF interpreter {found_interp!r} differs from {interpreter!r}')
    if stack is None or stack & 1:
        raise ValueError('produced ELF lacks a nonexecutable stack declaration')
    if dynamic is None:
        raise ValueError('produced ELF has no dynamic table')
    size = 8 if elf_class == 1 else 16
    tags = []
    for at in range(dynamic[0], dynamic[0] + dynamic[1], size):
        tag, value = struct.unpack_from(endian + word + word, data, at)
        if tag == 0:
            break
        tags.append((tag, value))
    if any(tag == 22 for tag, _ in tags) or any(tag == 30 and value & 4 for tag, value in tags):
        raise ValueError('produced ELF has text relocations')
    if not any(tag == 1 for tag, _ in tags):
        raise ValueError('produced ELF does not depend on libc.so')
    return dict(interpreter=found_interp, shared_object=shared_object, dynamic_tags=sorted({t for t, _ in tags}))


def mark_linux(path: Path, arch: str) -> None:
    """EI_OSABI selects the kernel's Linux personality; MIPS also needs EI_ABIVERSION 1."""
    data = bytearray(path.read_bytes())
    if data[7] not in (0, 3) or data[8] not in (0, 1):
        raise ValueError('linked program has an unexpected OSABI')
    data[7] = 3
    if arch in ('mips', 'mips64'):
        data[8] = 1
    path.write_bytes(bytes(data))


# A non-PIE executable's link address inside each profile's user window
# (user_begin + 4 MiB), below the kernel's ET_DYN main and interpreter biases.
EXEC_BASE = {'aarch64': 0x10400000, 'arm32': 0x10400000}


def build_cxx_probe(args, cxx: dict, compiler: Path, profile: list[str], program: Path, loader: str,
                    eabi: list[str], run, work: Path) -> dict:
    """cxx-probe: hosted libstdc++ (static) over musl's libc.so, a dynamic ET_EXEC.

    The compiler's libgcc (the unwinder) is not position independent, so the
    program is not a PIE; it is still linked against libc.so through ld.so.
    """
    stage = args.libstdcxx_build.resolve() / 'stage/usr'
    shared = args.shared_build.resolve()
    sysroot = shared / 'sysroot'
    headers = stage / 'include/c++/14.2.0'
    host = cxx['host']
    builtin = Path(cxx['runtime']['include'])
    obj = work / 'cxx-probe.o'
    gxx = compiler.with_name(compiler.name[:-3] + 'g++')
    # Our begin/end objects, named as the linker scripts expect for .ctors order.
    crt = work / 'cxx-crt'
    crt.mkdir()
    for name, macro in (('crtbegin.o', 'CXX_CRT_BEGIN'), ('crtend.o', 'CXX_CRT_END')):
        run([str(compiler), *profile, '-O2', '-D' + macro, '-fno-asynchronous-unwind-tables', '-fno-unwind-tables',
             '-fno-exceptions', '-c', str(SOURCES / 'cxx_crt.c'), '-o', str(crt / name)], 'compile-cxx-' + name[:-2])
    run([str(gxx), *profile, '-O2', '-std=c++20', '-D_GNU_SOURCE', '-nostdinc', '-nostdinc++',
         '-isystem', str(headers), '-isystem', str(headers / host), '-isystem', str(sysroot / 'usr/include'),
         '-isystem', str(builtin), '-Wall', '-Werror', '-c', str(SOURCES / 'cxx_probe.cpp'), '-o', str(obj)],
        'compile-cxx-probe')
    runtime = cxx['runtime']
    shared_object = ['-mshlib', '-Wl,--secure-plt'] if args.arch == 'ppc' else []
    hash_style = ['-Wl,--hash-style=sysv'] if args.arch in ('mips', 'mips64') else ['-Wl,--hash-style=both']
    run([str(gxx), *profile, '-nostdlib', '-no-pie', *shared_object, *hash_style,
         '-Wl,-Ttext-segment=' + hex(EXEC_BASE.get(args.arch, 0x40400000)), '-Wl,--dynamic-linker=' + loader,
         '-Wl,-z,max-page-size=4096', '-Wl,-z,noexecstack', '-Wl,-z,now', '-Wl,-z,relro', '-Wl,--build-id=none',
         '-Wl,--strip-debug', str(sysroot / 'usr/lib/crt1.o'), str(sysroot / 'usr/lib/crti.o'), str(crt / 'crtbegin.o'),
         str(obj), *eabi, str(args.libstdcxx_build.resolve() / cxx['library_dir'] / 'libstdc++.a'),
         *runtime['link_libraries'], str(sysroot / 'usr/lib/libc.so'), *runtime['link_libraries'], str(crt / 'crtend.o'),
         str(sysroot / 'usr/lib/crtn.o'), '-o', str(program)], 'link-cxx-probe')
    mark_linux(program, args.arch)
    return elf_check(program.read_bytes(), args.arch, loader, False, elf_type=2)


def build(args) -> dict:
    output = args.out.resolve()
    if args.out.is_symlink() or output.exists():
        raise ValueError('output must be a new directory')
    validate_build_path(output)
    shared = args.shared_build.resolve()
    manifest = admit_shared(shared, args.shared_manifest_sha256, args.arch, args.mode)
    toolchain = args.toolchain.resolve()
    triple = ARCH_TRIPLES[args.arch]
    compiler = toolchain / 'bin' / (triple + '-gcc')
    readelf = toolchain / 'bin' / (triple + '-readelf')
    recorded = manifest['tools']['gcc']
    if str(compiler) != recorded['path'] or digest(compiler) != recorded['sha256']:
        raise ValueError('compiler differs from the one that built the shared musl')
    # The shared build's own profile flags: ABI, adapter (-B) for the admitted
    # Linux-capable linker, MIPS -KPIC, PPC secure PLT. Debug-path maps and
    # optimization are replaced by this recipe's own.
    profile = [flag for flag in manifest['cflags']
               if not flag.startswith(('-ffile-prefix-map=', '-fdebug-prefix-map=')) and flag not in ('-O2', '-g')]
    sysroot = shared / 'sysroot'
    loader = manifest['loader_path']
    env = {key: value for key, value in os.environ.items()
           if key not in ('CPATH', 'C_INCLUDE_PATH', 'LIBRARY_PATH', 'COMPILER_PATH', 'GCC_EXEC_PREFIX',
                          'CFLAGS', 'LDFLAGS')}
    env.update(LC_ALL='C', SOURCE_DATE_EPOCH='1708128000')
    hash_style = ['-Wl,--hash-style=sysv'] if args.arch in ('mips', 'mips64') else ['-Wl,--hash-style=both']
    # powerpc-eabi GCC links -dn -Bstatic unless -mshlib (its spec's shared-library switch).
    secure_plt = ['-mshlib', '-Wl,--secure-plt'] if args.arch == 'ppc' else []
    common_link = ['-nostdlib', '-Wl,-z,max-page-size=4096', '-Wl,-z,noexecstack', '-Wl,-z,now',
                   '-Wl,-z,relro', '-Wl,-z,text', '-Wl,--build-id=none', *hash_style, *secure_plt]
    compile_flags = [*profile, '-O2', '-fPIC', '-fno-stack-protector', '-nostdinc',
                     '-isystem', str(sysroot / 'usr/include'), '-Wall', '-Werror']
    output.mkdir(parents=True)
    work = output / 'work'
    root = output / 'root'
    for directory in (work, root / TEST_BIN, root / TEST_LIB, root / 'lib', root / 'usr/lib'):
        directory.mkdir(parents=True, exist_ok=True)
    cxx = None
    if args.libstdcxx_build:
        from build_libstdcxx import admit as admit_libstdcxx
        cxx = admit_libstdcxx(args.libstdcxx_build, args.libstdcxx_manifest_sha256, args.arch,
                              args.shared_manifest_sha256)
    record = dict(schema=1, status='building', architecture=args.arch, mode=args.mode,
                  recipe_sha256=digest(Path(__file__)), shared_manifest_sha256=args.shared_manifest_sha256,
                  loader_path=loader, compiler=dict(path=str(compiler), sha256=digest(compiler)),
                  sources={name: digest(SOURCES / name) for name in sorted(os.listdir(SOURCES))},
                  commands=[], elves={}, files={}, symlinks={}, target_executed=False,
                  qualification='built-not-executed; guest execution is scripts/test_shared_musl_guest.py')

    def run(argv, label):
        with (work / (label + '.log')).open('wb') as log:
            result = subprocess.run(argv, env=env, stdout=log, stderr=subprocess.STDOUT)
        record['commands'].append(dict(argv=argv, returncode=result.returncode, log=label + '.log'))
        if result.returncode:
            raise ValueError(label + ' failed with exit ' + str(result.returncode) + ': ' +
                             (work / (label + '.log')).read_text()[-2000:])

    crt = [str(sysroot / 'usr/lib' / name) for name in ('Scrt1.o', 'crti.o')]
    # libc.so by path: a bare-metal linker may not search for shared libraries
    # (powerpc-eabi ld selects libc.a for -lc).
    tail = [str(sysroot / 'usr/lib/libc.so'), *manifest['_runtimes'], str(sysroot / 'usr/lib/crtn.o')]
    try:
        library = root / TEST_LIB / 'libdlprobe.so'
        run([str(compiler), *compile_flags, '-c', str(SOURCES / 'dlprobe.c'), '-o', str(work / 'dlprobe.o')],
            'compile-dlprobe')
        run([str(compiler), *profile, *common_link, '-shared', '-Wl,-shared', '-Wl,-soname,libdlprobe.so',
             '-Wl,-z,defs', str(sysroot / 'usr/lib/crti.o'), str(work / 'dlprobe.o'), *tail, '-o', str(library)],
            'link-dlprobe')
        record['elves'][str(library.relative_to(root))] = elf_check(library.read_bytes(), args.arch, None, True)
        # powerpc-eabi GCC calls __eabi from main; programs link an empty hidden one.
        eabi = []
        if args.arch == 'ppc':
            run([str(compiler), *compile_flags, '-c', str(SOURCES / 'ppc_eabi.c'), '-o', str(work / 'ppc_eabi.o')],
                'compile-ppc-eabi')
            eabi = [str(work / 'ppc_eabi.o')]
        programs = dict(PROGRAMS, **{'dyn-missing': 'dyn_hello.c'})
        for name, source in programs.items():
            obj = work / (name + '.o')
            if not obj.exists():
                run([str(compiler), *compile_flags, '-c', str(SOURCES / source), '-o', str(obj)], 'compile-' + name)
            interpreter = MISSING_INTERPRETER if name == 'dyn-missing' else loader
            program = root / TEST_BIN / name
            run([str(compiler), *profile, *common_link, '-pie', '-Wl,-pie', '-Wl,-e,_start',
                 '-Wl,--dynamic-linker=' + interpreter, *crt, str(obj), *eabi, *tail, '-o', str(program)],
                'link-' + name)
            mark_linux(program, args.arch)
            record['elves'][str(program.relative_to(root))] = elf_check(program.read_bytes(), args.arch,
                                                                         interpreter, False)
        if args.libstdcxx_build:
            record['cxx'] = True
            record['elves'][TEST_BIN + '/cxx-probe'] = build_cxx_probe(
                args, cxx, compiler, profile, root / TEST_BIN / 'cxx-probe', loader, eabi, run, work)
        inspection = subprocess.run([str(readelf), '-h', '-l', '-d', *sorted(
            str(root / name) for name in record['elves'])], env=env, capture_output=True, text=True, check=True)
        (work / 'readelf.log').write_text(inspection.stdout)
        shutil.copyfile(sysroot / 'usr/lib/libc.so', root / 'usr/lib/libc.so')
        (root / 'usr/lib/libc.so').chmod(0o755)
        if digest(root / 'usr/lib/libc.so') != manifest['files']['sysroot/usr/lib/libc.so']:
            raise ValueError('copied libc.so differs from the shared musl manifest')
        (root / loader.lstrip('/')).symlink_to('../usr/lib/libc.so')
        if digest(compiler) != record['compiler']['sha256']:
            raise ValueError('compiler changed during the build')
        record['status'] = 'built-not-executed'
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        record['status'] = 'build-failed'
        record['failure'] = str(error)
    finally:
        for path in sorted(root.rglob('*')):
            relative = str(path.relative_to(root))
            if path.is_symlink():
                record['symlinks'][relative] = os.readlink(path)
            elif path.is_file():
                record['files'][relative] = digest(path)
        (output / 'manifest.json').write_text(json.dumps(record, indent=2, sort_keys=True) + '\n')
    if record['status'] != 'built-not-executed':
        raise ValueError(record['failure'])
    return record


def expected_entries(loader: str, cxx: bool = False) -> tuple[list[str], dict[str, str]]:
    """The exact staged inventory: regular files and the one loader symlink."""
    files = ['usr/lib/libc.so', TEST_LIB + '/libdlprobe.so',
             *(TEST_BIN + '/' + name for name in (*PROGRAMS, 'dyn-missing', *(['cxx-probe'] if cxx else [])))]
    return sorted(files), {loader.lstrip('/'): '../usr/lib/libc.so'}


def admit(build_dir: Path, manifest_sha256: str, arch: str) -> dict:
    """Recheck a build for staging: manifest pin, profile, status and every staged entry."""
    build_dir = build_dir.resolve()
    path = build_dir / 'manifest.json'
    if digest(path) != manifest_sha256:
        raise ValueError('shared musl tests manifest differs from the pinned SHA-256')
    manifest = json.loads(path.read_text())
    if (manifest.get('schema') != 1 or manifest.get('architecture') != arch or
            manifest.get('status') != 'built-not-executed' or manifest.get('target_executed') is not False or
            not str(manifest.get('loader_path', '')).startswith('/lib/ld-musl-')):
        raise ValueError('shared musl tests build is not a completed build for this profile')
    files, symlinks = expected_entries(manifest['loader_path'], bool(manifest.get('cxx')))
    if sorted(manifest.get('files', {})) != files or manifest.get('symlinks') != symlinks:
        raise ValueError('shared musl tests build inventory differs from the expected entries')
    root = build_dir / 'root'
    for name in files:
        target = root / name
        if not target.is_file() or target.is_symlink() or digest(target) != manifest['files'][name]:
            raise ValueError('shared musl tests artifact mismatch: ' + name)
    for name, link in symlinks.items():
        if not (root / name).is_symlink() or os.readlink(root / name) != link:
            raise ValueError('shared musl loader link mismatch: ' + name)
    for name in (*PROGRAMS, 'dyn-missing', *(['cxx-probe'] if manifest.get('cxx') else [])):
        if (root / TEST_BIN / name).read_bytes()[7] != 3:
            raise ValueError('shared musl test program is not marked Linux: ' + name)
    return manifest


def stage(build_dir: Path, manifest: dict, out: Path) -> None:
    """Copy the admitted entries into a staged root tree with explicit modes."""
    files, symlinks = expected_entries(manifest['loader_path'], bool(manifest.get('cxx')))
    root = build_dir.resolve() / 'root'

    def parents(name: str) -> None:
        for parent in reversed(Path(name).parents[:-1]):
            directory = out / parent
            if not directory.exists():
                directory.mkdir()
                directory.chmod(0o755)
    for name in files:
        parents(name)
        shutil.copyfile(root / name, out / name)
        (out / name).chmod(0o755)
    for name, link in symlinks.items():
        parents(name)
        (out / name).symlink_to(link)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--arch', choices=ARCH_TRIPLES, required=True)
    parser.add_argument('--mode', choices=('debug', 'release'), required=True)
    parser.add_argument('--shared-build', type=Path, required=True)
    parser.add_argument('--shared-manifest-sha256', required=True)
    parser.add_argument('--toolchain', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--libstdcxx-build', type=Path, help='Admitted hosted libstdc++ build (tools/build_libstdcxx.py)')
    parser.add_argument('--libstdcxx-manifest-sha256')
    args = parser.parse_args()
    if bool(args.libstdcxx_build) != bool(args.libstdcxx_manifest_sha256):
        parser.error('--libstdcxx-build and --libstdcxx-manifest-sha256 go together')
    try:
        record = build(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print('shared musl tests error: ' + str(error), file=sys.stderr)
        return 1
    print(f"PASS {args.arch} {args.mode}: {len(record['elves'])} dynamic ELFs built, target execution pending")
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
