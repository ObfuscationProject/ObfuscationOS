#!/usr/bin/env python3
"""Validate or assemble an image from an exported ObfuscationKernel SDK."""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import shlex
import shutil
import struct
import subprocess
from functools import lru_cache
from pathlib import Path

MODULE_ABI = 108
ARCH_TRIPLES = {
    "i386": "i386-elf", "x86_64": "x86_64-elf", "aarch64": "aarch64-elf",
    "arm32": "arm-none-eabi", "rv64": "riscv64-elf", "rv32": "riscv32-elf",
    "loongarch64": "loongarch64-elf", "mips": "mips-elf", "mips64": "mips64-elf", "ppc": "powerpc-eabi",
}
# BIOS loader extents: the unversioned 4 MiB loader, and the versioned (OKB2)
# loaders of 8 MiB and, since kernel smp-scaling WP7b, 16 MiB. The payload
# is loaded at 1 MiB, so the largest extent ends below 17 MiB.
LEGACY_BIOS_PAYLOAD_CAPACITY = 256 * 32 * 512
EXTENDED_BIOS_PAYLOAD_CAPACITY = 512 * 32 * 512
LARGE_BIOS_PAYLOAD_CAPACITY = 1024 * 32 * 512
VERSIONED_BIOS_PAYLOAD_CAPACITIES = (EXTENDED_BIOS_PAYLOAD_CAPACITY, LARGE_BIOS_PAYLOAD_CAPACITY)
COMMON_PROFILE = "serialized-common-eight-family-directory-create-ordered-free-init-zero-refill-optional-revoke-legacy-v4"
NATIVE_TERMINATION_PROFILE = "bootcpu-positive-pid-probe-term-kill-deferred-v1"


BOOT_ARCHIVE_DIRECTORY_PROFILE = "root-owned-ram-exact-sticky-sgid-v1"
NATIVE_CONSOLE_INPUT_PROFILE = "pid1-issued-epoch-fork-exec-leader-revoke-ntty-compat-default-v2"
NATIVE_CONSOLE_INPUT_PROFILE_HEADER = "ok/sched/console_input_profile.hpp"
NATIVE_CONSOLE_INPUT_HEADERS = (
    NATIVE_CONSOLE_INPUT_PROFILE_HEADER, "ok/sched/console_input.hpp",
    "ok/sched/scheduler.hpp", "ok/uapi/syscall.h", "ok/core/types.hpp",
)
NATIVE_CONSOLE_INPUT_DEFINES = {
    "OK_NATIVE_CONSOLE_LEASE_VERSION": "1", "OK_CONSOLE_EPOCH_MAX": "0x3fffffffU",
    "OK_SYS_CONSOLE_CLAIM": "1028ULL", "OK_SYS_CONSOLE_REVOKE": "1029ULL",
    "OK_SYS_CONSOLE_FLUSH": "1030ULL",
}

NATIVE_PERSISTENT_SYNC_PROFILE = "retained-linked-mounted-ordered-journal-device-flush-v1"
NATIVE_PERSISTENT_SYNC_PROFILE_HEADER = "ok/fs/persistent_sync_profile.hpp"
NATIVE_PERSISTENT_SYNC_HEADERS = (
    NATIVE_PERSISTENT_SYNC_PROFILE_HEADER, "ok/fs/vfs.hpp", "ok/fs/ext4/mount.hpp",
    "ok/posix/posix.hpp", "ok/uapi/syscall.h", "ok/core/types.hpp",
)
NATIVE_PERSISTENT_SYNC_DEFINES = {
    "OK_NATIVE_PERSISTENT_SYNC_VERSION": "1", "OK_SYS_SYNC_PERSISTENT": "1031ULL",
}

NATIVE_MOUNT_INFO_PROFILE = "global-nine-slot-read-only-derived-generation-v1"
NATIVE_MOUNT_INFO_PROFILE_HEADER = "ok/fs/mount_snapshot_profile.hpp"
NATIVE_MOUNT_INFO_HEADERS = (NATIVE_MOUNT_INFO_PROFILE_HEADER, "ok/fs/mount_snapshot.hpp",
                             "ok/user/native_mount_info.hpp", "ok/fs/vfs.hpp", "ok/uapi/syscall.h")
NATIVE_MOUNT_INFO_DEFINES = {
    "OK_NATIVE_MOUNT_INFO_VERSION": "1", "OK_SYS_MOUNT_INFO": "1034ULL",
    "OK_MOUNT_INFO_CAPACITY": "9U", "OK_MOUNT_INFO_PATH_CAPACITY": "256U",
    "OK_MOUNT_STATE_UNUSED": "0U", "OK_MOUNT_STATE_UNDERLYING_RAM": "1U",
    "OK_MOUNT_STATE_BORROWED": "2U", "OK_MOUNT_STATE_OWNED_PROVIDER": "3U",
    "OK_MOUNT_STATE_OWNED_RAM": "4U", "OK_MOUNT_STATE_DETACHED": "5U",
}


def validate_native_mount_info_profile(headers: Path) -> None:
    """Admit the exact bounded, pointer-free, observational native inventory."""
    for name in NATIVE_MOUNT_INFO_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK mount inventory header missing: " + name)
    source = (headers / NATIVE_MOUNT_INFO_PROFILE_HEADER).read_text()
    if not source.isascii() or any(token in source for token in ('\\', '??', '%:')):
        raise ValueError("kernel SDK mount inventory profile syntax mismatch")
    lines = [" ".join(line.split()) for line in source.split("\n") if line.strip()]
    expected = ["#pragma once", '#include "ok/core/types.hpp"', "#include <string_view>",
                "namespace ok::fs", "{",
                'inline constexpr std::string_view native_mount_snapshot_profile = "global-nine-slot-read-only-derived-generation-v1";',
                "inline constexpr u32 native_mount_snapshot_version = 1;",
                "inline constexpr u32 native_mount_snapshot_slots = 9;",
                "inline constexpr u32 native_mount_snapshot_path_bytes = 256;",
                "inline constexpr u32 native_mount_snapshot_wire_bytes = 288;", "} // namespace ok::fs"]
    if lines != expected:
        raise ValueError("kernel SDK mount inventory profile mismatch")
    validate_native_credentials_profile(headers)
    validate_uapi_version(headers / "ok/uapi/syscall.h")
    source = (headers / "ok/uapi/syscall.h").read_text()
    if not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source):
        raise ValueError("kernel SDK mount inventory UAPI syntax mismatch")
    source = re.sub(r"/\*.*?\*/|//[^\n]*", lambda match: re.sub(r"[^\n]", " ", match[0]),
                    source, flags=re.DOTALL)
    directives = [" ".join(line.split()) for line in source.split("\n") if line.lstrip().startswith("#")]
    for line in directives:
        if line.startswith("#define ") and not re.match(r"#define OK_[A-Z0-9_]+(?:\s|\(|$)", line):
            raise ValueError("kernel SDK mount inventory UAPI local macro mismatch")
    for name, value in NATIVE_MOUNT_INFO_DEFINES.items():
        definitions = [line for line in directives if re.match(r"#define " + name + r"(?:\s|\(|$)", line)]
        if definitions != ["#define " + name + " " + value]:
            raise ValueError("kernel SDK mount inventory UAPI mismatch: " + name)
    code = re.sub(r"^[ \t]*#.*$", "", source, flags=re.MULTILINE)
    records = re.findall(r"\bstruct\s+ok_mount_info\s*\{([^{}]*)\}\s*;", code)
    fields = ("uint32_t version; uint32_t size; uint32_t generation; uint32_t slot; "
              "uint32_t capacity; uint32_t state; uint32_t parent_id; uint32_t path_length; char path[OK_MOUNT_INFO_PATH_CAPACITY];")
    normalize = lambda value: re.findall(r"[A-Za-z_][A-Za-z_0-9]*|[0-9]+|[^\s]", value)
    if (len(records) != 1 or normalize(records[0]) != normalize(fields) or
            len(re.findall(r"\bok_mount_info\b", code)) != 1):
        raise ValueError("kernel SDK mount inventory wire layout mismatch")


NATIVE_SESSIONS_PROFILE = "bootcpu-serialized-process-group-session-console-pty-jobctl-lifecycle-v4"
NATIVE_SESSIONS_PROFILE_HEADER = "ok/user/native_sessions_profile.hpp"
NATIVE_SESSIONS_HEADERS = (
    NATIVE_SESSIONS_PROFILE_HEADER, "ok/sched/resources.hpp", "ok/sched/scheduler.hpp",
    "ok/posix/posix.hpp", "ok/syscall/syscall.hpp", "ok/uapi/syscall.h",
    "ok/core/module.hpp", "ok/core/types.hpp", "ok/user/linux_bootstrap.hpp",
    "ok/abi/linux_profile_data.hpp",
)
NATIVE_SESSIONS_DEFINES = {
    "OK_NATIVE_SESSIONS_VERSION": "4", "OK_SYS_SETPGID": "109ULL",
    "OK_SYS_GETPGRP": "111ULL", "OK_SYS_SETSID": "112ULL",
    "OK_SYS_GETPGID": "121ULL", "OK_SYS_GETSID": "124ULL", "OK_ESRCH": "3",
}


TASK_TABLE_HEADER = "ok/sched/task_table.hpp"
RESOURCES_HEADER = "ok/sched/resources.hpp"
FILE_LIMITS_HEADER = "ok/sched/file_limits.hpp"


def scheduler_limit(source: str, name: str) -> int:
    """Parse one freestanding limit from a verified scheduler header."""
    source = shared_file_contract_code(source, preserve_strings=False, allow_directives=True)
    if name == "max_process_fds":
        # The split file limits header also offers a hosted test override.
        source = re.sub(r"^#if defined\(OK_HOSTED_MAX_PROCESS_FDS\) && __STDC_HOSTED__ && "
                        r"!defined\(OK_KERNEL_FREESTANDING\)\n"
                        r"inline constexpr usize max_process_fds = OK_HOSTED_MAX_PROCESS_FDS;\n#else\n"
                        r"(inline constexpr usize max_process_fds = [1-9][0-9]*;\n)#endif$",
                        r"\1", source, flags=re.MULTILINE)
    matches = list(re.finditer(rf"^inline constexpr usize {name} = ([1-9][0-9]*);$", source, re.MULTILINE))
    assignments = re.findall(rf"\b{name}\s*=(?!=)", source)
    if len(assignments) != 1 or len(matches) != 1 or int(matches[0][1]) >= 2**31:
        raise ValueError("kernel SDK invalid scheduler limit: " + name)
    # Comments, raw strings and conditional branches cannot supply a limit.
    prefix = shared_file_contract_code(source[:matches[0].end()], preserve_strings=False)
    if not prefix.endswith(matches[0][0]):
        raise ValueError("kernel SDK masked scheduler limit: " + name)
    return int(matches[0][1])


def scheduler_limits(headers: Path, files: dict) -> dict[str, int]:
    def verified(name: str) -> str:
        # Exports may be replaced between admission and consumer setup.
        data = (headers / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != files.get("include/" + name):
            raise ValueError("kernel SDK scheduler header checksum mismatch: " + name)
        return data.decode("utf-8")

    resources = verified(RESOURCES_HEADER)
    source = shared_file_contract_code(resources, allow_directives=True)
    includes = list(re.finditer(r'^[ \t\v\f]*(?:#|%:)[ \t\v\f]*include[ \t\v\f]*["<]ok/sched/file_limits\.hpp[">].*$',
                                source, re.MULTILINE))
    code = shared_file_contract_code(source, preserve_strings=False, allow_directives=True)
    selected = resources
    if includes:
        # Only the canonical unconditional include may switch the source of the limit.
        if len(includes) != 1 or includes[0][0].strip() != f'#include "{FILE_LIMITS_HEADER}"':
            raise ValueError("kernel SDK ambiguous file limits include")
        shared_file_contract_code(source[:includes[0].start()])
        if "include/" + FILE_LIMITS_HEADER not in files:
            raise ValueError("kernel SDK missing hashed file limits header")
        if re.search(r"\bmax_process_fds\s*=(?!=)", code):
            raise ValueError("kernel SDK conflicting descriptor limits")
        selected = verified(FILE_LIMITS_HEADER)
    processes = scheduler_limit(verified(TASK_TABLE_HEADER), "max_processes")
    descriptors = scheduler_limit(selected, "max_process_fds")
    if descriptors < 32:
        raise ValueError("kernel SDK lacks the native readiness descriptor range")
    # Only resources.hpp declares the child limit in this SDK layout.
    if len(re.findall(r"\bmax_process_children\b", code)) != 1:
        raise ValueError("kernel SDK requires one hashed child limit in resources.hpp")
    if scheduler_limit(resources, "max_process_children") < processes - 1:
        raise ValueError("kernel SDK child table cannot hold adopted processes")
    # A fixed bitmap can constrain the table independently of its declaration.
    scheduler = shared_file_contract_code(verified("ok/sched/scheduler.hpp"),
                                          preserve_strings=False, allow_directives=True)
    for layout, name, value in ((code, "max_process_fds", descriptors), (scheduler, "max_processes", processes)):
        for limit in re.findall(rf"\bstatic_assert\s*\(\s*{name}\s*==\s*([0-9]+)\b", layout):
            if int(limit) != value:
                raise ValueError("kernel SDK scheduler layout mismatch: " + name)
    return {"OK_SDK_MAX_PROCESSES": processes, "OK_SDK_MAX_PROCESS_FDS": descriptors}


def validate_native_sessions_profile(headers: Path, processes: int) -> None:
    """Admit bounded process membership with a derived console or PTY controlling terminal."""
    for name in NATIVE_SESSIONS_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK native sessions header missing: " + name)
    source = (headers / NATIVE_SESSIONS_PROFILE_HEADER).read_text()
    if (not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source) or
            any(token in source for token in ('\\', '??', '%:'))):
        raise ValueError("kernel SDK native sessions profile requires canonical ASCII lines")
    lines = [" ".join(line.split()) for line in source.split("\n") if line.strip()]
    expected = [
        '#pragma once',
        '#include "ok/core/types.hpp"',
        '#include <string_view>',
        'namespace ok::user',
        '{',
        'inline constexpr std::string_view native_sessions_profile = "bootcpu-serialized-process-group-session-console-pty-jobctl-lifecycle-v4";',
        'inline constexpr u32 native_sessions_version = 4;',
        f'inline constexpr u32 native_sessions_module_abi = {MODULE_ABI};',
        'inline constexpr u32 native_sessions_pid_bits = 32;',
        f'inline constexpr u32 native_sessions_process_capacity = {processes};',
        'inline constexpr u32 native_sessions_fork_inherits = 1;',
        'inline constexpr u32 native_sessions_exec_preserves = 1;',
        'inline constexpr u32 native_sessions_reparent_preserves = 1;',
        'inline constexpr u32 native_sessions_controlling_tty = 1;',
        'inline constexpr u32 native_sessions_ctty_derived = 1;',
        'inline constexpr u32 native_sessions_orphaned_group_hup = 1;',
        'inline constexpr u32 native_sessions_pty = 1;',
        'inline constexpr u32 native_sessions_job_control = 1;',
        '} // namespace ok::user',
    ]
    if lines != expected:
        raise ValueError("kernel SDK native sessions profile mismatch")
    validate_module_abi(headers / "ok/core/module.hpp")
    validate_uapi_version(headers / "ok/uapi/syscall.h")
    validate_native_credentials_profile(headers)
    _check_native_sessions_uapi((headers / "ok/uapi/syscall.h").read_text())


# Profiles share syscall.h. Cache only parsing, keyed by the complete text.
@lru_cache(maxsize=16)
def _check_native_sessions_uapi(source: str) -> None:
    source = re.sub(r"/\*.*?\*/|//[^\n]*", lambda match: re.sub(r"[^\n]", " ", match[0]),
                    source, flags=re.DOTALL)
    directives = [" ".join(line.split()) for line in source.split("\n") if line.lstrip().startswith("#")]
    for name, value in NATIVE_SESSIONS_DEFINES.items():
        definitions = [line for line in directives if re.match(r"#define " + re.escape(name) + r"(?:\s|\(|$)", line)]
        if definitions != ["#define " + name + " " + value]:
            raise ValueError("kernel SDK native sessions UAPI mismatch: " + name)


NATIVE_GROUP_SIGNAL_PROFILE = 'bootcpu-signed32-current-negative-pgid-probe-all-signals-stop-continue-orphan-hupcont-same-session-cont-partial-v3'
NATIVE_GROUP_SIGNAL_PROFILE_HEADER = "ok/user/native_group_signal_profile.hpp"
NATIVE_GROUP_SIGNAL_HEADERS = (
    NATIVE_GROUP_SIGNAL_PROFILE_HEADER, "ok/user/native_signal_target.hpp",
    "ok/user/native_process_group_signal.hpp",
    "ok/sched/resources.hpp", "ok/sched/scheduler.hpp", "ok/uapi/signal.h",
    "ok/uapi/syscall.h", "ok/core/module.hpp", "ok/core/types.hpp",
)


def validate_native_group_signal_profile(headers: Path, processes: int) -> None:
    """Admit serialized group signals with stop/continue and orphaned-group hangups."""
    for name in NATIVE_GROUP_SIGNAL_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK native group signal header missing: " + name)
    source = (headers / NATIVE_GROUP_SIGNAL_PROFILE_HEADER).read_text()
    if (not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source) or
            any(token in source for token in (chr(92), "??", "%:"))):
        raise ValueError("kernel SDK native group signal profile requires canonical ASCII lines")
    lines = [" ".join(line.split()) for line in source.split("\n") if line.strip()]
    expected = [
        '#pragma once',
        '#include "ok/core/types.hpp"',
        '#include <string_view>',
        'namespace ok::user',
        '{',
        'inline constexpr std::string_view native_group_signal_profile = "bootcpu-signed32-current-negative-pgid-probe-all-signals-stop-continue-orphan-hupcont-same-session-cont-partial-v3";',
        'inline constexpr u32 native_group_signal_version = 3;',
        f'inline constexpr u32 native_group_signal_module_abi = {MODULE_ABI};',
        'inline constexpr u32 native_group_signal_pid_bits = 32;',
        f'inline constexpr u32 native_group_signal_process_capacity = {processes};',
        'inline constexpr u32 native_group_signal_current_group = 1;',
        'inline constexpr u32 native_group_signal_negative_group = 1;',
        'inline constexpr u32 native_group_signal_probe = 1;',
        'inline constexpr u32 native_group_signal_term = 15;',
        'inline constexpr u32 native_group_signal_kill = 9;',
        'inline constexpr u32 native_group_signal_deferred_fatal = 1;',
        'inline constexpr u32 native_group_signal_partial_success = 1;',
        'inline constexpr u32 native_group_signal_default_actions = 1;',
        'inline constexpr u32 native_group_signal_same_session_continue = 1;',
        'inline constexpr u32 native_group_signal_orphan_hangup = 1;',
        'inline constexpr u32 native_group_signal_broadcast = 0;',
        'inline constexpr u32 native_group_signal_stop_continue = 1;',
        'inline constexpr u32 native_group_signal_controlling_tty = 1;',
        'inline constexpr u32 native_group_signal_job_control = 1;',
        'inline constexpr u32 native_group_signal_smp = 0;',
        '} // namespace ok::user',
    ]
    if lines != expected:
        raise ValueError("kernel SDK native group signal profile mismatch")
    validate_native_sessions_profile(headers, processes)
    validate_native_termination_profile(headers)


NATIVE_CONSOLE_CONTROL_PROFILE = "bootcpu-lease-epoch-explicit-console-pty-session-foreground-sigttin-sigttou-pid32-ioctl-v2"
NATIVE_CONSOLE_CONTROL_PROFILE_HEADER = "ok/user/native_console_control_profile.hpp"
# Each implementation boundary used by this capability is explicitly hashed.
# The OS still links the exported library and never compiles kernel sources.
NATIVE_CONSOLE_CONTROL_HEADERS = (
    NATIVE_CONSOLE_CONTROL_PROFILE_HEADER, "ok/sched/console_control.hpp",
    "ok/sched/console_input.hpp", "ok/sched/console_input_profile.hpp",
    "ok/sched/resources.hpp", "ok/sched/scheduler.hpp", "ok/posix/posix.hpp",
    "ok/syscall/syscall.hpp", "ok/syscall/linux.hpp", "ok/user/console_control_dispatch.hpp",
    "ok/user/linux_bootstrap.hpp", "ok/abi/linux_console_ioctl.hpp",
    "ok/abi/linux_user.hpp", "ok/abi/linux_profile_data.hpp",
    "ok/user/native_sessions_profile.hpp", "ok/user/native_group_signal_profile.hpp",
    "ok/sched/terminal.hpp", "ok/abi/linux_termios.hpp",
    "ok/uapi/syscall.h", "ok/core/module.hpp", "ok/core/types.hpp",
)
NATIVE_CONSOLE_CONTROL_DEFINES = {
    "OK_NATIVE_CONSOLE_CONTROL_VERSION": "2", "OK_SYS_IOCTL": "16ULL",
    "OK_TIOCSCTTY": "0x540eU", "OK_TIOCGSID": "0x5429U",
    "OK_TIOCGPGRP": "0x540fU", "OK_TIOCSPGRP": "0x5410U",
    "OK_EBADF": "9", "OK_EACCES": "13", "OK_EFAULT": "14", "OK_EIO": "5",
    "OK_EPERM": "1", "OK_ESRCH": "3", "OK_ENOTTY": "25", "OK_EOPNOTSUPP": "95",
}


def validate_native_console_control_profile(headers: Path, processes: int) -> None:
    """Admit console and PTY foreground control with SIGTTIN/SIGTTOU job control."""
    for name in NATIVE_CONSOLE_CONTROL_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK native console control header missing: " + name)
    source = (headers / NATIVE_CONSOLE_CONTROL_PROFILE_HEADER).read_text()
    if (not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source) or
            any(token in source for token in (chr(92), "??", "%:"))):
        raise ValueError("kernel SDK native console control profile requires canonical ASCII lines")
    lines = [" ".join(line.split()) for line in source.split("\n") if line.strip()]
    expected = [
        '#pragma once',
        '#include "ok/core/types.hpp"',
        '#include <string_view>',
        'namespace ok::user',
        '{',
        'inline constexpr std::string_view native_console_control_profile = "bootcpu-lease-epoch-explicit-console-pty-session-foreground-sigttin-sigttou-pid32-ioctl-v2";',
        'inline constexpr u32 native_console_control_version = 2;',
        f'inline constexpr u32 native_console_control_module_abi = {MODULE_ABI};',
        'inline constexpr u32 native_console_control_serialized_boot_cpu = 1;',
        'inline constexpr u32 native_console_control_lease_epoch = 1;',
        'inline constexpr u32 native_console_control_explicit_acquire = 1;',
        'inline constexpr u32 native_console_control_original_lease_session_leader = 1;',
        'inline constexpr u32 native_console_control_foreground_read = 1;',
        'inline constexpr u32 native_console_control_background_eio = 0;',
        'inline constexpr u32 native_console_control_background_sigttin = 1;',
        'inline constexpr u32 native_console_control_background_sigttou = 1;',
        'inline constexpr u32 native_console_control_same_session_background_control = 1;',
        'inline constexpr u32 native_console_control_zombie_group_until_reap = 1;',
        'inline constexpr u32 native_console_control_pid_bytes = 4;',
        'inline constexpr u32 native_console_control_native_uniform_requests = 1;',
        'inline constexpr u32 native_console_control_linux_generated_requests = 1;',
        'inline constexpr u32 native_console_control_auto_open_acquire = 1;',
        'inline constexpr u32 native_console_control_console_auto_open_acquire = 0;',
        'inline constexpr u32 native_console_control_dev_tty = 1;',
        'inline constexpr u32 native_console_control_noctty_open = 1;',
        'inline constexpr u32 native_console_control_force_steal = 0;',
        'inline constexpr u32 native_console_control_empty_foreground_replaced = 0;',
        'inline constexpr u32 native_console_control_pty = 1;',
        'inline constexpr u32 native_console_control_termios = 1;',
        'inline constexpr u32 native_console_control_stop_continue = 1;',
        'inline constexpr u32 native_console_control_job_control = 1;',
        'inline constexpr u32 native_console_control_smp = 0;',
        '} // namespace ok::user',
    ]
    if lines != expected:
        raise ValueError("kernel SDK native console control profile mismatch")
    validate_native_sessions_profile(headers, processes)
    validate_native_group_signal_profile(headers, processes)
    validate_native_console_input_profile(headers)
    _check_native_console_control_uapi((headers / "ok/uapi/syscall.h").read_text())


@lru_cache(maxsize=16)
def _check_native_console_control_uapi(source: str) -> None:
    source = re.sub(r"/\*.*?\*/|//[^\n]*", lambda match: re.sub(r"[^\n]", " ", match[0]),
                    source, flags=re.DOTALL)
    directives = [" ".join(line.split()) for line in source.split("\n") if line.lstrip().startswith("#")]
    for name, value in NATIVE_CONSOLE_CONTROL_DEFINES.items():
        definitions = [line for line in directives if re.match(r"#define " + re.escape(name) + r"(?:\s|\(|$)", line)]
        if definitions != ["#define " + name + " " + value]:
            raise ValueError("kernel SDK native console control UAPI mismatch: " + name)


NATIVE_PTY_PROFILE = "bootcpu-native-pair-devpts-counted-endpoints-ntty-hangup-v2"
NATIVE_PTY_PROFILE_HEADER = "ok/user/native_pty_profile.hpp"
# Hash each owner, reservation and publication boundary; these are admission
# dependencies, not evidence that a target executed the transport.
NATIVE_PTY_HEADERS = (
    NATIVE_PTY_PROFILE_HEADER, "ok/sched/raw_pty_transport.hpp",
    "ok/sched/pty_pair.hpp", "ok/sched/resources.hpp", "ok/sched/scheduler.hpp",
    "ok/sched/descriptor_reservation.hpp", "ok/user/native_pty_pair_dispatch.hpp",
    "ok/sched/terminal.hpp", "ok/tty/termios.hpp", "ok/tty/n_tty.hpp", "ok/fs/terminal_node.hpp",
    "ok/syscall/syscall.hpp", "ok/uapi/syscall.h", "ok/core/module.hpp", "ok/core/types.hpp",
)
NATIVE_PTY_DEFINES = {
    "OK_SYS_PTY_PAIR": "1035ULL", "OK_NATIVE_PTY_PAIR_VERSION": "1U",
    "OK_NATIVE_PTY_NONBLOCK": "0x0800U", "OK_NATIVE_PTY_CLOEXEC": "0x080000U",
}


def validate_native_pty_profile(headers: Path) -> None:
    """Admit the eight shared PTY pairs: raw native pairs and /dev/ptmx terminals."""
    for name in NATIVE_PTY_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK native PTY header missing: " + name)
    source = (headers / NATIVE_PTY_PROFILE_HEADER).read_text()
    if (not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source) or
            any(token in source for token in (chr(92), "??", "%:"))):
        raise ValueError("kernel SDK native PTY profile requires canonical ASCII lines")
    lines = [" ".join(line.split()) for line in source.split("\n") if line.strip()]
    expected = [
        '#pragma once',
        '#include "ok/core/types.hpp"',
        '#include <string_view>',
        'namespace ok::user',
        '{',
        'inline constexpr std::string_view native_pty_profile = "bootcpu-native-pair-devpts-counted-endpoints-ntty-hangup-v2";',
        'inline constexpr u32 native_pty_version = 2;',
        f'inline constexpr u32 native_pty_module_abi = {MODULE_ABI};',
        'inline constexpr u32 native_pty_pair_capacity = 8;',
        'inline constexpr u32 native_pty_queue_capacity = 4096;',
        'inline constexpr u32 native_pty_canonical_capacity = 4096;',
        'inline constexpr u32 native_pty_echo_capacity = 512;',
        'inline constexpr u32 native_pty_generation_bits = 64;',
        'inline constexpr u32 native_pty_descriptor_bytes = 4;',
        'inline constexpr u32 native_pty_pair_output_bytes = 8;',
        'inline constexpr u32 native_pty_serialized_boot_cpu = 1;',
        'inline constexpr u32 native_pty_raw = 1;',
        'inline constexpr u32 native_pty_retained_ofd_waits = 1;',
        'inline constexpr u32 native_pty_unconditional_hangup = 1;',
        'inline constexpr u32 native_pty_slave_master_closed_poll_error = 1;',
        'inline constexpr u32 native_pty_master_slave_closed_poll_error = 0;',
        'inline constexpr u32 native_pty_open_counts = 1;',
        'inline constexpr u32 native_pty_dormant_slave_read_block = 1;',
        'inline constexpr u32 native_pty_master_slave_closed_eio = 1;',
        'inline constexpr u32 native_pty_ptmx_hangup_discard = 1;',
        'inline constexpr u32 native_pty_raw_hangup_drain = 1;',
        'inline constexpr u32 native_pty_scm_rights = 0;',
        'inline constexpr u32 native_pty_linux_creation = 1;',
        'inline constexpr u32 native_pty_slave_reopen = 1;',
        'inline constexpr u32 native_pty_termios = 1;',
        'inline constexpr u32 native_pty_controlling_terminal = 1;',
        'inline constexpr u32 native_pty_terminal_signals = 1;',
        'inline constexpr u32 native_pty_job_control = 1;',
        'inline constexpr u32 native_pty_devpts = 1;',
        'inline constexpr u32 native_pty_smp = 0;',
        '} // namespace ok::user',
    ]
    if lines != expected:
        raise ValueError("kernel SDK native PTY profile mismatch")
    validate_module_abi(headers / "ok/core/module.hpp")
    validate_uapi_version(headers / "ok/uapi/syscall.h")
    _check_native_pty_uapi((headers / "ok/uapi/syscall.h").read_text())


@lru_cache(maxsize=16)
def _check_native_pty_uapi(source: str) -> None:
    if not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source):
        raise ValueError("kernel SDK native PTY UAPI requires canonical ASCII lines")
    source = re.sub(r"/\*.*?\*/|//[^\n]*", lambda match: re.sub(r"[^\n]", " ", match[0]),
                    source, flags=re.DOTALL)
    directives = [" ".join(line.split()) for line in source.split("\n") if line.lstrip().startswith("#")]
    conditions = [line for line in directives if re.match(r"#\s*(?:if|ifdef|ifndef|elif|else|endif)\b", line)]
    if conditions != ["#ifndef OK_UAPI_SYSCALL_H", "#endif"]:
        raise ValueError("kernel SDK native PTY UAPI must be unconditional within its include guard")
    if directives[:2] != ["#ifndef OK_UAPI_SYSCALL_H", "#define OK_UAPI_SYSCALL_H"] or directives[-1:] != ["#endif"]:
        raise ValueError("kernel SDK native PTY UAPI requires its canonical include guard")
    for name, value in NATIVE_PTY_DEFINES.items():
        definitions = [line for line in directives if re.match(r"#\s*define\s+" + re.escape(name) + r"(?:\s|\(|$)", line)]
        if definitions != ["#define " + name + " " + value] or any(
                re.match(r"#\s*undef\s+" + re.escape(name) + r"(?:\s|$)", line) for line in directives):
            raise ValueError("kernel SDK native PTY UAPI mismatch: " + name)


NATIVE_TTY_PROFILE = "bootcpu-ntty-template-console-pts8-devfs-ptmx-tty-console-v1"
NATIVE_TTY_PROFILE_HEADER = "ok/user/native_tty_profile.hpp"
# Terminal objects, the N_TTY template, the device nodes and the open path;
# hashed admission dependencies, not evidence that a target ran a terminal.
NATIVE_TTY_HEADERS = (
    NATIVE_TTY_PROFILE_HEADER, "ok/tty/termios.hpp", "ok/tty/n_tty.hpp",
    "ok/sched/terminal.hpp", "ok/sched/terminal_open.hpp", "ok/sched/raw_pty_transport.hpp",
    "ok/sched/scheduler.hpp", "ok/fs/terminal_node.hpp", "ok/fs/devfs.hpp",
    "ok/abi/linux_termios.hpp", "ok/abi/linux_profile_data.hpp",
    "ok/user/console_control_dispatch.hpp", "ok/uapi/termios.h", "ok/uapi/syscall.h",
    "ok/core/module.hpp", "ok/core/types.hpp",
)
NATIVE_TTY_DEFINES = {
    "OK_NATIVE_TTY_VERSION": "1", "OK_TCGETS": "0x5401U", "OK_TCSETS": "0x5402U",
    "OK_TCSETSW": "0x5403U", "OK_TCSETSF": "0x5404U", "OK_TCSBRK": "0x5409U",
    "OK_TCFLSH": "0x540bU", "OK_TIOCGWINSZ": "0x5413U", "OK_TIOCSWINSZ": "0x5414U",
    "OK_FIONREAD": "0x541bU", "OK_TIOCNOTTY": "0x5422U", "OK_TIOCGPTN": "0x80045430U",
    "OK_TIOCSPTLCK": "0x40045431U", "OK_PTS_MAJOR": "136U", "OK_PTS_CAPACITY": "8U",
    "OK_O_NOCTTY": "0x0100U", "OK_EINTR": "4", "OK_ENXIO": "6", "OK_ENOSPC": "28",
}
NATIVE_TERMIOS_DEFINES = {
    "OK_NCCS": "19", "OK_VINTR": "0", "OK_VQUIT": "1", "OK_VERASE": "2", "OK_VKILL": "3",
    "OK_VEOF": "4", "OK_VTIME": "5", "OK_VMIN": "6", "OK_VSWTC": "7", "OK_VSTART": "8",
    "OK_VSTOP": "9", "OK_VSUSP": "10", "OK_VEOL": "11", "OK_VREPRINT": "12",
    "OK_VDISCARD": "13", "OK_VWERASE": "14", "OK_VLNEXT": "15", "OK_VEOL2": "16",
    "OK_ICRNL": "0x00000100U", "OK_IXON": "0x00000400U", "OK_IUTF8": "0x00004000U",
    "OK_OPOST": "0x00000001U", "OK_ONLCR": "0x00000004U", "OK_CS8": "0x00000030U",
    "OK_CREAD": "0x00000080U", "OK_HUPCL": "0x00000400U", "OK_CLOCAL": "0x00000800U",
    "OK_B38400": "0x0000000fU", "OK_B115200": "0x00001002U", "OK_ISIG": "0x00000001U",
    "OK_ICANON": "0x00000002U", "OK_ECHO": "0x00000008U", "OK_ECHOE": "0x00000010U",
    "OK_ECHOK": "0x00000020U", "OK_ECHONL": "0x00000040U", "OK_NOFLSH": "0x00000080U",
    "OK_TOSTOP": "0x00000100U", "OK_ECHOCTL": "0x00000200U", "OK_ECHOKE": "0x00000800U",
    "OK_IEXTEN": "0x00008000U", "OK_TCIFLUSH": "0", "OK_TCOFLUSH": "1", "OK_TCIOFLUSH": "2",
}
NATIVE_TERMIOS_RECORDS = {
    "ok_termios": "{ uint32_t c_iflag; uint32_t c_oflag; uint32_t c_cflag; uint32_t c_lflag; "
                  "uint8_t c_line; uint8_t c_cc[OK_NCCS]; }",
    "ok_winsize": "{ uint16_t ws_row; uint16_t ws_col; uint16_t ws_xpixel; uint16_t ws_ypixel; }",
}


def uapi_contract_directives(path: Path, guard: str, conditions: list[str], label: str) -> tuple[str, list[str]]:
    """Return comment-free code and directives of a C UAPI with a fixed conditional shape."""
    source = path.read_text()
    if (not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source) or
            any(token in source for token in (chr(92), "??", "%:"))):
        raise ValueError(f"kernel SDK {label} UAPI requires canonical ASCII lines")
    code = re.sub(r"/\*.*?\*/|//[^\n]*", lambda match: re.sub(r"[^\n]", " ", match[0]),
                  source, flags=re.DOTALL)
    if "/*" in code or "*/" in code:
        raise ValueError(f"kernel SDK {label} UAPI has unsupported syntax")
    directives = [" ".join(line.split()) for line in code.split("\n") if line.lstrip().startswith("#")]
    found = [line for line in directives if re.match(r"#\s*(?:if|ifdef|ifndef|elif|else|endif)\b", line)]
    if (found != conditions or directives[:2] != ["#ifndef " + guard, "#define " + guard] or
            directives[-1:] != ["#endif"] or any(re.match(r"#\s*undef\b", line) for line in directives)):
        raise ValueError(f"kernel SDK {label} UAPI must be unconditional within its include guard")
    if "#ifdef __cplusplus" in conditions:
        # The language branches may hold only matching assertions; every pinned
        # definition and record must sit outside them, where C consumers see it.
        lines = [" ".join(line.split()) for line in code.split("\n")]
        start = lines.index("#ifdef __cplusplus")
        middle = lines.index("#else", start)
        end = lines.index("#endif", middle)
        cxx = [line for line in lines[start + 1:middle] if line]
        c = [line for line in lines[middle + 1:end] if line]
        if (not cxx or any(not re.fullmatch(r"static_assert\([^;{}]*\);", line) for line in cxx) or
                c != ["_S" + line[1:] for line in cxx]):
            raise ValueError(f"kernel SDK {label} UAPI language branches may hold only matching assertions")
        code = "\n".join("" if start <= index <= end else line
                         for index, line in enumerate(code.split("\n")))
        directives = [" ".join(line.split()) for line in code.split("\n") if line.lstrip().startswith("#")]
    return code, directives


def require_uapi_defines(directives: list[str], defines: dict[str, str], label: str) -> None:
    _check_defines(tuple(directives), tuple(defines.items()), label)


@lru_cache(maxsize=32)
def _check_defines(directives: tuple[str, ...], defines: tuple[tuple[str, str], ...], label: str) -> None:
    for name, value in defines:
        definitions = [line for line in directives if re.match(r"#\s*define\s+" + re.escape(name) + r"(?:\s|\(|$)", line)]
        if definitions != ["#define " + name + " " + value]:
            raise ValueError(f"kernel SDK {label} UAPI mismatch: " + name)


def require_uapi_records(code: str, records: dict[str, str], label: str) -> None:
    _check_records(code, tuple(records.items()), label)


@lru_cache(maxsize=32)
def _check_records(code: str, records: tuple[tuple[str, str], ...], label: str) -> None:
    flat = " ".join(code.split())
    for name, body in records:
        found = re.findall(r"\bstruct " + name + r"\s*(\{[^}]*\})\s*;", flat)
        if [" ".join(item.replace("{", "{ ").replace("}", " }").replace(";", "; ").split()) for item in found] != [body] or \
                len(re.findall(r"\bstruct " + name + r"\s*\{", flat)) != 1:
            raise ValueError(f"kernel SDK {label} UAPI record mismatch: " + name)


def validate_native_tty_profile(headers: Path, processes: int) -> None:
    """Admit the bounded N_TTY terminal set: the console and eight PTY slaves."""
    for name in NATIVE_TTY_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK native TTY header missing: " + name)
    source = (headers / NATIVE_TTY_PROFILE_HEADER).read_text()
    if (not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source) or
            any(token in source for token in (chr(92), "??", "%:"))):
        raise ValueError("kernel SDK native TTY profile requires canonical ASCII lines")
    lines = [" ".join(line.split()) for line in source.split("\n") if line.strip()]
    expected = [
        '#pragma once',
        '#include "ok/core/types.hpp"',
        '#include <string_view>',
        'namespace ok::user',
        '{',
        'inline constexpr std::string_view native_tty_profile = "bootcpu-ntty-template-console-pts8-devfs-ptmx-tty-console-v1";',
        'inline constexpr u32 native_tty_version = 1;',
        f'inline constexpr u32 native_tty_module_abi = {MODULE_ABI};',
        'inline constexpr u32 native_tty_serialized_boot_cpu = 1;',
        'inline constexpr u32 native_tty_terminal_capacity = 9;',
        'inline constexpr u32 native_tty_pts_capacity = 8;',
        'inline constexpr u32 native_tty_pts_major = 136;',
        'inline constexpr u32 native_tty_read_capacity = 4096;',
        'inline constexpr u32 native_tty_echo_capacity = 512;',
        'inline constexpr u32 native_tty_master_queue_capacity = 4096;',
        'inline constexpr u32 native_tty_signal_outbox_capacity = 8;',
        'inline constexpr u32 native_tty_console_write_limit = 65536;',
        'inline constexpr u32 native_tty_native_termios_bytes = 36;',
        'inline constexpr u32 native_tty_native_nccs = 19;',
        'inline constexpr u32 native_tty_winsize_bytes = 8;',
        'inline constexpr u32 native_tty_linux_codec_revision = 3;',
        'inline constexpr u32 native_tty_canonical = 1;',
        'inline constexpr u32 native_tty_echo = 1;',
        'inline constexpr u32 native_tty_isig = 1;',
        'inline constexpr u32 native_tty_opost = 1;',
        'inline constexpr u32 native_tty_iutf8 = 1;',
        'inline constexpr u32 native_tty_vmin_vtime = 1;',
        'inline constexpr u32 native_tty_pty_vtime = 1;',
        'inline constexpr u32 native_tty_pty_ixon = 1;',
        'inline constexpr u32 native_tty_console_compat_default = 1;',
        'inline constexpr u32 native_tty_console_vtime = 0;',
        'inline constexpr u32 native_tty_console_vhangup = 0;',
        'inline constexpr u32 native_tty_console_ixon = 0;',
        'inline constexpr u32 native_tty_parity = 0;',
        'inline constexpr u32 native_tty_ixany_ixoff = 0;',
        'inline constexpr u32 native_tty_imaxbel = 0;',
        'inline constexpr u32 native_tty_case_mapping = 0;',
        'inline constexpr u32 native_tty_vdiscard = 0;',
        'inline constexpr u32 native_tty_baud_reprogramming = 0;',
        'inline constexpr u32 native_tty_dev_tty = 1;',
        'inline constexpr u32 native_tty_dev_console = 1;',
        'inline constexpr u32 native_tty_dev_ptmx = 1;',
        'inline constexpr u32 native_tty_pts_mode = 0620;',
        'inline constexpr u32 native_tty_pts_owner_opener = 1;',
        'inline constexpr u32 native_tty_grantpt_noop = 1;',
        'inline constexpr u32 native_tty_locked_listed = 1;',
        'inline constexpr u32 native_tty_separate_devpts_mount = 0;',
        'inline constexpr u32 native_tty_stat_rdev_linux = 1;',
        'inline constexpr u32 native_tty_stat_rdev_native = 0;',
        'inline constexpr u32 native_tty_tiocgptpeer = 0;',
        'inline constexpr u32 native_tty_packet_mode = 0;',
        'inline constexpr u32 native_tty_tiocsti = 0;',
        'inline constexpr u32 native_tty_termios2 = 0;',
        'inline constexpr u32 native_tty_smp = 0;',
        '} // namespace ok::user',
    ]
    if lines != expected:
        raise ValueError("kernel SDK native TTY profile mismatch")
    validate_module_abi(headers / "ok/core/module.hpp")
    validate_uapi_version(headers / "ok/uapi/syscall.h")
    _, directives = uapi_contract_directives(headers / "ok/uapi/syscall.h", "OK_UAPI_SYSCALL_H",
                                             ["#ifndef OK_UAPI_SYSCALL_H", "#endif"], "native TTY")
    require_uapi_defines(directives, NATIVE_TTY_DEFINES, "native TTY")
    code, directives = uapi_contract_directives(
        headers / "ok/uapi/termios.h", "OK_UAPI_TERMIOS_H",
        ["#ifndef OK_UAPI_TERMIOS_H", "#ifdef __cplusplus", "#else", "#endif", "#endif"], "native termios")
    require_uapi_defines(directives, NATIVE_TERMIOS_DEFINES, "native termios")
    require_uapi_records(code, NATIVE_TERMIOS_RECORDS, "native termios")
    validate_native_pty_profile(headers)
    validate_native_console_control_profile(headers, processes)


NATIVE_JOB_CONTROL_PROFILE = "bootcpu-overlay-stop-cont-wuntraced-wcontinued-pgrp-wait-nocldstop-owed-kernel-v1"
NATIVE_JOB_CONTROL_PROFILE_HEADER = "ok/user/native_job_control_profile.hpp"
NATIVE_JOB_CONTROL_HEADERS = (
    NATIVE_JOB_CONTROL_PROFILE_HEADER, "ok/sched/job_control.hpp", "ok/sched/child_exit.hpp",
    "ok/sched/pending_signals.hpp", "ok/sched/process.hpp", "ok/sched/scheduler.hpp",
    "ok/user/job_control_signals.hpp", "ok/user/native_signal_action.hpp",
    "ok/uapi/job_control.h", "ok/uapi/signal.h", "ok/uapi/syscall.h",
    "ok/core/module.hpp", "ok/core/types.hpp",
)
NATIVE_JOB_CONTROL_DEFINES = {
    "OK_SIGHUP": "1", "OK_SIGINT": "2", "OK_SIGQUIT": "3", "OK_SIGCHLD": "17",
    "OK_SIGCONT": "18", "OK_SIGSTOP": "19", "OK_SIGTSTP": "20", "OK_SIGTTIN": "21",
    "OK_SIGTTOU": "22", "OK_SIGWINCH": "28", "OK_SIG_DFL": "0", "OK_SIG_IGN": "1",
    "OK_NATIVE_SIGNAL_ACTION_VERSION": "1", "OK_WNOHANG": "1", "OK_WUNTRACED": "2",
    "OK_WCONTINUED": "8",
}
NATIVE_JOB_CONTROL_RECORDS = {"ok_sigaction": "{ uint64_t handler; uint64_t flags; uint64_t mask; }"}


def validate_native_job_control_profile(headers: Path, processes: int) -> None:
    """Admit serialized stop/continue, stop and continue waits and SIG_DFL/SIG_IGN native dispositions."""
    for name in NATIVE_JOB_CONTROL_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK native job control header missing: " + name)
    source = (headers / NATIVE_JOB_CONTROL_PROFILE_HEADER).read_text()
    if (not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source) or
            any(token in source for token in (chr(92), "??", "%:"))):
        raise ValueError("kernel SDK native job control profile requires canonical ASCII lines")
    lines = [" ".join(line.split()) for line in source.split("\n") if line.strip()]
    expected = [
        '#pragma once',
        '#include "ok/core/types.hpp"',
        '#include <string_view>',
        'namespace ok::user',
        '{',
        'inline constexpr std::string_view native_job_control_profile = "bootcpu-overlay-stop-cont-wuntraced-wcontinued-pgrp-wait-nocldstop-owed-kernel-v1";',
        'inline constexpr u32 native_job_control_version = 1;',
        f'inline constexpr u32 native_job_control_module_abi = {MODULE_ABI};',
        'inline constexpr u32 native_job_control_serialized_boot_cpu = 1;',
        f'inline constexpr u32 native_job_control_process_capacity = {processes};',
        'inline constexpr u32 native_job_control_signal_max = 64;',
        f'inline constexpr u32 native_job_control_owed_kernel_records = {processes};',
        'inline constexpr u32 native_job_control_sigaction_bytes = 24;',
        'inline constexpr u32 native_job_control_cld_stopped = 5;',
        'inline constexpr u32 native_job_control_cld_continued = 6;',
        'inline constexpr u32 native_job_control_stop_overlay = 1;',
        'inline constexpr u32 native_job_control_wait_untraced = 1;',
        'inline constexpr u32 native_job_control_wait_continued = 1;',
        'inline constexpr u32 native_job_control_group_wait = 1;',
        'inline constexpr u32 native_job_control_waitid_pgid = 1;',
        'inline constexpr u32 native_job_control_nowait = 1;',
        'inline constexpr u32 native_job_control_waitid_profiles = 10;',
        'inline constexpr u32 native_job_control_nocldstop = 1;',
        'inline constexpr u32 native_job_control_orphaned_stop_discard = 1;',
        'inline constexpr u32 native_job_control_orphan_hangup = 1;',
        'inline constexpr u32 native_job_control_same_session_continue = 1;',
        'inline constexpr u32 native_job_control_native_dfl_ign = 1;',
        'inline constexpr u32 native_job_control_init_protection = 1;',
        'inline constexpr u32 native_job_control_owed_kernel_signals = 1;',
        'inline constexpr u32 native_job_control_native_handlers = 0;',
        'inline constexpr u32 native_job_control_native_masks = 0;',
        'inline constexpr u32 native_job_control_native_child_sigchld = 0;',
        'inline constexpr u32 native_job_control_broadcast = 0;',
        'inline constexpr u32 native_job_control_ptrace = 0;',
        'inline constexpr u32 native_job_control_core_dump = 0;',
        'inline constexpr u32 native_job_control_smp = 0;',
        '} // namespace ok::user',
    ]
    if lines != expected:
        raise ValueError("kernel SDK native job control profile mismatch")
    validate_module_abi(headers / "ok/core/module.hpp")
    validate_uapi_version(headers / "ok/uapi/syscall.h")
    _, directives = uapi_contract_directives(headers / "ok/uapi/syscall.h", "OK_UAPI_SYSCALL_H",
                                             ["#ifndef OK_UAPI_SYSCALL_H", "#endif"], "native job control")
    require_uapi_defines(directives, {"OK_NATIVE_JOB_CONTROL_VERSION": "1"}, "native job control")
    code, directives = uapi_contract_directives(headers / "ok/uapi/job_control.h", "OK_UAPI_JOB_CONTROL_H",
                                                ["#ifndef OK_UAPI_JOB_CONTROL_H", "#endif"], "native job control")
    require_uapi_defines(directives, NATIVE_JOB_CONTROL_DEFINES, "native job control")
    require_uapi_records(code, NATIVE_JOB_CONTROL_RECORDS, "native job control")
    validate_native_termination_profile(headers)
    validate_native_group_signal_profile(headers, processes)


NATIVE_METADATA_PROFILE = "checked-mode-root-owner-u32-v1"
NATIVE_METADATA_PROFILE_HEADER = "ok/user/native_metadata_profile.hpp"
NATIVE_METADATA_HEADERS = (NATIVE_METADATA_PROFILE_HEADER, "ok/user/native_metadata.hpp",
                           "ok/fs/mode_change.hpp", "ok/fs/vfs.hpp", "ok/posix/posix.hpp",
                           "ok/syscall/linux.hpp", "ok/syscall/syscall.hpp", "ok/uapi/syscall.h",
                           "ok/core/types.hpp", "ok/core/module.hpp")
NATIVE_METADATA_DEFINES = {
    "OK_NATIVE_METADATA_VERSION": "1", "OK_SYS_CHMOD": "90ULL", "OK_SYS_FCHMOD": "91ULL",
    "OK_SYS_CHOWN": "92ULL", "OK_SYS_FCHOWN": "93ULL", "OK_SYS_FCHOWNAT": "260ULL",
    "OK_SYS_FCHMODAT": "268ULL", "OK_AT_EMPTY_PATH": "0x1000U", "OK_AT_SYMLINK_NOFOLLOW": "0x0100U",
}


def validate_native_metadata_profile(headers: Path) -> None:
    """Require the checked provider-result boundary, not a hardware claim."""
    for name in NATIVE_METADATA_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK native metadata header missing: " + name)
    source = (headers / NATIVE_METADATA_PROFILE_HEADER).read_text()
    if (not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source) or
            any(token in source for token in ('\\', '??', '%:'))):
        raise ValueError("kernel SDK native metadata profile requires canonical ASCII lines")
    lines = [" ".join(line.split()) for line in source.split("\n") if line.strip()]
    expected = ["#pragma once", '#include "ok/core/types.hpp"', "#include <string_view>",
                "namespace ok::user", "{",
                'inline constexpr std::string_view native_metadata_profile = "checked-mode-root-owner-u32-v1";',
                "inline constexpr u32 native_metadata_version = 1;",
                f"inline constexpr u32 native_metadata_module_abi = {MODULE_ABI};", "} // namespace ok::user"]
    if lines != expected:
        raise ValueError("kernel SDK native metadata profile mismatch")
    validate_module_abi(headers / "ok/core/module.hpp")
    validate_native_credentials_profile(headers)
    validate_uapi_version(headers / "ok/uapi/syscall.h")
    source = (headers / "ok/uapi/syscall.h").read_text()
    source = re.sub(r"/\*.*?\*/|//[^\n]*", lambda match: re.sub(r"[^\n]", " ", match[0]),
                    source, flags=re.DOTALL)
    directives = [" ".join(line.split()) for line in source.split("\n") if line.lstrip().startswith("#")]
    for name, value in NATIVE_METADATA_DEFINES.items():
        definitions = [line for line in directives if re.match(r"#define " + re.escape(name) + r"(?:\s|\(|$)", line)]
        if definitions != ["#define " + name + " " + value]:
            raise ValueError("kernel SDK native metadata UAPI mismatch: " + name)


NATIVE_POWER_PROFILE = "original-init-scalar-prepare-queued-commit-v1"
NATIVE_POWER_PROFILE_HEADER = "ok/user/native_power_profile.hpp"
NATIVE_POWER_HEADERS = (NATIVE_POWER_PROFILE_HEADER, "ok/uapi/syscall.h", "ok/core/types.hpp")
NATIVE_POWER_DEFINES = {
    "OK_NATIVE_POWER_VERSION": "1", "OK_POWER_TOKEN_MAX": "0x3fffffffU",
    "OK_POWER_HALT": "1U", "OK_POWER_REBOOT": "2U", "OK_POWER_POWEROFF": "3U",
    "OK_SYS_POWER_PREPARE": "1032ULL", "OK_SYS_POWER_COMMIT": "1033ULL",
}


def validate_native_power_profile(headers: Path) -> None:
    """Require scalar selectors and queued commit; this is not backend support."""
    for name in NATIVE_POWER_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK native power header missing: " + name)
    source = (headers / NATIVE_POWER_PROFILE_HEADER).read_text()
    if (not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source) or
            "\\" in source or "??" in source):
        raise ValueError("kernel SDK native power profile requires canonical ASCII lines")
    lines = [" ".join(line.split()) for line in source.split("\n") if line.strip()]
    expected = ["#pragma once", '#include "ok/core/types.hpp"', "#include <string_view>",
                "namespace ok::user", "{",
                'inline constexpr std::string_view native_power_profile = "original-init-scalar-prepare-queued-commit-v1";',
                "inline constexpr u32 native_power_version = 1;",
                "inline constexpr u32 native_power_token_limit = 0x3fffffff;", "} // namespace ok::user"]
    if lines != expected:
        raise ValueError("kernel SDK native power profile mismatch")
    validate_native_console_input_profile(headers)
    validate_uapi_version(headers / "ok/uapi/syscall.h")
    source = (headers / "ok/uapi/syscall.h").read_text()
    source = re.sub(r"/\*.*?\*/|//[^\n]*", lambda m: re.sub(r"[^\n]", " ", m.group()), source, flags=re.DOTALL)
    directives = [" ".join(line.split()) for line in source.split("\n") if line.lstrip().startswith("#")]
    for name, value in NATIVE_POWER_DEFINES.items():
        definitions = [line for line in directives if re.match(r"#define " + re.escape(name) + r"(?:\s|\(|$)", line)]
        if definitions != ["#define " + name + " " + value]:
            raise ValueError("kernel SDK native power UAPI mismatch: " + name)


def validate_native_persistent_sync_profile(headers: Path) -> None:
    """Require explicit retained mounted-provider synchronization capability."""
    for name in NATIVE_PERSISTENT_SYNC_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK persistent sync header missing: " + name)
    source = (headers / NATIVE_PERSISTENT_SYNC_PROFILE_HEADER).read_text()
    if (not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source) or
            "\\" in source or "??" in source):
        raise ValueError("kernel SDK persistent sync profile requires canonical ASCII lines")
    lines = [" ".join(line.split()) for line in source.split("\n") if line.strip()]
    expected = ["#pragma once", '#include "ok/core/types.hpp"', "#include <string_view>",
                "namespace ok::fs", "{",
                'inline constexpr std::string_view native_persistent_sync_profile = "retained-linked-mounted-ordered-journal-device-flush-v1";',
                "inline constexpr u32 native_persistent_sync_version = 1;", "} // namespace ok::fs"]
    if lines != expected:
        raise ValueError("kernel SDK persistent sync profile mismatch")
    validate_native_console_input_profile(headers)
    source = (headers / "ok/uapi/syscall.h").read_text()
    source = re.sub(r"/\*.*?\*/|//[^\n]*",
                    lambda m: re.sub(r"[^\n]", " ", m.group()), source, flags=re.DOTALL)
    directives = [" ".join(line.split()) for line in source.split("\n") if line.lstrip().startswith("#")]
    for name, value in NATIVE_PERSISTENT_SYNC_DEFINES.items():
        definitions = [line for line in directives
                       if re.match(r"#define " + re.escape(name) + r"(?:\s|\(|$)", line)]
        if definitions != ["#define " + name + " " + value]:
            raise ValueError("kernel SDK persistent sync UAPI mismatch: " + name)


def validate_native_console_input_profile(headers: Path) -> None:
    """Require explicit epoch-bound console authority and its native UAPI."""
    for name in NATIVE_CONSOLE_INPUT_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK native console input header missing: " + name)
    source = (headers / NATIVE_CONSOLE_INPUT_PROFILE_HEADER).read_text()
    if not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source):
        raise ValueError("kernel SDK native console input profile requires ASCII source lines")
    lines = [" ".join(line.split()) for line in source.split("\n") if line.strip()]
    expected = ["#pragma once", '#include "ok/core/types.hpp"', "#include <string_view>",
                "namespace ok::sched", "{",
                'inline constexpr std::string_view native_console_input_profile = "pid1-issued-epoch-fork-exec-leader-revoke-ntty-compat-default-v2";',
                "inline constexpr u32 native_console_epoch_limit = 0x3fffffff;",
                "} // namespace ok::sched"]
    if lines != expected:
        raise ValueError("kernel SDK native console input profile mismatch")
    # The existing unconditional UAPI checks reject literals and directives that
    # can hide definitions. Preserve token boundaries when erasing comments.
    validate_native_credentials_profile(headers)
    _check_native_console_input_uapi((headers / "ok/uapi/syscall.h").read_text())


@lru_cache(maxsize=16)
def _check_native_console_input_uapi(source: str) -> None:
    if not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source):
        raise ValueError("kernel SDK native console input UAPI requires ASCII source lines")
    source = re.sub(r"/\*.*?\*/|//[^\n]*",
                    lambda match: re.sub(r"[^\n]", " ", match.group()), source, flags=re.DOTALL)
    directives = [" ".join(line.split()) for line in source.split("\n") if line.lstrip().startswith("#")]
    for name, value in NATIVE_CONSOLE_INPUT_DEFINES.items():
        definitions = [line for line in directives
                       if re.match(r"#define " + re.escape(name) + r"(?:\s|\(|$)", line)]
        if definitions != ["#define " + name + " " + value]:
            raise ValueError("kernel SDK native console input UAPI mismatch: " + name)


BOOT_ARCHIVE_DIRECTORY_PROFILE_HEADER = "ok/fs/archive_directory_profile.hpp"
BOOT_ARCHIVE_DIRECTORY_PROFILE_HEADERS = (
    BOOT_ARCHIVE_DIRECTORY_PROFILE_HEADER, "ok/fs/archive.hpp", "ok/fs/vfs.hpp",
    "ok/core/types.hpp",
)


def validate_boot_archive_directory_profile(headers: Path) -> None:
    """Require the exact bounded RAM-directory mode capability declaration."""
    for name in BOOT_ARCHIVE_DIRECTORY_PROFILE_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK boot archive directory header missing: " + name)
    source = (headers / BOOT_ARCHIVE_DIRECTORY_PROFILE_HEADER).read_text()
    if not source.isascii() or any(ord(c) < 32 and c not in "\t\n" for c in source):
        raise ValueError("kernel SDK boot archive directory profile requires ASCII source lines")
    if "\\" in source or "??" in source:
        raise ValueError("kernel SDK boot archive directory profile rejects line splicing")
    # Admit this canonical header verbatim; regex comment removal can alter
    # string literals or join distinct preprocessing tokens.
    lines = [" ".join(line.split()) for line in source.split("\n") if line.strip()]
    expected = ["#pragma once", '#include "ok/core/types.hpp"', "#include <string_view>",
                "namespace ok::fs", "{",
                'inline constexpr std::string_view boot_archive_directory_profile = "root-owned-ram-exact-sticky-sgid-v1";',
                "inline constexpr u32 boot_archive_directory_mode_mask = 03777;",
                "inline constexpr u32 boot_archive_regular_mode_mask = 0777;", "} // namespace ok::fs"]
    if lines != expected:
        raise ValueError("kernel SDK boot archive directory profile mismatch")


NATIVE_CREDENTIALS_PROFILE = "bootcpu-single-live-thread-real-effective-saved-v1"
NATIVE_CREDENTIALS_HEADERS = (
    "ok/uapi/syscall.h", "ok/user/native_credentials.hpp",
    "ok/user/credential_change.hpp", "ok/user/linux_credentials.hpp",
    "ok/sched/scheduler.hpp",
)
NATIVE_CREDENTIALS_DEFINES = {
    "OK_NATIVE_CREDENTIALS_VERSION": "1", "OK_SYS_SETUID": "105ULL",
    "OK_SYS_SETGID": "106ULL", "OK_SYS_SETREUID": "113ULL",
    "OK_SYS_SETREGID": "114ULL", "OK_SYS_SETRESUID": "117ULL",
    "OK_SYS_GETRESUID": "118ULL", "OK_SYS_SETRESGID": "119ULL",
    "OK_SYS_GETRESGID": "120ULL", "OK_ID_UNCHANGED": "UINT32_C(0xffffffff)",
}


def validate_native_credentials_profile(headers: Path) -> None:
    """Require an unconditional fixed-width additive native credential UAPI."""
    for name in NATIVE_CREDENTIALS_HEADERS:
        if not (headers / name).is_file():
            raise ValueError("kernel SDK native credentials header missing: " + name)
    _check_native_credentials_uapi((headers / "ok/uapi/syscall.h").read_text())


@lru_cache(maxsize=16)
def _check_native_credentials_uapi(source: str) -> None:
    if "\\" in source or "??" in source:
        raise ValueError("kernel SDK native credentials UAPI rejects line splicing")
    source = re.sub(r"/\*.*?\*/|//[^\n]*", "", source, flags=re.DOTALL)
    # This C UAPI has one include guard and no conditional feature sections.
    # Reject local directives, line splicing and literal impersonations.
    if any(token in source for token in ('\\', '"', "'", '%:', '??')):
        raise ValueError("kernel SDK native credentials UAPI has unsupported syntax")
    directives = [" ".join(line.split()) for line in source.splitlines()
                  if line.lstrip().startswith("#")]
    if (directives[:2] != ["#ifndef OK_UAPI_SYSCALL_H", "#define OK_UAPI_SYSCALL_H"] or
            not directives or directives[-1] != "#endif" or
            any(not (line.startswith("#define ") or line == "#include <stdint.h>")
                for line in directives[2:-1])):
        raise ValueError("kernel SDK native credentials UAPI must be unconditional")
    if [line for line in directives if re.match(r"#define OK_UAPI_SYSCALL_H(?:\s|\(|$)", line)] != ["#define OK_UAPI_SYSCALL_H"]:
        raise ValueError("kernel SDK native credentials UAPI redefines its guard")
    if any(re.match(r"#define UINT32_C(?:\s|\(|$)", line) for line in directives):
        raise ValueError("kernel SDK native credentials UAPI redefines UINT32_C")
    for name, value in NATIVE_CREDENTIALS_DEFINES.items():
        definitions = [line for line in directives
                       if re.match(r"#define " + re.escape(name) + r"(?:\s|\(|$)", line)]
        if definitions != ["#define " + name + " " + value]:
            raise ValueError("kernel SDK native credentials UAPI mismatch: " + name)


def validate_native_termination_profile(headers: Path) -> None:
    """Pin the complete bounded C UAPI, including its unconditional definitions."""
    path = headers / "ok/uapi/signal.h"
    if not path.is_file():
        raise ValueError("kernel SDK native termination UAPI is missing")
    source = re.sub(r"/\*.*?\*/|//[^\n]*", "", path.read_text(), flags=re.DOTALL)
    lines = [" ".join(line.split()) for line in source.splitlines() if line.strip()]
    expected = ["#ifndef OK_UAPI_SIGNAL_H", "#define OK_UAPI_SIGNAL_H",
                "#define OK_SIGKILL 9", "#define OK_SIGTERM 15",
                "#define OK_NATIVE_SIGNAL_MAX 64", "#define OK_NATIVE_TERMINATION_VERSION 1", "#endif"]
    if lines != expected:
        raise ValueError("kernel SDK native termination UAPI mismatch")


COMMON_HEADERS = (
    "include/ok/fs/ext4_mounted_common_profile.hpp",
    "include/ok/fs/ext4/mount.hpp",
    "include/ok/block/session_counters.hpp",
)


DIRECTORY_CREATE_PROFILE_HEADER = "ok/fs/ext4_directory_create_sdk_profile.hpp"
DIRECTORY_CREATE_PROFILE = "bounded-journalled-single-block-directory-create-ordered-free-init-v2"
DIRECTORY_CREATE_PROFILE_HEADERS = (
    DIRECTORY_CREATE_PROFILE_HEADER, "ok/fs/ext4/alloc.hpp", "ok/fs/ext4/txn.hpp",
    "ok/fs/ext4/mount.hpp", "ok/fs/ext4/dir.hpp", "ok/fs/ext4/journal.hpp", "ok/fs/ext4/recovery.hpp",
    "ok/fs/ext4/detail/mounted_startup_port.inc",
)


def validate_directory_create_profile(headers: Path) -> None:
    """Require the explicit bounded directory producer/consumer contract."""
    for name in DIRECTORY_CREATE_PROFILE_HEADERS:
        if not (headers / name).is_file():
            raise ValueError(f"SDK{MODULE_ABI} directory-create contract header is missing: " + name)
    source = shared_file_contract_code((headers / DIRECTORY_CREATE_PROFILE_HEADER).read_text())
    name = "ext4_directory_create_profile"
    pattern = rf'^[ \t]*inline[ \t]+constexpr[ \t]+std::string_view[ \t]+{name}[ \t]*=[ \t]*"([^"\n]+)"[ \t]*;[ \t]*$'
    if contract_declaration_values(source, name, pattern) != [DIRECTORY_CREATE_PROFILE]:
        raise ValueError(f"SDK{MODULE_ABI} directory-create profile mismatch")
    for name, kind, expected in (("ext4_directory_create_module_abi", "u32", str(MODULE_ABI)),
                                 ("ext4_directory_create_home_capacity", "usize", "8"),
                                 ("ext4_directory_create_owner_buffers", "usize", "9")):
        pattern = rf"^[ \t]*inline[ \t]+constexpr[ \t]+{kind}[ \t]+{name}[ \t]*=[ \t]*([0-9]+)[ \t]*;[ \t]*$"
        if contract_declaration_values(source, name, pattern) != [expected]:
            raise ValueError(f"SDK{MODULE_ABI} directory-create contract mismatch: " + name)


UNIX_PATHNAME_PROFILE_HEADER = "ok/sched/unix_pathname_sdk_profile.hpp"
UNIX_PATHNAME_PROFILE = "bootcpu-ram-pathname-stream-owned-queue-direct-v1"
UNIX_PATHNAME_PROFILE_HEADERS = (
    UNIX_PATHNAME_PROFILE_HEADER, "ok/sched/unix_rights.hpp", "ok/sched/resources.hpp",
    "ok/fs/vfs.hpp", "ok/abi/linux_unix_pathname.hpp", "ok/user/unix_pathname.hpp",
    "ok/user/unix_original_ofd.hpp", "ok/user/unix_pathname_operation.hpp",
)


def validate_unix_pathname_profile(headers: Path) -> None:
    for name in UNIX_PATHNAME_PROFILE_HEADERS:
        if not (headers / name).is_file():
            raise ValueError(f"SDK{MODULE_ABI} UNIX pathname contract header is missing: " + name)
    source = shared_file_contract_code((headers / UNIX_PATHNAME_PROFILE_HEADER).read_text())
    for name in ("native_unix_pathname_profile", "linux_unix_pathname_profile"):
        pattern = rf'^[ \t]*inline[ \t]+constexpr[ \t]+std::string_view[ \t]+{name}[ \t]*=[ \t]*"([^"\n]+)"[ \t]*;[ \t]*$'
        if contract_declaration_values(source, name, pattern) != [UNIX_PATHNAME_PROFILE]:
            raise ValueError(f"SDK{MODULE_ABI} UNIX pathname profile mismatch: " + name)
    for name, kind, expected in (("unix_pathname_module_abi", "u32", str(MODULE_ABI)),
            ("unix_pathname_endpoint_capacity", "usize", "512"),
            ("unix_pathname_backlog_capacity", "usize", "16"),
            ("unix_pathname_address_capacity", "usize", "110"),
            ("unix_pathname_text_capacity", "usize", "107"),
            ("unix_pathname_peer_credentials_bytes", "usize", "12")):
        pattern = rf"^[ \t]*inline[ \t]+constexpr[ \t]+{kind}[ \t]+{name}[ \t]*=[ \t]*([0-9]+)[ \t]*;[ \t]*$"
        if contract_declaration_values(source, name, pattern) != [expected]:
            raise ValueError(f"SDK{MODULE_ABI} UNIX pathname contract mismatch: " + name)


UDP_PROFILE_HEADER = "ok/net/native_udp_sdk_profile.hpp"
NATIVE_UDP_PROFILE = "bootcpu-static-peer-ipv4-polling-captured-connected-zero-send-v3"
LINUX_UDP_PROFILE = "bootcpu-static-peer-ipv4-captured-connected-zero-send-v3"
CONNECTED_UDP_PROFILE = "bounded-static-peer-association-zero-destination-output-v2"
UDP_PROFILE_HEADERS = (
    UDP_PROFILE_HEADER, "ok/net/wire.hpp", "ok/net/native_udp.hpp", "ok/net/native_udp_executor.hpp",
    "ok/net/native_udp_poll.hpp", "ok/net/native_udp_readiness_sequence.hpp",
    "ok/abi/linux_udp_address.hpp", "ok/abi/linux_udp_call.hpp", "ok/abi/linux_udp_data.hpp",
    "ok/abi/linux_udp_name_data.hpp", "ok/abi/linux_udp_connected_data.hpp",
)


SHARED_FILE_PROFILE_HEADER = "ok/user/native_shared_files_sdk_profile.hpp"
NATIVE_SHARED_FILE_PROFILE = "bootcpu-volatile-sealed-size-write-eager-pages-v3"
LINUX_SHARED_FILE_PROFILE = "bootcpu-volatile-sealed-size-write-eager-pages-v3"
SHARED_FILE_PROFILE_HEADERS = (
    SHARED_FILE_PROFILE_HEADER, "ok/user/native_shared_files.hpp",
    "ok/user/native_shared_file_handle.hpp", "ok/user/native_mapping_pages.hpp",
    "ok/user/native_page_pool.hpp", "ok/abi/linux_memfd.hpp",
)


FUTEX_WAKE_OPERATION_PROFILE_HEADER = "ok/user/native_futex_wake_operation_sdk_profile.hpp"
FUTEX_WAKE_OPERATION_PROFILE = "kernel-lock-atomic-word-two-key-private-anonymous-shared-signed-wrap-legacy-count-v2"
FUTEX_WAKE_OPERATION_PROFILE_HEADERS = (
    FUTEX_WAKE_OPERATION_PROFILE_HEADER, "ok/user/native_futex.hpp",
    "ok/abi/linux_futex_wake_operation.hpp", "ok/user/linux_bootstrap.hpp",
    "ok/user/native_mapping_pages.hpp", "ok/user/native_page_pool.hpp",
    "ok/sched/scheduler.hpp", "ok/sched/resources.hpp",
)


def validate_futex_wake_operation_profile(headers: Path) -> None:
    """Require the explicit atomic-word two-key contract, without claiming execution."""
    for name in FUTEX_WAKE_OPERATION_PROFILE_HEADERS:
        if not (headers / name).is_file():
            raise ValueError(f"SDK{MODULE_ABI} futex wake-operation contract header is missing: " + name)
    source = shared_file_contract_code((headers / FUTEX_WAKE_OPERATION_PROFILE_HEADER).read_text())
    for name in ("native_futex_wake_operation_profile", "linux_futex_wake_operation_profile"):
        pattern = rf'^[ \t]*inline[ \t]+constexpr[ \t]+std::string_view[ \t]+{name}[ \t]*=[ \t]*"([^"\n]+)"[ \t]*;[ \t]*$'
        if contract_declaration_values(source, name, pattern) != [FUTEX_WAKE_OPERATION_PROFILE]:
            raise ValueError(f"SDK{MODULE_ABI} futex wake-operation profile mismatch: " + name)
    for name, kind, expected in (
            ("native_futex_wake_operation_module_abi", "u32", str(MODULE_ABI)),
            ("native_futex_wake_operation_word_bits", "usize", "32"),
            ("native_futex_wake_operation_operand_bits", "usize", "12"),
            ("native_futex_wake_operation_shift_bits", "usize", "5"),
            ("native_futex_wake_operation_arithmetic_count", "usize", "5"),
            ("native_futex_wake_operation_comparison_count", "usize", "6"),
            ("native_futex_wake_operation_wake_passes", "usize", "2"),
            ("native_futex_wake_operation_key_domains", "usize", "2"),
            ("native_futex_wake_operation_nonpositive_wake_minimum", "usize", "1"),
            ("native_futex_wake_operation_smp_atomic", "u32", "1"),
            ("native_futex_wake_operation_file_backed", "u32", "0"),
            ("native_futex_wake_operation_cross_process_clone_vm", "u32", "0")):
        pattern = rf"^[ \t]*inline[ \t]+constexpr[ \t]+{kind}[ \t]+{name}[ \t]*=[ \t]*([0-9]+)[ \t]*;[ \t]*$"
        if contract_declaration_values(source, name, pattern) != [expected]:
            raise ValueError(f"SDK{MODULE_ABI} futex wake-operation contract mismatch: " + name)


FUTEX_REQUEUE_PROFILE_HEADER = "ok/user/native_futex_requeue_sdk_profile.hpp"
FUTEX_REQUEUE_PROFILE = "kernel-lock-atomic-compare-nonpi-read-keys-signed-counts-exact-origin-ticket-sequence-owned-transfer-v2"
FUTEX_REQUEUE_PROFILE_HEADERS = (
    FUTEX_REQUEUE_PROFILE_HEADER, "ok/user/native_futex.hpp", "ok/user/linux_bootstrap.hpp",
    "ok/user/native_page_pool.hpp", "ok/user/native_mapping_pages.hpp",
    "ok/sched/scheduler.hpp", "ok/sched/resources.hpp",
)


def validate_futex_requeue_profile(headers: Path, *, waiter_capacity: int = 64) -> None:
    """The standalone profile lacks a task table. Full SDKs supply its limit."""
    for name in FUTEX_REQUEUE_PROFILE_HEADERS:
        if not (headers / name).is_file():
            raise ValueError(f"SDK{MODULE_ABI} futex requeue contract header is missing: " + name)
    source = shared_file_contract_code((headers / FUTEX_REQUEUE_PROFILE_HEADER).read_text())
    for name in ("native_futex_requeue_profile", "linux_futex_requeue_profile"):
        pattern = rf'^[ \t]*inline[ \t]+constexpr[ \t]+std::string_view[ \t]+{name}[ \t]*=[ \t]*"([^"\n]+)"[ \t]*;[ \t]*$'
        if contract_declaration_values(source, name, pattern) != [FUTEX_REQUEUE_PROFILE]:
            raise ValueError(f"SDK{MODULE_ABI} futex requeue profile mismatch: " + name)
    for name, kind, expected in (
            ("native_futex_requeue_module_abi", "u32", str(MODULE_ABI)),
            ("native_futex_requeue_word_bits", "usize", "32"),
            ("native_futex_requeue_operation_count", "usize", "2"),
            ("native_futex_requeue_linux_operation", "usize", "3"),
            ("native_futex_cmp_requeue_linux_operation", "usize", "4"),
            ("native_futex_requeue_private_flag", "usize", "128"),
            ("native_futex_requeue_key_domains", "usize", "2"),
            ("native_futex_requeue_waiter_capacity", "usize", str(waiter_capacity)),
            ("native_futex_requeue_sequence_bits", "usize", "64"),
            ("native_futex_requeue_original_continuation_preserved", "u32", "1"),
            ("native_futex_requeue_same_key_sequence_preserved", "u32", "1"),
            ("native_futex_requeue_zero_wake_minimum", "u32", "0"),
            ("native_futex_requeue_signed_negative_counts_rejected", "u32", "1"),
            ("native_futex_requeue_transfer_pin_owners_retained", "u32", "1"),
            ("native_futex_requeue_smp_atomic", "u32", "1"),
            ("native_futex_requeue_priority_inheritance", "u32", "0"),
            ("native_futex_requeue_realtime_priority", "u32", "0"),
            ("native_futex_requeue_file_backed", "u32", "0"),
            ("native_futex_requeue_cross_process_clone_vm", "u32", "0"),
    ):
        pattern = rf"^[ \t]*inline[ \t]+constexpr[ \t]+{kind}[ \t]+{name}[ \t]*=[ \t]*([0-9]+)[ \t]*;[ \t]*$"
        if contract_declaration_values(source, name, pattern) != [expected]:
            raise ValueError(f"SDK{MODULE_ABI} futex requeue contract mismatch: " + name)


@lru_cache(maxsize=64)
def shared_file_contract_code(source: str, preserve_strings: bool = True, *, allow_directives: bool = False) -> str:
    """Read unconditional marker code, masking comments and C++ raw literals.

    The native marker headers are canonical, unconditional contracts. Do
    not infer a compiler's macro state or accept conditional marker headers.
    These headers use no physical line continuations. Refuse them rather than
    approximating C++ raw-string restoration of preprocessing transformations.
    """
    if re.search(r"\\[ \t]*\r?\n", source):
        raise ValueError(f"SDK{MODULE_ABI} contract markers cannot use physical line continuations")
    output: list[str] = []
    index = 0
    raw_start = re.compile(r'(?:u8|[uUL])?R"([^ ()\\\t\v\f\r\n]{0,16})\(')

    def mask(value: str) -> str:
        return re.sub(r"[^\n]", " ", value)

    while index < len(source):
        if source.startswith("//", index):
            end = source.find("\n", index)
            end = len(source) if end < 0 else end
            output.append(mask(source[index:end]))
            index = end
            continue
        if source.startswith("/*", index):
            end = source.find("*/", index + 2)
            if end < 0:
                raise ValueError(f"SDK{MODULE_ABI} contract has an unterminated comment")
            end += 2
            output.append(mask(source[index:end]))
            index = end
            continue
        boundary = index == 0 or not (source[index - 1].isalnum() or source[index - 1] == "_")
        if allow_directives and boundary and source[index].isdigit():
            # Scheduler addresses use C++ digit separators.
            number = re.match(r"[0-9][0-9a-fA-FxX]*(?:'[0-9a-fA-F]+)*", source[index:])
            output.append(number[0])
            index += len(number[0])
            continue
        raw = raw_start.match(source, index) if boundary else None
        if raw:
            end_token = ")" + raw[1] + '"'
            end = source.find(end_token, raw.end())
            if end < 0:
                raise ValueError(f"SDK{MODULE_ABI} contract has an unterminated raw string")
            end += len(end_token)
            output.append(mask(source[index:end]))
            index = end
            continue
        if source[index] in ('"', "'"):
            quote = source[index]
            end = index + 1
            while end < len(source) and source[end] != quote:
                if source[end] == "\n":
                    raise ValueError(f"SDK{MODULE_ABI} contract has an invalid multiline quoted literal")
                end += 2 if source[end] == "\\" else 1
            if end >= len(source):
                raise ValueError(f"SDK{MODULE_ABI} contract has an unterminated quoted literal")
            end += 1
            value = source[index:end]
            output.append(value if preserve_strings and quote == '"' else mask(value))
            index = end
            continue
        output.append(source[index])
        index += 1
    code = "".join(output)
    if not allow_directives and re.search(r"^[ \t\v\f]*(?:#|%:)[ \t\v\f]*(?:if|ifdef|ifndef|elif|else|endif|define|undef)\b", code, re.MULTILINE):
        raise ValueError(f"SDK{MODULE_ABI} contract markers must be unconditional and free of local macros")
    return code


def contract_declaration_values(source: str, name: str, pattern: str) -> list[str]:
    return list(_declaration_values(source, name, pattern))


@lru_cache(maxsize=512)
def _declaration_values(source: str, name: str, pattern: str) -> tuple[str, ...]:
    """Require one canonical marker statement and bound its other permitted uses.

    These marker headers use their declared fields only in static assertions;
    the native module manifest also defaults its ABI member to the marker.
    Refuse every other marker-bearing statement instead of guessing arbitrary
    C++ declarator syntax from the punctuation immediately after a name.
    """
    matches = list(re.finditer(pattern, source, re.MULTILINE))
    if len(matches) != 1:
        return ()
    code = shared_file_contract_code(source, preserve_strings=False)
    marker = re.escape(name)
    canonical = matches[0]
    covered_end = 0
    for statement in re.finditer(r"[^;]*;", code):
        covered_end = statement.end()
        value = statement[0][:-1]
        if not re.search(rf"\b{marker}\b", value):
            continue
        if statement.start() <= canonical.start() < statement.end():
            if len(re.findall(rf"\b{marker}\b", value)) != 1 or canonical.end() > statement.end():
                return ()
            continue
        if re.match(r"^[ \t\r\n]*static_assert[ \t\r\n]*\(", value) and not re.search(
                r"\b(?:constexpr|extern|constinit)\b", value):
            continue
        if name == "kernel_module_abi_version" and re.fullmatch(
                r"[ \t\r\n]*u32[ \t]+abi_version[ \t]*\{[ \t]*kernel_module_abi_version[ \t]*\}[ \t\r\n]*", value):
            continue
        return ()
    if re.search(rf"\b{marker}\b", code[covered_end:]):
        return ()
    return (canonical[1],)


def validate_shared_file_profile(headers: Path) -> None:
    """Require exact typed declarations in the named bounded contract header."""
    for name in SHARED_FILE_PROFILE_HEADERS:
        if not (headers / name).is_file():
            raise ValueError(f"SDK{MODULE_ABI} shared-file contract header is missing: " + name)
    source = shared_file_contract_code((headers / SHARED_FILE_PROFILE_HEADER).read_text())
    for name, expected in (("native_shared_file_profile", NATIVE_SHARED_FILE_PROFILE),
                           ("linux_shared_file_profile", LINUX_SHARED_FILE_PROFILE)):
        pattern = rf'^[ \t]*inline[ \t]+constexpr[ \t]+std::string_view[ \t]+{name}[ \t]*=[ \t]*"([^"\n]+)"[ \t]*;[ \t]*$'
        if contract_declaration_values(source, name, pattern) != [expected]:
            raise ValueError(f"SDK{MODULE_ABI} shared-file profile mismatch: " + name)
    # Profile v3 has no fixed file or page-count bound; the pool's quotas apply.
    for name, kind, expected in (("native_shared_file_module_abi", "u32", str(MODULE_ABI)),
                                 ("native_shared_file_page_size", "usize", "4096"),
                                 ("native_shared_file_supported_seals", "u32", "15")):
        pattern = rf"^[ \t]*inline[ \t]+constexpr[ \t]+{kind}[ \t]+{name}[ \t]*=[ \t]*([0-9]+)[ \t]*;[ \t]*$"
        if contract_declaration_values(source, name, pattern) != [expected]:
            raise ValueError(f"SDK{MODULE_ABI} shared-file contract marker mismatch: " + name)


TCP_PROFILE_HEADER = "ok/net/native_tcp_sdk_profile.hpp"
NATIVE_TCP_PROFILE = "bootcpu-static-peer-ipv4-captured-nonblocking-immediate-v1"
LINUX_TCP_PROFILE = "bootcpu-direct-static-peer-ipv4-captured-nonblocking-immediate-v1"
NATIVE_TCP_ACCEPT_PROFILE = "bootcpu-explicit-ipv4-captured-nonblocking-reserved-accept-v1"
LINUX_TCP_ACCEPT_PROFILE = "bootcpu-direct-explicit-ipv4-captured-nonblocking-reserved-accept-v1"
TCP_PROFILE_HEADERS = (
    TCP_PROFILE_HEADER, "ok/net/tcp_wire.hpp", "ok/net/tcp_transport.hpp", "ok/net/tcp_executor.hpp",
    "ok/net/tcp_endpoints.hpp", "ok/net/tcp_stream_handle.hpp", "ok/net/native_tcp_stream.hpp",
    "ok/net/tcp_stream_wait.hpp", "ok/net/tcp_stream_checked.hpp", "ok/net/native_tcp_ethernet.hpp",
    "ok/abi/linux_tcp_data.hpp", "ok/abi/linux_tcp_accept_call.hpp",
    "ok/net/tcp_prepared_accept.hpp", "ok/net/tcp_accept_copied.hpp",
)

def validate_tcp_profile(headers: Path) -> None:
    """Require real typed declarations for bounded client and prepared accept profiles."""
    for name in TCP_PROFILE_HEADERS:
        if not (headers / name).is_file():
            raise ValueError(f"SDK{MODULE_ABI} TCP contract header is missing: " + name)
    source = shared_file_contract_code((headers / TCP_PROFILE_HEADER).read_text())
    for name, expected in (("native_tcp_profile", NATIVE_TCP_PROFILE),
                           ("linux_tcp_profile", LINUX_TCP_PROFILE),
                           ("native_tcp_accept_profile", NATIVE_TCP_ACCEPT_PROFILE),
                           ("linux_tcp_accept_profile", LINUX_TCP_ACCEPT_PROFILE)):
        pattern = rf'^[ \t]*inline[ \t]+constexpr[ \t]+std::string_view[ \t]+{name}[ \t]*=[ \t]*"([^"\n]+)"[ \t]*;[ \t]*$'
        if contract_declaration_values(source, name, pattern) != [expected]:
            raise ValueError(f"SDK{MODULE_ABI} TCP profile mismatch: " + name)
    for name, expected in (("native_tcp_module_abi", str(MODULE_ABI)), ("native_tcp_stream_capacity", "192"),
                           ("native_tcp_connection_capacity", "160"), ("native_tcp_listener_capacity", "32"),
                           ("native_tcp_backlog_capacity", "64"), ("native_tcp_send_capacity", "16384"),
                           ("native_tcp_receive_capacity", "16384"), ("native_tcp_segment_capacity", "1460"),
                           ("native_tcp_poll_budget", "8")):
        kind = "u32" if name == "native_tcp_module_abi" else "usize"
        pattern = rf"^[ \t]*inline[ \t]+constexpr[ \t]+{kind}[ \t]+{name}[ \t]*=[ \t]*([0-9]+)[ \t]*;[ \t]*$"
        if contract_declaration_values(source, name, pattern) != [expected]:
            raise ValueError(f"SDK{MODULE_ABI} TCP contract marker mismatch: " + name)


def validate_udp_profile(headers: Path) -> None:
    """Require the existing bounded UDP values as actual typed declarations."""
    for name in UDP_PROFILE_HEADERS:
        if not (headers / name).is_file():
            raise ValueError(f"SDK{MODULE_ABI} UDP contract header is missing: " + name)
    source = shared_file_contract_code((headers / UDP_PROFILE_HEADER).read_text())
    for name, expected in (("native_udp_profile", NATIVE_UDP_PROFILE),
                           ("linux_udp_profile", LINUX_UDP_PROFILE),
                           ("native_udp_connected_profile", CONNECTED_UDP_PROFILE)):
        pattern = rf'^[ \t]*inline[ \t]+constexpr[ \t]+std::string_view[ \t]+{name}[ \t]*=[ \t]*"([^"\n]+)"[ \t]*;[ \t]*$'
        if contract_declaration_values(source, name, pattern) != [expected]:
            raise ValueError(f"SDK{MODULE_ABI} UDP profile mismatch: " + name)
    for name, expected in (("native_udp_module_abi", str(MODULE_ABI)), ("native_udp_socket_capacity", "16"),
                           ("native_udp_queue_capacity", "2"), ("native_udp_datagram_capacity", "1472"),
                           ("native_udp_frame_capacity", "1514")):
        kind = "u32" if name == "native_udp_module_abi" else "usize"
        pattern = rf"^[ \t]*inline[ \t]+constexpr[ \t]+{kind}[ \t]+{name}[ \t]*=[ \t]*([0-9]+)[ \t]*;[ \t]*$"
        if contract_declaration_values(source, name, pattern) != [expected]:
            raise ValueError(f"SDK{MODULE_ABI} UDP contract marker mismatch: " + name)


def validate_common_profile(sdk: Path) -> None:
    """Require actual typed declarations for the preserved ext4 common profile."""
    for name in COMMON_HEADERS:
        if not (sdk / name).is_file():
            raise ValueError(f"SDK{MODULE_ABI} common-opening header is missing: " + name)
    source = shared_file_contract_code((sdk / COMMON_HEADERS[0]).read_text())
    pattern = r'^[ \t]*inline[ \t]+constexpr[ \t]+std::string_view[ \t]+ext4_common_opening_profile[ \t]*=[ \t]*"([^"\n]+)"[ \t]*;[ \t]*$'
    if contract_declaration_values(source, "ext4_common_opening_profile", pattern) != [COMMON_PROFILE]:
        raise ValueError(f"SDK{MODULE_ABI} common-opening profile declaration mismatch")
    for name, expected in (("ext4_common_module_abi", str(MODULE_ABI)), ("ext4_common_session_counter_bits", "64")):
        pattern = rf"^[ \t]*inline[ \t]+constexpr[ \t]+u32[ \t]+{name}[ \t]*=[ \t]*([0-9]+)[ \t]*;[ \t]*$"
        if contract_declaration_values(source, name, pattern) != [expected]:
            raise ValueError(f"SDK{MODULE_ABI} common-opening contract mismatch: " + name)


def bios_payload_capacity(manifest: dict, boot_sector: bytes) -> int:
    """Bind the manifest extent to the actual versioned BIOS loader."""
    capacity = manifest.get("bios_payload_bytes", LEGACY_BIOS_PAYLOAD_CAPACITY)
    if type(capacity) is not int or capacity not in (LEGACY_BIOS_PAYLOAD_CAPACITY,
                                                     *VERSIONED_BIOS_PAYLOAD_CAPACITIES):
        raise ValueError("kernel SDK has invalid BIOS payload extent")
    if len(boot_sector) != 512 or boot_sector[-2:] != b"\x55\xaa":
        raise ValueError("invalid BIOS boot sector in kernel SDK")
    marker = boot_sector[0x1f0:0x1f4]
    if marker == b"OKB2":
        declared = struct.unpack_from("<I", boot_sector, 0x1f4)[0]
        if ("bios_payload_bytes" not in manifest or declared != capacity or
                declared not in VERSIONED_BIOS_PAYLOAD_CAPACITIES):
            raise ValueError("BIOS loader and manifest payload extent mismatch")
    elif capacity != LEGACY_BIOS_PAYLOAD_CAPACITY:
        raise ValueError("BIOS loader and manifest payload extent mismatch")
    return capacity


# The session service owns the desktop's processes through these.
NATIVE_PROCESS_JOBS_DEFINES = {
    "OK_SYS_JOB_CREATE": "1037ULL", "OK_SYS_JOB_FORK": "1038ULL", "OK_SYS_JOB_SIGNAL": "1039ULL",
    "OK_SYS_JOB_QUERY": "1040ULL", "OK_NATIVE_PROCESS_JOBS_VERSION": "1U", "OK_JOB_KILL_ON_CLOSE": "1U",
    "OK_JOB_SEALED": "2U", "OK_JOB_SENDING": "4U",
}


def validate_uapi_version(header: Path) -> None:
    """Check real unconditional version directives, excluding comment decoys."""
    _check_uapi_version(header.read_text())


@lru_cache(maxsize=16)
def _check_uapi_version(source: str) -> None:
    if any(token in source for token in ('\\', '??', '%:')):
        raise ValueError("kernel SDK UAPI version rejects line splicing")
    source = re.sub(r"/\*.*?\*/|//[^\n]*", lambda match: re.sub(r"[^\n]", " ", match[0]),
                    source, flags=re.DOTALL)
    if any(token in source for token in ('/*', '*/', '"', "'")):
        raise ValueError("kernel SDK UAPI version has unsupported syntax")
    directives = [" ".join(line.split()) for line in source.split("\n") if line.lstrip().startswith("#")]
    for component, expected in (("MAJOR", "0"), ("MINOR", "24"), ("PATCH", "0")):
        name = "OK_UAPI_VERSION_" + component
        definitions = [line for line in directives if re.match(r"#define " + name + r"(?:\s|\(|$)", line)]
        if definitions != ["#define " + name + " " + expected]:
            raise ValueError(f"kernel SDK UAPI version requires UAPI 0.24.0: invalid {component.lower()} version")
    require_uapi_defines(directives, {"OK_SYS_CHILD_EVENTS": "1036ULL", "OK_NATIVE_CHILD_EVENTS_VERSION": "1U",
                                      "OK_SYS_FORK": "57ULL", "OK_SYS_WAIT4": "61ULL", "OK_SYS_POLL": "7ULL"}, "native child events")
    require_uapi_defines(directives, NATIVE_PROCESS_JOBS_DEFINES, "native process jobs")
    names, numbers = set(), set()
    for line in directives:
        if not re.match(r"#\s*define OK_SYS_", line):
            continue
        match = re.fullmatch(r"#define (OK_SYS_[A-Z0-9_]+) (0|[1-9][0-9]*)ULL", line)
        # okcrt takes a signed long on every profile, including ILP32.
        if not match or int(match[2]) >= 2**31:
            raise ValueError("kernel SDK UAPI version: unsupported child events syscall definition: " + line)
        if match[1] in names or match[2] in numbers:
            raise ValueError("kernel SDK UAPI version: child events syscall number collision: " + match[1])
        names.add(match[1])
        numbers.add(match[2])


def validate_module_abi(header: Path) -> None:
    """Check one actual typed native ABI declaration in the hashed SDK header."""
    source = shared_file_contract_code(header.read_text())
    pattern = r"^[ \t]*inline[ \t]+constexpr[ \t]+u32[ \t]+kernel_module_abi_version[ \t]*=[ \t]*([0-9]+)[ \t]*;[ \t]*$"
    if contract_declaration_values(source, "kernel_module_abi_version", pattern) != [str(MODULE_ABI)]:
        raise ValueError(f"kernel SDK requires the compiled native module ABI{MODULE_ABI} header")


def signal_macro_options(flags: list[str]) -> list[tuple[str, str]]:
    """Read direct and forwarded preprocessor options without executing them."""
    words = []
    for flag in flags:
        words.extend(flag[4:].split(",") if flag.startswith("-Wp,") else shlex.split(flag))
    result = []
    index = 0
    while index < len(words):
        word = words[index]
        if word in ("-D", "-U"):
            index += 1
            if index >= len(words):
                raise ValueError("kernel SDK incomplete preprocessor option")
            result.append((word[1], words[index]))
        elif word.startswith(("-D", "-U")):
            result.append((word[1], word[2:]))
        index += 1
    return result


# The kernel's platform power backends (ObfuscationKernel feat/platform-power,
# docs/modules/platform-power.md): compiled in per profile, active when boot
# discovery finds the firmware-described control. A kernel without them
# exports "unsupported"; an SDK may name only its own profile's backend.
PLATFORM_POWEROFF_BACKENDS = {
    "i386": "x86-acpi-pm1-s5-v1", "x86_64": "x86-acpi-pm1-s5-v1",
    "aarch64": "arm-psci-system-off-v1", "arm32": "arm-psci-system-off-v1",
    "rv64": "fdt-syscon-poweroff-v1", "rv32": "fdt-syscon-poweroff-v1", "loongarch64": "fdt-syscon-poweroff-v1",
    "mips": "malta-piix4-pm-s5-v1", "mips64": "malta-piix4-pm-s5-v1", "ppc": "e500-gpio-poweroff-v1",
}
PLATFORM_REBOOT_BACKENDS = {
    "i386": "x86-acpi-reset-8042-v1", "x86_64": "x86-acpi-reset-8042-v1",
    "aarch64": "arm-psci-system-reset-v1", "arm32": "arm-psci-system-reset-v1",
    "rv64": "fdt-syscon-reboot-v1", "rv32": "fdt-syscon-reboot-v1", "loongarch64": "fdt-syscon-reboot-v1",
    "mips": "malta-fpga-softres-v1", "mips64": "malta-fpga-softres-v1", "ppc": "e500-guts-rstcr-v1",
}


def validate_terminal_reboot_backend(manifest: dict, arch: str) -> None:
    """Bind machine-specific reset admission to one explicit exported build policy."""
    name = "OK_NATIVE_PC8042_REBOOT"
    def names_backend(value: str) -> bool:
        identifier = re.match(r"\s*([A-Za-z_][A-Za-z_0-9]*)", value)
        return bool(identifier and identifier[1] == name)
    definitions = [flag for flag in manifest["defines"] if names_backend(flag)]
    if definitions and definitions != [name + "=1"]:
        raise ValueError("kernel SDK reboot backend requires one canonical opt-in definition")
    for field in ("cxxflags", "asflags"):
        if any(names_backend(value) for _, value in signal_macro_options(manifest[field])):
            raise ValueError("kernel SDK reboot backend macro override is not permitted")
    if definitions and arch != "x86_64":
        raise ValueError("kernel SDK PC/8042 reboot backend requires x86_64")
    expected = {"x86_64-pc-8042-v1"} if definitions else {"unsupported", PLATFORM_REBOOT_BACKENDS.get(arch)}
    if manifest.get("terminal_reboot_backend") not in expected - {None}:
        raise ValueError("kernel SDK terminal reboot backend contradicts its exported build policy")


def validate_terminal_poweroff_backend(manifest: dict, arch: str) -> None:
    """Bind selected PM poweroff admission to one explicit exported build policy."""
    name = "OK_NATIVE_QEMU_PIIX4_POWEROFF"
    def names_backend(value: str) -> bool:
        identifier = re.match(r"\s*([A-Za-z_][A-Za-z_0-9]*)", value)
        return bool(identifier and identifier[1] == name)
    definitions = [flag for flag in manifest["defines"] if names_backend(flag)]
    if definitions and definitions != [name + "=1"]:
        raise ValueError("kernel SDK poweroff backend requires one canonical opt-in definition")
    for field in ("cxxflags", "asflags"):
        if any(names_backend(value) for _, value in signal_macro_options(manifest[field])):
            raise ValueError("kernel SDK poweroff backend macro override is not permitted")
    if definitions and arch != "x86_64":
        raise ValueError("kernel SDK QEMU PIIX4 PM poweroff backend requires x86_64")
    expected = {"x86_64-qemu-piix4-pm-v1"} if definitions else {"unsupported", PLATFORM_POWEROFF_BACKENDS.get(arch)}
    if manifest.get("terminal_poweroff_backend") not in expected - {None}:
        raise ValueError("kernel SDK terminal poweroff backend contradicts its exported build policy")


def validate_arm32_image(payload: bytes) -> None:
    """Validate the exported ARM format without consulting kernel source."""
    if len(payload) < 52:
        raise ValueError("ARM image is truncated: header and entry instruction are required")
    magic, start, end = struct.unpack_from("<III", payload, 0x24)
    if magic != 0x016f2818:
        raise ValueError("invalid ARM Linux image magic")
    if start != 0x40010000:
        raise ValueError("ARM image must link at 0x40010000")
    if end <= start or end - start != len(payload):
        raise ValueError("ARM image file extent does not match the emitted bytes")
    branch, = struct.unpack_from("<I", payload)
    if branch & 0xff000000 != 0xea000000:
        raise ValueError("ARM image entry must be an unconditional ARM B instruction")
    displacement = branch & 0x00ffffff
    if displacement >= 0x00800000:
        displacement -= 0x01000000
    destination = 8 + 4 * displacement
    if destination < 48 or destination % 4 or destination + 4 > len(payload):
        raise ValueError("ARM image entry branch must land after the header inside the emitted image")


NATIVE_AUDIO_PROFILE = "ok.audio.playback.v1"
NATIVE_AUDIO_HEADERS = ("ok/audio/device.hpp", "ok/audio/service.hpp", "ok/audio/node.hpp",
                        "ok/core/module_abi.hpp", "ok/uapi/audio.h", "ok/arch/pci_config.hpp",
                        "ok/interrupt/platform.hpp", "ok/interrupt/irq_chip.hpp")
NATIVE_AUDIO_DEFINES = {
    "OK_AUDIO_UAPI_VERSION": "1U", "OK_AUDIO_POSITION_UNCERTAIN": "1U",
    "OK_AUDIO_S16LE": "1U", "OK_AUDIO_RATE": "48000U", "OK_AUDIO_CHANNELS": "2U",
    "OK_AUDIO_PERIOD_FRAMES": "960U", "OK_AUDIO_PERIOD_BYTES": "3840U",
    "OK_AUDIO_PERIODS": "6U", "OK_AUDIO_TARGET": "5U", "OK_AUDIO_REFILL": "3U",
    "OK_AUDIO_ACQUIRED": "1U", "OK_AUDIO_CONFIGURED": "2U", "OK_AUDIO_PREPARED": "3U",
    "OK_AUDIO_RUNNING": "4U", "OK_AUDIO_DRAINING": "5U", "OK_AUDIO_XRUN": "6U",
    **{"OK_AUDIO_IOC_" + request: f"0x6f41{i:04x}U" for i, request in enumerate(
        ("GET_INFO", "ACQUIRE", "CONFIGURE", "PREPARE", "START", "GET_STATUS",
         "DRAIN", "DROP", "RELEASE", "SESSION"), 1)},
}
_AUDIO_HEADER = "{ uint32_t size; uint32_t version; "
_AUDIO_OWNER = _AUDIO_HEADER + "uint64_t session; uint64_t generation; "
NATIVE_AUDIO_RECORDS = {
    "ok_audio_info": _AUDIO_HEADER + "uint64_t session; uint32_t active; uint32_t format; uint32_t rate; "
                     "uint32_t channels; uint32_t period_frames; uint32_t periods; uint32_t target; "
                     "uint32_t refill; char name[48]; uint32_t reserved[2]; }",
    "ok_audio_session": _AUDIO_HEADER + "uint64_t generation; uint32_t active; uint32_t reserved; }",
    "ok_audio_lease": _AUDIO_OWNER + "uint32_t reserved[2]; }",
    "ok_audio_config": _AUDIO_OWNER + "uint32_t format; uint32_t rate; uint32_t channels; "
                       "uint32_t period_frames; uint32_t periods; uint32_t reserved; }",
    "ok_audio_status": _AUDIO_OWNER + "uint64_t epoch; uint64_t submitted_frames; uint64_t completed_frames; "
                       "uint64_t discarded_frames; uint64_t underruns; uint64_t missed_refills; uint64_t timestamp_ns; "
                       "uint32_t state; uint32_t queued_periods; uint32_t available_periods; uint32_t latency_frames; "
                       "uint32_t error; uint32_t flags; }",
}


def validate_native_audio_profile(headers: Path) -> None:
    device = shared_file_contract_code((headers / "ok/audio/device.hpp").read_text())
    declarations = " ".join(device.split())
    for expected in ('constexpr std::string_view playback_interface{"' + NATIVE_AUDIO_PROFILE + '"};',
                     "class PlaybackDevice", "constexpr u32 position_uncertain = 1;",
                     "constexpr u32 position_underrun = 2;",
                     "enum class Outcome : u32 { consumed, underrun, lost, missed_refill, };",
                     "struct Position { u64 submitted; u64 completed; u64 timestamp_ns; "
                     "u32 available; u32 latency_frames; u32 flags{}; };"):
        if declarations.count(expected) != 1:
            raise ValueError("kernel SDK audio playback contract mismatch: " + expected)
    abi = (headers / "ok/core/module_abi.hpp").read_text()
    abi = re.sub(r"/\*.*?\*/|//[^\n]*", " ", abi, flags=re.DOTALL)
    if "enum class ModuleDeviceClass : u8 { generic, entropy, block, network, display, input, audio, };" not in " ".join(abi.split()):
        raise ValueError("kernel SDK audio device class mismatch")
    code, directives = uapi_contract_directives(headers / "ok/uapi/audio.h", "OK_UAPI_AUDIO_H",
                                                ["#ifndef OK_UAPI_AUDIO_H", "#endif"], "audio")
    require_uapi_defines(directives, NATIVE_AUDIO_DEFINES, "audio")
    require_uapi_records(code, NATIVE_AUDIO_RECORDS, "audio")


WINDOW_VERSION = 3


def validate_window_build(manifest: dict) -> None:
    for key, value in (("kernel_sdk_abi", MODULE_ABI), ("window_version", WINDOW_VERSION)):
        if type(manifest.get(key)) is not int or manifest[key] != value:
            raise ValueError(f"window interface mismatch: expected {key} {value}")


WINDOW_DEFINES = {
    "OK_WINDOW_UAPI_VERSION": f"{WINDOW_VERSION}U",
    "OK_WINDOW_MAX_RECORD": "4096U",
    "OK_WINDOW_MAX_DESKTOPS": "9U",
    "OK_WINDOW_MAX_CONNECTIONS": "212U",
    "OK_WINDOW_MAX_WINDOWS": "64U",
    "OK_WINDOW_MAX_DESKTOP_WINDOWS": "256U",
    "OK_WINDOW_MAX_BUFFERS": "3U",
    "OK_WINDOW_MAX_DAMAGE": "16U",
    "OK_WINDOW_MAX_EDGE": "8192U",
    "OK_WINDOW_MAX_QUEUED": "256U",
    "OK_WINDOW_TEXT_CAPACITY": "256U",
    "OK_WINDOW_TYPE_CAPACITY": "64U",
    "OK_WINDOW_MAX_CLIPBOARD": "(1U << 20)",
    "OK_WINDOW_ROLE_MANAGER": "1U",
    "OK_WINDOW_ROLE_PROGRAM": "2U",
    "OK_WINDOW_ROLE_COMPOSITOR": "3U",
    "OK_WINDOW_ROLE_SHELL": "4U",
    "OK_WINDOW_ROLE_INPUT_METHOD": "5U",
    "OK_WINDOW_DESKTOP_GREETER": "1U",
    "OK_WINDOW_DESIGNATE_NEXT_OPEN": "1U",
    "OK_WINDOW_DESKTOP_SHOWN": "2U",
    "OK_WINDOW_DESKTOP_LOCKED": "4U",
    "OK_WINDOW_DESKTOP_LOCK_PENDING": "8U",
    "OK_WINDOW_DESKTOP_READY": "16U",
    "OK_WINDOW_DESKTOP_BLANKED": "32U",
    "OK_WINDOW_DESKTOP_SHELL_UNRESPONSIVE": "64U",
    "OK_WINDOW_DESKTOP_INPUT_METHOD": "128U",
    "OK_WINDOW_KIND_TOPLEVEL": "1U",
    "OK_WINDOW_KIND_POPUP": "2U",
    "OK_WINDOW_KIND_LAYER": "3U",
    "OK_WINDOW_KIND_CANDIDATE": "4U",
    "OK_WINDOW_CREATE_UNDECORATED": "1U",
    "OK_WINDOW_CREATE_GRABBED": "2U",
    "OK_WINDOW_CREATE_PASSIVE": "4U",
    "OK_WINDOW_SET_TITLE": "1U",
    "OK_WINDOW_SET_APPLICATION": "2U",
    "OK_WINDOW_SET_LIMITS": "4U",
    "OK_WINDOW_SET_STATE": "8U",
    "OK_WINDOW_SET_CURSOR": "16U",
    "OK_WINDOW_STATE_MINIMIZED": "1U",
    "OK_WINDOW_STATE_MAXIMIZED": "2U",
    "OK_WINDOW_CURSOR_ARROW": "0U",
    "OK_WINDOW_CURSOR_TEXT": "1U",
    "OK_WINDOW_CURSOR_HAND": "2U",
    "OK_WINDOW_CURSOR_WAIT": "3U",
    "OK_WINDOW_CURSOR_CROSS": "4U",
    "OK_WINDOW_CURSOR_MOVE": "5U",
    "OK_WINDOW_CURSOR_HORIZONTAL": "6U",
    "OK_WINDOW_CURSOR_VERTICAL": "7U",
    "OK_WINDOW_CURSOR_DIAGONAL": "8U",
    "OK_WINDOW_CURSOR_ANTIDIAGONAL": "9U",
    "OK_WINDOW_CURSOR_HIDDEN": "10U",
    "OK_WINDOW_FORMAT_XRGB8888": "1U",
    "OK_WINDOW_FORMAT_ARGB8888": "2U",
    "OK_WINDOW_BUFFER_SERVICE": "1U",
    "OK_WINDOW_EVENT_CONFIGURE": "1U",
    "OK_WINDOW_EVENT_CLOSE": "2U",
    "OK_WINDOW_EVENT_BUFFER_RELEASED": "3U",
    "OK_WINDOW_EVENT_DISMISSED": "4U",
    "OK_WINDOW_EVENT_DESKTOP_ENDED": "5U",
    "OK_WINDOW_EVENT_FOCUS": "6U",
    "OK_WINDOW_EVENT_KEY": "7U",
    "OK_WINDOW_EVENT_BUTTON": "8U",
    "OK_WINDOW_EVENT_POINTER": "9U",
    "OK_WINDOW_EVENT_WHEEL": "10U",
    "OK_WINDOW_EVENT_SYNC_LOST": "11U",
    "OK_WINDOW_EVENT_CLIPBOARD": "12U",
    "OK_WINDOW_EVENT_FRAME": "13U",
    "OK_WINDOW_EVENT_SCENE": "14U",
    "OK_WINDOW_EVENT_LOCKED": "15U",
    "OK_WINDOW_EVENT_DESKTOPS_CHANGED": "16U",
    "OK_WINDOW_EVENT_OUTPUT_CHANGED": "17U",
    "OK_WINDOW_EVENT_LIST_CHANGED": "18U",
    "OK_WINDOW_EVENT_TEXT_FIELD": "19U",
    "OK_WINDOW_EVENT_KEY_CONSUMED": "20U",
    "OK_WINDOW_EVENT_REPEAT_STOP": "21U",
    "OK_WINDOW_FIELD_BEGIN": "1U",
    "OK_WINDOW_FIELD_UPDATE": "2U",
    "OK_WINDOW_FIELD_END": "3U",
    "OK_WINDOW_FIELD_CHECK": "4U",
    "OK_WINDOW_KEY_FORWARD": "1U",
    "OK_WINDOW_KEY_CONSUME": "2U",
    "OK_WINDOW_KEY_DISPATCHED": "3U",
    "OK_WINDOW_MAX_INTERCEPTED": "64U",
    "OK_WINDOW_RELEASE_CANCELLED": "1U",
    "OK_WINDOW_MODIFIER_SHIFT": "1U",
    "OK_WINDOW_MODIFIER_CONTROL": "2U",
    "OK_WINDOW_MODIFIER_ALT": "4U",
    "OK_WINDOW_MODIFIER_SUPER": "8U",
    "OK_WINDOW_MODIFIER_CAPS_LOCK": "16U",
    "OK_WINDOW_MODIFIER_NUM_LOCK": "32U",
    "OK_WINDOW_MODIFIER_ALT_GR": "64U",
    "OK_WINDOW_ACTION_ACTIVATE": "1U",
    "OK_WINDOW_ACTION_MOVE": "2U",
    "OK_WINDOW_ACTION_RESIZE": "3U",
    "OK_WINDOW_EDGE_LEFT": "1U",
    "OK_WINDOW_EDGE_RIGHT": "2U",
    "OK_WINDOW_EDGE_TOP": "4U",
    "OK_WINDOW_EDGE_BOTTOM": "8U",
    "OK_WINDOW_TASK_ACTIVATE": "1U",
    "OK_WINDOW_TASK_MINIMIZE": "2U",
    "OK_WINDOW_TASK_CLOSE": "3U",
    "OK_WINDOW_MAX_LAYERS": "8U",
    "OK_WINDOW_MAX_PROGRAM_WINDOWS": "(OK_WINDOW_MAX_DESKTOP_WINDOWS - OK_WINDOW_MAX_LAYERS - 1U)",
    "OK_WINDOW_LAYER_BACKGROUND": "1U",
    "OK_WINDOW_LAYER_PANEL": "2U",
    "OK_WINDOW_LAYER_OVERLAY": "3U",
    "OK_WINDOW_LAYER_LOCK": "4U",
    "OK_WINDOW_KEYBOARD_NONE": "0U",
    "OK_WINDOW_KEYBOARD_ON_DEMAND": "1U",
    "OK_WINDOW_KEYBOARD_EXCLUSIVE": "2U",
    "OK_WINDOW_SCENE_FOCUSED": "1U",
    "OK_WINDOW_SCENE_UNDECORATED": "2U",
    "OK_WINDOW_SCENE_UNRESPONSIVE": "4U",
    "OK_WINDOW_IOC_CONNECT": "0x6f570001U",
    "OK_WINDOW_IOC_CREATE_DESKTOP": "0x6f570002U",
    "OK_WINDOW_IOC_END_DESKTOP": "0x6f570003U",
    "OK_WINDOW_IOC_SHOW_DESKTOP": "0x6f570004U",
    "OK_WINDOW_IOC_CREATE_WINDOW": "0x6f570005U",
    "OK_WINDOW_IOC_DESTROY_WINDOW": "0x6f570006U",
    "OK_WINDOW_IOC_SET_WINDOW": "0x6f570007U",
    "OK_WINDOW_IOC_CREATE_BUFFER": "0x6f570008U",
    "OK_WINDOW_IOC_DESTROY_BUFFER": "0x6f570009U",
    "OK_WINDOW_IOC_PRESENT": "0x6f57000aU",
    "OK_WINDOW_IOC_ACT": "0x6f57000bU",
    "OK_WINDOW_IOC_SET_SCREEN": "0x6f57000cU",
    "OK_WINDOW_IOC_LOCK": "0x6f57000dU",
    "OK_WINDOW_IOC_UNLOCK": "0x6f57000eU",
    "OK_WINDOW_IOC_SET_CLIPBOARD": "0x6f57000fU",
    "OK_WINDOW_IOC_GET_CLIPBOARD": "0x6f570010U",
    "OK_WINDOW_IOC_GET_SCENE": "0x6f570011U",
    "OK_WINDOW_IOC_FRAME_DONE": "0x6f570012U",
    "OK_WINDOW_IOC_GET_TITLE": "0x6f570013U",
    "OK_WINDOW_IOC_GET_DESKTOPS": "0x6f570014U",
    "OK_WINDOW_IOC_GET_OUTPUT": "0x6f570015U",
    "OK_WINDOW_IOC_SET_LAYER": "0x6f570016U",
    "OK_WINDOW_IOC_GET_TOPLEVEL": "0x6f570017U",
    "OK_WINDOW_IOC_TASK": "0x6f570018U",
    "OK_WINDOW_IOC_REPOSITION": "0x6f570019U",
    "OK_WINDOW_IOC_SET_TEXT_FIELD": "0x6f57001aU",
    "OK_WINDOW_IOC_RETURN_KEY": "0x6f57001bU",
    "OK_WINDOW_IOC_DESIGNATE_INPUT_METHOD": "0x6f57001cU",
    "OK_WINDOW_IOC_RETIRE_SHELL": "0x6f57001dU",
    "OK_WINDOW_IOC_GET_BUDGET": "0x6f57001eU",
    "OK_WINDOW_IOC_DESIGNATE_SHELL": "0x6f570021U",
}

WINDOW_RECORDS = {
    "ok_window_connect": "{ uint32_t size; uint32_t version; uint32_t role; uint32_t desktop; uint32_t reserved[4]; }",
    "ok_window_desktop": "{ uint32_t size; uint32_t uid; uint32_t flags; uint32_t desktop; }",
    "ok_window_designate": "{ uint32_t size; uint32_t desktop; uint32_t pid; uint32_t flags; }",
    "ok_window_retire_shell": "{ uint32_t size; uint32_t desktop; uint64_t shell; }",
    "ok_window_desktop_info": "{ uint32_t size; uint32_t desktop; uint32_t uid; uint32_t flags; uint32_t shell_pid; uint32_t reserved; uint64_t activity_ns; uint64_t shell; }",
    "ok_window_desktops": "{ uint32_t size; uint32_t count; struct ok_window_desktop_info entries[OK_WINDOW_MAX_DESKTOPS]; }",
    "ok_window_reposition": "{ uint32_t size; uint32_t window; int32_t x, y; uint32_t width, height; uint32_t token; }",
    "ok_window_create": "{ uint32_t size; uint32_t kind; uint32_t parent; uint32_t width; uint32_t height; int32_t x; int32_t y; uint32_t window; uint32_t flags; uint32_t serial; uint64_t field; }",
    "ok_window_set": "{ uint32_t size; uint32_t window; uint32_t fields; uint32_t state; uint32_t minimum_width; uint32_t minimum_height; uint32_t maximum_width; uint32_t maximum_height; uint32_t cursor; uint32_t reserved[3]; char title[OK_WINDOW_TEXT_CAPACITY]; char application[OK_WINDOW_TEXT_CAPACITY]; }",
    "ok_window_budget": "{ uint32_t size; uint32_t max_pixels; uint32_t available_pixels; uint32_t pair_pixels; uint32_t service_pixels; }",
    "ok_window_buffer": "{ uint32_t size; uint32_t window; uint32_t width; uint32_t height; uint32_t format; uint32_t flags; uint32_t buffer; uint32_t pitch; uint64_t length; uint64_t offset; }",
    "ok_window_rectangle": "{ uint32_t x; uint32_t y; uint32_t width; uint32_t height; }",
    "ok_window_present": "{ uint32_t size; uint32_t window; uint32_t buffer; uint32_t serial; uint32_t damage_count; uint32_t reserved[3]; struct ok_window_rectangle damage[OK_WINDOW_MAX_DAMAGE]; }",
    "ok_window_text_field": "{ uint32_t size; uint32_t window; uint64_t field; uint32_t action; uint32_t peer_pid; struct ok_window_rectangle caret; }",
    "ok_window_return_key": "{ uint32_t size; uint32_t serial; uint64_t field; uint32_t action; uint32_t reserved; }",
    "ok_window_event": "{ uint32_t size; uint32_t type; uint32_t window; uint32_t serial; int32_t values[4]; uint32_t modifiers; uint32_t milliseconds; uint32_t flags; uint32_t token; uint64_t field; }",
    "ok_window_screen": "{ uint32_t size; uint32_t width; uint32_t height; uint32_t title; uint32_t button; uint32_t border; uint32_t grip; uint32_t reserved; }",
    "ok_window_toplevel": "{ uint32_t size; uint32_t cursor; uint32_t window; uint32_t pid; uint32_t state; uint32_t flags; char application[OK_WINDOW_TEXT_CAPACITY]; char title[OK_WINDOW_TEXT_CAPACITY]; }",
    "ok_window_task": "{ uint32_t size; uint32_t window; uint32_t action; uint32_t reserved; }",
    "ok_window_layer": "{ uint32_t size; uint32_t window; uint32_t layer; uint32_t anchors; uint32_t width; uint32_t height; uint32_t left, right, top, bottom; uint32_t exclusive; uint32_t keyboard; uint32_t output, scale; }",
    "ok_window_output": "{ uint32_t size; uint32_t output; uint32_t scale; uint32_t width; uint32_t height; struct ok_window_rectangle work; uint32_t reserved; }",
    "ok_window_action": "{ uint32_t size; uint32_t window; uint32_t action; uint32_t serial; uint32_t edges; uint32_t reserved[3]; }",
    "ok_window_clipboard": "{ uint32_t size; uint32_t serial; uint32_t length; uint32_t item; uint64_t data; uint32_t reserved[2]; char type[OK_WINDOW_TYPE_CAPACITY]; }",
    "ok_window_scene_window": "{ uint32_t size; uint32_t window; uint32_t kind; uint32_t state; uint32_t flags; int32_t x; int32_t y; uint32_t width; uint32_t height; uint32_t format; uint32_t pitch; uint32_t picture; uint32_t title; uint32_t reserved; uint64_t length; uint64_t offset; uint32_t damage_count; uint32_t padding; struct ok_window_rectangle damage[OK_WINDOW_MAX_DAMAGE]; }",
    "ok_window_scene": "{ uint32_t size; uint32_t capacity; uint64_t windows; uint32_t serial; uint32_t desktop; uint32_t count; uint32_t cursor; int32_t pointer_x; int32_t pointer_y; uint32_t reserved[2]; }",
    "ok_window_frame": "{ uint32_t size; uint32_t serial; uint32_t milliseconds; uint32_t reserved; }",
    "ok_window_title": "{ uint32_t size; uint32_t window; uint32_t serial; uint32_t reserved; char title[OK_WINDOW_TEXT_CAPACITY]; }",
}

DISPLAY_DEFINES = {
    "OK_DISPLAY_UAPI_VERSION": "2",
    "OK_DISPLAY_PRESENT_EVENT": "2U",
    "OK_DISPLAY_EVENT_MODE_CHANGED": "3U",
    "OK_DISPLAY_IOC_PRESENT": "0x6f440004U",
}

DISPLAY_RECORDS = {
    "ok_display_present": "{ uint32_t size; uint32_t handle; uint32_t flags; uint32_t scene; uint64_t sequence; }",
}


def validate_window_profile(headers: Path) -> None:
    for name, defines, records in (("window", WINDOW_DEFINES, WINDOW_RECORDS),
                                   ("display", DISPLAY_DEFINES, DISPLAY_RECORDS)):
        guard = "OK_UAPI_" + name.upper() + "_H"
        code, directives = uapi_contract_directives(headers / (name + ".h"), guard,
                                                   ["#ifndef " + guard, "#endif"], name)
        if any(line.startswith("#pragma") or (line.startswith("#include") and line != "#include <stdint.h>")
               for line in directives):
            raise ValueError(f"kernel SDK {name} UAPI has unsupported layout directives")
        require_uapi_defines(directives, defines, name)
        require_uapi_records(code, records, name)


def validate_sdk(sdk: Path, arch: str, mode: str, compiler: Path | None = None) -> dict:
    sdk = sdk.resolve()
    manifest_path = sdk / "manifest.json"
    if not manifest_path.is_file():
        raise ValueError(f"kernel SDK missing: {manifest_path}; build 'xmake -b kernel-sdk' in ObfuscationKernel first")
    manifest = json.loads(manifest_path.read_text())
    # JSON booleans and floating values must not borrow Python's numeric
    # equality to impersonate exact schema or native module ABI identities.
    for field in ("schema", "abi_version"):
        if type(manifest.get(field)) is not int:
            raise ValueError(f"kernel SDK {field} must be an integer")
    expected = {"schema": 1, "abi_version": MODULE_ABI, "arch": arch, "mode": mode, "triple": ARCH_TRIPLES.get(arch)}
    for key, value in expected.items():
        if value is None or manifest.get(key) != value:
            raise ValueError(f"kernel SDK {key} mismatch: expected {value!r}, found {manifest.get(key)!r}")
    if not manifest.get("kernel_version"):
        raise ValueError("kernel SDK has no kernel version")
    for name, expected_profile in (("native_udp_profile", NATIVE_UDP_PROFILE),
                                    ("linux_udp_profile", LINUX_UDP_PROFILE),
                           ("native_udp_connected_profile", CONNECTED_UDP_PROFILE)):
        if manifest.get(name) != expected_profile:
            raise ValueError("kernel SDK UDP profile mismatch: " + name)
    for name, expected_profile in (("native_tcp_profile", NATIVE_TCP_PROFILE),
                                    ("linux_tcp_profile", LINUX_TCP_PROFILE),
                                    ("native_tcp_accept_profile", NATIVE_TCP_ACCEPT_PROFILE),
                                    ("linux_tcp_accept_profile", LINUX_TCP_ACCEPT_PROFILE)):
        if manifest.get(name) != expected_profile:
            raise ValueError("kernel SDK TCP profile mismatch: " + name)
    for name, expected_profile in (("native_shared_file_profile", NATIVE_SHARED_FILE_PROFILE),
                                    ("linux_shared_file_profile", LINUX_SHARED_FILE_PROFILE)):
        if manifest.get(name) != expected_profile:
            raise ValueError("kernel SDK shared-file profile mismatch: " + name)
    for name in ("native_futex_wake_operation_profile", "linux_futex_wake_operation_profile"):
        if manifest.get(name) != FUTEX_WAKE_OPERATION_PROFILE:
            raise ValueError("kernel SDK futex wake-operation profile mismatch: " + name)
    for name in ("native_futex_requeue_profile", "linux_futex_requeue_profile"):
        if manifest.get(name) != FUTEX_REQUEUE_PROFILE:
            raise ValueError("kernel SDK futex requeue profile mismatch: " + name)
    for name in ("native_unix_pathname_profile", "linux_unix_pathname_profile"):
        if manifest.get(name) != UNIX_PATHNAME_PROFILE:
            raise ValueError("kernel SDK UNIX pathname profile mismatch: " + name)
    if manifest.get("ext4_directory_create_profile") != DIRECTORY_CREATE_PROFILE:
        raise ValueError("kernel SDK directory-create profile mismatch")
    if manifest.get("ext4_common_opening_profile") != COMMON_PROFILE:
        raise ValueError("kernel SDK common-opening profile mismatch")
    compiler_metadata = manifest.get("compiler")
    if (not isinstance(compiler_metadata, dict) or compiler_metadata.get("family") != "gcc" or
            not isinstance(compiler_metadata.get("version"), str) or
            not re.fullmatch(r"[0-9]+(?:\.[0-9]+)*", compiler_metadata["version"])):
        raise ValueError("kernel SDK requires an explicit GCC compiler family and version")
    if manifest.get("ext4_ordered_data_profile") != "bounded-mounted-dirty-existing-file-v1":
        raise ValueError("kernel SDK mounted-dirty ordered-data profile mismatch")
    if manifest.get("ext4_directory_rename_profile") != "bounded-mounted-dirty-same-dir-absent-fit-or-relocate-ordered-home-v2":
        raise ValueError("kernel SDK ordered-home directory-rename profile mismatch")
    if manifest.get("ext4_empty_create_profile") != "bounded-mounted-dirty-empty-regular-initial-attrs-ordered-home-v1":
        raise ValueError("kernel SDK ordered-home empty-create profile mismatch")
    if manifest.get("ext4_first_data_profile") != "bounded-mounted-dirty-fresh-empty-first-block-ordered-home-v1":
        raise ValueError("kernel SDK ordered-home first-data profile mismatch")
    if manifest.get("ext4_next_data_profile") != "bounded-mounted-dirty-aligned-inline-next-block-ordered-home-v1":
        raise ValueError("kernel SDK ordered-home next-data profile mismatch")
    for field in ("cxxflags", "asflags", "ldflags", "defines"):
        flags = manifest.get(field)
        if not isinstance(flags, list) or not all(isinstance(flag, str) for flag in flags):
            raise ValueError(f"kernel SDK has invalid or missing {field}")
    # The native C++ layout version does not imply the ordinary signal service.
    # Older SDK exports had the same layouts with that service disabled.
    if manifest.get("native_signal_profile") != "bounded-bootcpu-v1":
        raise ValueError("kernel SDK requires native_signal_profile bounded-bootcpu-v1")
    if manifest.get("native_init_profile") != "designated-pid1-native-linux-adoption-v2":
        raise ValueError("kernel SDK requires native_init_profile designated-pid1-native-linux-adoption-v2")
    if manifest.get("native_console_input_profile") != NATIVE_CONSOLE_INPUT_PROFILE:
        raise ValueError("kernel SDK native console input profile mismatch")
    if manifest.get("native_persistent_sync_profile") != NATIVE_PERSISTENT_SYNC_PROFILE:
        raise ValueError("kernel SDK persistent sync profile mismatch")
    if manifest.get("native_mount_info_profile") != NATIVE_MOUNT_INFO_PROFILE:
        raise ValueError("kernel SDK mount inventory profile mismatch")
    if manifest.get("native_power_profile") != NATIVE_POWER_PROFILE:
        raise ValueError("kernel SDK native power profile mismatch")
    if manifest.get("native_sessions_profile") != NATIVE_SESSIONS_PROFILE:
        raise ValueError("kernel SDK native sessions profile mismatch")
    if manifest.get("native_group_signal_profile") != NATIVE_GROUP_SIGNAL_PROFILE:
        raise ValueError("kernel SDK native group signal profile mismatch")
    if manifest.get("native_console_control_profile") != NATIVE_CONSOLE_CONTROL_PROFILE:
        raise ValueError("kernel SDK native console control profile mismatch")
    if manifest.get("native_pty_profile") != NATIVE_PTY_PROFILE:
        raise ValueError("kernel SDK native PTY profile mismatch")
    if manifest.get("native_tty_profile") != NATIVE_TTY_PROFILE:
        raise ValueError("kernel SDK native TTY profile mismatch")
    if manifest.get("native_job_control_profile") != NATIVE_JOB_CONTROL_PROFILE:
        raise ValueError("kernel SDK native job control profile mismatch")
    if manifest.get("native_metadata_profile") != NATIVE_METADATA_PROFILE:
        raise ValueError("kernel SDK native metadata profile mismatch")
    validate_terminal_reboot_backend(manifest, arch)
    validate_terminal_poweroff_backend(manifest, arch)
    if manifest.get("boot_archive_directory_profile") != BOOT_ARCHIVE_DIRECTORY_PROFILE:
        raise ValueError("kernel SDK boot archive directory profile mismatch")
    if manifest.get("native_credentials_profile") != NATIVE_CREDENTIALS_PROFILE:
        raise ValueError("kernel SDK native credentials profile mismatch")
    if manifest.get("native_termination_profile") != NATIVE_TERMINATION_PROFILE:
        raise ValueError("kernel SDK native termination profile mismatch")
    runtime_defines = [flag for flag in manifest["defines"]
                       if flag.split("=", 1)[0] == "OK_NATIVE_SIGNAL_RUNTIME"]
    if runtime_defines != ["OK_NATIVE_SIGNAL_RUNTIME"]:
        raise ValueError("kernel SDK native signal profile contradicts runtime definition")
    controls = {"OK_NATIVE_SIGNAL_RUNTIME", "OK_ENABLE_TEST_POINTS", "OK_PRIVATE_SIGNAL_DELIVERY_FIXTURE"}
    for name in controls - {"OK_NATIVE_SIGNAL_RUNTIME"}:
        values = [flag for flag in manifest["defines"] if flag.split("=", 1)[0] == name]
        if values and values != [name]:
            raise ValueError("kernel SDK diagnostics require one canonical bare definition")
    cpp_options = signal_macro_options(manifest["cxxflags"])
    asm_options = signal_macro_options(manifest["asflags"])
    if any(action == "U" and name.split("=", 1)[0] in controls
           for action, name in cpp_options + asm_options):
        raise ValueError("kernel SDK signal macro override contradicts exported capability")
    if any(name.split("=", 1)[0] in controls for _, name in cpp_options):
        raise ValueError("kernel SDK runtime and diagnostics must use canonical exported defines")
    assembly_controls = [name for _, name in asm_options if name.split("=", 1)[0] in controls]
    if (len(assembly_controls) != len(set(assembly_controls)) or
            any(name not in manifest["defines"] for name in assembly_controls)):
        raise ValueError("kernel SDK assembly admission for runtime/diagnostics contradicts exported defines")
    asm_runtime = [(action, name) for action, name in asm_options
                   if name.split("=", 1)[0] == "OK_NATIVE_SIGNAL_RUNTIME"]
    if asm_runtime != ([("D", "OK_NATIVE_SIGNAL_RUNTIME")] if arch == "mips64" else []):
        raise ValueError("kernel SDK runtime assembly admission differs from architecture profile")
    defined = {flag.split("=", 1)[0] for flag in manifest["defines"]}
    for action, name in cpp_options + asm_options:
        if action == "D": defined.add(name.split("=", 1)[0])
    if "OK_PRIVATE_SIGNAL_DELIVERY_FIXTURE" in defined and (
            mode != "debug" or "OK_ENABLE_TEST_POINTS" not in defined):
        raise ValueError("kernel SDK private diagnostics require Debug test points")
    if mode == "release":
        diagnostics = {"OK_ENABLE_TEST_POINTS", "OK_PRIVATE_SIGNAL_DELIVERY_FIXTURE"}
        if defined & diagnostics:
            raise ValueError("kernel SDK Release exposes private signal or test-point diagnostics")
    image_format = manifest.get("image_format")
    if image_format not in {"bios-disk", "elf", "linux-image", "arm32-linux-image"}:
        raise ValueError(f"unsupported kernel image format: {image_format}")
    if (arch == "arm32") != (image_format == "arm32-linux-image"):
        raise ValueError("arm32 requires the ARM-only arm32-linux-image format")
    files = manifest.get("files", {})
    required = {"lib/libokernel.a", "lib/libokernel_boot.a", "boot/linker.ld", "image/kernel.bin", "image/kernel.elf", "include/ok/uapi/syscall.h", "include/ok/core/module.hpp"}
    required.update({"include/ok/display/device.hpp", "include/ok/display/seat.hpp",
                     "include/ok/uapi/input.h", "include/ok/uapi/display.h"})
    required.add("include/" + TASK_TABLE_HEADER)
    required.update(COMMON_HEADERS)
    required.add("include/ok/uapi/signal.h")
    required.update("include/" + name for name in NATIVE_CREDENTIALS_HEADERS)
    required.update("include/" + name for name in BOOT_ARCHIVE_DIRECTORY_PROFILE_HEADERS)
    required.update("include/" + name for name in NATIVE_CONSOLE_INPUT_HEADERS)
    required.update("include/" + name for name in NATIVE_PERSISTENT_SYNC_HEADERS)
    required.update("include/" + name for name in NATIVE_MOUNT_INFO_HEADERS)
    required.update("include/" + name for name in NATIVE_POWER_HEADERS)
    required.update("include/" + name for name in NATIVE_METADATA_HEADERS)
    required.update("include/" + name for name in NATIVE_SESSIONS_HEADERS)
    required.update("include/" + name for name in NATIVE_GROUP_SIGNAL_HEADERS)
    required.update("include/" + name for name in NATIVE_CONSOLE_CONTROL_HEADERS)
    required.update("include/" + name for name in NATIVE_PTY_HEADERS)
    required.update("include/" + name for name in NATIVE_TTY_HEADERS)
    required.update("include/" + name for name in NATIVE_JOB_CONTROL_HEADERS)
    required.update("include/" + name for name in DIRECTORY_CREATE_PROFILE_HEADERS)
    required.update("include/" + name for name in UDP_PROFILE_HEADERS)
    required.update("include/" + name for name in TCP_PROFILE_HEADERS)
    required.update("include/" + name for name in SHARED_FILE_PROFILE_HEADERS)
    required.update("include/" + name for name in UNIX_PATHNAME_PROFILE_HEADERS)
    required.update("include/" + name for name in FUTEX_WAKE_OPERATION_PROFILE_HEADERS)
    required.update("include/" + name for name in FUTEX_REQUEUE_PROFILE_HEADERS)
    required.update(NATIVE_MODULE_HEADERS)
    if manifest.get("native_audio_profile") != NATIVE_AUDIO_PROFILE:
        raise ValueError(f"kernel SDK requires native_audio_profile {NATIVE_AUDIO_PROFILE}")
    required.update("include/" + name for name in NATIVE_AUDIO_HEADERS)
    required.add("module/exports.txt")
    if image_format == "bios-disk":
        required.add("boot/boot16.bin")
    if not required.issubset(files):
        raise ValueError(f"kernel SDK manifest is missing artifacts: {sorted(required - files.keys())}")
    for relative, digest in files.items():
        artifact = (sdk / relative).resolve()
        if not artifact.is_relative_to(sdk):
            raise ValueError(f"kernel SDK artifact escapes SDK root: {relative}")
        if not artifact.is_file():
            raise ValueError(f"kernel SDK artifact is missing: {relative}")
        if hashlib.sha256(artifact.read_bytes()).hexdigest() != digest:
            raise ValueError(f"kernel SDK artifact checksum mismatch: {relative}")
    if image_format == "bios-disk":
        bios_payload_capacity(manifest, (sdk / "boot/boot16.bin").read_bytes())
    validate_uapi_version(sdk / "include/ok/uapi/syscall.h")
    validate_module_abi(sdk / "include/ok/core/module.hpp")
    limits = scheduler_limits(sdk / "include", files)
    for name in ("include/ok/uapi/window.h", "include/ok/uapi/display.h"):
        if name not in files:
            raise ValueError(f"kernel SDK UAPI missing from manifest: {name}")
    validate_window_profile(sdk / "include/ok/uapi")
    validate_module_profile(manifest)
    module_exports(sdk, arch)
    validate_driver_interfaces(sdk / "include")
    validate_common_profile(sdk)
    validate_udp_profile(sdk / "include")
    validate_tcp_profile(sdk / "include")
    validate_shared_file_profile(sdk / "include")
    validate_unix_pathname_profile(sdk / "include")
    validate_directory_create_profile(sdk / "include")
    validate_futex_wake_operation_profile(sdk / "include")
    validate_futex_requeue_profile(sdk / "include", waiter_capacity=limits["OK_SDK_MAX_PROCESSES"])
    validate_native_credentials_profile(sdk / "include")
    validate_boot_archive_directory_profile(sdk / "include")
    validate_native_console_input_profile(sdk / "include")
    validate_native_persistent_sync_profile(sdk / "include")
    validate_native_mount_info_profile(sdk / "include")
    validate_native_power_profile(sdk / "include")
    validate_native_metadata_profile(sdk / "include")
    validate_native_sessions_profile(sdk / "include", limits["OK_SDK_MAX_PROCESSES"])
    validate_native_group_signal_profile(sdk / "include", limits["OK_SDK_MAX_PROCESSES"])
    validate_native_console_control_profile(sdk / "include", limits["OK_SDK_MAX_PROCESSES"])
    validate_native_pty_profile(sdk / "include")
    validate_native_audio_profile(sdk / "include")
    validate_native_tty_profile(sdk / "include", limits["OK_SDK_MAX_PROCESSES"])
    validate_native_job_control_profile(sdk / "include", limits["OK_SDK_MAX_PROCESSES"])
    validate_native_termination_profile(sdk / "include")
    if image_format == "arm32-linux-image":
        validate_arm32_image((sdk / "image/kernel.bin").read_bytes())
    if compiler:
        triple = subprocess.check_output([str(compiler), "-dumpmachine"], text=True).strip()
        version = subprocess.check_output([str(compiler), "-dumpfullversion"], text=True).strip()
        if triple != manifest["triple"] or version != manifest["compiler"]["version"]:
            raise ValueError(f"C++ module ABI requires SDK compiler {manifest['triple']} GCC {manifest['compiler']['version']}; got {triple} GCC {version}")
    return manifest


def capacity_contract(sdk: Path, manifest: dict) -> dict:
    """Record the exact validated export and the limits compiled into consumers."""
    data = (sdk / "manifest.json").read_bytes()
    if json.loads(data) != manifest:
        raise ValueError("kernel SDK manifest changed after validation")
    return {"kernel_sdk_manifest_sha256": hashlib.sha256(data).hexdigest(),
            "scheduler_limits": scheduler_limits(sdk / "include", manifest["files"])}


IMAGE_SDK_PREFIX = "OK_DISTRO_SDK_V1:"


def image_sdk_identity(arch: str, mode: str, contract: dict) -> str:
    digest = contract.get("kernel_sdk_manifest_sha256")
    limits = contract.get("scheduler_limits")
    keys = ("OK_SDK_MAX_PROCESSES", "OK_SDK_MAX_PROCESS_FDS")
    if (arch not in ARCH_TRIPLES or mode not in ("debug", "release") or
            not isinstance(digest, str) or not re.fullmatch("[0-9a-f]{64}", digest) or
            not isinstance(limits, dict) or set(limits) != set(keys) or
            any(type(limits[key]) is not int or not 0 < limits[key] < 2**31 for key in keys)):
        raise ValueError("missing or invalid scheduler capacity provenance")
    return IMAGE_SDK_PREFIX + ":".join([arch, mode, digest, *(str(limits[key]) for key in keys)])


def verify_image_sdk(image: Path, arch: str, mode: str, contract: dict) -> None:
    expected = image_sdk_identity(arch, mode, contract).encode("ascii")
    data = image.read_bytes()
    if data.count(b"\0" + IMAGE_SDK_PREFIX.encode("ascii")) != 1 or b"\0" + expected + b"\0" not in data:
        raise ValueError("distribution image SDK identity or scheduler limits mismatch")


def assemble_image(elf: Path, output: Path, sdk: Path, image_format: str, objcopy: Path | None) -> None:
    if image_format not in {"bios-disk", "elf", "linux-image", "arm32-linux-image"}:
        raise ValueError(f"unsupported kernel image format: {image_format}")
    output.parent.mkdir(parents=True, exist_ok=True)
    if image_format == "elf":
        shutil.copy2(elf, output)
        return
    if objcopy is None:
        raise ValueError("non-ELF image requires --objcopy")
    payload_path = output.with_name(output.stem + "_payload.bin")
    subprocess.run([str(objcopy), "-O", "binary", str(elf), str(payload_path)], check=True)
    payload = payload_path.read_bytes()
    if image_format == "arm32-linux-image":
        validate_arm32_image(payload)
        output.write_bytes(payload)
        return
    if image_format == "linux-image":
        output.write_bytes(payload)
        return
    boot_sector = (sdk / "boot/boot16.bin").read_bytes()
    manifest = json.loads((sdk / "manifest.json").read_text())
    capacity = bios_payload_capacity(manifest, boot_sector)
    if len(payload) > capacity:
        raise ValueError(f"kernel payload too large: {len(payload)} > {capacity}")
    output.write_bytes(boot_sector + payload + bytes(capacity - len(payload)))


NATIVE_MODULE_PROFILE = "okmod-elf-rel-v1"
NATIVE_MODULE_HEADERS = ("include/ok/core/module_abi.hpp", "include/ok/core/module_loader.hpp",
                         "include/ok/arch/pci_config.hpp", "include/ok/display/device.hpp",
                         "include/ok/interrupt/platform.hpp", "include/ok/core/extension.hpp")
DRIVER_SERVICES = ("ok::arch::pci_config_read", "ok::arch::pci_config_write",
                   "ok::arch::pci_config_update", "ok::display::settle_rescue_console",
                   "ok::native_module_register_shutdown", "ok::interrupt::bind_device_irq",
                   "ok::interrupt::unbind_device_irq", "ok::interrupt::bind_input_irq",
                   "ok::interrupt::unbind_input_irq")
X86_DRIVER_SERVICES = ("ok::interrupt::bind_ps2_irqs", "ok::interrupt::unbind_ps2_irqs",
                       "ok::interrupt::isa_irq_line")
# Both names existed before the driver owned its binding and framing state.
DRIVER_SIGNATURES = {"ok::interrupt::count_device_wait": "_ZN2ok9interrupt17count_device_waitERNS0_16DeviceCompletionE",
                     "ok::display::lend_rescue_input": "_ZN2ok7display17lend_rescue_inputEbRNS0_10Ps2FramingE"}
NATIVE_MODULE_MAGIC = 0x4F4B4D44  # "OKMD"
NATIVE_MODULE_MAX_SYMBOLS = 16384  # The kernel loader's bound (src/core/module_elf.hpp, max_symbols).
ELF_MACHINES = {"i386": (3, 1, 1), "x86_64": (62, 2, 1), "aarch64": (183, 2, 1), "arm32": (40, 1, 1),
                "rv64": (243, 2, 1), "rv32": (243, 1, 1), "loongarch64": (258, 2, 1), "mips": (8, 1, 2),
                "mips64": (8, 2, 2), "ppc": (20, 1, 2)}


def validate_module_profile(manifest: dict) -> None:
    """The native module build contract: profile, flag lists and the export list artifact."""
    if manifest.get("module_profile") != NATIVE_MODULE_PROFILE:
        raise ValueError(f"kernel SDK native module profile must be {NATIVE_MODULE_PROFILE}")
    for field in ("module_cxxflags", "module_ldflags"):
        flags = manifest.get(field)
        if type(flags) is not list or any(type(flag) is not str or not flag for flag in flags):
            raise ValueError(f"kernel SDK {field} must be a list of flags")
    if manifest.get("module_exports") != "module/exports.txt":
        raise ValueError("kernel SDK native module export list must be module/exports.txt")


def validate_driver_interfaces(headers: Path) -> None:
    device = shared_file_contract_code((headers / "ok/display/device.hpp").read_text())
    device = " ".join(device.split())
    for marker in ('constexpr std::string_view input_interface{"ok.input.device.v2"};',
                   "enum class InputOrigin : u8 { poll, interrupt };",
                   "struct InputSample { InputRecord record{}; InputOrigin origin{};",
                   "virtual usize poll(std::span<InputSample> events) = 0;", "void report_loss()"):
        if marker not in device:
            raise ValueError(f"SDK{MODULE_ABI} input interface mismatch: {marker}")
    extension = shared_file_contract_code((headers / "ok/core/extension.hpp").read_text())
    for name in ("shutdown_storage_capability", "shutdown_storage_preflight", "shutdown_storage_seal",
                 "shutdown_capability", "shutdown_transmit_idle", "shutdown_preflight", "shutdown_stop_producers"):
        if not re.search(rf"^\s*virtual Status {name}\([^;]*\) = 0;", extension, re.M):
            raise ValueError(f"SDK{MODULE_ABI} shutdown interface mismatch: {name}")


def module_exports(sdk: Path, arch: str) -> set[str]:
    names = (sdk / "module/exports.txt").read_text().splitlines()
    if not names or any(not name or name != name.strip() for name in names) or len(names) != len(set(names)):
        raise ValueError("kernel SDK module export list is empty, blank or repeats a name")
    # Check qualified names here. package_module checks the compiler's exact
    # imports, including the profile-specific argument types.
    for service, symbol in DRIVER_SIGNATURES.items():
        if symbol not in names:
            raise ValueError(f"kernel SDK module export list is missing {service}")
    for service in DRIVER_SERVICES + (X86_DRIVER_SERVICES if arch in ("i386", "x86_64") else ()):
        prefix = "_ZN" + "".join(f"{len(part)}{part}" for part in service.split("::")) + "E"
        if not any(name.startswith(prefix) for name in names):
            raise ValueError(f"kernel SDK module export list is missing {service}")
    return set(names)


def module_descriptor(module: Path, arch: str) -> tuple[str, int]:
    """(name, ABI) from the .ok_module descriptor of one ELF relocatable object."""
    data = module.read_bytes()
    machine, elf_class, encoding = ELF_MACHINES[arch]
    if data[:4] != b"\x7fELF" or data[4] != elf_class or data[5] != encoding:
        raise ValueError(f"{module.name} is not an ELF object of the {arch} profile")
    order = "<" if encoding == 1 else ">"
    wide = elf_class == 2
    kind, found_machine = struct.unpack_from(order + "HH", data, 16)
    if kind != 1 or found_machine != machine:
        raise ValueError(f"{module.name} is not an ELF relocatable object for {arch}")
    shoff = struct.unpack_from(order + ("Q" if wide else "I"), data, 40 if wide else 32)[0]
    entsize, count, names = struct.unpack_from(order + "HHH", data, 58 if wide else 46)
    sections = []
    for index in range(count):
        at = shoff + index * entsize
        if wide:
            name, _, _, _, offset, size = struct.unpack_from(order + "IIQQQQ", data, at)
        else:
            name, _, _, _, offset, size = struct.unpack_from(order + "IIIIII", data, at)
        sections.append((name, offset, size))
    table = sections[names][1]
    descriptor = [s for s in sections if data[table + s[0]:data.index(b"\0", table + s[0])] == b".ok_module"]
    if len(descriptor) != 1 or descriptor[0][2] < 80:
        raise ValueError(f"{module.name} has no single .ok_module descriptor")
    offset = descriptor[0][1]
    magic, abi, _size, flags = struct.unpack_from(order + "IIII", data, offset)
    if magic != NATIVE_MODULE_MAGIC or flags != 0:
        raise ValueError(f"{module.name} descriptor magic or flags are invalid")
    raw = data[offset + 16:offset + 64]
    if b"\0" not in raw:
        raise ValueError(f"{module.name} descriptor name is unterminated")
    return raw[:raw.index(b"\0")].decode(), abi


def module_symbol_count(module: Path, arch: str) -> int:
    """Entries of the symbol table of one ELF object."""
    data = module.read_bytes()
    _, elf_class, encoding = ELF_MACHINES[arch]
    order, wide = "<" if encoding == 1 else ">", elf_class == 2
    shoff = struct.unpack_from(order + ("Q" if wide else "I"), data, 40 if wide else 32)[0]
    entsize, count = struct.unpack_from(order + "HH", data, 58 if wide else 46)
    total = 0
    for index in range(count):
        at = shoff + index * entsize
        if struct.unpack_from(order + "I", data, at + 4)[0] == 2:  # SHT_SYMTAB
            total += struct.unpack_from(order + ("Q" if wide else "I"), data, at + (32 if wide else 20))[0] // (24 if wide else 16)
    return total


def package_module(sdk: Path, manifest: dict, compiler: Path, name: str, objects: list[Path], out: Path) -> None:
    """`ld -r` the objects into one native module and check it against this SDK before it ships."""
    tools = compiler.parent
    triple = manifest["triple"]
    out.parent.mkdir(parents=True, exist_ok=True)
    staged = out.with_name(out.name + ".new")
    # Debug information stays in the objects; the boot archive carries code.
    subprocess.run([str(tools / f"{triple}-ld"), "-r", "--strip-debug", *manifest["module_ldflags"], "-o", str(staged),
                    *map(str, objects)], check=True)
    # The mips64 assembler keeps the compiler's debug labels (`$L` names) as
    # symbols, about a hundred for each real one, and the loader bounds them.
    # Local symbols that a relocation names stay.
    if manifest["arch"] == "mips64":
        subprocess.run([str(tools / f"{triple}-objcopy"), "--discard-all", str(staged)], check=True)
    symbols = module_symbol_count(staged, manifest["arch"])
    if symbols > NATIVE_MODULE_MAX_SYMBOLS:
        raise ValueError(f"module {name} has {symbols} symbols, the kernel loads at most {NATIVE_MODULE_MAX_SYMBOLS}")
    found, abi = module_descriptor(staged, manifest["arch"])
    if found != name or abi != manifest["abi_version"]:
        raise ValueError(f"{staged.name} describes module {found!r} ABI {abi}, expected {name!r} ABI {manifest['abi_version']}")
    listing = subprocess.run([str(tools / f"{triple}-nm"), "-u", str(staged)], check=True, capture_output=True,
                             text=True).stdout
    imports = {line.split()[-1] for line in listing.splitlines() if line.strip()}
    exports = module_exports(sdk, manifest["arch"])
    missing = sorted(imports - exports)
    if missing:
        raise ValueError(f"module {name} imports symbols the kernel does not export: {', '.join(missing)}")
    # Kernel state that header-inline code shares (inline variables, emitted
    # weak "V" or unique "u" in every object that uses them) must bind to the
    # kernel's definition, which the loader does for exported names only; a
    # private copy would split the lock records, check counters or services.
    defined = subprocess.run([str(tools / f"{triple}-nm"), "--defined-only", str(staged)], check=True,
                             capture_output=True, text=True).stdout
    private = sorted(module_private_kernel_state(defined) - exports)
    if private:
        raise ValueError(f"module {name} keeps a private copy of kernel state the kernel does not export: "
                         f"{', '.join(private)}")
    staged.replace(out)


def module_private_kernel_state(listing: str) -> set[str]:
    """The vague-linkage objects of the kernel's namespace an `nm --defined-only` listing defines."""
    names = set()
    for line in listing.splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[1] in ("V", "u") and fields[2].startswith("_ZN2ok"):
            names.add(fields[2])
    return names


def require_fat_filesystem(manifest: dict) -> None:
    """The distribution storage extension needs the optional mounted FAT API."""
    required = {"include/ok/fs/fat.hpp", "include/ok/fs/fat_fs.hpp"}
    if not required.issubset(manifest.get("files", {})):
        raise ValueError("kernel SDK lacks mounted FAT32/exFAT artifacts; export a fresh matching SDK")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("validate", "assemble", "module", "limits", "identity"))
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--arch", required=True)
    parser.add_argument("--mode", required=True)
    parser.add_argument("--compiler", type=Path)
    parser.add_argument("--require-fat-filesystem", action="store_true")
    parser.add_argument("--verify-image-sdk", action="store_true")
    parser.add_argument("--elf", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--objcopy", type=Path)
    parser.add_argument("--name", help="module: the descriptor name the module must carry")
    parser.add_argument("--object", type=Path, action="append", default=[], help="module: an input object")
    args = parser.parse_args()
    try:
        manifest = validate_sdk(args.sdk, args.arch, args.mode, args.compiler)
        if args.require_fat_filesystem:
            require_fat_filesystem(manifest)
        if args.command == "identity":
            print(image_sdk_identity(args.arch, args.mode, capacity_contract(args.sdk, manifest)))
            return
        if args.command == "limits":
            limits = scheduler_limits(args.sdk / "include", manifest["files"])
            print(" ".join(f"{name}={value}" for name, value in limits.items()))
            return
        if args.command == "assemble":
            if args.elf is None or args.out is None:
                parser.error("assemble requires --elf and --out")
            assemble_image(args.elf, args.out, args.sdk, manifest["image_format"], args.objcopy)
            if args.verify_image_sdk:
                verify_image_sdk(args.out, args.arch, args.mode, capacity_contract(args.sdk, manifest))
        if args.command == "module":
            if args.compiler is None or args.name is None or args.out is None or not args.object:
                parser.error("module requires --compiler, --name, --out and at least one --object")
            package_module(args.sdk.resolve(), manifest, args.compiler, args.name, args.object, args.out)
            print(f"[native-module] {args.name}: {args.out}")
        print(f"[kernel-sdk] {args.arch}/{args.mode} version={manifest['kernel_version']} verified: {args.sdk}")
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"kernel SDK error: {exc}\n")


if __name__ == "__main__":
    main()
