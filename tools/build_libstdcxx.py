#!/usr/bin/env python3
"""Build hosted libstdc++ from the pinned GCC 14.2.0 source against one shared musl build.

The compiler is the freestanding `*-elf` GCC that built the admitted shared
musl (`xmake musl-shared-build`); its own libstdc++ is freestanding. A
compiler adapter gives libstdc++-v3's configure what a `<arch>-linux-musl`
GCC would: the musl headers (no compiler C++ headers), `-D_GNU_SOURCE` for C++
as Linux g++ defines it, the POSIX thread model (gthr-posix.h) and static
musl links for configure's link probes. The result is a static libstdc++.a
(with libsupc++) and its headers under `stage/usr`; programs link it with the
compiler's libgcc (unwinder) and musl's libc.so as dynamic executables.

Only the GCC members libstdc++-v3 needs are extracted from the archive, whose
SHA-256 must equal ports/libstdcxx/port.json. No target code is executed.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import sys
import tarfile

from build_shared_musl_tests import admit_shared
from musl_source import ARCH_TRIPLES, FLAGS, digest, validate_build_path

PROJECT = Path(__file__).resolve().parents[1]
PORT = PROJECT / 'ports/libstdcxx/port.json'
VERSION = '14.2.0'
TOP = 'gcc-' + VERSION
# libstdc++-v3's configure host per profile (selects os/generic for musl).
HOSTS = {'i386': 'i686-linux-musl', 'x86_64': 'x86_64-linux-musl', 'aarch64': 'aarch64-linux-musl',
         'arm32': 'arm-linux-musleabi', 'rv64': 'riscv64-linux-musl', 'rv32': 'riscv32-linux-musl',
         'loongarch64': 'loongarch64-linux-musl', 'mips': 'mips-linux-musl', 'mips64': 'mips64-linux-musl',
         'ppc': 'powerpc-linux-muslsf'}
# The GCC tree members configure and the build read: libstdc++-v3, the libgcc
# gthread headers, libiberty (the demangler) and the shared autoconf files.
MEMBER_PREFIXES = ('libstdc++-v3/', 'libgcc/', 'libiberty/', 'include/', 'config/', 'gcc/config/', 'gcc/common/config/')
# GCC's own headers (coretypes.h, tsystem.h, defaults.h, ...) for the unwinder build.
MEMBER_SUFFIXES = (('gcc/', '.h'), ('gcc/', '.def'))
# Profiles whose compiler libgcc unwinder cannot be linked as it is: on MIPS
# it is not -mabicalls code (the Linux linker refuses it), on PPC it is not
# secure-PLT code (it forces a writable executable PLT). Their unwinder is
# built from libgcc/unwind-dw2*.c with the generated GCC headers the shared
# build retains from its PIC libgcc inputs (runtime-inputs/<kind>/inputs).
UNWINDER_PROFILES = {'mips': 'pic-libgcc', 'mips64': 'pic-libgcc', 'ppc': 'ppc-pic'}
MEMBER_FILES = {'config.guess', 'config.sub', 'config.rpath', 'install-sh', 'ltmain.sh', 'missing',
                'mkinstalldirs', 'move-if-change', 'config-ml.in', 'depcomp', 'compile', 'ar-lib',
                'test-driver', 'symlink-tree', 'COPYING', 'COPYING3', 'COPYING.LIB', 'COPYING3.LIB',
                'COPYING.RUNTIME', 'libtool.m4', 'ltoptions.m4', 'ltsugar.m4', 'ltversion.m4',
                'lt~obsolete.m4', 'gcc/BASE-VER', 'gcc/DATESTAMP', 'gcc/DEV-PHASE'}
EXTRACT_LIMIT = 512 * 1024 * 1024


def admit_archive(path: Path) -> str:
    port = json.loads(PORT.read_text())
    if port.get('name') != 'libstdcxx' or port.get('version') != VERSION or port.get('archive') != path.name:
        raise ValueError('archive is not the pinned libstdcxx port archive')
    if digest(path) != port['sha256']:
        raise ValueError('GCC archive checksum differs from ports/libstdcxx/port.json')
    return port['sha256']


def extract(archive: Path, directory: Path) -> Path:
    total = 0
    with tarfile.open(archive, 'r:xz') as tar:
        for member in tar:
            name = PurePosixPath(member.name)
            if name.is_absolute() or '..' in name.parts or not name.parts or name.parts[0] != TOP:
                raise ValueError('unsafe GCC archive member: ' + member.name)
            relative = '/'.join(name.parts[1:])
            top_level_header = any(relative.startswith(prefix) and relative.endswith(suffix) and
                                   relative.count('/') == 1 for prefix, suffix in MEMBER_SUFFIXES)
            if not (relative in MEMBER_FILES or relative.startswith(MEMBER_PREFIXES) or top_level_header):
                continue
            target = directory / member.name
            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
            elif member.isfile():
                total += member.size
                if total > EXTRACT_LIMIT:
                    raise ValueError('GCC archive exceeds the extraction budget')
                target.parent.mkdir(parents=True, exist_ok=True)
                with tar.extractfile(member) as source, target.open('xb') as output:
                    shutil.copyfileobj(source, output)
                target.chmod(member.mode & 0o755)
            elif member.issym() and relative.startswith(MEMBER_PREFIXES):
                link = PurePosixPath(member.linkname)
                if link.is_absolute() or '..' in link.parts[:-1]:
                    raise ValueError('unsafe GCC archive link: ' + member.name)
                target.parent.mkdir(parents=True, exist_ok=True)
                target.symlink_to(member.linkname)
    return directory / TOP


def i386_headers(root: Path) -> Path:
    """Use the compiler's size and difference types throughout this C++ ABI."""
    path = root / 'bits/alltypes.h'
    path.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(PORT.parent / 'i386-alltypes.h', path)
    return root


def write_adapter(work: Path, compiler: Path, flags: list[str], include: list[Path], startfiles: list[Path],
                  libraries: list[Path]) -> tuple[Path, Path]:
    """Shell adapters for libstdc++-v3's configure and build (C and C++)."""
    q = lambda items: ' '.join("'" + str(item).replace("'", "'\\''") + "'" for item in items)
    common = q([*flags, '-nostdinc', *[f for d in include for f in ('-isystem', d)]])
    adapters = []
    for name, driver, extra in (('cc', compiler, ''), ('cxx', compiler.with_name(compiler.name[:-3] + 'g++'),
                                                       "'-D_GNU_SOURCE'")):
        path = work / name
        path.write_text(f'''#!/bin/sh
# Generated by tools/build_libstdcxx.py: musl headers, POSIX thread model, static musl probe links.
if [ "$#" = 1 ] && [ "$1" = "-v" ]; then
  '{driver}' -v 2>&1 | sed 's/^Thread model: single$/Thread model: posix/'; exit 0
fi
link=1
for a in "$@"; do case "$a" in -c|-S|-E|-M|-MM) link=0;; esac; done
if [ $link = 1 ]; then
  exec '{driver}' {common} {extra} -nostdlib -static {q(startfiles[:2])} "$@" {q(libraries)} {q(startfiles[2:])}
fi
exec '{driver}' {common} {extra} "$@"
''')
        path.chmod(0o755)
        adapters.append(path)
    return adapters[0], adapters[1]


def build_unwinder(args, source: Path, shared: Path, compiler: Path, profile: list[str], builtin: Path,
                   work: Path, run, ar: Path) -> Path:
    """A position-independent libgcc unwinder (unwind-dw2, unwind-dw2-fde) for this profile.

    The generated GCC headers come from the shared build's retained PIC libgcc
    inputs, which were configured for the same compiler; the bare-metal
    unwinder model is kept (no signal-frame unwinding, single-threaded
    registry as in the compiler's own libgcc)."""
    generated = shared / 'runtime-inputs' / UNWINDER_PROFILES[args.arch] / 'inputs/generated'
    target = generated / (ARCH_TRIPLES[args.arch] + '/libgcc')
    if not (generated / 'gcc/tm.h').is_file() or not (target / 'libgcc_tm.h').is_file():
        raise ValueError('shared build retains no generated GCC headers for the unwinder')
    directory = work / 'unwinder'
    directory.mkdir()
    shutil.copyfile(source / 'libgcc/config/no-unwind.h', directory / 'md-unwind-support.h')
    shutil.copyfile(source / 'libgcc/gthr-single.h', directory / 'gthr-default.h')
    objects = []
    for name in ('unwind-dw2', 'unwind-dw2-fde'):
        obj = directory / (name + '.o')
        run([str(compiler), *profile, '-O2', '-fPIC', '-fexceptions', '-fnon-call-exceptions', '-fvisibility=hidden',
             '-ffreestanding', '-nostdinc', '-Dinhibit_libc', '-DIN_LIBGCC2', '-DIN_GCC', '-fbuilding-libgcc',
             '-DHAVE_CC_TLS', '-I', str(directory), '-I', str(target), '-I', str(generated / 'gcc'),
             '-I', str(source / 'libgcc'), '-I', str(source / 'gcc'), '-I', str(source / 'include'),
             '-isystem', str(builtin), '-c', str(source / 'libgcc' / (name + '.c')), '-o', str(obj)],
            'compile-' + name, work)
        objects.append(obj)
    archive = directory / 'libgcc_unwind.a'
    run([str(ar), 'rcsD', str(archive), *map(str, objects)], 'archive-unwinder', work)
    return archive


def compiler_flags(cflags: list[str], toolchain: Path, shared: Path, output: Path) -> list[str]:
    # Keep the shared ABI and linker adapter, but map this build's own inputs.
    flags = [flag for flag in cflags
             if not flag.startswith(('-ffile-prefix-map=', '-fdebug-prefix-map=')) and flag not in ('-O2', '-g')]
    roots = {'os': PROJECT, 'toolchain': toolchain, 'shared-musl': shared, 'libstdcxx': output}
    return flags + [f'-ffile-prefix-map={path}=/usr/src/{name}'
                    for name, path in sorted(roots.items(), key=lambda item: len(str(item[1])))]


def build(args) -> dict:
    output = args.out.resolve()
    if args.out.is_symlink() or output.exists():
        raise ValueError('output must be a new directory')
    validate_build_path(output)
    archive_sha = admit_archive(args.archive.resolve())
    shared = args.shared_build.resolve()
    manifest = admit_shared(shared, args.shared_manifest_sha256, args.arch, args.mode)
    toolchain = args.toolchain.resolve()
    triple = ARCH_TRIPLES[args.arch]
    compiler = toolchain / 'bin' / (triple + '-gcc')
    if str(compiler) != manifest['tools']['gcc']['path'] or digest(compiler) != manifest['tools']['gcc']['sha256']:
        raise ValueError('compiler differs from the one that built the shared musl')
    env = {key: value for key, value in os.environ.items()
           if key not in ('CPATH', 'C_INCLUDE_PATH', 'CPLUS_INCLUDE_PATH', 'LIBRARY_PATH', 'COMPILER_PATH',
                          'GCC_EXEC_PREFIX', 'CFLAGS', 'CXXFLAGS', 'LDFLAGS', 'MAKEFLAGS')}
    env.update(LC_ALL='C', SOURCE_DATE_EPOCH='1708128000')
    profile = compiler_flags(manifest['cflags'], toolchain, shared, output)
    selection = [f for f in profile if f.startswith('-m') or f in ('-EB', '-G0')] or FLAGS[args.arch]
    builtin = Path(subprocess.check_output([str(compiler), *selection, '-print-file-name=include'],
                                           env=env, text=True).strip())
    libgcc = Path(subprocess.check_output([str(compiler), *selection, '-print-libgcc-file-name'],
                                          env=env, text=True).strip())
    sysroot = shared / 'sysroot'
    for path in (builtin / 'unwind.h', libgcc):
        if not path.is_file():
            raise ValueError('missing compiler runtime input: ' + str(path))
    runtimes = [Path(p) for p in manifest['_runtimes']]
    output.mkdir(parents=True)
    work = output / 'work'
    work.mkdir()
    record = dict(schema=1, status='building', architecture=args.arch, mode=args.mode, version=VERSION,
                  recipe_sha256=digest(Path(__file__)), archive_sha256=archive_sha,
                  shared_manifest_sha256=args.shared_manifest_sha256, host=HOSTS[args.arch],
                  compiler=dict(path=str(compiler), sha256=digest(compiler)),
                  runtime=dict(libgcc=str(libgcc), libgcc_sha256=digest(libgcc), include=str(builtin),
                               shared_runtimes=[str(p) for p in runtimes]),
                  flags=profile, commands=[], files={}, target_executed=False,
                  qualification='built-not-executed; guest execution is the cxx check of xmake shared-musl-test')

    def run(argv, label, cwd):
        with (work / (label + '.log')).open('wb') as log:
            result = subprocess.run(argv, cwd=cwd, env=env, stdout=log, stderr=subprocess.STDOUT)
        record['commands'].append(dict(argv=[str(a) for a in argv], returncode=result.returncode,
                                       log=label + '.log', log_sha256=digest(work / (label + '.log'))))
        if result.returncode:
            raise ValueError(label + ' failed with exit ' + str(result.returncode))
    try:
        source = extract(args.archive.resolve(), work / 'source')
        # GCC's build places the configured thread header here for its target
        # libraries; libstdc++-v3's gthreads probe and headers read it.
        (work / 'libgcc').mkdir()
        shutil.copyfile(source / 'libgcc/gthr-posix.h', work / 'libgcc/gthr-default.h')
        # Configure's probes link statically against musl's libc.a. The
        # compiler's crtbegin/crtend are not used (MIPS ones do not link with
        # the Linux linker); applications link their own (cxx_crt.c).
        startfiles = [sysroot / 'usr/lib/crt1.o', sysroot / 'usr/lib/crti.o', sysroot / 'usr/lib/crtn.o']
        libraries = [sysroot / 'usr/lib/libc.a', *runtimes, libgcc, sysroot / 'usr/lib/libc.a']
        if args.arch == 'ppc':
            # powerpc-eabi GCC calls __eabi from main; libgcc's needs EABI linker symbols.
            stub = work / 'ppc_eabi.o'
            run([str(compiler), *profile, '-O2', '-c', str(PROJECT / 'tests/musl/shared/ppc_eabi.c'), '-o', str(stub)],
                'compile-ppc-eabi', work)
            libraries.insert(0, stub)
            record['runtime']['ppc_eabi_stub'] = digest(stub)
        include = [sysroot / 'usr/include', builtin]
        if args.arch == 'i386':
            include.insert(0, i386_headers(work / 'i386'))
        cc, cxx = write_adapter(work, compiler, profile, include, startfiles, libraries)
        build_dir = work / 'build'
        build_dir.mkdir()
        tools = {name: toolchain / 'bin' / f'{triple}-{name}' for name in ('ar', 'ranlib', 'nm', 'ld')}
        debug = ['-g'] if args.mode == 'debug' else []
        run([str(source / 'libstdc++-v3/configure'), '--host=' + HOSTS[args.arch],
             '--build=x86_64-pc-linux-gnu', '--prefix=/usr', '--disable-multilib', '--disable-nls',
             '--disable-shared', '--enable-static', '--disable-libstdcxx-pch', '--disable-symvers',
             '--enable-clocale=generic', '--enable-cstdio=stdio', '--enable-tls', '--enable-libstdcxx-threads=yes',
             '--disable-libstdcxx-backtrace', 'CC=' + str(cc), 'CXX=' + str(cxx),
             *[f'{name.upper()}={path}' for name, path in tools.items()],
             'CFLAGS=' + ' '.join(['-O2', *debug]), 'CXXFLAGS=' + ' '.join(['-O2', *debug])], 'configure', build_dir)
        config = (build_dir / 'config.h').read_text()
        for wanted in ('#define _GLIBCXX_HAS_GTHREADS 1', '#define _GLIBCXX_HOSTED __STDC_HOSTED__'):
            if wanted not in config:
                raise ValueError('configured libstdc++ lacks ' + wanted)
        run(['make', '-j' + str(args.jobs)], 'build', build_dir)
        # The archives an application links after libstdc++.a, in order.
        if args.arch in UNWINDER_PROFILES:
            unwinder = build_unwinder(args, source, shared, compiler, profile, builtin, work, run, tools['ar'])
            staged = output / 'stage/usr/lib/unwind'
            staged.mkdir(parents=True)
            shutil.copyfile(unwinder, staged / 'libgcc_unwind.a')
            # MIPS keeps no compiler libgcc at all; PPC still needs its soft-float helpers.
            record['runtime']['link_libraries'] = [str(staged / 'libgcc_unwind.a'), *map(str, runtimes),
                                                   *([str(libgcc)] if args.arch == 'ppc' else [])]
        else:
            record['runtime']['link_libraries'] = [*map(str, runtimes), str(libgcc)]
        run(['make', 'install', 'DESTDIR=' + str(output / 'stage')], 'install', build_dir)
        if args.arch == 'i386':
            i386_headers(output / 'stage/usr/include/c++' / VERSION / HOSTS[args.arch])
        # The compiler's multilib OS directory decides where make install puts
        # the archives (lib, lib64, lib/nof, lib/rv64imafdc/lp64d); exactly one.
        found = sorted((output / 'stage/usr').rglob('libstdc++.a'))
        if len(found) != 1 or not (found[0].parent / 'libsupc++.a').is_file():
            raise ValueError('installed libstdc++ archives are absent or ambiguous: ' + ', '.join(map(str, found)))
        record['library_dir'] = str(found[0].parent.relative_to(output))
        if digest(compiler) != record['compiler']['sha256']:
            raise ValueError('compiler changed during the build')
        record['status'] = 'built-not-executed'
    except (OSError, ValueError, subprocess.CalledProcessError, tarfile.TarError) as error:
        record['status'] = 'build-failed'
        record['failure'] = str(error)
    finally:
        stage = output / 'stage'
        if stage.is_dir():
            for path in sorted(stage.rglob('*')):
                if path.is_file() and not path.is_symlink():
                    record['files'][str(path.relative_to(output))] = digest(path)
        (output / 'manifest.json').write_text(json.dumps(record, indent=2, sort_keys=True) + '\n')
    if record['status'] != 'built-not-executed':
        raise ValueError(record['failure'])
    return record


def admit(build_dir: Path, manifest_sha256: str, arch: str, shared_manifest_sha256: str) -> dict:
    """Recheck a libstdc++ build for linking against the named shared musl build."""
    build_dir = build_dir.resolve()
    path = build_dir / 'manifest.json'
    if digest(path) != manifest_sha256:
        raise ValueError('libstdc++ manifest differs from the pinned SHA-256')
    record = json.loads(path.read_text())
    if (record.get('schema') != 1 or record.get('architecture') != arch or record.get('version') != VERSION or
            record.get('status') != 'built-not-executed' or
            record.get('shared_manifest_sha256') != shared_manifest_sha256):
        raise ValueError('libstdc++ build does not belong to this profile and shared musl build')
    library = record.get('library_dir', '')
    if not library.startswith('stage/usr/lib') or '..' in library:
        raise ValueError('libstdc++ build records no installed library directory')
    for name in (library + '/libstdc++.a', library + '/libsupc++.a'):
        if record['files'].get(name) != digest(build_dir / name):
            raise ValueError('libstdc++ artifact differs from its manifest: ' + name)
    if arch == 'i386':
        shim = 'stage/usr/include/c++/' + VERSION + '/' + HOSTS[arch] + '/bits/alltypes.h'
        if record['files'].get(shim) != digest(PORT.parent / 'i386-alltypes.h') or digest(build_dir / shim) != record['files'][shim]:
            raise ValueError('i386 C++ type header differs from the port')
    if digest(Path(record['runtime']['libgcc'])) != record['runtime']['libgcc_sha256']:
        raise ValueError('compiler libgcc changed since the libstdc++ build')
    return record


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--arch', choices=ARCH_TRIPLES, required=True)
    parser.add_argument('--mode', choices=('debug', 'release'), required=True)
    parser.add_argument('--archive', type=Path, required=True, help='Pinned gcc-14.2.0.tar.xz')
    parser.add_argument('--shared-build', type=Path, required=True)
    parser.add_argument('--shared-manifest-sha256', required=True)
    parser.add_argument('--toolchain', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--jobs', type=int, default=8)
    args = parser.parse_args()
    if not 1 <= args.jobs <= 64:
        parser.error('jobs must be between 1 and 64')
    try:
        build(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print('libstdc++ error: ' + str(error), file=sys.stderr)
        return 1
    print(f'PASS {args.arch} {args.mode}: hosted libstdc++ {VERSION} built, target execution pending')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
