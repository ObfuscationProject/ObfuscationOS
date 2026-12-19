"""Host checks of the dynamic musl guest-program recipe: ELF checks, the Linux
personality mark, and the exact staging inventory. No target code runs."""
import hashlib
import json
import os
import stat
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from build_shared_musl import PROFILES
from build_shared_musl_tests import (PROGRAMS, TEST_BIN, TEST_LIB, admit, elf_check, expected_entries,
                                     mark_linux, stage)

INTERPRETER = '/lib/ld-musl-test.so.1'


def elf(arch, interpreter=INTERPRETER, text_flags=5, stack_flags=6, tags=((1, 1), (0, 0)), stack=True):
    """An ET_DYN with PT_INTERP, two loads, PT_DYNAMIC and PT_GNU_STACK."""
    cls, order, machine = PROFILES[arch]
    endian = '<' if order == 1 else '>'
    word = 4 if cls == 1 else 8
    header, phsize = (52, 32) if cls == 1 else (64, 56)
    data = bytearray(2048)
    data[:7] = b'\x7fELF' + bytes((cls, order, 1))
    struct.pack_into(endian + 'HHI', data, 16, 3, machine, 1)
    headers = [(1, text_flags, 0, 0, 1024), (1, 6, 1024, 0x1400, 512), (2, 6, 1024, 0x1400, 2 * word * len(tags))]
    if interpreter is not None:
        path = interpreter.encode() + b'\0'
        data[600:600 + len(path)] = path
        headers.append((3, 4, 600, 600, len(path)))
    if stack:
        headers.append((0x6474e551, stack_flags, 0, 0, 0))
    if cls == 1:
        struct.pack_into(endian + 'II', data, 24, 0x100, header)
        struct.pack_into(endian + 'HHH', data, 40, header, phsize, len(headers))
    else:
        struct.pack_into(endian + 'QQ', data, 24, 0x100, header)
        struct.pack_into(endian + 'HHH', data, 52, header, phsize, len(headers))
    for index, (kind, flags, offset, address, size) in enumerate(headers):
        at = header + index * phsize
        if cls == 1:
            struct.pack_into(endian + 'IIIIIIII', data, at, kind, offset, address, address, size, size, flags, 4)
        else:
            struct.pack_into(endian + 'IIQQQQQQ', data, at, kind, flags, offset, address, address, size, size, 8)
    for index, pair in enumerate(tags):
        struct.pack_into(endian + ('II' if cls == 1 else 'QQ'), data, 1024 + index * 2 * word, *pair)
    return bytes(data)


class ElfCheckTests(unittest.TestCase):
    def test_every_profile_accepts_a_pie_and_a_shared_object(self):
        for arch in PROFILES:
            with self.subTest(arch=arch):
                record = elf_check(elf(arch), arch, INTERPRETER, False)
                self.assertEqual(record['interpreter'], INTERPRETER)
                self.assertIn(1, record['dynamic_tags'])
                self.assertEqual(elf_check(elf(arch, interpreter=None), arch, None, True)['interpreter'], None)

    def test_refusals(self):
        cases = {
            'interpreter': (elf('x86_64'), '/lib/other.so.1'),
            'writable executable': (elf('x86_64', text_flags=7), INTERPRETER),
            'executable stack': (elf('x86_64', stack_flags=7), INTERPRETER),
            'no stack declaration': (elf('x86_64', stack=False), INTERPRETER),
            'DT_TEXTREL': (elf('x86_64', tags=((1, 1), (22, 0), (0, 0))), INTERPRETER),
            'DF_TEXTREL': (elf('x86_64', tags=((1, 1), (30, 4), (0, 0))), INTERPRETER),
            'no libc dependency': (elf('x86_64', tags=((0, 0),)), INTERPRETER),
        }
        for name, (data, interpreter) in cases.items():
            with self.subTest(name), self.assertRaises(ValueError):
                elf_check(data, 'x86_64', interpreter, False)
        with self.assertRaises(ValueError):
            elf_check(elf('ppc'), 'x86_64', INTERPRETER, False)

    def test_linux_mark(self):
        with tempfile.TemporaryDirectory() as directory:
            for arch, version in (('x86_64', 0), ('mips', 1), ('mips64', 1)):
                path = Path(directory) / arch
                path.write_bytes(elf(arch))
                mark_linux(path, arch)
                self.assertEqual(path.read_bytes()[7:9], bytes((3, version)))
            path.write_bytes(elf('x86_64')[:7] + b'\x09' + elf('x86_64')[8:])
            with self.assertRaises(ValueError):
                mark_linux(path, 'x86_64')


class StagingTests(unittest.TestCase):
    def build(self, directory, arch='x86_64', loader='/lib/ld-musl-x86_64.so.1'):
        root = Path(directory) / 'root'
        files, symlinks = expected_entries(loader)
        record = dict(schema=1, architecture=arch, status='built-not-executed', target_executed=False,
                      loader_path=loader, files={}, symlinks=symlinks)
        for name in files:
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            data = elf(arch) if name.startswith(TEST_BIN) else b'library ' + name.encode()
            if name.startswith(TEST_BIN):
                data = data[:7] + b'\x03' + data[8:]
            path.write_bytes(data)
            record['files'][name] = hashlib.sha256(data).hexdigest()
        for name, link in symlinks.items():
            (root / name).parent.mkdir(parents=True, exist_ok=True)
            (root / name).symlink_to(link)
        manifest = Path(directory) / 'manifest.json'
        manifest.write_text(json.dumps(record))
        return hashlib.sha256(manifest.read_bytes()).hexdigest()

    def test_exact_inventory(self):
        files, symlinks = expected_entries('/lib/ld-musl-arm.so.1')
        self.assertEqual(len(files), 2 + len(PROGRAMS) + 1)
        self.assertIn(TEST_LIB + '/libdlprobe.so', files)
        self.assertEqual(symlinks, {'lib/ld-musl-arm.so.1': '../usr/lib/libc.so'})

    def test_admit_and_stage(self):
        with tempfile.TemporaryDirectory() as directory, tempfile.TemporaryDirectory() as target:
            pin = self.build(directory)
            manifest = admit(Path(directory), pin, 'x86_64')
            out = Path(target)
            stage(Path(directory), manifest, out)
            self.assertEqual(os.readlink(out / 'lib/ld-musl-x86_64.so.1'), '../usr/lib/libc.so')
            for name in manifest['files']:
                mode = stat.S_IMODE((out / name).stat().st_mode)
                self.assertEqual(mode, 0o755, name)
            self.assertEqual(stat.S_IMODE((out / 'usr/libexec').stat().st_mode), 0o755)

    def test_admission_refusals(self):
        with tempfile.TemporaryDirectory() as directory:
            pin = self.build(directory)
            with self.assertRaises(ValueError):
                admit(Path(directory), '0' * 64, 'x86_64')
            with self.assertRaises(ValueError):
                admit(Path(directory), pin, 'arm32')
            (Path(directory) / 'root' / TEST_LIB / 'libdlprobe.so').write_bytes(b'changed')
            with self.assertRaises(ValueError):
                admit(Path(directory), pin, 'x86_64')
        with tempfile.TemporaryDirectory() as directory:
            pin = self.build(directory)
            link = Path(directory) / 'root/lib/ld-musl-x86_64.so.1'
            link.unlink()
            link.symlink_to('/usr/lib/libc.so')
            with self.assertRaises(ValueError):
                admit(Path(directory), pin, 'x86_64')
        with tempfile.TemporaryDirectory() as directory:
            pin = self.build(directory)
            program = Path(directory) / 'root' / TEST_BIN / 'dyn-hello'
            data = bytearray(program.read_bytes())
            data[7] = 0
            program.write_bytes(bytes(data))
            manifest = json.loads((Path(directory) / 'manifest.json').read_text())
            manifest['files'][TEST_BIN + '/dyn-hello'] = hashlib.sha256(bytes(data)).hexdigest()
            (Path(directory) / 'manifest.json').write_text(json.dumps(manifest))
            pin = hashlib.sha256((Path(directory) / 'manifest.json').read_bytes()).hexdigest()
            with self.assertRaises(ValueError):
                admit(Path(directory), pin, 'x86_64')


if __name__ == '__main__':
    unittest.main()


class CxxProbeTests(unittest.TestCase):
    def test_inventory_adds_the_cxx_probe_only_when_built(self):
        plain, _ = expected_entries('/lib/ld-musl-x86_64.so.1')
        with_cxx, _ = expected_entries('/lib/ld-musl-x86_64.so.1', cxx=True)
        self.assertEqual(sorted(set(with_cxx) - set(plain)), [TEST_BIN + '/cxx-probe'])

    def test_exec_type_is_explicit(self):
        data = bytearray(elf('x86_64'))
        data[16:18] = (2).to_bytes(2, 'little')
        with self.assertRaises(ValueError):
            elf_check(bytes(data), 'x86_64', INTERPRETER, False)
        self.assertEqual(elf_check(bytes(data), 'x86_64', INTERPRETER, False, elf_type=2)['interpreter'], INTERPRETER)
