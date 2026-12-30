"""Host checks of the hosted libstdc++ recipe. No target code runs."""
import io
import json
import os
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
import build_libstdcxx
from build_libstdcxx import HOSTS, admit_archive, extract, write_adapter


def tarball(path: Path, members: dict) -> None:
    with tarfile.open(path, 'w:xz') as tar:
        for name, data in members.items():
            info = tarfile.TarInfo(name)
            info.size = len(data)
            info.mode = 0o644
            tar.addfile(info, io.BytesIO(data))


class LibstdcxxRecipeTests(unittest.TestCase):
    def test_debug_and_file_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            tools, shared, output = root / 'tools', root / 'shared', root / 'output'
            output.mkdir()
            for path in (tools, shared):
                path.mkdir()
                (path / 'header.h').write_text(f'const char *{path.name} = __FILE__;\n')
            source = output / 'file.cc'
            source.write_text(f'#include "{tools}/header.h"\n#include "{shared}/header.h"\nconst char *file = __FILE__;\n')
            flags = build_libstdcxx.compiler_flags(['-ffile-prefix-map=/old=/unused'], tools, shared, output)
            subprocess.run(['g++', *flags, '-g', '-c', source], cwd=output, check=True)
            data = (output / 'file.o').read_bytes()
            self.assertNotIn(os.fsencode(root), data)
            for suffix in (b'toolchain/header.h', b'shared-musl/header.h', b'libstdcxx/file.cc'):
                self.assertIn(b'/usr/src/' + suffix, data)

    def test_port_pin_and_every_profile_has_a_host(self):
        port = json.loads(build_libstdcxx.PORT.read_text())
        self.assertEqual((port['version'], port['archive']), ('14.2.0', 'gcc-14.2.0.tar.xz'))
        self.assertEqual(sorted(HOSTS), sorted(['i386', 'x86_64', 'aarch64', 'arm32', 'rv64', 'rv32',
                                                'loongarch64', 'mips', 'mips64', 'ppc']))
        self.assertTrue(all(host.split('-')[-1].startswith('musl') for host in HOSTS.values()))
        with tempfile.TemporaryDirectory() as directory:
            fake = Path(directory) / 'gcc-14.2.0.tar.xz'
            fake.write_bytes(b'not the pinned archive')
            with self.assertRaisesRegex(ValueError, 'checksum'):
                admit_archive(fake)

    def test_extract_keeps_only_the_libstdcxx_inputs_and_refuses_escapes(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            archive = root / 'gcc.tar.xz'
            tarball(archive, {'gcc-14.2.0/libstdc++-v3/configure': b'#!/bin/sh\n',
                              'gcc-14.2.0/libgcc/gthr-posix.h': b'/* gthr */\n',
                              'gcc-14.2.0/gcc/BASE-VER': b'14.2.0\n',
                              'gcc-14.2.0/gcc/cp/parser.cc': b'// compiler\n',
                              'gcc-14.2.0/config.sub': b'#!/bin/sh\n'})
            top = extract(archive, root / 'out')
            self.assertTrue((top / 'libstdc++-v3/configure').is_file())
            self.assertTrue((top / 'gcc/BASE-VER').is_file())
            self.assertFalse((top / 'gcc/cp/parser.cc').exists())
            bad = root / 'bad.tar.xz'
            tarball(bad, {'gcc-14.2.0/../escape': b'x'})
            with self.assertRaisesRegex(ValueError, 'unsafe'):
                extract(bad, root / 'bad')

    def test_adapter_reports_posix_threads_and_links_musl_statically(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            driver = work / 'x-elf-gcc'
            driver.write_text('#!/bin/sh\nif [ "$1" = "-v" ]; then echo "Thread model: single"; exit 0; fi\n'
                              'printf "%s\\n" "$@"\n')
            driver.chmod(0o755)
            (work / 'x-elf-g++').write_text(driver.read_text())
            (work / 'x-elf-g++').chmod(0o755)
            starts = [work / name for name in ('crt1.o', 'crti.o', 'crtn.o')]
            cc, cxx = write_adapter(work, driver, ['-m64'], [work / 'musl/include', work / 'gcc/include'],
                                    starts, [work / 'libc.a', work / 'libgcc.a'])
            self.assertEqual(subprocess.run([str(cxx), '-v'], capture_output=True, text=True).stdout.strip(),
                             'Thread model: posix')
            compiled = subprocess.run([str(cxx), '-c', 'a.cc'], capture_output=True, text=True).stdout.split()
            self.assertIn('-D_GNU_SOURCE', compiled)
            self.assertIn('-nostdinc', compiled)
            self.assertNotIn('-static', compiled)
            linked = subprocess.run([str(cc), 'a.o', '-o', 'a'], capture_output=True, text=True).stdout.split()
            self.assertEqual(linked[linked.index('-static') + 1:linked.index('a.o')],
                             [str(p) for p in starts[:2]])
            self.assertEqual(linked[-1:], [str(p) for p in starts[2:]])
            self.assertNotIn('-D_GNU_SOURCE', linked)


if __name__ == '__main__':
    unittest.main()
