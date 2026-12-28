"""Static Linux image admission shared by PID 1 and pkg."""
import struct

ELF_PROFILES = {
    "i386": (1, 1, 3), "x86_64": (2, 1, 62),
    "aarch64": (2, 1, 183), "arm32": (1, 1, 40),
    "rv64": (2, 1, 243), "rv32": (1, 1, 243),
    "loongarch64": (2, 1, 258), "mips": (1, 2, 8),
    "mips64": (2, 2, 8), "ppc": (1, 2, 20),
}


def inspect_static_elf(payload: bytes, arch: str) -> dict:
    """Verify a static Linux executable independently of its build manifest."""
    if arch not in ELF_PROFILES:
        raise ValueError("unsupported static ELF architecture")
    elf_class, byte_order, machine = ELF_PROFILES[arch]
    header_size = 52 if elf_class == 1 else 64
    ph_size = 32 if elf_class == 1 else 56
    abi_version = 1 if arch in ("mips", "mips64") else 0
    if (len(payload) < header_size or payload[:7] != b"\x7fELF" +
            bytes((elf_class, byte_order, 1)) or payload[7:9] != bytes((3, abi_version))):
        raise ValueError("static ELF class, endian, version or Linux personality mismatch")
    endian = "<" if byte_order == 1 else ">"
    elf_type, actual_machine, version = struct.unpack_from(endian + "HHI", payload, 16)
    if elf_type != 2 or actual_machine != machine or version != 1:
        raise ValueError("static ELF type or machine mismatch")
    if elf_class == 1:
        entry, phoff = struct.unpack_from(endian + "II", payload, 24)
        ehsize, phentsize, phnum = struct.unpack_from(endian + "HHH", payload, 40)
    else:
        entry, phoff = struct.unpack_from(endian + "QQ", payload, 24)
        ehsize, phentsize, phnum = struct.unpack_from(endian + "HHH", payload, 52)
    if (ehsize != header_size or phentsize != ph_size or phnum == 0 or phnum > 128 or
            phoff < header_size or phoff + phentsize * phnum > len(payload)):
        raise ValueError("static ELF program header table is invalid")
    load_count = 0
    executable_entry = False
    for index in range(phnum):
        offset = phoff + index * phentsize
        if elf_class == 1:
            kind, file_offset, vaddr, _, file_size, mem_size, flags, alignment = struct.unpack_from(
                endian + "IIIIIIII", payload, offset)
        else:
            kind, flags, file_offset, vaddr, _, file_size, mem_size, alignment = struct.unpack_from(
                endian + "IIQQQQQQ", payload, offset)
        if kind in (2, 3):
            raise ValueError("static ELF must be static and have no interpreter")
        if kind != 1:
            continue
        load_count += 1
        if not flags & 4 or flags & 3 == 3:
            raise ValueError("static ELF load segment is unreadable or both writable and executable")
        if (file_size > mem_size or file_offset + file_size > len(payload) or
                mem_size > ((1 << (32 if elf_class == 1 else 64)) - 1) - vaddr or
                (alignment not in (0, 1) and
                 (alignment & (alignment - 1) or vaddr % alignment != file_offset % alignment))):
            raise ValueError("static ELF load segment is invalid")
        if flags & 1 and vaddr <= entry < vaddr + file_size:
            executable_entry = True
    if not load_count or not executable_entry:
        raise ValueError("static ELF lacks an executable entry in PT_LOAD")
    return {"class": 32 if elf_class == 1 else 64,
            "byte_order": "little" if byte_order == 1 else "big",
            "machine": machine, "type": "ET_EXEC", "interpreter": None, "executed": False}
