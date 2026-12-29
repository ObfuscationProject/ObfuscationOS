"""Artifact contract tests independent of an installed cross compiler."""
from __future__ import annotations

import hashlib
import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from kernel_sdk import (module_exports, NATIVE_PROCESS_JOBS_DEFINES, NATIVE_AUDIO_HEADERS, NATIVE_AUDIO_DEFINES, NATIVE_AUDIO_RECORDS,
                        scheduler_limits, TASK_TABLE_HEADER, RESOURCES_HEADER, FILE_LIMITS_HEADER,
                        ARCH_TRIPLES, EXTENDED_BIOS_PAYLOAD_CAPACITY, LARGE_BIOS_PAYLOAD_CAPACITY,
                        LEGACY_BIOS_PAYLOAD_CAPACITY, assemble_image,
                        validate_arm32_image, validate_sdk, UDP_PROFILE_HEADER, UDP_PROFILE_HEADERS,
                        NATIVE_UDP_PROFILE, LINUX_UDP_PROFILE, CONNECTED_UDP_PROFILE,
                        TCP_PROFILE_HEADER, TCP_PROFILE_HEADERS, NATIVE_TCP_PROFILE, LINUX_TCP_PROFILE,
                        NATIVE_TCP_ACCEPT_PROFILE, LINUX_TCP_ACCEPT_PROFILE,
                        SHARED_FILE_PROFILE_HEADER, SHARED_FILE_PROFILE_HEADERS,
                        NATIVE_SHARED_FILE_PROFILE, LINUX_SHARED_FILE_PROFILE,
                        UNIX_PATHNAME_PROFILE_HEADER, UNIX_PATHNAME_PROFILE_HEADERS, UNIX_PATHNAME_PROFILE,
                        DIRECTORY_CREATE_PROFILE_HEADER, DIRECTORY_CREATE_PROFILE_HEADERS, DIRECTORY_CREATE_PROFILE,
                        FUTEX_WAKE_OPERATION_PROFILE_HEADER, FUTEX_WAKE_OPERATION_PROFILE_HEADERS,
                        FUTEX_WAKE_OPERATION_PROFILE, FUTEX_REQUEUE_PROFILE_HEADER,
                        FUTEX_REQUEUE_PROFILE_HEADERS, FUTEX_REQUEUE_PROFILE,
                        NATIVE_CREDENTIALS_PROFILE, NATIVE_CREDENTIALS_HEADERS,
                        NATIVE_CREDENTIALS_DEFINES, BOOT_ARCHIVE_DIRECTORY_PROFILE,
                        BOOT_ARCHIVE_DIRECTORY_PROFILE_HEADER, BOOT_ARCHIVE_DIRECTORY_PROFILE_HEADERS,
                        NATIVE_CONSOLE_INPUT_PROFILE_HEADER, NATIVE_CONSOLE_INPUT_HEADERS,
                        NATIVE_PERSISTENT_SYNC_PROFILE_HEADER, NATIVE_PERSISTENT_SYNC_HEADERS,
                        NATIVE_POWER_PROFILE_HEADER, NATIVE_POWER_HEADERS, NATIVE_MOUNT_INFO_HEADERS,
                        NATIVE_MOUNT_INFO_PROFILE_HEADER, NATIVE_METADATA_PROFILE_HEADER,
                        NATIVE_METADATA_HEADERS, NATIVE_METADATA_PROFILE, NATIVE_SESSIONS_PROFILE,
                        NATIVE_SESSIONS_HEADERS, NATIVE_SESSIONS_PROFILE_HEADER,
                        NATIVE_GROUP_SIGNAL_PROFILE, NATIVE_GROUP_SIGNAL_PROFILE_HEADER, NATIVE_GROUP_SIGNAL_HEADERS,
                        NATIVE_CONSOLE_CONTROL_PROFILE, NATIVE_CONSOLE_CONTROL_PROFILE_HEADER, NATIVE_CONSOLE_CONTROL_HEADERS,
                        NATIVE_PTY_PROFILE, NATIVE_PTY_PROFILE_HEADER, NATIVE_PTY_HEADERS,
                        NATIVE_TTY_PROFILE, NATIVE_TTY_PROFILE_HEADER, NATIVE_TTY_HEADERS,
                        NATIVE_JOB_CONTROL_PROFILE, NATIVE_JOB_CONTROL_PROFILE_HEADER, NATIVE_JOB_CONTROL_HEADERS)

UNIX_PATHNAME_HEADER = 'inline constexpr std::string_view native_unix_pathname_profile = "bootcpu-ram-pathname-stream-owned-queue-direct-v1";\ninline constexpr std::string_view linux_unix_pathname_profile = "bootcpu-ram-pathname-stream-owned-queue-direct-v1";\ninline constexpr u32 unix_pathname_module_abi = 107;\ninline constexpr usize unix_pathname_endpoint_capacity = 512;\ninline constexpr usize unix_pathname_backlog_capacity = 16;\ninline constexpr usize unix_pathname_address_capacity = 110;\ninline constexpr usize unix_pathname_text_capacity = 107;\ninline constexpr usize unix_pathname_peer_credentials_bytes = 12;\n'

DIRECTORY_CREATE_HEADER = 'inline constexpr std::string_view ext4_directory_create_profile = "bounded-journalled-single-block-directory-create-ordered-free-init-v2";\ninline constexpr u32 ext4_directory_create_module_abi = 107;\ninline constexpr usize ext4_directory_create_home_capacity = 8;\ninline constexpr usize ext4_directory_create_owner_buffers = 9;\n'

BOOT_ARCHIVE_DIRECTORY_HEADER = ('#pragma once\n#include "ok/core/types.hpp"\n#include <string_view>\n'
    'namespace ok::fs\n{\n'
    'inline constexpr std::string_view boot_archive_directory_profile = "root-owned-ram-exact-sticky-sgid-v1";\n'
    'inline constexpr u32 boot_archive_directory_mode_mask = 03777;\n'
    'inline constexpr u32 boot_archive_regular_mode_mask = 0777;\n} // namespace ok::fs\n')

CONSOLE_INPUT_HEADER = ('#pragma once\n#include "ok/core/types.hpp"\n#include <string_view>\n'
    'namespace ok::sched\n{\n'
    'inline constexpr std::string_view native_console_input_profile = "pid1-issued-epoch-fork-exec-leader-revoke-ntty-compat-default-v2";\n'
    'inline constexpr u32 native_console_epoch_limit = 0x3fffffff;\n} // namespace ok::sched\n')
CONSOLE_INPUT_DEFINITIONS = (
    ('OK_NATIVE_CONSOLE_LEASE_VERSION', '1'), ('OK_CONSOLE_EPOCH_MAX', '0x3fffffffU'),
    ('OK_SYS_CONSOLE_CLAIM', '1028ULL'), ('OK_SYS_CONSOLE_REVOKE', '1029ULL'),
    ('OK_SYS_CONSOLE_FLUSH', '1030ULL'))

PERSISTENT_SYNC_HEADER = ('#pragma once\n#include "ok/core/types.hpp"\n#include <string_view>\n'
    'namespace ok::fs\n{\n'
    'inline constexpr std::string_view native_persistent_sync_profile = "retained-linked-mounted-ordered-journal-device-flush-v1";\n'
    'inline constexpr u32 native_persistent_sync_version = 1;\n} // namespace ok::fs\n')
PERSISTENT_SYNC_DEFINITIONS = (('OK_NATIVE_PERSISTENT_SYNC_VERSION', '1'),
                              ('OK_SYS_SYNC_PERSISTENT', '1031ULL'))

POWER_HEADER = ('#pragma once\n#include "ok/core/types.hpp"\n#include <string_view>\n'
    'namespace ok::user\n{\n'
    'inline constexpr std::string_view native_power_profile = "original-init-scalar-prepare-queued-commit-v1";\n'
    'inline constexpr u32 native_power_version = 1;\n'
    'inline constexpr u32 native_power_token_limit = 0x3fffffff;\n} // namespace ok::user\n')
POWER_DEFINITIONS = (
    ('OK_NATIVE_POWER_VERSION', '1'), ('OK_POWER_TOKEN_MAX', '0x3fffffffU'),
    ('OK_POWER_HALT', '1U'), ('OK_POWER_REBOOT', '2U'), ('OK_POWER_POWEROFF', '3U'),
    ('OK_SYS_POWER_PREPARE', '1032ULL'), ('OK_SYS_POWER_COMMIT', '1033ULL'))

METADATA_HEADER = '#pragma once\n#include "ok/core/types.hpp"\n#include <string_view>\nnamespace ok::user\n{\ninline constexpr std::string_view native_metadata_profile = "checked-mode-root-owner-u32-v1";\ninline constexpr u32 native_metadata_version = 1;\ninline constexpr u32 native_metadata_module_abi = 107;\n} // namespace ok::user\n'
METADATA_DEFINITIONS = (('OK_NATIVE_METADATA_VERSION', '1'), ('OK_SYS_CHMOD', '90ULL'), ('OK_SYS_FCHMOD', '91ULL'), ('OK_SYS_CHOWN', '92ULL'), ('OK_SYS_FCHOWN', '93ULL'), ('OK_SYS_FCHOWNAT', '260ULL'), ('OK_SYS_FCHMODAT', '268ULL'), ('OK_AT_EMPTY_PATH', '0x1000U'), ('OK_AT_SYMLINK_NOFOLLOW', '0x0100U'))

EXPECTED_CREDENTIALS_PROFILE = 'bootcpu-single-live-thread-real-effective-saved-v1'
EXPECTED_CREDENTIALS_HEADERS = ('ok/uapi/syscall.h', 'ok/user/native_credentials.hpp',
                               'ok/user/credential_change.hpp', 'ok/user/linux_credentials.hpp',
                               'ok/sched/scheduler.hpp')
CREDENTIALS_DEFINITIONS = (
    ('OK_NATIVE_CREDENTIALS_VERSION', '1'), ('OK_SYS_SETUID', '105ULL'),
    ('OK_SYS_SETGID', '106ULL'), ('OK_SYS_SETREUID', '113ULL'),
    ('OK_SYS_SETREGID', '114ULL'), ('OK_SYS_SETRESUID', '117ULL'),
    ('OK_SYS_GETRESUID', '118ULL'), ('OK_SYS_SETRESGID', '119ULL'),
    ('OK_SYS_GETRESGID', '120ULL'), ('OK_ID_UNCHANGED', 'UINT32_C(0xffffffff)'))
UAPI_HEADER = ('#ifndef OK_UAPI_SYSCALL_H\n#define OK_UAPI_SYSCALL_H\n#include <stdint.h>\n'
               '#define OK_UAPI_VERSION_MAJOR 0\n#define OK_UAPI_VERSION_MINOR 24\n'
               '#define OK_UAPI_VERSION_PATCH 0\n'
               '#define OK_SYS_FORK 57ULL\n#define OK_SYS_POLL 7ULL\n#define OK_SYS_WAIT4 61ULL\n'
               '#define OK_SYS_CHILD_EVENTS 1036ULL\n#define OK_NATIVE_CHILD_EVENTS_VERSION 1U\n' +
               ''.join(f'#define {name} {value}\n' for name, value in NATIVE_PROCESS_JOBS_DEFINES.items()) +
               ''.join('#define ' + name + ' ' + value + '\n'
                       for name, value in CREDENTIALS_DEFINITIONS + CONSOLE_INPUT_DEFINITIONS +
                                          PERSISTENT_SYNC_DEFINITIONS + POWER_DEFINITIONS + METADATA_DEFINITIONS) + '#endif\n')

MOUNT_INFO_HEADER = '#pragma once\n#include "ok/core/types.hpp"\n#include <string_view>\nnamespace ok::fs\n{\ninline constexpr std::string_view native_mount_snapshot_profile = "global-nine-slot-read-only-derived-generation-v1";\ninline constexpr u32 native_mount_snapshot_version = 1;\ninline constexpr u32 native_mount_snapshot_slots = 9;\ninline constexpr u32 native_mount_snapshot_path_bytes = 256;\ninline constexpr u32 native_mount_snapshot_wire_bytes = 288;\n} // namespace ok::fs\n'
MOUNT_INFO_UAPI = '#define OK_NATIVE_MOUNT_INFO_VERSION 1\n#define OK_MOUNT_INFO_CAPACITY 9U\n#define OK_MOUNT_INFO_PATH_CAPACITY 256U\n#define OK_MOUNT_STATE_UNUSED 0U\n#define OK_MOUNT_STATE_UNDERLYING_RAM 1U\n#define OK_MOUNT_STATE_BORROWED 2U\n#define OK_MOUNT_STATE_OWNED_PROVIDER 3U\n#define OK_MOUNT_STATE_OWNED_RAM 4U\n#define OK_MOUNT_STATE_DETACHED 5U\n#define OK_SYS_MOUNT_INFO 1034ULL\nstruct ok_mount_info\n{\n    uint32_t version;\n    uint32_t size;\n    uint32_t generation;\n    uint32_t slot;\n    uint32_t capacity;\n    uint32_t state;\n    uint32_t parent_id;\n    uint32_t path_length;\n    char path[OK_MOUNT_INFO_PATH_CAPACITY];\n};\n'
UAPI_HEADER = UAPI_HEADER.replace("#endif", MOUNT_INFO_UAPI + "#endif")

def invalid_credentials_sources():
    """Rehashing a misleading header must not turn it into an admitted UAPI."""
    for name, value in CREDENTIALS_DEFINITIONS:
        line = '#define ' + name + ' ' + value + '\n'
        yield 'absent ' + name, UAPI_HEADER.replace(line, '')
        yield 'wrong ' + name, UAPI_HEADER.replace(line, '#define ' + name + ' 0\n')
        yield 'duplicate ' + name, UAPI_HEADER.replace('#endif', line + '#endif')
        yield 'function replacement ' + name, UAPI_HEADER.replace(
            line, '#define ' + name + '(value) ' + value + '\n')
        yield 'function duplicate ' + name, UAPI_HEADER.replace(
            '#endif', '#define ' + name + '() ' + value + '\n#endif')
        yield 'conditional ' + name, UAPI_HEADER.replace(line, '#if 0\n' + line + '#endif\n')
        yield 'quoted ' + name, UAPI_HEADER.replace(line, 'const char text[] = "' + line.rstrip() + '";\n')
        yield 'continued comment ' + name, UAPI_HEADER.replace(line, '// hidden definition\\\n' + line)
    for directive in ('#define UINT32_C(value) 0', '#define UINT32_C 0',
                      '#define UINT32_C(value) value', '#define OK_UAPI_SYSCALL_H(value) 0'):
        yield directive, UAPI_HEADER.replace('#endif', directive + '\n#endif')
    yield 'quoted contract', 'const char text[] = R"contract(\n' + UAPI_HEADER + ')contract";\n'
    yield 'comment contract', '/*\n' + UAPI_HEADER + '*/\n'
    yield 'conditional contract', '#if 0\n' + UAPI_HEADER + '#endif\n'
    yield 'digraph conditional', '%:if 0\n' + UAPI_HEADER + '%:endif\n'
    yield 'trigraph continuation', '// hidden contract??/\n' + UAPI_HEADER
TERMINATION_HEADER = '#ifndef OK_UAPI_SIGNAL_H\n#define OK_UAPI_SIGNAL_H\n#define OK_SIGKILL 9\n#define OK_SIGTERM 15\n#define OK_NATIVE_SIGNAL_MAX 64\n#define OK_NATIVE_TERMINATION_VERSION 1\n#endif\n'
COMMON_HEADER = 'inline constexpr std::string_view ext4_common_opening_profile = "serialized-common-eight-family-directory-create-ordered-free-init-zero-refill-optional-revoke-legacy-v4";\ninline constexpr u32 ext4_common_module_abi = 107;\ninline constexpr u32 ext4_common_session_counter_bits = 64;\n'


UDP_HEADER = 'inline constexpr std::string_view native_udp_profile = "bootcpu-static-peer-ipv4-polling-captured-connected-zero-send-v3";\ninline constexpr std::string_view linux_udp_profile = "bootcpu-static-peer-ipv4-captured-connected-zero-send-v3";\ninline constexpr std::string_view native_udp_connected_profile = "bounded-static-peer-association-zero-destination-output-v2";\ninline constexpr u32 native_udp_module_abi = 107;\ninline constexpr usize native_udp_socket_capacity = 16;\ninline constexpr usize native_udp_queue_capacity = 2;\ninline constexpr usize native_udp_datagram_capacity = 1472;\ninline constexpr usize native_udp_frame_capacity = 1514;\n'


TCP_HEADER = 'inline constexpr std::string_view native_tcp_profile = "bootcpu-static-peer-ipv4-captured-nonblocking-immediate-v1";\ninline constexpr std::string_view linux_tcp_profile = "bootcpu-direct-static-peer-ipv4-captured-nonblocking-immediate-v1";\ninline constexpr std::string_view native_tcp_accept_profile = "bootcpu-explicit-ipv4-captured-nonblocking-reserved-accept-v1";\ninline constexpr std::string_view linux_tcp_accept_profile = "bootcpu-direct-explicit-ipv4-captured-nonblocking-reserved-accept-v1";\ninline constexpr u32 native_tcp_module_abi = 107;\ninline constexpr usize native_tcp_stream_capacity = 192;\ninline constexpr usize native_tcp_connection_capacity = 160;\ninline constexpr usize native_tcp_listener_capacity = 32;\ninline constexpr usize native_tcp_backlog_capacity = 64;\ninline constexpr usize native_tcp_send_capacity = 16384;\ninline constexpr usize native_tcp_receive_capacity = 16384;\ninline constexpr usize native_tcp_segment_capacity = 1460;\ninline constexpr usize native_tcp_poll_budget = 8;\n'


SHARED_FILE_HEADER = 'inline constexpr std::string_view native_shared_file_profile = "bootcpu-volatile-sealed-size-write-eager-pages-v3";\ninline constexpr std::string_view linux_shared_file_profile = "bootcpu-volatile-sealed-size-write-eager-pages-v3";\ninline constexpr u32 native_shared_file_module_abi = 107;\ninline constexpr usize native_shared_file_page_size = 4096;\ninline constexpr u32 native_shared_file_supported_seals = 15;\n'


FUTEX_WAKE_OPERATION_HEADER = 'inline constexpr std::string_view native_futex_wake_operation_profile = "kernel-lock-atomic-word-two-key-private-anonymous-shared-signed-wrap-legacy-count-v2";\ninline constexpr std::string_view linux_futex_wake_operation_profile = "kernel-lock-atomic-word-two-key-private-anonymous-shared-signed-wrap-legacy-count-v2";\ninline constexpr u32 native_futex_wake_operation_module_abi = 107;\ninline constexpr usize native_futex_wake_operation_word_bits = 32;\ninline constexpr usize native_futex_wake_operation_operand_bits = 12;\ninline constexpr usize native_futex_wake_operation_shift_bits = 5;\ninline constexpr usize native_futex_wake_operation_arithmetic_count = 5;\ninline constexpr usize native_futex_wake_operation_comparison_count = 6;\ninline constexpr usize native_futex_wake_operation_wake_passes = 2;\ninline constexpr usize native_futex_wake_operation_key_domains = 2;\ninline constexpr usize native_futex_wake_operation_nonpositive_wake_minimum = 1;\ninline constexpr u32 native_futex_wake_operation_smp_atomic = 1;\ninline constexpr u32 native_futex_wake_operation_file_backed = 0;\ninline constexpr u32 native_futex_wake_operation_cross_process_clone_vm = 0;\n'


PROCESS_CAPACITY = 1024
DESCRIPTOR_CAPACITY = 64

FUTEX_REQUEUE_HEADER = 'inline constexpr std::string_view native_futex_requeue_profile = "kernel-lock-atomic-compare-nonpi-read-keys-signed-counts-exact-origin-ticket-sequence-owned-transfer-v2";\ninline constexpr std::string_view linux_futex_requeue_profile = "kernel-lock-atomic-compare-nonpi-read-keys-signed-counts-exact-origin-ticket-sequence-owned-transfer-v2";\ninline constexpr u32 native_futex_requeue_module_abi = 107;\ninline constexpr usize native_futex_requeue_word_bits = 32;\ninline constexpr usize native_futex_requeue_operation_count = 2;\ninline constexpr usize native_futex_requeue_linux_operation = 3;\ninline constexpr usize native_futex_cmp_requeue_linux_operation = 4;\ninline constexpr usize native_futex_requeue_private_flag = 128;\ninline constexpr usize native_futex_requeue_key_domains = 2;\ninline constexpr usize native_futex_requeue_waiter_capacity = %d;\ninline constexpr usize native_futex_requeue_sequence_bits = 64;\ninline constexpr u32 native_futex_requeue_original_continuation_preserved = 1;\ninline constexpr u32 native_futex_requeue_same_key_sequence_preserved = 1;\ninline constexpr u32 native_futex_requeue_zero_wake_minimum = 0;\ninline constexpr u32 native_futex_requeue_signed_negative_counts_rejected = 1;\ninline constexpr u32 native_futex_requeue_transfer_pin_owners_retained = 1;\ninline constexpr u32 native_futex_requeue_smp_atomic = 1;\ninline constexpr u32 native_futex_requeue_priority_inheritance = 0;\ninline constexpr u32 native_futex_requeue_realtime_priority = 0;\ninline constexpr u32 native_futex_requeue_file_backed = 0;\ninline constexpr u32 native_futex_requeue_cross_process_clone_vm = 0;\n' % PROCESS_CAPACITY

SESSIONS_HEADER = '#pragma once\n#include "ok/core/types.hpp"\n#include <string_view>\nnamespace ok::user\n{\ninline constexpr std::string_view native_sessions_profile = "bootcpu-serialized-process-group-session-console-pty-jobctl-lifecycle-v4";\ninline constexpr u32 native_sessions_version = 4;\ninline constexpr u32 native_sessions_module_abi = 107;\ninline constexpr u32 native_sessions_pid_bits = 32;\ninline constexpr u32 native_sessions_process_capacity = %d;\ninline constexpr u32 native_sessions_fork_inherits = 1;\ninline constexpr u32 native_sessions_exec_preserves = 1;\ninline constexpr u32 native_sessions_reparent_preserves = 1;\ninline constexpr u32 native_sessions_controlling_tty = 1;\ninline constexpr u32 native_sessions_ctty_derived = 1;\ninline constexpr u32 native_sessions_orphaned_group_hup = 1;\ninline constexpr u32 native_sessions_pty = 1;\ninline constexpr u32 native_sessions_job_control = 1;\n} // namespace ok::user\n' % PROCESS_CAPACITY
GROUP_SIGNAL_HEADER = '#pragma once\n#include "ok/core/types.hpp"\n#include <string_view>\nnamespace ok::user\n{\ninline constexpr std::string_view native_group_signal_profile = "bootcpu-signed32-current-negative-pgid-probe-all-signals-stop-continue-orphan-hupcont-same-session-cont-partial-v3";\ninline constexpr u32 native_group_signal_version = 3;\ninline constexpr u32 native_group_signal_module_abi = 107;\ninline constexpr u32 native_group_signal_pid_bits = 32;\ninline constexpr u32 native_group_signal_process_capacity = %d;\ninline constexpr u32 native_group_signal_current_group = 1;\ninline constexpr u32 native_group_signal_negative_group = 1;\ninline constexpr u32 native_group_signal_probe = 1;\ninline constexpr u32 native_group_signal_term = 15;\ninline constexpr u32 native_group_signal_kill = 9;\ninline constexpr u32 native_group_signal_deferred_fatal = 1;\ninline constexpr u32 native_group_signal_partial_success = 1;\ninline constexpr u32 native_group_signal_default_actions = 1;\ninline constexpr u32 native_group_signal_same_session_continue = 1;\ninline constexpr u32 native_group_signal_orphan_hangup = 1;\ninline constexpr u32 native_group_signal_broadcast = 0;\ninline constexpr u32 native_group_signal_stop_continue = 1;\ninline constexpr u32 native_group_signal_controlling_tty = 1;\ninline constexpr u32 native_group_signal_job_control = 1;\ninline constexpr u32 native_group_signal_smp = 0;\n} // namespace ok::user\n' % PROCESS_CAPACITY
SESSIONS_DEFINITIONS = (("OK_NATIVE_SESSIONS_VERSION", "4"), ("OK_SYS_SETPGID", "109ULL"), ("OK_SYS_GETPGRP", "111ULL"), ("OK_SYS_SETSID", "112ULL"), ("OK_SYS_GETPGID", "121ULL"), ("OK_SYS_GETSID", "124ULL"), ("OK_ESRCH", "3"))
UAPI_HEADER = UAPI_HEADER.replace("#endif", "".join("#define " + n + " " + v + "\n" for n,v in SESSIONS_DEFINITIONS) + "#endif")

CONSOLE_CONTROL_HEADER = '#pragma once\n#include "ok/core/types.hpp"\n#include <string_view>\nnamespace ok::user\n{\ninline constexpr std::string_view native_console_control_profile = "bootcpu-lease-epoch-explicit-console-pty-session-foreground-sigttin-sigttou-pid32-ioctl-v2";\ninline constexpr u32 native_console_control_version = 2;\ninline constexpr u32 native_console_control_module_abi = 107;\ninline constexpr u32 native_console_control_serialized_boot_cpu = 1;\ninline constexpr u32 native_console_control_lease_epoch = 1;\ninline constexpr u32 native_console_control_explicit_acquire = 1;\ninline constexpr u32 native_console_control_original_lease_session_leader = 1;\ninline constexpr u32 native_console_control_foreground_read = 1;\ninline constexpr u32 native_console_control_background_eio = 0;\ninline constexpr u32 native_console_control_background_sigttin = 1;\ninline constexpr u32 native_console_control_background_sigttou = 1;\ninline constexpr u32 native_console_control_same_session_background_control = 1;\ninline constexpr u32 native_console_control_zombie_group_until_reap = 1;\ninline constexpr u32 native_console_control_pid_bytes = 4;\ninline constexpr u32 native_console_control_native_uniform_requests = 1;\ninline constexpr u32 native_console_control_linux_generated_requests = 1;\ninline constexpr u32 native_console_control_auto_open_acquire = 1;\ninline constexpr u32 native_console_control_console_auto_open_acquire = 0;\ninline constexpr u32 native_console_control_dev_tty = 1;\ninline constexpr u32 native_console_control_noctty_open = 1;\ninline constexpr u32 native_console_control_force_steal = 0;\ninline constexpr u32 native_console_control_empty_foreground_replaced = 0;\ninline constexpr u32 native_console_control_pty = 1;\ninline constexpr u32 native_console_control_termios = 1;\ninline constexpr u32 native_console_control_stop_continue = 1;\ninline constexpr u32 native_console_control_job_control = 1;\ninline constexpr u32 native_console_control_smp = 0;\n} // namespace ok::user\n'
CONSOLE_CONTROL_DEFINITIONS = (('OK_NATIVE_CONSOLE_CONTROL_VERSION', '2'), ('OK_SYS_IOCTL', '16ULL'), ('OK_TIOCSCTTY', '0x540eU'), ('OK_TIOCGSID', '0x5429U'), ('OK_TIOCGPGRP', '0x540fU'), ('OK_TIOCSPGRP', '0x5410U'), ('OK_EBADF', '9'), ('OK_EACCES', '13'), ('OK_EFAULT', '14'), ('OK_EIO', '5'), ('OK_EPERM', '1'), ('OK_ENOTTY', '25'), ('OK_EOPNOTSUPP', '95'))
UAPI_HEADER = UAPI_HEADER.replace("#endif", "".join("#define " + n + " " + v + "\n" for n,v in CONSOLE_CONTROL_DEFINITIONS) + "#endif")

PTY_HEADER = '#pragma once\n#include "ok/core/types.hpp"\n#include <string_view>\nnamespace ok::user\n{\ninline constexpr std::string_view native_pty_profile = "bootcpu-native-pair-devpts-counted-endpoints-ntty-hangup-v2";\ninline constexpr u32 native_pty_version = 2;\ninline constexpr u32 native_pty_module_abi = 107;\ninline constexpr u32 native_pty_pair_capacity = 8;\ninline constexpr u32 native_pty_queue_capacity = 4096;\ninline constexpr u32 native_pty_canonical_capacity = 4096;\ninline constexpr u32 native_pty_echo_capacity = 512;\ninline constexpr u32 native_pty_generation_bits = 64;\ninline constexpr u32 native_pty_descriptor_bytes = 4;\ninline constexpr u32 native_pty_pair_output_bytes = 8;\ninline constexpr u32 native_pty_serialized_boot_cpu = 1;\ninline constexpr u32 native_pty_raw = 1;\ninline constexpr u32 native_pty_retained_ofd_waits = 1;\ninline constexpr u32 native_pty_unconditional_hangup = 1;\ninline constexpr u32 native_pty_slave_master_closed_poll_error = 1;\ninline constexpr u32 native_pty_master_slave_closed_poll_error = 0;\ninline constexpr u32 native_pty_open_counts = 1;\ninline constexpr u32 native_pty_dormant_slave_read_block = 1;\ninline constexpr u32 native_pty_master_slave_closed_eio = 1;\ninline constexpr u32 native_pty_ptmx_hangup_discard = 1;\ninline constexpr u32 native_pty_raw_hangup_drain = 1;\ninline constexpr u32 native_pty_scm_rights = 0;\ninline constexpr u32 native_pty_linux_creation = 1;\ninline constexpr u32 native_pty_slave_reopen = 1;\ninline constexpr u32 native_pty_termios = 1;\ninline constexpr u32 native_pty_controlling_terminal = 1;\ninline constexpr u32 native_pty_terminal_signals = 1;\ninline constexpr u32 native_pty_job_control = 1;\ninline constexpr u32 native_pty_devpts = 1;\ninline constexpr u32 native_pty_smp = 0;\n} // namespace ok::user\n'
PTY_DEFINITIONS = (('OK_SYS_PTY_PAIR', '1035ULL'), ('OK_NATIVE_PTY_PAIR_VERSION', '1U'), ('OK_NATIVE_PTY_NONBLOCK', '0x0800U'), ('OK_NATIVE_PTY_CLOEXEC', '0x080000U'))
UAPI_HEADER = UAPI_HEADER.replace("#endif", "".join("#define " + n + " " + v + "\n" for n, v in PTY_DEFINITIONS) + "#endif")

TTY_HEADER = '#pragma once\n#include "ok/core/types.hpp"\n#include <string_view>\nnamespace ok::user\n{\ninline constexpr std::string_view native_tty_profile = "bootcpu-ntty-template-console-pts8-devfs-ptmx-tty-console-v1";\ninline constexpr u32 native_tty_version = 1;\ninline constexpr u32 native_tty_module_abi = 107;\ninline constexpr u32 native_tty_serialized_boot_cpu = 1;\ninline constexpr u32 native_tty_terminal_capacity = 9;\ninline constexpr u32 native_tty_pts_capacity = 8;\ninline constexpr u32 native_tty_pts_major = 136;\ninline constexpr u32 native_tty_read_capacity = 4096;\ninline constexpr u32 native_tty_echo_capacity = 512;\ninline constexpr u32 native_tty_master_queue_capacity = 4096;\ninline constexpr u32 native_tty_signal_outbox_capacity = 8;\ninline constexpr u32 native_tty_console_write_limit = 65536;\ninline constexpr u32 native_tty_native_termios_bytes = 36;\ninline constexpr u32 native_tty_native_nccs = 19;\ninline constexpr u32 native_tty_winsize_bytes = 8;\ninline constexpr u32 native_tty_linux_codec_revision = 3;\ninline constexpr u32 native_tty_canonical = 1;\ninline constexpr u32 native_tty_echo = 1;\ninline constexpr u32 native_tty_isig = 1;\ninline constexpr u32 native_tty_opost = 1;\ninline constexpr u32 native_tty_iutf8 = 1;\ninline constexpr u32 native_tty_vmin_vtime = 1;\ninline constexpr u32 native_tty_pty_vtime = 1;\ninline constexpr u32 native_tty_pty_ixon = 1;\ninline constexpr u32 native_tty_console_compat_default = 1;\ninline constexpr u32 native_tty_console_vtime = 0;\ninline constexpr u32 native_tty_console_vhangup = 0;\ninline constexpr u32 native_tty_console_ixon = 0;\ninline constexpr u32 native_tty_parity = 0;\ninline constexpr u32 native_tty_ixany_ixoff = 0;\ninline constexpr u32 native_tty_imaxbel = 0;\ninline constexpr u32 native_tty_case_mapping = 0;\ninline constexpr u32 native_tty_vdiscard = 0;\ninline constexpr u32 native_tty_baud_reprogramming = 0;\ninline constexpr u32 native_tty_dev_tty = 1;\ninline constexpr u32 native_tty_dev_console = 1;\ninline constexpr u32 native_tty_dev_ptmx = 1;\ninline constexpr u32 native_tty_pts_mode = 0620;\ninline constexpr u32 native_tty_pts_owner_opener = 1;\ninline constexpr u32 native_tty_grantpt_noop = 1;\ninline constexpr u32 native_tty_locked_listed = 1;\ninline constexpr u32 native_tty_separate_devpts_mount = 0;\ninline constexpr u32 native_tty_stat_rdev_linux = 1;\ninline constexpr u32 native_tty_stat_rdev_native = 0;\ninline constexpr u32 native_tty_tiocgptpeer = 0;\ninline constexpr u32 native_tty_packet_mode = 0;\ninline constexpr u32 native_tty_tiocsti = 0;\ninline constexpr u32 native_tty_termios2 = 0;\ninline constexpr u32 native_tty_smp = 0;\n} // namespace ok::user\n'
TTY_DEFINITIONS = (('OK_NATIVE_TTY_VERSION', '1'), ('OK_TCGETS', '0x5401U'), ('OK_TCSETS', '0x5402U'), ('OK_TCSETSW', '0x5403U'), ('OK_TCSETSF', '0x5404U'), ('OK_TCSBRK', '0x5409U'), ('OK_TCFLSH', '0x540bU'), ('OK_TIOCGWINSZ', '0x5413U'), ('OK_TIOCSWINSZ', '0x5414U'), ('OK_FIONREAD', '0x541bU'), ('OK_TIOCNOTTY', '0x5422U'), ('OK_TIOCGPTN', '0x80045430U'), ('OK_TIOCSPTLCK', '0x40045431U'), ('OK_PTS_MAJOR', '136U'), ('OK_PTS_CAPACITY', '8U'), ('OK_O_NOCTTY', '0x0100U'), ('OK_EINTR', '4'), ('OK_ENXIO', '6'), ('OK_ENOSPC', '28'))
UAPI_HEADER = UAPI_HEADER.replace("#endif", "".join("#define " + n + " " + v + "\n" for n, v in TTY_DEFINITIONS) + "#endif")
TERMIOS_DEFINITIONS = (('OK_VINTR', '0'), ('OK_VQUIT', '1'), ('OK_VERASE', '2'), ('OK_VKILL', '3'), ('OK_VEOF', '4'), ('OK_VTIME', '5'), ('OK_VMIN', '6'), ('OK_VSWTC', '7'), ('OK_VSTART', '8'), ('OK_VSTOP', '9'), ('OK_VSUSP', '10'), ('OK_VEOL', '11'), ('OK_VREPRINT', '12'), ('OK_VDISCARD', '13'), ('OK_VWERASE', '14'), ('OK_VLNEXT', '15'), ('OK_VEOL2', '16'), ('OK_ICRNL', '0x00000100U'), ('OK_IXON', '0x00000400U'), ('OK_IUTF8', '0x00004000U'), ('OK_OPOST', '0x00000001U'), ('OK_ONLCR', '0x00000004U'), ('OK_CS8', '0x00000030U'), ('OK_CREAD', '0x00000080U'), ('OK_HUPCL', '0x00000400U'), ('OK_CLOCAL', '0x00000800U'), ('OK_B38400', '0x0000000fU'), ('OK_B115200', '0x00001002U'), ('OK_ISIG', '0x00000001U'), ('OK_ICANON', '0x00000002U'), ('OK_ECHO', '0x00000008U'), ('OK_ECHOE', '0x00000010U'), ('OK_ECHOK', '0x00000020U'), ('OK_ECHONL', '0x00000040U'), ('OK_NOFLSH', '0x00000080U'), ('OK_TOSTOP', '0x00000100U'), ('OK_ECHOCTL', '0x00000200U'), ('OK_ECHOKE', '0x00000800U'), ('OK_IEXTEN', '0x00008000U'), ('OK_TCIFLUSH', '0'), ('OK_TCOFLUSH', '1'), ('OK_TCIOFLUSH', '2'))
TERMIOS_UAPI = ('#ifndef OK_UAPI_TERMIOS_H\n#define OK_UAPI_TERMIOS_H\n#include <stdint.h>\n#define OK_NCCS 19\n'
                'struct ok_termios {\n    uint32_t c_iflag;\n    uint32_t c_oflag;\n    uint32_t c_cflag;\n    uint32_t c_lflag;\n'
                '    uint8_t c_line;\n    uint8_t c_cc[OK_NCCS];\n};\n'
                'struct ok_winsize {\n    uint16_t ws_row;\n    uint16_t ws_col;\n    uint16_t ws_xpixel;\n    uint16_t ws_ypixel;\n};\n'
                '#ifdef __cplusplus\nstatic_assert(sizeof(struct ok_termios) == 36, "size");\n#else\n'
                '_Static_assert(sizeof(struct ok_termios) == 36, "size");\n#endif\n' +
                ''.join('#define ' + n + ' ' + v + '\n' for n, v in TERMIOS_DEFINITIONS) + '#endif\n')

JOB_CONTROL_HEADER = '#pragma once\n#include "ok/core/types.hpp"\n#include <string_view>\nnamespace ok::user\n{\ninline constexpr std::string_view native_job_control_profile = "bootcpu-overlay-stop-cont-wuntraced-wcontinued-pgrp-wait-nocldstop-owed-kernel-v1";\ninline constexpr u32 native_job_control_version = 1;\ninline constexpr u32 native_job_control_module_abi = 107;\ninline constexpr u32 native_job_control_serialized_boot_cpu = 1;\ninline constexpr u32 native_job_control_process_capacity = %d;\ninline constexpr u32 native_job_control_signal_max = 64;\ninline constexpr u32 native_job_control_owed_kernel_records = %d;\ninline constexpr u32 native_job_control_sigaction_bytes = 24;\ninline constexpr u32 native_job_control_cld_stopped = 5;\ninline constexpr u32 native_job_control_cld_continued = 6;\ninline constexpr u32 native_job_control_stop_overlay = 1;\ninline constexpr u32 native_job_control_wait_untraced = 1;\ninline constexpr u32 native_job_control_wait_continued = 1;\ninline constexpr u32 native_job_control_group_wait = 1;\ninline constexpr u32 native_job_control_waitid_pgid = 1;\ninline constexpr u32 native_job_control_nowait = 1;\ninline constexpr u32 native_job_control_waitid_profiles = 10;\ninline constexpr u32 native_job_control_nocldstop = 1;\ninline constexpr u32 native_job_control_orphaned_stop_discard = 1;\ninline constexpr u32 native_job_control_orphan_hangup = 1;\ninline constexpr u32 native_job_control_same_session_continue = 1;\ninline constexpr u32 native_job_control_native_dfl_ign = 1;\ninline constexpr u32 native_job_control_init_protection = 1;\ninline constexpr u32 native_job_control_owed_kernel_signals = 1;\ninline constexpr u32 native_job_control_native_handlers = 0;\ninline constexpr u32 native_job_control_native_masks = 0;\ninline constexpr u32 native_job_control_native_child_sigchld = 0;\ninline constexpr u32 native_job_control_broadcast = 0;\ninline constexpr u32 native_job_control_ptrace = 0;\ninline constexpr u32 native_job_control_core_dump = 0;\ninline constexpr u32 native_job_control_smp = 0;\n} // namespace ok::user\n' % (PROCESS_CAPACITY, PROCESS_CAPACITY)
JOB_CONTROL_DEFINITIONS = (('OK_SIGHUP', '1'), ('OK_SIGINT', '2'), ('OK_SIGQUIT', '3'), ('OK_SIGCHLD', '17'), ('OK_SIGCONT', '18'), ('OK_SIGSTOP', '19'), ('OK_SIGTSTP', '20'), ('OK_SIGTTIN', '21'), ('OK_SIGTTOU', '22'), ('OK_SIGWINCH', '28'), ('OK_SIG_DFL', '0'), ('OK_SIG_IGN', '1'), ('OK_NATIVE_SIGNAL_ACTION_VERSION', '1'), ('OK_WNOHANG', '1'), ('OK_WUNTRACED', '2'), ('OK_WCONTINUED', '8'))
JOB_CONTROL_UAPI = ('#ifndef OK_UAPI_JOB_CONTROL_H\n#define OK_UAPI_JOB_CONTROL_H\n#include <stdint.h>\n' +
                    ''.join('#define ' + n + ' ' + v + '\n' for n, v in JOB_CONTROL_DEFINITIONS) +
                    'struct ok_sigaction\n{\n    uint64_t handler;\n    uint64_t flags;\n    uint64_t mask;\n};\n#endif\n')
UAPI_HEADER = UAPI_HEADER.replace("#endif", "#define OK_NATIVE_JOB_CONTROL_VERSION 1\n#endif")

def nondeclaration_marker_sources(declaration):
    """Exercise contexts that a comment-only regex mistakes for declarations."""
    sources = ["#if 0\n" + declaration + "#endif\n",
               "%:if 0\n" + declaration + "%:endif\n",
               "\v#if 0\n" + declaration + "#endif\n",
               "#define constexpr\n" + declaration,
               "#ifdef SDK_MARKERS\n" + declaration + "#endif\n",
               "#if 1\n// intentionally absent\n#else\n" + declaration + "#endif\n",
               "#i\\\nf 0\n" + declaration + "#endif\n",
               "// continued comment\\\n" + declaration.replace("\n", "\\\n") + "\n"]
    for prefix in ("R", "u8R", "uR", "UR", "LR"):
        sources.append('constexpr auto text = ' + prefix + '"markers(\n' + declaration + ')markers";\n')
    sources.append('constexpr auto text = R"tag(\n)ta\\\ng";\n' + declaration +
                   'constexpr auto another = R"tag(\n)tag";\n')
    for line in declaration.splitlines(keepends=True):
        field = line.split(" = ", 1)[0].rsplit(" ", 1)[1]
        sources.append("#define " + field + " unrelated_marker\n" + declaration)
        sources.append(declaration + "extern int " + field + " = 0;\n")
        sources.append(declaration + "extern int " + field + "{0};\n")
        sources.append(declaration + "extern int " + field + "(0);\n")
        sources.append(declaration + "extern int " + field + ";\n")
        sources.append("inline constexpr int " + field + "{0}\n" + declaration)
        sources.append(declaration + "inline constexpr int " + field + "{0}\n")
        sources.append("extern int " + field + "\n" + declaration)
        sources.append(declaration + "extern int " + field + "\n")
        sources.append(declaration + "inline constexpr int " + field + " [[maybe_unused]] = 0;\n")
        sources.append(declaration + "inline constexpr int " + field + "[1] = {0};\n")
        sources.append(declaration + "inline constexpr int (" + field + ") = 0;\n")
        sources.append(declaration + "inline constexpr int ((" + field + ")) = 0;\n")
        sources.append(declaration + "inline constexpr int " + field + " __attribute__((unused)) = 0;\n")
        sources.append(declaration + "[[maybe_unused]] inline constexpr int (" + field + ") = 0;\n")
        sources.append(declaration + "alignas(4) inline constexpr int (" + field + ") = 0;\n")
        sources.append(declaration + "inline constexpr decltype(0) (" + field + ") = 0;\n")
        sources.append(declaration + "[[maybe_unused]] int (" + field + ") = 0;\n")
    return sources

AUDIO_UAPI = ("#ifndef OK_UAPI_AUDIO_H\n#define OK_UAPI_AUDIO_H\n" +
              "".join(f"#define {key} {value}\n" for key, value in NATIVE_AUDIO_DEFINES.items()) +
              "".join(f"struct {key} {value};\n" for key, value in NATIVE_AUDIO_RECORDS.items()) + "#endif\n")
AUDIO_DEVICE = """constexpr std::string_view playback_interface{"ok.audio.playback.v1"};
constexpr u32 position_uncertain = 1;
constexpr u32 position_underrun = 2;
enum class Outcome : u32 { consumed, underrun, lost, missed_refill, };
struct Position { u64 submitted; u64 completed; u64 timestamp_ns; u32 available; u32 latency_frames; u32 flags{}; };
class PlaybackDevice {};
"""


# Linkage names from the x86_64 module objects.
DRIVER_EXPORTS = ("_ZN2ok4arch15pci_config_readENS0_11PciFunctionEt",
                  "_ZN2ok4arch16pci_config_writeENS0_11PciFunctionEtj",
                  "_ZN2ok4arch17pci_config_updateENS0_11PciFunctionEtjj",
                  "_ZN2ok7display21settle_rescue_consoleEb",
                  "_ZN2ok31native_module_register_shutdownERKNS_19NativeModuleContextEPFNS_6StatusENS_19ModuleShutdownPhaseEE",
                  "_ZN2ok9interrupt15bind_device_irqERNS0_13DeviceBindingEtNS0_10IrqTriggerE",
                  "_ZN2ok9interrupt17unbind_device_irqERNS0_13DeviceBindingE",
                  "_ZN2ok9interrupt14bind_input_irqERNS0_8InputIrqEtNS0_10IrqTriggerENS0_8InputArmE",
                  "_ZN2ok9interrupt16unbind_input_irqERNS0_8InputIrqE",
                  "_ZN2ok9interrupt17count_device_waitERNS0_16DeviceCompletionE",
                  "_ZN2ok7display17lend_rescue_inputEbRNS0_10Ps2FramingE")
X86_EXPORTS = ("_ZN2ok9interrupt13bind_ps2_irqsERNS0_7Ps2IrqsE",
               "_ZN2ok9interrupt15unbind_ps2_irqsERNS0_7Ps2IrqsE",
               "_ZN2ok9interrupt12isa_irq_lineEhNS0_10IrqTriggerE")
INPUT_HEADER = ('constexpr std::string_view input_interface{"ok.input.device.v2"};\n'
                'enum class InputOrigin : u8 { poll, interrupt };\n'
                'struct InputSample { InputRecord record{}; InputOrigin origin{}; };\n'
                'virtual usize poll(std::span<InputSample> events) = 0;\nvoid report_loss() {}\n')
EXTENSION_HEADER = "".join(f"virtual Status {name}() = 0;\n" for name in (
    "shutdown_storage_capability", "shutdown_storage_preflight", "shutdown_storage_seal",
    "shutdown_capability", "shutdown_transmit_idle", "shutdown_preflight", "shutdown_stop_producers"))


class KernelSdkTests(unittest.TestCase):
    def test_driver_service_contract(self):
        for name in ("include/ok/arch/pci_config.hpp", "include/ok/display/device.hpp",
                     "include/ok/interrupt/platform.hpp", "include/ok/core/extension.hpp"):
            digest = self.manifest["files"].pop(name)
            self.save()
            with self.subTest(header=name), self.assertRaisesRegex(ValueError, "missing artifacts"):
                validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest["files"][name] = digest
        name = "module/exports.txt"
        exports = self.sdk / name
        original = exports.read_text()
        for symbol in DRIVER_EXPORTS + X86_EXPORTS:
            exports.write_text(original.replace(symbol, symbol.replace("2ok", "2os")))
            self.manifest["files"][name] = hashlib.sha256(exports.read_bytes()).hexdigest()
            self.save()
            with self.subTest(symbol=symbol), self.assertRaisesRegex(ValueError, "module export"):
                validate_sdk(self.sdk, "x86_64", "debug")

        exports.write_text("\n".join(DRIVER_EXPORTS))
        for arch in ARCH_TRIPLES:
            with self.subTest(arch=arch):
                if arch in ("i386", "x86_64"):
                    with self.assertRaisesRegex(ValueError, "bind_ps2_irqs"):
                        module_exports(self.sdk, arch)
                else:
                    self.assertEqual(module_exports(self.sdk, arch), set(DRIVER_EXPORTS))
        for old in ("_ZN2ok9interrupt17count_device_waitENS0_10DeviceWaitEb", "_ZN2ok7display17lend_rescue_inputEb"):
            prefix = old.split("E", 1)[0] + "E"
            symbol = next(name for name in DRIVER_EXPORTS if name.startswith(prefix))
            exports.write_text(original.replace(symbol, old))
            with self.subTest(old=old), self.assertRaisesRegex(ValueError, "module export"):
                module_exports(self.sdk, "x86_64")

    def test_driver_interface_markers(self):
        for name, source in (("include/ok/display/device.hpp", INPUT_HEADER),
                             ("include/ok/core/extension.hpp", EXTENSION_HEADER)):
            path = self.sdk / name
            for line in source.splitlines():
                path.write_text(source.replace(line, "// " + line))
                self.manifest["files"][name] = hashlib.sha256(path.read_bytes()).hexdigest()
                self.save()
                with self.subTest(line=line), self.assertRaisesRegex(ValueError, "interface mismatch"):
                    validate_sdk(self.sdk, "x86_64", "debug")
            path.write_text(source)
            self.manifest["files"][name] = hashlib.sha256(path.read_bytes()).hexdigest()

    def test_playback_requires_profile_and_hashed_headers(self):
        validate_sdk(self.sdk, "x86_64", "debug")
        del self.manifest["native_audio_profile"]
        self.save()
        with self.assertRaisesRegex(ValueError, "native_audio_profile"):
            validate_sdk(self.sdk, "x86_64", "debug")
        for marker in (None, True, "ok.audio.playback.v2"):
            self.manifest["native_audio_profile"] = marker
            self.save()
            with self.assertRaisesRegex(ValueError, "native_audio_profile"):
                validate_sdk(self.sdk, "x86_64", "debug")
        self.manifest["native_audio_profile"] = "ok.audio.playback.v1"
        for name in NATIVE_AUDIO_HEADERS:
            relative = "include/" + name
            digest = self.manifest["files"].pop(relative)
            self.save()
            with self.assertRaisesRegex(ValueError, relative):
                validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest["files"][relative] = digest
            self.save()
            header = self.sdk / relative
            original = header.read_bytes()
            header.write_text("changed")
            with self.assertRaisesRegex(ValueError, "checksum mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")
            header.write_bytes(original)

    def test_rehashed_stale_playback_contract(self):
        for name, old, new in (("audio/device.hpp", "missed_refill,", ""),
                               ("audio/device.hpp", "position_uncertain = 1", "position_uncertain = 2"),
                               ("core/module_abi.hpp", "input, audio,", "input,"),
                               ("uapi/audio.h", "uint32_t flags;", "uint32_t reserved;"),
                               ("uapi/audio.h", "OK_AUDIO_UAPI_VERSION 1U", "OK_AUDIO_UAPI_VERSION 2U")):
            relative = "include/ok/" + name
            header = self.sdk / relative
            original = header.read_text()
            self.assertIn(old, original)
            header.write_text(original.replace(old, new))
            self.manifest["files"][relative] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(field=old), self.assertRaisesRegex(ValueError, "audio"):
                validate_sdk(self.sdk, "x86_64", "debug")
            header.write_text(original)
            self.manifest["files"][relative] = hashlib.sha256(header.read_bytes()).hexdigest()

    def test_native_module_profile_is_required(self):
        validate_sdk(self.sdk, "x86_64", "debug")
        for field, value, diagnostic in (("module_profile", "okmod-elf-rel-v0", "native module profile"),
                                         ("module_cxxflags", "-fno-common", "module_cxxflags"),
                                         ("module_ldflags", [""], "module_ldflags"),
                                         ("module_exports", "exports.txt", "export list")):
            saved = self.manifest[field]
            self.manifest[field] = value
            self.save()
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, diagnostic):
                validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest[field] = saved
        self.save()
        exports = self.sdk / "module/exports.txt"
        for text in ("", "memcpy\nmemcpy\n", "memcpy\n\n"):
            exports.write_text(text)
            self.manifest["files"]["module/exports.txt"] = hashlib.sha256(exports.read_bytes()).hexdigest()
            self.save()
            with self.subTest(exports=text), self.assertRaisesRegex(ValueError, "export list"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_module_descriptor_is_read_from_the_object(self):
        from kernel_sdk import module_descriptor
        import struct
        def elf(name=b"virtio-rng", abi=107, magic=0x4F4B4D44, machine=62):
            descriptor = struct.pack("<IIII", magic, abi, 96, 0) + name.ljust(48, b"\0") + bytes(32)
            names = b"\0.ok_module\0.shstrtab\0"
            body = descriptor + names
            shoff = 64 + len(body)
            header = bytearray(64)
            header[:7] = b"\x7fELF\x02\x01\x01"
            struct.pack_into("<HH", header, 16, 1, machine)
            struct.pack_into("<Q", header, 40, shoff)
            struct.pack_into("<HHH", header, 58, 64, 3, 2)
            sections = bytes(64) + struct.pack("<IIQQQQIIQQ", 1, 1, 2, 0, 64, len(descriptor), 0, 0, 8, 0)
            sections += struct.pack("<IIQQQQIIQQ", 12, 3, 0, 0, 64 + len(descriptor), len(names), 0, 0, 1, 0)
            return bytes(header) + body + sections
        module = self.root / "virtio-rng.okmod"
        module.write_bytes(elf())
        self.assertEqual(module_descriptor(module, "x86_64"), ("virtio-rng", 107))
        for image, diagnostic in ((elf(magic=0), "magic"), (elf(machine=183), "relocatable object"),
                                  (elf(name=b"x" * 48), "unterminated")):
            module.write_bytes(image)
            with self.subTest(diagnostic=diagnostic), self.assertRaisesRegex(ValueError, diagnostic):
                module_descriptor(module, "x86_64")
        with self.assertRaisesRegex(ValueError, "not an ELF object"):
            module_descriptor(module, "ppc")

    def test_module_symbols_are_counted_in_both_elf_classes(self):
        from kernel_sdk import module_symbol_count
        import struct
        def elf(wide, order, entries):
            shoff = 64
            header = bytearray(64)
            header[:7] = b"\x7fELF" + bytes((2 if wide else 1, 1 if order == "<" else 2, 1))
            struct.pack_into(order + ("Q" if wide else "I"), header, 40 if wide else 32, shoff)
            struct.pack_into(order + "HH", header, 58 if wide else 46, 64 if wide else 40, 2)
            layout, entry = ("IIQQQQIIQQ", 24) if wide else ("IIIIIIIIII", 16)
            size = struct.calcsize(order + layout)
            return bytes(header) + bytes(size) + struct.pack(order + layout, 0, 2, 0, 0, 0, entries * entry, 0, 0, 8, entry)
        module = self.root / "count.okmod"
        for arch, wide, order in (("x86_64", True, "<"), ("mips64", True, ">"), ("i386", False, "<"), ("ppc", False, ">")):
            module.write_bytes(elf(wide, order, 17017))
            with self.subTest(arch=arch):
                self.assertEqual(module_symbol_count(module, arch), 17017)

    def test_module_private_kernel_state_names_vague_kernel_objects(self):
        from kernel_sdk import module_private_kernel_state
        listing = ("0000000000000000 V _ZN2ok3smp12spin_serviceE\n"
                   "0000000000000000 u _ZN2ok3smp9cpu_modesE\n"
                   "0000000000000000 V _ZTIN2ok6driver11BlockDeviceE\n"
                   "0000000000000000 V _ZN2os7drivers12block_deviceE\n"
                   "0000000000000000 W _ZN2ok6Status7successEv\n"
                   "0000000000000000 D ok_native_module_descriptor\n"
                   "0000000000000000 d _ZN2ok3smp4hereE\n")
        self.assertEqual(module_private_kernel_state(listing),
                         {"_ZN2ok3smp12spin_serviceE", "_ZN2ok3smp9cpu_modesE"})

    def test_fat_consumer_requires_explicit_hashed_sdk_headers(self):
        from kernel_sdk import require_fat_filesystem
        manifest = validate_sdk(self.sdk, "x86_64", "debug")
        with self.assertRaisesRegex(ValueError, "mounted FAT32/exFAT"):
            require_fat_filesystem(manifest)
        for name in ("include/ok/fs/fat.hpp", "include/ok/fs/fat_fs.hpp"):
            path = self.sdk / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("// FAT SDK test artifact\n")
            self.manifest["files"][name] = hashlib.sha256(path.read_bytes()).hexdigest()
        self.save()
        require_fat_filesystem(validate_sdk(self.sdk, "x86_64", "debug"))
        path.write_text("// Modified FAT SDK artifact\n")
        with self.assertRaisesRegex(ValueError, "checksum mismatch"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_abi88_rehashed_profiles_refuse_stale84_to_87_and_future89(self):
        cases = (("include/ok/fs/ext4_mounted_common_profile.hpp", COMMON_HEADER),
                 ("include/" + UDP_PROFILE_HEADER, UDP_HEADER),
                 ("include/" + TCP_PROFILE_HEADER, TCP_HEADER),
                 ("include/" + SHARED_FILE_PROFILE_HEADER, SHARED_FILE_HEADER),
                 ("include/" + UNIX_PATHNAME_PROFILE_HEADER, UNIX_PATHNAME_HEADER),
                 ("include/" + DIRECTORY_CREATE_PROFILE_HEADER, DIRECTORY_CREATE_HEADER),
                 ("include/" + FUTEX_WAKE_OPERATION_PROFILE_HEADER, FUTEX_WAKE_OPERATION_HEADER),
                 ("include/" + FUTEX_REQUEUE_PROFILE_HEADER, FUTEX_REQUEUE_HEADER))
        self.assertEqual(validate_sdk(self.sdk, "x86_64", "debug")["abi_version"], 107)
        for name, declaration in cases:
            self.assertIn("module_abi = 107;", declaration)
            header = self.sdk / name
            for version in (69, 70, 71, 72, 73, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 95, 96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 108):
                header.write_text(declaration.replace("module_abi = 107;", f"module_abi = {version};"))
                self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
                self.save()
                with self.subTest(marker=name, version=version), self.assertRaises(ValueError):
                    validate_sdk(self.sdk, "x86_64", "debug")
            header.write_text(declaration)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_native_credentials_requires_exact_independent_contract(self):
        self.assertEqual(NATIVE_CREDENTIALS_PROFILE, EXPECTED_CREDENTIALS_PROFILE)
        self.assertEqual(NATIVE_CREDENTIALS_HEADERS, EXPECTED_CREDENTIALS_HEADERS)
        self.assertEqual(NATIVE_CREDENTIALS_DEFINES, dict(CREDENTIALS_DEFINITIONS))
        self.assertEqual(validate_sdk(self.sdk, 'x86_64', 'debug')['native_credentials_profile'],
                         EXPECTED_CREDENTIALS_PROFILE)

    def test_native_credentials_manifest_capability_is_required(self):
        for value in (None, '', True, 'linux-only-real-effective-saved-v1',
                      'smp-per-thread-posix-credentials-v1'):
            if value is None:
                self.manifest.pop('native_credentials_profile', None)
            else:
                self.manifest['native_credentials_profile'] = value
            self.save()
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, 'native credentials profile mismatch'):
                validate_sdk(self.sdk, 'x86_64', 'debug')

    def test_native_credentials_dependency_files_and_hashes_are_required(self):
        for relative in EXPECTED_CREDENTIALS_HEADERS:
            name = 'include/' + relative
            path = self.sdk / name
            original = path.read_bytes()
            path.unlink()
            with self.subTest(header=name, refusal='missing'), self.assertRaisesRegex(ValueError, 'artifact is missing'):
                validate_sdk(self.sdk, 'x86_64', 'debug')
            path.write_bytes(original + b' changed')
            with self.subTest(header=name, refusal='hash'), self.assertRaisesRegex(ValueError, 'checksum mismatch'):
                validate_sdk(self.sdk, 'x86_64', 'debug')
            path.write_bytes(original)
            digest = self.manifest['files'].pop(name)
            self.save()
            with self.subTest(header=name, refusal='manifest'), self.assertRaisesRegex(ValueError, 'missing artifacts'):
                validate_sdk(self.sdk, 'x86_64', 'debug')
            self.manifest['files'][name] = digest
            self.save()

    def test_native_credentials_rehashed_UAPI_refuses_deception(self):
        name = 'include/ok/uapi/syscall.h'
        path = self.sdk / name
        for label, source in invalid_credentials_sources():
            path.write_text(source)
            self.manifest['files'][name] = hashlib.sha256(path.read_bytes()).hexdigest()
            self.save()
            with self.subTest(label=label), self.assertRaisesRegex(ValueError, '(native credentials UAPI|UAPI version)'):
                validate_sdk(self.sdk, 'x86_64', 'debug')

    def test_native_termination_manifest_and_UAPI_cannot_claim_full_signals(self):
        original = self.manifest['native_termination_profile']
        for value in (None, True, 'full-posix-signals-v1'):
            self.manifest['native_termination_profile'] = value
            self.save()
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, 'native termination'):
                validate_sdk(self.sdk, 'x86_64', 'debug')
        self.manifest['native_termination_profile'] = original
        name = 'include/ok/uapi/signal.h'
        path = self.sdk / name
        for source in ('#if 0\n' + TERMINATION_HEADER + '#endif\n',
                       TERMINATION_HEADER.replace('OK_SIGTERM 15', 'OK_SIGTERM 10'),
                       TERMINATION_HEADER + '#define OK_SIGKILL 9\n'):
            path.write_text(source)
            self.manifest['files'][name] = hashlib.sha256(path.read_bytes()).hexdigest()
            self.save()
            with self.subTest(source=source), self.assertRaisesRegex(ValueError, 'native termination UAPI'):
                validate_sdk(self.sdk, 'x86_64', 'debug')

    def test_futex_wake_operation_manifest_capabilities_are_required(self):
        for name in ("native_futex_wake_operation_profile", "linux_futex_wake_operation_profile"):
            original = self.manifest[name]
            for invalid in (None, "", True, "smp-file-backed-full-posix-v1"):
                if invalid is None:
                    self.manifest.pop(name, None)
                else:
                    self.manifest[name] = invalid
                self.save()
                with self.subTest(name=name, invalid=invalid), self.assertRaisesRegex(
                        ValueError, "futex wake-operation profile mismatch"):
                    validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest[name] = original
            self.save()

    def test_futex_wake_operation_hashed_contract_refuses_marker_changes(self):
        name = "include/" + FUTEX_WAKE_OPERATION_PROFILE_HEADER
        header = self.sdk / name
        lines = FUTEX_WAKE_OPERATION_HEADER.splitlines(keepends=True)
        invalid = [FUTEX_WAKE_OPERATION_HEADER.replace(line, "") for line in lines]
        invalid += [FUTEX_WAKE_OPERATION_HEADER + line for line in lines]
        invalid += [FUTEX_WAKE_OPERATION_HEADER.replace("module_abi = 107", "module_abi = 65"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("module_abi = 107", "module_abi = 108"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("word_bits = 32", "word_bits = 64"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("operand_bits = 12", "operand_bits = 16"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("shift_bits = 5", "shift_bits = 6"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("arithmetic_count = 5", "arithmetic_count = 8"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("comparison_count = 6", "comparison_count = 16"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("wake_passes = 2", "wake_passes = 1"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("key_domains = 2", "key_domains = 3"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("nonpositive_wake_minimum = 1", "nonpositive_wake_minimum = 0"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("smp_atomic = 1", "smp_atomic = 0"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("kernel-lock-atomic-word-two-key-private-anonymous-shared-signed-wrap-legacy-count-v2", "bootcpu-serialized-two-key-private-anonymous-shared-signed-wrap-legacy-count-v1"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("file_backed = 0", "file_backed = 1"),
                    FUTEX_WAKE_OPERATION_HEADER.replace("cross_process_clone_vm = 0", "cross_process_clone_vm = 1")]
        for source in invalid:
            header.write_text(source)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(source=source), self.assertRaisesRegex(ValueError, "futex wake-operation"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_futex_wake_operation_dependency_files_and_hashes_are_required(self):
        for relative in FUTEX_WAKE_OPERATION_PROFILE_HEADERS:
            name = "include/" + relative
            header = self.sdk / name
            content = header.read_bytes()
            header.unlink()
            with self.subTest(header=name, refusal="missing"), self.assertRaisesRegex(ValueError, "artifact is missing"):
                validate_sdk(self.sdk, "x86_64", "debug")
            header.write_bytes(content + b" changed")
            with self.subTest(header=name, refusal="hash"), self.assertRaisesRegex(ValueError, "checksum mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")
            header.write_bytes(content)
            digest = self.manifest["files"].pop(name)
            self.save()
            with self.subTest(header=name, refusal="manifest"), self.assertRaisesRegex(ValueError, "missing artifacts"):
                validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest["files"][name] = digest
            self.save()

    def test_futex_wake_operation_contract_preserves_ten_architectures_and_twenty_sdk_modes(self):
        expected_arches = ("i386", "x86_64", "aarch64", "arm32", "rv64", "rv32",
                           "loongarch64", "mips", "mips64", "ppc")
        self.assertEqual(tuple(ARCH_TRIPLES), expected_arches)
        rows = []
        # These are SDK metadata/header admission models. No target image runs.
        for arch in expected_arches:
            for mode in ("debug", "release"):
                if arch == "arm32":
                    self.set_arm_image(self.arm_image())
                else:
                    self.manifest.update(arch=arch, triple=ARCH_TRIPLES[arch], image_format=(
                        "bios-disk" if arch in ("i386", "x86_64") else
                        "linux-image" if arch == "aarch64" else "elf"))
                self.manifest.update(mode=mode, asflags=(
                    ["-DOK_NATIVE_SIGNAL_RUNTIME"] if arch == "mips64" else []))
                self.save()
                with self.subTest(arch=arch, mode=mode):
                    admitted = validate_sdk(self.sdk, arch, mode)
                    self.assertEqual(admitted["abi_version"], 107)
                    self.assertEqual(admitted['native_credentials_profile'], EXPECTED_CREDENTIALS_PROFILE)
                    self.assertEqual(admitted["native_futex_wake_operation_profile"], FUTEX_WAKE_OPERATION_PROFILE)
                    self.assertEqual(admitted["linux_futex_wake_operation_profile"], FUTEX_WAKE_OPERATION_PROFILE)
                rows.append((arch, mode))
        self.assertEqual(len(rows), 20)

    def test_shared_file_manifest_capabilities_are_required(self):
        for name in ("native_shared_file_profile", "linux_shared_file_profile"):
            original = self.manifest[name]
            for invalid in (None, "", True, "persistent-unsealed-file-mappings-v1"):
                if invalid is None:
                    self.manifest.pop(name, None)
                else:
                    self.manifest[name] = invalid
                self.save()
                with self.subTest(name=name, invalid=invalid), self.assertRaisesRegex(ValueError, "shared-file profile mismatch"):
                    validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest[name] = original
            self.save()

    def test_shared_file_hashed_contract_rejects_missing_duplicate_or_wrong_markers(self):
        name = "include/" + SHARED_FILE_PROFILE_HEADER
        header = self.sdk / name
        invalid = [SHARED_FILE_HEADER.replace(line, "") for line in SHARED_FILE_HEADER.splitlines(keepends=True)]
        invalid += [SHARED_FILE_HEADER + line for line in SHARED_FILE_HEADER.splitlines(keepends=True)]
        invalid += [SHARED_FILE_HEADER.replace("module_abi = 107", "module_abi = 59"),
                    SHARED_FILE_HEADER.replace("module_abi = 107", "module_abi = 58"),
                    SHARED_FILE_HEADER.replace("module_abi = 107", "module_abi = 64"),
                    SHARED_FILE_HEADER.replace("module_abi = 107", "module_abi = 65"),
                    SHARED_FILE_HEADER.replace("module_abi = 107", "module_abi = 108"),
                    SHARED_FILE_HEADER.replace("write-eager-pages-v3", "write-eager-pages-v2"),
                    SHARED_FILE_HEADER.replace("page_size = 4096", "page_size = 8192"),
                    SHARED_FILE_HEADER.replace("supported_seals = 15", "supported_seals = 7"),
                    SHARED_FILE_HEADER.replace("supported_seals = 15", "supported_seals = 31"),
                    SHARED_FILE_HEADER.replace("volatile-sealed-size-write-eager-pages-v3", "persistent-full-v1"),
                    SHARED_FILE_HEADER.replace("volatile-sealed-size-write-eager-pages-v3", "volatile-sealed-size-eager-pages-v1")]
        for source in invalid:
            header.write_text(source)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(source=source), self.assertRaisesRegex(ValueError, "shared-file"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_shared_file_dependency_files_and_hashes_are_required(self):
        for relative in SHARED_FILE_PROFILE_HEADERS:
            name = "include/" + relative
            header = self.sdk / name
            content = header.read_bytes()
            header.unlink()
            with self.subTest(header=name, refusal="missing"), self.assertRaisesRegex(ValueError, "artifact is missing"):
                validate_sdk(self.sdk, "x86_64", "debug")
            header.write_bytes(content + b" changed")
            with self.subTest(header=name, refusal="hash"), self.assertRaisesRegex(ValueError, "checksum mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")
            header.write_bytes(content)
            digest = self.manifest["files"].pop(name)
            self.save()
            with self.subTest(header=name, refusal="manifest"), self.assertRaisesRegex(ValueError, "missing artifacts"):
                validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest["files"][name] = digest
            self.save()

    def test_shared_file_renamed_and_comment_only_declarations_are_refused(self):
        name = "include/" + SHARED_FILE_PROFILE_HEADER
        header = self.sdk / name
        for source in (SHARED_FILE_HEADER.replace(" native_shared_file_", " bogus_native_shared_file_")
                                        .replace(" linux_shared_file_", " bogus_linux_shared_file_"),
                       "// " + SHARED_FILE_HEADER.replace("\n", "\n// "),
                       "/*\n" + SHARED_FILE_HEADER + "*/\n"):
            header.write_text(source)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(source=source), self.assertRaisesRegex(ValueError, "shared-file"):
                validate_sdk(self.sdk, "x86_64", "debug")


    def test_tcp_manifest_capabilities_are_required(self):
        for name in ("native_tcp_profile", "linux_tcp_profile", "native_tcp_accept_profile", "linux_tcp_accept_profile"):
            original = self.manifest[name]
            for invalid in (None, "", True, "bootcpu-static-peer-ipv4-captured-blocking-full-v1"):
                if invalid is None:
                    self.manifest.pop(name, None)
                else:
                    self.manifest[name] = invalid
                self.save()
                with self.subTest(name=name, invalid=invalid), self.assertRaisesRegex(ValueError, "TCP profile mismatch"):
                    validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest[name] = original
            self.save()

    def test_tcp_hashed_contract_rejects_missing_duplicate_or_old_markers(self):
        name = "include/" + TCP_PROFILE_HEADER
        header = self.sdk / name
        invalid = [TCP_HEADER.replace(line, "") for line in TCP_HEADER.splitlines(keepends=True)]
        invalid += [TCP_HEADER + line for line in TCP_HEADER.splitlines(keepends=True)]
        invalid += [TCP_HEADER.replace("module_abi = 107", "module_abi = 59"),
                    TCP_HEADER.replace("module_abi = 107", "module_abi = 55"),
                    TCP_HEADER.replace("module_abi = 107", "module_abi = 56"),
                    TCP_HEADER.replace("module_abi = 107", "module_abi = 58"),
                    TCP_HEADER.replace("module_abi = 107", "module_abi = 64"),
                    TCP_HEADER.replace("module_abi = 107", "module_abi = 65"),
                    TCP_HEADER.replace("module_abi = 107", "module_abi = 108"),
                    TCP_HEADER.replace("nonblocking-immediate-v1", "blocking-full-v1"),
                    TCP_HEADER.replace("stream_capacity = 192", "stream_capacity = 16"),
                    TCP_HEADER.replace("connection_capacity = 160", "connection_capacity = 8"),
                    TCP_HEADER.replace("listener_capacity = 32", "listener_capacity = 4"),
                    TCP_HEADER.replace("backlog_capacity = 64", "backlog_capacity = 4"),
                    TCP_HEADER.replace("send_capacity = 16384", "send_capacity = 1024"),
                    TCP_HEADER.replace("receive_capacity = 16384", "receive_capacity = 1024"),
                    TCP_HEADER.replace("segment_capacity = 1460", "segment_capacity = 536")]
        for source in invalid:
            header.write_text(source)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(source=source), self.assertRaisesRegex(ValueError, "TCP"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_tcp_dependency_files_and_hashes_are_required(self):
        for relative in TCP_PROFILE_HEADERS:
            name = "include/" + relative
            header = self.sdk / name
            content = header.read_bytes()
            header.unlink()
            with self.subTest(header=name, refusal="missing"), self.assertRaisesRegex(ValueError, "artifact is missing"):
                validate_sdk(self.sdk, "x86_64", "debug")
            header.write_bytes(content + b" changed")
            with self.subTest(header=name, refusal="hash"), self.assertRaisesRegex(ValueError, "checksum mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")
            header.write_bytes(content)
            digest = self.manifest["files"].pop(name)
            self.save()
            with self.subTest(header=name, refusal="manifest"), self.assertRaisesRegex(ValueError, "missing artifacts"):
                validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest["files"][name] = digest
            self.save()

    def test_existing_native_contracts_require_real_typed_markers_and_ABI94(self):
        cases = (("include/ok/fs/ext4_mounted_common_profile.hpp", COMMON_HEADER),
                 ("include/" + UDP_PROFILE_HEADER, UDP_HEADER),
                 ("include/" + SHARED_FILE_PROFILE_HEADER, SHARED_FILE_HEADER))
        for name, declaration in cases:
            header = self.sdk / name
            bad = ["// " + declaration.replace("\n", "\n// "), "/*\n" + declaration + "*/\n",
                   declaration.replace("inline constexpr", "extern"),
                   declaration.replace("module_abi = 107", "module_abi = 59"),
                   declaration.replace("module_abi = 107", "module_abi = 64"),
                   declaration.replace("module_abi = 107", "module_abi = 65"),
                   declaration.replace("module_abi = 107", "module_abi = 108")]
            for line in declaration.splitlines(keepends=True):
                field = line.split(" = ", 1)[0].rsplit(" ", 1)[1]
                bad.append(declaration.replace(field, "unrelated_" + field))
                bad.append(declaration.replace(line, "// " + line))
            for source in bad:
                header.write_text(source)
                self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
                self.save()
                with self.subTest(marker=name, source=source), self.assertRaises(ValueError):
                    validate_sdk(self.sdk, "x86_64", "debug")
            header.write_text(declaration)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_tcp_accept_fields_comment_only_typed_markers_and_all_capacities(self):
        name = "include/" + TCP_PROFILE_HEADER
        header = self.sdk / name
        bad = ["// " + TCP_HEADER.replace("\n", "\n// "), "/*\n" + TCP_HEADER + "*/\n",
               TCP_HEADER.replace(" native_tcp_", " unrelated_native_tcp_").replace(" linux_tcp_", " unrelated_linux_tcp_"),
               TCP_HEADER.replace("inline constexpr", "extern")]
        for line in TCP_HEADER.splitlines(keepends=True):
            if "capacity" in line or "poll_budget" in line:
                bad.append(TCP_HEADER.replace(line, line.replace(" = ", " = 9")))
            if "accept_profile" in line:
                bad.append(TCP_HEADER.replace(line, "// " + line))
                bad.append(TCP_HEADER.replace(line, line.replace("reserved-accept-v1", "blocking-full-v1")))
        for source in bad:
            header.write_text(source)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(source=source), self.assertRaisesRegex(ValueError, "TCP"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_comment_only_and_untyped_native_module_declarations_are_refused(self):
        name = "include/ok/core/module.hpp"
        header = self.sdk / name
        for source in ("// inline constexpr u32 kernel_module_abi_version = 107;\n",
                       "/* inline constexpr u32 kernel_module_abi_version = 107; */\n",
                       "kernel_module_abi_version = 107;\n"):
            header.write_text(source)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(source=source), self.assertRaisesRegex(ValueError, "ABI107 header"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_all_native_markers_reject_conditional_raw_string_and_malformed_duplicate_declarations(self):
        cases = (("include/ok/fs/ext4_mounted_common_profile.hpp", COMMON_HEADER),
                 ("include/" + UDP_PROFILE_HEADER, UDP_HEADER),
                 ("include/" + TCP_PROFILE_HEADER, TCP_HEADER),
                 ("include/" + SHARED_FILE_PROFILE_HEADER, SHARED_FILE_HEADER),
                 ("include/" + FUTEX_WAKE_OPERATION_PROFILE_HEADER, FUTEX_WAKE_OPERATION_HEADER),
                 ("include/ok/core/module.hpp", "inline constexpr u32 kernel_module_abi_version = 107;\n"))
        for name, declaration in cases:
            header = self.sdk / name
            for source in nondeclaration_marker_sources(declaration):
                header.write_text(source)
                self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
                self.save()
                with self.subTest(marker=name, source=source), self.assertRaises(ValueError):
                    validate_sdk(self.sdk, "x86_64", "debug")
            header.write_text('constexpr auto example = R"example(\n' + declaration + ')example";\n' + declaration)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            validate_sdk(self.sdk, "x86_64", "debug")

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.sdk = self.root / "sdk"
        self.sdk.mkdir()
        files = {}
        for name in ("lib/libokernel.a", "lib/libokernel_boot.a", "boot/linker.ld",
                     "image/kernel.bin", "image/kernel.elf", "include/ok/uapi/syscall.h",
                     "include/ok/uapi/signal.h", "include/" + TASK_TABLE_HEADER,
                     *("include/" + name for name in EXPECTED_CREDENTIALS_HEADERS),
                     *("include/" + name for name in BOOT_ARCHIVE_DIRECTORY_PROFILE_HEADERS),
                     *("include/" + name for name in NATIVE_CONSOLE_INPUT_HEADERS),
                     *("include/" + name for name in NATIVE_PERSISTENT_SYNC_HEADERS),
                     *("include/" + name for name in NATIVE_MOUNT_INFO_HEADERS),
                     *("include/" + name for name in NATIVE_POWER_HEADERS),
                     *("include/" + name for name in NATIVE_METADATA_HEADERS),
                     *("include/" + name for name in NATIVE_SESSIONS_HEADERS),
                     *("include/" + name for name in NATIVE_GROUP_SIGNAL_HEADERS),
                     *("include/" + name for name in NATIVE_CONSOLE_CONTROL_HEADERS),
                     *("include/" + name for name in NATIVE_PTY_HEADERS),
                     *("include/" + name for name in NATIVE_TTY_HEADERS),
                     *("include/" + name for name in NATIVE_JOB_CONTROL_HEADERS),
                     "include/ok/core/module.hpp", "boot/boot16.bin",
                     "include/ok/display/device.hpp", "include/ok/display/seat.hpp",
                     "include/ok/uapi/display.h", "include/ok/uapi/input.h",
                     "include/ok/fs/ext4_mounted_common_profile.hpp",
                     "include/ok/fs/ext4/mount.hpp",
                     "include/ok/block/session_counters.hpp",
                     *("include/" + name for name in UDP_PROFILE_HEADERS),
                     *("include/" + name for name in TCP_PROFILE_HEADERS),
                     *("include/" + name for name in SHARED_FILE_PROFILE_HEADERS),
                     *("include/" + name for name in UNIX_PATHNAME_PROFILE_HEADERS),
                     *("include/" + name for name in DIRECTORY_CREATE_PROFILE_HEADERS),
                     *("include/" + name for name in FUTEX_WAKE_OPERATION_PROFILE_HEADERS),
                     *("include/" + name for name in FUTEX_REQUEUE_PROFILE_HEADERS),
                     *("include/" + name for name in NATIVE_AUDIO_HEADERS),
                     "include/ok/core/module_loader.hpp", "include/ok/display/device.hpp", "include/ok/core/extension.hpp",
                     "module/exports.txt"):
            path = self.sdk / name
            path.parent.mkdir(parents=True, exist_ok=True)
            content = (bytes(510) + b"\x55\xaa" if name.endswith("boot16.bin") else
                       f"inline constexpr usize max_processes = {PROCESS_CAPACITY};\n".encode()
                       if name == "include/" + TASK_TABLE_HEADER else
                       (f"inline constexpr usize max_process_fds = {DESCRIPTOR_CAPACITY};\n"
                        f"inline constexpr usize max_process_children = {PROCESS_CAPACITY};\n").encode()
                       if name == "include/" + RESOURCES_HEADER else
                       AUDIO_UAPI.encode() if name.endswith("uapi/audio.h") else
                       AUDIO_DEVICE.encode() if name.endswith("audio/device.hpp") else
                       b"enum class ModuleDeviceClass : u8 { generic, entropy, block, network, display, input, audio, };"
                       if name.endswith("core/module_abi.hpp") else
                       INPUT_HEADER.encode() if name.endswith("display/device.hpp") else
                       EXTENSION_HEADER.encode() if name.endswith("core/extension.hpp") else
                       UAPI_HEADER.encode() if name.endswith("syscall.h") else
                       TERMINATION_HEADER.encode() if name == "include/ok/uapi/signal.h" else
                       TERMIOS_UAPI.encode() if name == "include/ok/uapi/termios.h" else
                       JOB_CONTROL_UAPI.encode() if name == "include/ok/uapi/job_control.h" else
                       TTY_HEADER.encode() if name == "include/" + NATIVE_TTY_PROFILE_HEADER else
                       JOB_CONTROL_HEADER.encode() if name == "include/" + NATIVE_JOB_CONTROL_PROFILE_HEADER else
                       b"inline constexpr u32 kernel_module_abi_version = 107;\n"
                       if name.endswith("module.hpp") else
                       COMMON_HEADER.encode() if name.endswith("ext4_mounted_common_profile.hpp") else
                       UDP_HEADER.encode() if name == "include/" + UDP_PROFILE_HEADER else
                       TCP_HEADER.encode() if name == "include/" + TCP_PROFILE_HEADER else
                       SHARED_FILE_HEADER.encode() if name == "include/" + SHARED_FILE_PROFILE_HEADER else
                       UNIX_PATHNAME_HEADER.encode() if name == "include/" + UNIX_PATHNAME_PROFILE_HEADER else
                       DIRECTORY_CREATE_HEADER.encode() if name == "include/" + DIRECTORY_CREATE_PROFILE_HEADER else
                       CONSOLE_INPUT_HEADER.encode() if name == "include/" + NATIVE_CONSOLE_INPUT_PROFILE_HEADER else
                       PERSISTENT_SYNC_HEADER.encode() if name == "include/" + NATIVE_PERSISTENT_SYNC_PROFILE_HEADER else
                       MOUNT_INFO_HEADER.encode() if name == "include/" + NATIVE_MOUNT_INFO_PROFILE_HEADER else
                       POWER_HEADER.encode() if name == "include/" + NATIVE_POWER_PROFILE_HEADER else
                       METADATA_HEADER.encode() if name == "include/" + NATIVE_METADATA_PROFILE_HEADER else
                       SESSIONS_HEADER.encode() if name == "include/" + NATIVE_SESSIONS_PROFILE_HEADER else
                       GROUP_SIGNAL_HEADER.encode() if name == "include/" + NATIVE_GROUP_SIGNAL_PROFILE_HEADER else
                       CONSOLE_CONTROL_HEADER.encode() if name == "include/" + NATIVE_CONSOLE_CONTROL_PROFILE_HEADER else
                       PTY_HEADER.encode() if name == "include/" + NATIVE_PTY_PROFILE_HEADER else
                       BOOT_ARCHIVE_DIRECTORY_HEADER.encode() if name == "include/" + BOOT_ARCHIVE_DIRECTORY_PROFILE_HEADER else
                       FUTEX_WAKE_OPERATION_HEADER.encode() if name == "include/" + FUTEX_WAKE_OPERATION_PROFILE_HEADER else
                       FUTEX_REQUEUE_HEADER.encode() if name == "include/" + FUTEX_REQUEUE_PROFILE_HEADER else
                       ("memcpy\nmemset\n" + "\n".join(DRIVER_EXPORTS + X86_EXPORTS)).encode() if name == "module/exports.txt" else name.encode())
            path.write_bytes(content)
            files[name] = hashlib.sha256(content).hexdigest()
        self.manifest = {"schema": 1, "abi_version": 107, "kernel_version": "0.1.0",
                         "native_audio_profile": "ok.audio.playback.v1",
                         "native_udp_profile": NATIVE_UDP_PROFILE, "linux_udp_profile": LINUX_UDP_PROFILE,
                         "native_udp_connected_profile": CONNECTED_UDP_PROFILE,
                         "native_tcp_profile": NATIVE_TCP_PROFILE, "linux_tcp_profile": LINUX_TCP_PROFILE,
                         "native_tcp_accept_profile": NATIVE_TCP_ACCEPT_PROFILE,
                         "linux_tcp_accept_profile": LINUX_TCP_ACCEPT_PROFILE,
                         "native_unix_pathname_profile": UNIX_PATHNAME_PROFILE,
                         "linux_unix_pathname_profile": UNIX_PATHNAME_PROFILE,
                         "native_shared_file_profile": NATIVE_SHARED_FILE_PROFILE,
                         "linux_shared_file_profile": LINUX_SHARED_FILE_PROFILE,
                         "native_futex_wake_operation_profile": FUTEX_WAKE_OPERATION_PROFILE,
                         "linux_futex_wake_operation_profile": FUTEX_WAKE_OPERATION_PROFILE,
                         "native_futex_requeue_profile": FUTEX_REQUEUE_PROFILE,
                         "linux_futex_requeue_profile": FUTEX_REQUEUE_PROFILE,
                         "ext4_common_opening_profile": "serialized-common-eight-family-directory-create-ordered-free-init-zero-refill-optional-revoke-legacy-v4",
                         "ext4_directory_create_profile": DIRECTORY_CREATE_PROFILE,
                         "ext4_ordered_data_profile": "bounded-mounted-dirty-existing-file-v1",
                         "ext4_empty_create_profile": "bounded-mounted-dirty-empty-regular-initial-attrs-ordered-home-v1",
                         "ext4_first_data_profile": "bounded-mounted-dirty-fresh-empty-first-block-ordered-home-v1",
                         "ext4_next_data_profile": "bounded-mounted-dirty-aligned-inline-next-block-ordered-home-v1",
                         "ext4_directory_rename_profile": "bounded-mounted-dirty-same-dir-absent-fit-or-relocate-ordered-home-v2", "arch": "x86_64",
                         "mode": "debug", "triple": "x86_64-elf", "image_format": "bios-disk",
                         "cxxflags": [], "asflags": [], "ldflags": [], "defines": ["OK_NATIVE_SIGNAL_RUNTIME"],
                         "native_signal_profile": "bounded-bootcpu-v1",
                         "native_init_profile": "designated-pid1-native-linux-adoption-v2",
                         "native_termination_profile": "bootcpu-positive-pid-probe-term-kill-deferred-v1",
                         "native_credentials_profile": EXPECTED_CREDENTIALS_PROFILE,
                         "boot_archive_directory_profile": "root-owned-ram-exact-sticky-sgid-v1",
                         "native_console_input_profile": "pid1-issued-epoch-fork-exec-leader-revoke-ntty-compat-default-v2",
                         "native_persistent_sync_profile": "retained-linked-mounted-ordered-journal-device-flush-v1",
                         "native_mount_info_profile": "global-nine-slot-read-only-derived-generation-v1",
                         "native_power_profile": "original-init-scalar-prepare-queued-commit-v1",
                         "native_metadata_profile": NATIVE_METADATA_PROFILE,
                         "native_sessions_profile": NATIVE_SESSIONS_PROFILE,
                         "native_group_signal_profile": NATIVE_GROUP_SIGNAL_PROFILE,
                         "native_console_control_profile": NATIVE_CONSOLE_CONTROL_PROFILE,
                         "native_pty_profile": NATIVE_PTY_PROFILE,
                         "native_tty_profile": NATIVE_TTY_PROFILE,
                         "native_job_control_profile": NATIVE_JOB_CONTROL_PROFILE,
                         "terminal_reboot_backend": "unsupported",
                         "terminal_poweroff_backend": "unsupported",
                         "module_profile": "okmod-elf-rel-v1", "module_cxxflags": ["-fno-common"],
                         "module_ldflags": [], "module_exports": "module/exports.txt",
                         "compiler": {"family": "gcc", "version": "14.2.0"}, "files": files}
        import kernel_sdk
        for name, defines, records in (("window", kernel_sdk.WINDOW_DEFINES, kernel_sdk.WINDOW_RECORDS),
                                        ("display", kernel_sdk.DISPLAY_DEFINES, kernel_sdk.DISPLAY_RECORDS)):
            guard = "OK_UAPI_" + name.upper() + "_H"
            lines = ["#ifndef " + guard, "#define " + guard]
            lines.extend(f"#define {key} {value}" for key, value in defines.items())
            lines.extend(f"struct {key} {value};" for key, value in records.items())
            path = self.sdk / f"include/ok/uapi/{name}.h"
            path.write_text("\n".join([*lines, "#endif", ""]))
            files[str(path.relative_to(self.sdk))] = hashlib.sha256(path.read_bytes()).hexdigest()
        self.save()

    def save(self):
        (self.sdk / "manifest.json").write_text(json.dumps(self.manifest))

    @staticmethod
    def arm_image(size=64, target=48):
        image = bytearray(size)
        struct.pack_into("<I", image, 0, 0xea000000 | ((target - 8) // 4 & 0x00ffffff))
        struct.pack_into("<III", image, 0x24, 0x016f2818, 0x40010000, 0x40010000 + size)
        struct.pack_into("<I", image, target, 0xe1a00000)
        return bytes(image)

    def set_arm_image(self, payload):
        self.manifest.update(arch="arm32", triple="arm-none-eabi", image_format="arm32-linux-image")
        (self.sdk / "image/kernel.bin").write_bytes(payload)
        self.manifest["files"]["image/kernel.bin"] = hashlib.sha256(payload).hexdigest()
        self.save()

    def test_connected_capability_header_refusals(self):
        declaration = 'inline constexpr std::string_view native_udp_connected_profile = "bounded-static-peer-association-zero-destination-output-v2";\n'
        invalid = (UDP_HEADER.replace(declaration, ""),
                   UDP_HEADER.replace(declaration, declaration + declaration),
                   UDP_HEADER.replace('bounded-static-peer-association-zero-destination-output-v2', "bounded-static-peer-association-v0"))
        name = "include/" + UDP_PROFILE_HEADER
        header = self.sdk / name
        for content in invalid:
            header.write_text(content)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(content=content), self.assertRaisesRegex(ValueError, "UDP profile mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_connected_and_name_header_file_and_hash_refusals(self):
        for relative in ("ok/abi/linux_udp_name_data.hpp", "ok/abi/linux_udp_connected_data.hpp", "ok/net/wire.hpp"):
            name = "include/" + relative
            header = self.sdk / name
            content = header.read_bytes()
            header.unlink()
            with self.subTest(header=relative, refusal="missing file"), self.assertRaisesRegex(ValueError, "artifact is missing"):
                validate_sdk(self.sdk, "x86_64", "debug")
            header.write_bytes(content + b" changed")
            with self.subTest(header=relative, refusal="checksum"), self.assertRaisesRegex(ValueError, "checksum mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")
            header.write_bytes(content)

    def test_previous_zero_port_gap_headers_and_manifests_are_refused(self):
        name = "include/" + UDP_PROFILE_HEADER
        header = self.sdk / name
        for key, old, current in (('native_udp_profile', 'bootcpu-static-peer-ipv4-polling-captured-connected-v2', 'bootcpu-static-peer-ipv4-polling-captured-connected-zero-send-v3'), ('linux_udp_profile', 'bootcpu-static-peer-ipv4-captured-connected-v2', 'bootcpu-static-peer-ipv4-captured-connected-zero-send-v3'), ('native_udp_connected_profile', 'bounded-static-peer-association-port-zero-wire-gap-v1', 'bounded-static-peer-association-zero-destination-output-v2')):
            self.assertEqual(UDP_HEADER.count(current), 1)
            header.write_text(UDP_HEADER.replace(current, old))
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(old=old, boundary="header"), self.assertRaisesRegex(ValueError, "UDP profile mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")
            header.write_text(UDP_HEADER)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.manifest[key] = old
            self.save()
            with self.subTest(old=old, boundary="manifest"), self.assertRaisesRegex(ValueError, "UDP profile mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest[key] = current
            self.save()
        validate_sdk(self.sdk, "x86_64", "debug")

    def test_valid_sdk(self):
        self.assertEqual(validate_sdk(self.sdk, "x86_64", "debug")["arch"], "x86_64")

    def test_unix_pathname_text_capacity(self):
        name = "include/" + UNIX_PATHNAME_PROFILE_HEADER
        header = self.sdk / name
        field = "unix_pathname_text_capacity = 107;"
        self.assertIn(field, header.read_text())
        header.write_text(header.read_text().replace(field, "unix_pathname_text_capacity = 108;"))
        self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
        self.save()
        with self.assertRaisesRegex(ValueError, "unix_pathname_text_capacity"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_exact_udp_manifest_profiles(self):
        for name, valid in (("native_udp_profile", NATIVE_UDP_PROFILE), ("linux_udp_profile", LINUX_UDP_PROFILE),
                            ("native_udp_connected_profile", CONNECTED_UDP_PROFILE)):
            for value in (None, False, {}, "disabled", valid + "-wrong"):
                self.manifest[name] = value
                self.save()
                with self.subTest(name=name, value=value), self.assertRaisesRegex(ValueError, "UDP profile mismatch"):
                    validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest[name] = valid
            self.save()

    def test_udp_headers_are_explicit_hashed_artifacts(self):
        for header in UDP_PROFILE_HEADERS:
            name = "include/" + header
            digest = self.manifest["files"].pop(name)
            self.save()
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "missing artifacts"):
                validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest["files"][name] = digest

    def test_rehashed_udp_contract_mixed_markers_are_rejected(self):
        name = "include/" + UDP_PROFILE_HEADER
        header = self.sdk / name
        for content in (UDP_HEADER.replace("module_abi = 107", "module_abi = 49"),
                        UDP_HEADER.replace("module_abi = 107", "module_abi = 51"),
                        UDP_HEADER.replace("module_abi = 107", "module_abi = 52"),
                        UDP_HEADER.replace("module_abi = 107", "module_abi = 53"),
                        UDP_HEADER.replace("module_abi = 107", "module_abi = 54"),
                        UDP_HEADER.replace("module_abi = 107", "module_abi = 55"),
                        UDP_HEADER.replace("module_abi = 107", "module_abi = 56"),
                        UDP_HEADER.replace("module_abi = 107", "module_abi = 57"),
                        UDP_HEADER.replace("module_abi = 107", "module_abi = 58"),
                        UDP_HEADER.replace("module_abi = 107", "module_abi = 64"),
                        UDP_HEADER.replace("module_abi = 107", "module_abi = 65"),
                        UDP_HEADER.replace("module_abi = 107", "module_abi = 108"),
                        UDP_HEADER.replace("capacity = 16", "capacity = 15"),
                        UDP_HEADER.replace("capacity = 2", "capacity = 1"),
                        UDP_HEADER.replace("capacity = 1472", "capacity = 1500"),
                        UDP_HEADER.replace("capacity = 1514", "capacity = 1518"),
                        UDP_HEADER.replace("bootcpu-static-peer-ipv4-captured-connected-zero-send-v3", "bootcpu-static-peer-ipv4-nonblocking-immediate-v1"),
                        UDP_HEADER.replace("bootcpu-static-peer-ipv4-polling-captured-connected-zero-send-v3", "bootcpu-static-peer-ipv4-polling-captured-receive-v1"),
                        UDP_HEADER + UDP_HEADER):
            header.write_text(content)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(content=content), self.assertRaisesRegex(ValueError, "UDP"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_requires_exact_common_profile(self):
        for profile in (None, False, {}, "disabled", "general-ext4", "serialized-common-v0",
                        "serialized-common-seven-family-zero-refill-bounded-legacy-v1",
                        "serialized-common-seven-family-zero-refill-optional-revoke-legacy-v2"):
            self.manifest["ext4_common_opening_profile"] = profile
            self.save()
            with self.subTest(profile=profile), self.assertRaisesRegex(ValueError, "common-opening profile"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_common_headers_must_be_explicit_hashed_artifacts(self):
        for name in ("include/ok/fs/ext4_mounted_common_profile.hpp",
                     "include/ok/fs/ext4/mount.hpp",
                     "include/ok/block/session_counters.hpp"):
            digest = self.manifest["files"].pop(name)
            self.save()
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "missing artifacts"):
                validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest["files"][name] = digest

    def test_rehashed_common_header_cannot_admit_old_or_duplicate_layout_markers(self):
        name = "include/ok/fs/ext4_mounted_common_profile.hpp"
        header = self.sdk / name
        for content in (COMMON_HEADER.replace("module_abi = 107", "module_abi = 51"),
                        COMMON_HEADER.replace("module_abi = 107", "module_abi = 52"),
                        COMMON_HEADER.replace("module_abi = 107", "module_abi = 53"),
                        COMMON_HEADER.replace("module_abi = 107", "module_abi = 54"),
                        COMMON_HEADER.replace("module_abi = 107", "module_abi = 55"),
                        COMMON_HEADER.replace("module_abi = 107", "module_abi = 56"),
                        COMMON_HEADER.replace("module_abi = 107", "module_abi = 57"),
                        COMMON_HEADER.replace("module_abi = 107", "module_abi = 58"),
                        COMMON_HEADER.replace("module_abi = 107", "module_abi = 64"),
                        COMMON_HEADER.replace("module_abi = 107", "module_abi = 65"),
                        COMMON_HEADER.replace("module_abi = 107", "module_abi = 108"),
                        COMMON_HEADER.replace("counter_bits = 64", "counter_bits = 32"),
                        COMMON_HEADER.replace("optional-revoke-legacy-v4", "unrestricted-v1"),
                        COMMON_HEADER + COMMON_HEADER,
                        "inline constexpr u32 unrelated = 52;\n"):
            header.write_text(content)
            self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(content=content), self.assertRaisesRegex(ValueError, "common-opening"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_requires_compiler_family_and_version_without_running_a_compiler(self):
        for metadata in (None, False, [], {}, {"family": "clang", "version": "14.2.0"},
                         {"family": "gcc", "version": ""}, {"family": "gcc", "version": 14}):
            self.manifest["compiler"] = metadata
            self.save()
            with self.subTest(metadata=metadata), self.assertRaisesRegex(ValueError, "GCC compiler"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_requires_explicit_ordinary_signal_capability(self):
        for value in (None, False, {}, "disabled", "private-debug-v1", "bounded-bootcpu-v2"):
            if value is None:
                self.manifest.pop("native_signal_profile", None)
            else:
                self.manifest["native_signal_profile"] = value
            self.save()
            with self.subTest(profile=value), self.assertRaisesRegex(ValueError, "native_signal_profile"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_requires_exact_init_adoption_capability(self):
        for value in (None, False, {}, "disabled", "designated-pid1-adoption-v1", "designated-pid1-adoption-v2"):
            self.manifest["native_init_profile"] = value
            self.save()
            with self.subTest(profile=value), self.assertRaisesRegex(ValueError, "native_init_profile"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_requires_exact_mounted_dirty_storage_capability(self):
        for value in (None, False, {}, "disabled", "bounded-mounted-dirty-existing-file-v2"):
            self.manifest["ext4_ordered_data_profile"] = value
            self.save()
            with self.subTest(profile=value), self.assertRaisesRegex(ValueError, "mounted-dirty"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_reboot_backend_requires_explicit_matching_machine_policy(self):
        self.assertEqual(validate_sdk(self.sdk, "x86_64", "debug")["terminal_reboot_backend"], "unsupported")
        self.manifest["defines"].append("OK_NATIVE_PC8042_REBOOT=1")
        self.manifest["terminal_reboot_backend"] = "x86_64-pc-8042-v1"
        self.save()
        self.assertEqual(validate_sdk(self.sdk, "x86_64", "debug")["terminal_reboot_backend"], "x86_64-pc-8042-v1")
        self.manifest.update(arch="aarch64", triple=ARCH_TRIPLES["aarch64"])
        self.save()
        with self.assertRaisesRegex(ValueError, "requires x86_64"):
            validate_sdk(self.sdk, "aarch64", "debug")

    def test_reboot_backend_rejects_missing_unknown_or_contradictory_manifest(self):
        for enabled in (False, True):
            self.manifest["defines"] = ["OK_NATIVE_SIGNAL_RUNTIME"] + (["OK_NATIVE_PC8042_REBOOT=1"] if enabled else [])
            for value in (None, False, "pc8042", "x86_64-pc-8042-v0", "unsupported" if enabled else "x86_64-pc-8042-v1"):
                self.manifest["terminal_reboot_backend"] = value
                self.save()
                with self.subTest(enabled=enabled, value=value), self.assertRaisesRegex(ValueError, "reboot backend"):
                    validate_sdk(self.sdk, "x86_64", "debug")
        self.manifest.pop("terminal_reboot_backend")
        self.save()
        with self.assertRaisesRegex(ValueError, "reboot backend"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_reboot_backend_rejects_ambiguous_opt_in_definitions(self):
        name = "OK_NATIVE_PC8042_REBOOT"
        for definitions in ([name], [name + "=0"], [name + "=true"], [name + "=1"] * 2,
                            [name + "=1", name + "=0"], [name + "=1 trailing"],
                            [name + " =1"], [" " + name + "=1"], [name + "()=1"]):
            self.manifest["defines"] = ["OK_NATIVE_SIGNAL_RUNTIME", *definitions]
            self.manifest["terminal_reboot_backend"] = "x86_64-pc-8042-v1"
            self.save()
            with self.subTest(definitions=definitions), self.assertRaisesRegex(ValueError, "canonical opt-in"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_reboot_backend_rejects_direct_and_forwarded_macro_overrides(self):
        name = "OK_NATIVE_PC8042_REBOOT"
        for field in ("cxxflags", "asflags"):
            for flags in (["-D" + name + "=1"], ["-D", name + "=0"], ["-U" + name],
                          ["-U", name], ["-Wp,-D," + name + "=1"], ["-Wp,-U," + name]):
                self.manifest[field] = flags
                self.save()
                with self.subTest(field=field, flags=flags), self.assertRaisesRegex(ValueError, "reboot backend macro override"):
                    validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest[field] = []

    def test_poweroff_backend_requires_explicit_matching_machine_policy(self):
        self.assertEqual(validate_sdk(self.sdk, "x86_64", "debug")["terminal_poweroff_backend"], "unsupported")
        self.manifest["defines"].append("OK_NATIVE_QEMU_PIIX4_POWEROFF=1")
        self.manifest["terminal_poweroff_backend"] = "x86_64-qemu-piix4-pm-v1"
        self.save()
        self.assertEqual(validate_sdk(self.sdk, "x86_64", "debug")["terminal_poweroff_backend"], "x86_64-qemu-piix4-pm-v1")
        self.manifest.update(arch="aarch64", triple=ARCH_TRIPLES["aarch64"])
        self.save()
        with self.assertRaisesRegex(ValueError, "requires x86_64"):
            validate_sdk(self.sdk, "aarch64", "debug")

    def test_poweroff_backend_rejects_missing_unknown_or_contradictory_manifest(self):
        for enabled in (False, True):
            self.manifest["defines"] = ["OK_NATIVE_SIGNAL_RUNTIME"] + (["OK_NATIVE_QEMU_PIIX4_POWEROFF=1"] if enabled else [])
            for value in (None, False, "piix4-pm", "x86_64-qemu-piix4-pm-v0", "unsupported" if enabled else "x86_64-qemu-piix4-pm-v1"):
                self.manifest["terminal_poweroff_backend"] = value
                self.save()
                with self.subTest(enabled=enabled, value=value), self.assertRaisesRegex(ValueError, "poweroff backend"):
                    validate_sdk(self.sdk, "x86_64", "debug")
        self.manifest.pop("terminal_poweroff_backend")
        self.save()
        with self.assertRaisesRegex(ValueError, "poweroff backend"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_platform_power_backends_are_admitted_only_for_their_profile(self):
        import kernel_sdk
        self.assertEqual(set(kernel_sdk.PLATFORM_POWEROFF_BACKENDS), set(ARCH_TRIPLES))
        self.assertEqual(set(kernel_sdk.PLATFORM_REBOOT_BACKENDS), set(ARCH_TRIPLES))
        self.manifest["terminal_poweroff_backend"] = "x86-acpi-pm1-s5-v1"
        self.manifest["terminal_reboot_backend"] = "x86-acpi-reset-8042-v1"
        self.save()
        validated = validate_sdk(self.sdk, "x86_64", "debug")
        self.assertEqual((validated["terminal_poweroff_backend"], validated["terminal_reboot_backend"]),
                         ("x86-acpi-pm1-s5-v1", "x86-acpi-reset-8042-v1"))
        # Another profile's backend, or a platform name under an explicit x86_64 policy, is refused.
        for field, value, policy in (("terminal_poweroff_backend", "arm-psci-system-off-v1", None),
                                     ("terminal_reboot_backend", "fdt-syscon-reboot-v1", None),
                                     ("terminal_poweroff_backend", "x86-acpi-pm1-s5-v1", "OK_NATIVE_QEMU_PIIX4_POWEROFF=1"),
                                     ("terminal_reboot_backend", "x86-acpi-reset-8042-v1", "OK_NATIVE_PC8042_REBOOT=1")):
            self.manifest["defines"] = ["OK_NATIVE_SIGNAL_RUNTIME"] + ([policy] if policy else [])
            self.manifest["terminal_poweroff_backend"] = "x86-acpi-pm1-s5-v1"
            self.manifest["terminal_reboot_backend"] = "x86-acpi-reset-8042-v1"
            self.manifest[field] = value
            if policy == "OK_NATIVE_QEMU_PIIX4_POWEROFF=1":
                self.manifest["terminal_reboot_backend"] = "x86-acpi-reset-8042-v1"
            if policy == "OK_NATIVE_PC8042_REBOOT=1":
                self.manifest["terminal_poweroff_backend"] = "x86-acpi-pm1-s5-v1"
            self.save()
            with self.subTest(field=field, value=value, policy=policy), self.assertRaisesRegex(ValueError, "backend"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_poweroff_backend_rejects_ambiguous_opt_in_definitions(self):
        name = "OK_NATIVE_QEMU_PIIX4_POWEROFF"
        for definitions in ([name], [name + "=0"], [name + "=true"], [name + "=1"] * 2,
                            [name + "=1", name + "=0"], [name + "=1 trailing"],
                            [name + " =1"], [" " + name + "=1"], [name + "()=1"], [name + "+1"], [name + "-1"]):
            self.manifest["defines"] = ["OK_NATIVE_SIGNAL_RUNTIME", *definitions]
            self.manifest["terminal_poweroff_backend"] = "x86_64-qemu-piix4-pm-v1"
            self.save()
            with self.subTest(definitions=definitions), self.assertRaisesRegex(ValueError, "canonical opt-in"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_poweroff_backend_rejects_direct_and_forwarded_macro_overrides(self):
        name = "OK_NATIVE_QEMU_PIIX4_POWEROFF"
        for field in ("cxxflags", "asflags"):
            for flags in (["-D" + name + "=1"], ["-D", name + "=0"], ["-U" + name],
                          ["-U", name], ["-Wp,-D," + name + "=1"], ["-Wp,-U," + name]):
                self.manifest[field] = flags
                self.save()
                with self.subTest(field=field, flags=flags), self.assertRaisesRegex(ValueError, "poweroff backend macro override"):
                    validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest[field] = []

    def test_signal_capability_requires_matching_runtime_definition(self):
        for flags in ([], ["OK_PRIVATE_SIGNAL_DELIVERY_FIXTURE"], ["OK_NATIVE_SIGNAL_RUNTIME=0"],
                      ["OK_NATIVE_SIGNAL_RUNTIME=1"], ["OK_NATIVE_SIGNAL_RUNTIME"] * 2,
                      ["OK_NATIVE_SIGNAL_RUNTIME", "OK_NATIVE_SIGNAL_RUNTIME=0"]):
            self.manifest["defines"] = flags
            self.save()
            with self.subTest(defines=flags), self.assertRaisesRegex(ValueError, "runtime definition"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_release_runtime_is_admitted_without_diagnostics(self):
        self.manifest["mode"] = "release"
        self.save()
        result = validate_sdk(self.sdk, "x86_64", "release")
        self.assertEqual(result["native_signal_profile"], "bounded-bootcpu-v1")

    def test_release_rejects_diagnostic_definitions(self):
        self.manifest["mode"] = "release"
        for field in ("defines", "cxxflags", "asflags"):
            for name in ("OK_ENABLE_TEST_POINTS", "OK_PRIVATE_SIGNAL_DELIVERY_FIXTURE"):
                for suffix in ("", "=1", "=0"):
                    flag = ("" if field == "defines" else "-D") + name + suffix
                    self.manifest[field].append(flag)
                    self.save()
                    with self.subTest(field=field, flag=flag), self.assertRaisesRegex(ValueError, "diagnostics"):
                        validate_sdk(self.sdk, "x86_64", "release")
                    self.manifest[field].pop()

    def test_debug_runtime_allows_explicit_private_diagnostics(self):
        self.manifest["defines"] += ["OK_ENABLE_TEST_POINTS", "OK_PRIVATE_SIGNAL_DELIVERY_FIXTURE"]
        self.save()
        self.assertEqual(validate_sdk(self.sdk, "x86_64", "debug")["native_signal_profile"],
                         "bounded-bootcpu-v1")

    def test_mips64_requires_canonical_assembly_runtime_admission(self):
        self.manifest.update(arch="mips64", triple="mips64-elf", image_format="elf")
        for flags in ([], ["-DOK_NATIVE_SIGNAL_RUNTIME=0"], ["-DOK_NATIVE_SIGNAL_RUNTIME=1"],
                      ["-DOK_NATIVE_SIGNAL_RUNTIME"] * 2):
            self.manifest["asflags"] = flags
            self.save()
            with self.subTest(flags=flags), self.assertRaisesRegex(ValueError, "assembly admission"):
                validate_sdk(self.sdk, "mips64", "debug")
        self.manifest["asflags"] = ["-DOK_NATIVE_SIGNAL_RUNTIME"]
        self.save()
        self.assertEqual(validate_sdk(self.sdk, "mips64", "debug")["arch"], "mips64")

    def test_signal_macro_undef_overrides_are_rejected(self):
        for field in ("cxxflags", "asflags"):
            for name in ("OK_NATIVE_SIGNAL_RUNTIME", "OK_ENABLE_TEST_POINTS", "OK_PRIVATE_SIGNAL_DELIVERY_FIXTURE"):
                for flags in (["-U" + name], ["-U", name], ["-Wp,-U," + name], ["-U " + name]):
                    self.manifest[field] = flags
                    self.save()
                    with self.subTest(field=field, flags=flags), self.assertRaisesRegex(ValueError, "macro override"):
                        validate_sdk(self.sdk, "x86_64", "debug")
                self.manifest[field] = []

    def test_private_diagnostics_require_debug_test_points(self):
        self.manifest["defines"].append("OK_PRIVATE_SIGNAL_DELIVERY_FIXTURE")
        self.save()
        with self.assertRaisesRegex(ValueError, "private diagnostics require"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_debug_diagnostics_use_canonical_definitions(self):
        for name in ("OK_ENABLE_TEST_POINTS", "OK_PRIVATE_SIGNAL_DELIVERY_FIXTURE"):
            for definitions in ([name + "=1"], [name + "=0"], [name, name]):
                self.manifest["defines"] = ["OK_NATIVE_SIGNAL_RUNTIME", *definitions]
                self.save()
                with self.subTest(definitions=definitions), self.assertRaisesRegex(ValueError, "canonical bare"):
                    validate_sdk(self.sdk, "x86_64", "debug")

    def test_diagnostics_cannot_bypass_canonical_defines_through_flags(self):
        for name in ("OK_ENABLE_TEST_POINTS", "OK_PRIVATE_SIGNAL_DELIVERY_FIXTURE"):
            for flags in (["-D" + name], ["-D", name], ["-Wp,-D," + name]):
                self.manifest["cxxflags"] = flags
                self.save()
                with self.subTest(flags=flags), self.assertRaisesRegex(ValueError, "canonical exported"):
                    validate_sdk(self.sdk, "x86_64", "debug")
        self.manifest["cxxflags"] = []
        self.manifest["asflags"] = ["-DOK_ENABLE_TEST_POINTS"]
        self.save()
        with self.assertRaisesRegex(ValueError, "assembly admission"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_directory_rename_profile_is_required(self):
        self.manifest.pop("ext4_directory_rename_profile")
        self.save()
        with self.assertRaisesRegex(ValueError, "directory-rename profile mismatch"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_reject_directory_rename_profile_without_ordered_home_boundary(self):
        for profile in ("bounded-mounted-dirty-same-dir-absent-fit-v1",
                        "bounded-mounted-dirty-same-dir-absent-fit-ordered-home-v1",
                        "bounded-mounted-dirty-same-dir-absent-fit-or-relocate-ordered-home-v1",
                        "bounded-mounted-dirty-same-dir-absent-fit-or-relocate-ordered-home-v3",
                        "bounded-mounted-dirty-existing-file-v1", "unknown"):
            self.manifest["ext4_directory_rename_profile"] = profile
            self.save()
            with self.subTest(profile=profile), self.assertRaisesRegex(ValueError, "directory-rename profile mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_reject_missing_or_mismatched_empty_create_profile(self):
        for profile in (None, "bounded-empty-regular-v1", ""):
            if profile is None:
                self.manifest.pop("ext4_empty_create_profile", None)
            else:
                self.manifest["ext4_empty_create_profile"] = profile
            self.save()
            with self.subTest(profile=profile), self.assertRaisesRegex(ValueError, "empty-create profile mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_reject_missing_or_mismatched_first_data_profile(self):
        for profile in (None, False, "", "bounded-mounted-dirty-empty-regular-initial-attrs-ordered-home-v1",
                        "bounded-mounted-dirty-fresh-empty-first-block-ordered-home-v2"):
            if profile is None:
                self.manifest.pop("ext4_first_data_profile", None)
            else:
                self.manifest["ext4_first_data_profile"] = profile
            self.save()
            with self.subTest(profile=profile), self.assertRaisesRegex(ValueError, "first-data profile mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_reject_wrong_arch_and_mode(self):
        for arch, mode in (("aarch64", "debug"), ("x86_64", "release")):
            with self.subTest(arch=arch, mode=mode), self.assertRaisesRegex(ValueError, "mismatch"):
                validate_sdk(self.sdk, arch, mode)

    def test_reject_missing_or_mismatched_next_data_profile(self):
        for profile in (None, False, '',
                        'bounded-mounted-dirty-fresh-empty-first-block-ordered-home-v1',
                        'bounded-mounted-dirty-aligned-inline-next-block-ordered-home-v2'):
            if profile is None:
                self.manifest.pop('ext4_next_data_profile', None)
            else:
                self.manifest['ext4_next_data_profile'] = profile
            self.save()
            with self.subTest(profile=profile), self.assertRaisesRegex(ValueError, 'next-data profile mismatch'):
                validate_sdk(self.sdk, 'x86_64', 'debug')

    def test_shell_sdk_needs_the_whole_new_contract(self):
        window = "include/ok/uapi/window.h"
        display = "include/ok/uapi/display.h"
        header = self.sdk / window
        self.assertEqual(validate_sdk(self.sdk, "x86_64", "debug")["abi_version"], 107)
        for key, marker in ((window, "EVENT_REPEAT_STOP"), (window, "uint64_t field"),
                            (window, "IOC_DESIGNATE_INPUT_METHOD"), (window, "uint64_t shell"),
                            (window, "KEY_DISPATCHED"), (window, "pair_pixels"), (window, "service_pixels"),
                            (window, "IOC_DESIGNATE_SHELL"), (window, "uint32_t token"),
                            (window, "BUFFER_SERVICE"), (window, "uint32_t pitch"),
                            (window, "uint32_t padding"), (window, "DESIGNATE_NEXT_OPEN"), (display, "uint32_t scene")):
            path = self.sdk / key
            good = path.read_text()
            path.write_text(good.replace(marker, marker + "_old"))
            self.manifest["files"][key] = hashlib.sha256(path.read_bytes()).hexdigest()
            self.save()
            with self.subTest(marker=marker), self.assertRaisesRegex(ValueError, "UAPI"):
                validate_sdk(self.sdk, "x86_64", "debug")
            path.write_text(good)
            self.manifest["files"][key] = hashlib.sha256(path.read_bytes()).hexdigest()
        header.write_text(header.read_text().replace("SHELL 4U", "SHELL 3U"))
        self.manifest["files"][window] = hashlib.sha256(header.read_bytes()).hexdigest()
        self.save()
        with self.assertRaisesRegex(ValueError, "ROLE_SHELL"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_reject_mismatched_native_interface_abi(self):
        for version in (*range(1, 107), 108):
            self.manifest["abi_version"] = version
            self.save()
            with self.subTest(abi_version=version), self.assertRaisesRegex(ValueError, "abi_version mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_schema_and_native_abi_require_json_integer_identity(self):
        # 1.0 == 1, True == 1 and 71.0 == 71 in Python; these exact-value
        # impostors previously passed the manifest equality comparison.
        for field, accepted in (("schema", 1), ("abi_version", 107)):
            for value in (True, False, float(accepted), float(accepted) + 0.5,
                          str(accepted), None, [], {}):
                self.manifest[field] = value
                self.save()
                with self.subTest(field=field, value=value), self.assertRaisesRegex(
                        ValueError, f"{field} must be an integer"):
                    validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest.pop(field)
            self.save()
            with self.subTest(field=field, missing=True), self.assertRaisesRegex(
                    ValueError, f"{field} must be an integer"):
                validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest[field] = accepted
            self.save()
            admitted = validate_sdk(self.sdk, "x86_64", "debug")
            self.assertIs(type(admitted[field]), int)
            self.assertEqual(admitted[field], accepted)

    def test_integer_schema_identity_still_requires_supported_value(self):
        for version in (0, 2, -1):
            self.manifest["schema"] = version
            self.save()
            with self.subTest(schema=version), self.assertRaisesRegex(ValueError, "schema mismatch"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_reject_mismatched_hashed_native_module_header(self):
        header = self.sdk / "include/ok/core/module.hpp"
        for source in ("inline constexpr u32 kernel_module_abi_version = 48;\n",
                       "inline constexpr u32 kernel_module_abi_version = 49;\n",
                       "inline constexpr u32 kernel_module_abi_version = 50;\n",
                       "inline constexpr u32 kernel_module_abi_version = 51;\n",
                       "inline constexpr u32 kernel_module_abi_version = 52;\n",
                       "inline constexpr u32 kernel_module_abi_version = 53;\n",
                       "inline constexpr u32 kernel_module_abi_version = 54;\n",
                       "inline constexpr u32 kernel_module_abi_version = 55;\n",
                       "inline constexpr u32 kernel_module_abi_version = 56;\n",
                       "inline constexpr u32 kernel_module_abi_version = 57;\n",
                       "inline constexpr u32 kernel_module_abi_version = 58;\n",
                       "inline constexpr u32 kernel_module_abi_version = 59;\n",
                       "inline constexpr u32 kernel_module_abi_version = 60;\n",
                       "inline constexpr u32 kernel_module_abi_version = 63;\n",
                       "inline constexpr u32 kernel_module_abi_version = 64;\n",
                       "inline constexpr u32 kernel_module_abi_version = 65;\n",
                       "inline constexpr u32 kernel_module_abi_version = 66;\n",
                       "inline constexpr u32 kernel_module_abi_version = 67;\n",
                       "inline constexpr u32 kernel_module_abi_version = 68;\n",
                       "inline constexpr u32 kernel_module_abi_version = 69;\n",
                       "inline constexpr u32 kernel_module_abi_version = 71;\n",
                       "inline constexpr u32 unrelated = 49;\n",
                       "inline constexpr u32 kernel_module_abi_version = 107;\n" * 2):
            header.write_text(source)
            self.manifest["files"]["include/ok/core/module.hpp"] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(source=source), self.assertRaisesRegex(ValueError, "ABI107 header"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_scheduler_limits_follow_the_hashed_sdk(self):
        def put(header, source):
            name = "include/" + header
            (self.sdk / name).write_text(source)
            self.manifest["files"][name] = hashlib.sha256(source.encode()).hexdigest()
            self.save()

        headers = self.sdk / "include"
        put(TASK_TABLE_HEADER, "inline constexpr usize max_processes = 128;\n")
        children = "inline constexpr usize max_process_children = 127;\n"
        put(RESOURCES_HEADER, children + "inline constexpr usize max_process_fds = 64;\n")
        with self.assertRaisesRegex(ValueError, "futex requeue contract mismatch"):
            validate_sdk(self.sdk, "x86_64", "debug")
        put(FUTEX_REQUEUE_PROFILE_HEADER, FUTEX_REQUEUE_HEADER.replace(f"waiter_capacity = {PROCESS_CAPACITY};",
                                                                      "waiter_capacity = 128;"))
        with self.assertRaisesRegex(ValueError, "sessions profile"):
            validate_sdk(self.sdk, "x86_64", "debug")
        for profile in (NATIVE_SESSIONS_PROFILE_HEADER, NATIVE_GROUP_SIGNAL_PROFILE_HEADER, NATIVE_JOB_CONTROL_PROFILE_HEADER):
            put(profile, (headers / profile).read_text().replace(f"process_capacity = {PROCESS_CAPACITY};",
                                                                "process_capacity = 128;")
                .replace(f"owed_kernel_records = {PROCESS_CAPACITY};", "owed_kernel_records = 128;"))
        put(RESOURCES_HEADER, children + f'#include "{FILE_LIMITS_HEADER}"\n')
        with self.assertRaisesRegex(ValueError, "hashed file limits"):
            validate_sdk(self.sdk, "x86_64", "debug")
        put(FILE_LIMITS_HEADER, "#if defined(OK_HOSTED_MAX_PROCESS_FDS) && __STDC_HOSTED__ && "
            "!defined(OK_KERNEL_FREESTANDING)\ninline constexpr usize max_process_fds = OK_HOSTED_MAX_PROCESS_FDS;\n"
            "#else\ninline constexpr usize max_process_fds = 256;\n#endif\n")
        manifest = validate_sdk(self.sdk, "x86_64", "debug")
        self.assertEqual(scheduler_limits(headers, manifest["files"]),
                         {"OK_SDK_MAX_PROCESSES": 128, "OK_SDK_MAX_PROCESS_FDS": 256})
        for header, name in ((FILE_LIMITS_HEADER, "max_process_fds"), (TASK_TABLE_HEADER, "max_processes")):
            good = (headers / header).read_text()
            line = f"inline constexpr usize {name} = 128;\n"
            for bad in ("", line * 2, line.replace("128", "0"), "#if 0\n" + line + "#endif\n", "/*\n" + line + "*/\n"):
                put(header, bad)
                with self.subTest(name=name, bad=bad), self.assertRaises(ValueError):
                    validate_sdk(self.sdk, "x86_64", "debug")
            put(header, good)

    def test_device_headers_require_manifest_hashes(self):
        for header in ("display/device.hpp", "display/seat.hpp", "uapi/input.h", "uapi/display.h"):
            key = "include/ok/" + header
            digest = self.manifest["files"].pop(key)
            self.save()
            with self.subTest(header=header), self.assertRaisesRegex(ValueError, "missing artifacts"):
                validate_sdk(self.sdk, "x86_64", "debug")
            self.manifest["files"][key] = digest

    def test_scheduler_replacement_during_validation_and_after_admission(self):
        from kernel_sdk import capacity_contract
        header = self.sdk / "include" / RESOURCES_HEADER
        original = header.read_bytes()
        replacement = original.replace(b"max_process_fds = 64;", b"max_process_fds = 128;")
        self.assertNotEqual(original, replacement)
        read = Path.read_bytes

        def replace_after_hash(path):
            data = read(path)
            if path == header:
                header.write_bytes(replacement)
            return data

        with patch.object(Path, "read_bytes", replace_after_hash), self.assertRaisesRegex(ValueError, "checksum"):
            validate_sdk(self.sdk, "x86_64", "debug")
        header.write_bytes(original)
        manifest = validate_sdk(self.sdk, "x86_64", "debug")
        header.write_bytes(replacement)
        with self.assertRaisesRegex(ValueError, "checksum"):
            capacity_contract(self.sdk, manifest)

    def scheduler_header(self, header, source):
        data = source.encode()
        (self.sdk / "include" / header).write_bytes(data)
        self.manifest["files"]["include/" + header] = hashlib.sha256(data).hexdigest()

    def test_adoption_bound(self):
        headers = self.sdk / "include"
        files = self.manifest["files"]
        direct = "inline constexpr usize max_process_fds = 64;\n"
        children = f"inline constexpr usize max_process_children = {PROCESS_CAPACITY - 1};\n"
        brace = "inline constexpr usize max_process_children{16};\n"
        for source in ("", brace, children + brace, children * 2,
                       children.replace(str(PROCESS_CAPACITY - 1), str(PROCESS_CAPACITY - 2)),
                       "#if 0\n" + children + "#endif\n", "/*\n" + children + "*/\n",
                       'auto old = R"(\n' + children + ')";\n'):
            self.scheduler_header(RESOURCES_HEADER, direct + source)
            with self.subTest(source=source), self.assertRaises(ValueError):
                scheduler_limits(headers, files)
        self.scheduler_header(RESOURCES_HEADER, direct + children)
        self.assertEqual(scheduler_limits(headers, files)["OK_SDK_MAX_PROCESSES"], PROCESS_CAPACITY)
        files.pop("include/" + RESOURCES_HEADER)
        with self.assertRaises(ValueError):
            scheduler_limits(headers, files)

    def test_scheduler_limit_selection_and_layout(self):
        headers = self.sdk / "include"
        files = self.manifest["files"]
        children = f"inline constexpr usize max_process_children = {PROCESS_CAPACITY};\n"
        split = f'#include "{FILE_LIMITS_HEADER}"\n'
        direct = "inline constexpr usize max_process_fds = 64;\n"
        self.scheduler_header(FILE_LIMITS_HEADER, direct.replace("64", "32"))
        for decoy in ("/*\n" + split + "*/\n", 'auto old = R"(\n' + split + ')";\n'):
            self.scheduler_header(RESOURCES_HEADER, children + decoy + direct)
            self.assertEqual(scheduler_limits(headers, files)["OK_SDK_MAX_PROCESS_FDS"], 64)
        self.scheduler_header(RESOURCES_HEADER, children + split + 'auto old = "max_process_fds = 64;";\n')
        self.assertEqual(scheduler_limits(headers, files)["OK_SDK_MAX_PROCESS_FDS"], 32)
        for source in ("#if 0\n" + split + "#endif\n", direct + split, split + direct,
                       direct + split.replace("include ", "include"),
                       split + "static_assert(max_process_fds == 64);\n",
                       direct + "inline constexpr usize max_process_children = 16;\n"):
            self.scheduler_header(RESOURCES_HEADER, children + source)
            with self.subTest(source=source), self.assertRaises(ValueError):
                scheduler_limits(headers, files)
        self.scheduler_header(RESOURCES_HEADER, children + direct)
        self.scheduler_header("ok/sched/scheduler.hpp", "static_assert(max_processes == 128);\n")
        with self.assertRaises(ValueError):
            scheduler_limits(headers, files)

    def test_syscall_width(self):
        from kernel_sdk import validate_uapi_version
        header = self.sdk / "include/ok/uapi/syscall.h"
        for number in (2**31, 2**32 + 61):
            for source in (UAPI_HEADER.replace("57ULL", f"{number}ULL"),
                           UAPI_HEADER.replace("#endif", f"#define OK_SYS_OTHER {number}ULL\n#endif")):
                header.write_text(source)
                with self.subTest(number=number), self.assertRaises(ValueError):
                    validate_uapi_version(header)
        header.write_text(UAPI_HEADER.replace("#endif", "#define OK_SYS_OTHER 2147483647ULL\n#endif"))
        validate_uapi_version(header)

    def test_child_event_contract(self):
        name = "include/ok/uapi/syscall.h"
        header = self.sdk / name
        for symbol, value in (("OK_SYS_CHILD_EVENTS", "1036ULL"), ("OK_NATIVE_CHILD_EVENTS_VERSION", "1U"),
                              ("OK_SYS_FORK", "57ULL"), ("OK_SYS_WAIT4", "61ULL"), ("OK_SYS_POLL", "7ULL")):
            line = f"#define {symbol} {value}\n"
            self.assertIn(line, UAPI_HEADER)
            for replacement in ("", line * 2, "// " + line, line.replace(value, "0"),
                                line.replace(value, "(1035ULL + 1ULL)"),
                                line + "#define OK_SYS_OTHER 61ULL\n",
                                line + "#define OK_SYS_OTHER (6ULL + 1ULL)\n",
                                line + "#define OK_SYS_OTHER 1036ULL\n"):
                header.write_text(UAPI_HEADER.replace(line, replacement))
                self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
                self.save()
                with self.subTest(symbol=symbol, replacement=replacement), self.assertRaisesRegex(ValueError, "child events"):
                    validate_sdk(self.sdk, "x86_64", "debug")

    def test_process_job_contract(self):
        name = "include/ok/uapi/syscall.h"
        header = self.sdk / name
        for symbol, value in NATIVE_PROCESS_JOBS_DEFINES.items():
            line = f"#define {symbol} {value}\n"
            self.assertIn(line, UAPI_HEADER)
            for replacement in ("", line * 2, "// " + line, line.replace(value, "9" + value)):
                header.write_text(UAPI_HEADER.replace(line, replacement))
                self.manifest["files"][name] = hashlib.sha256(header.read_bytes()).hexdigest()
                self.save()
                with self.subTest(symbol=symbol, replacement=replacement), self.assertRaisesRegex(ValueError, "process jobs"):
                    validate_sdk(self.sdk, "x86_64", "debug")

    def test_reject_wrong_hashed_uapi_version(self):
        header = self.sdk / "include/ok/uapi/syscall.h"
        for source in (UAPI_HEADER.replace("MINOR 24", "MINOR 9"),
                       UAPI_HEADER.replace("MINOR 24", "MINOR 16"),
                       UAPI_HEADER.replace("MINOR 24", "MINOR 22"),
                       UAPI_HEADER.replace("MINOR 24", "MINOR 25"),
                       UAPI_HEADER.replace("PATCH 0", "PATCH 1"),
                       UAPI_HEADER.replace("MAJOR 0", "MAJOR 1"),
                       UAPI_HEADER.replace("#define OK_UAPI_VERSION_MINOR 24\n", ""),
                       UAPI_HEADER + "#define OK_UAPI_VERSION_MINOR 24\n"):
            header.write_text(source)
            self.manifest["files"]["include/ok/uapi/syscall.h"] = hashlib.sha256(header.read_bytes()).hexdigest()
            self.save()
            with self.subTest(source=source), self.assertRaisesRegex(ValueError, "UAPI 0.24.0"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_all_ten_profile_contracts(self):
        for arch, triple in ARCH_TRIPLES.items():
            with self.subTest(arch=arch):
                self.manifest["asflags"] = ["-DOK_NATIVE_SIGNAL_RUNTIME"] if arch == "mips64" else []
                if arch == "arm32":
                    self.set_arm_image(self.arm_image())
                else:
                    image_format = {"i386": "bios-disk", "x86_64": "bios-disk", "aarch64": "linux-image"}.get(arch, "elf")
                    self.manifest.update(arch=arch, triple=triple, image_format=image_format)
                    self.save()
                self.assertEqual(validate_sdk(self.sdk, arch, "debug")["arch"], arch)

    def test_arm32_requires_explicit_format(self):
        self.set_arm_image(self.arm_image())
        for image_format in ("elf", "linux-image", "bios-disk"):
            self.manifest["image_format"] = image_format
            self.save()
            with self.subTest(image_format=image_format), self.assertRaisesRegex(ValueError, "ARM-only"):
                validate_sdk(self.sdk, "arm32", "debug")

    def test_arm_format_cannot_be_used_by_other_architectures(self):
        self.set_arm_image(self.arm_image())
        for arch, triple in ARCH_TRIPLES.items():
            if arch == "arm32":
                continue
            self.manifest.update(arch=arch, triple=triple)
            self.manifest["asflags"] = ["-DOK_NATIVE_SIGNAL_RUNTIME"] if arch == "mips64" else []
            self.save()
            with self.subTest(arch=arch), self.assertRaisesRegex(ValueError, "ARM-only"):
                validate_sdk(self.sdk, arch, "debug")

    def test_arm_entry_at_first_and_last_complete_instruction(self):
        for size, target in ((52, 48), (64, 48), (64, 60), (65, 60)):
            with self.subTest(size=size, target=target):
                self.set_arm_image(self.arm_image(size, target))
                validate_sdk(self.sdk, "arm32", "debug")

    def test_arm_header_and_entry_truncation_rejected(self):
        image = self.arm_image()
        for size in range(52):
            with self.subTest(size=size), self.assertRaisesRegex(ValueError, "truncated"):
                validate_arm32_image(image[:size])

    def test_arm_header_corruption_rejected_even_with_matching_checksum(self):
        cases = (
            (0x24, 0, "magic"), (0x24, 0x18286f01, "magic"),
            (0x28, 0x40008000, "link"), (0x28, 0xfffffff0, "link"),
            (0x2c, 0x40010000, "extent"), (0x2c, 0x4000ffff, "extent"),
            (0x2c, 0x4001003f, "extent"), (0x2c, 0x40010041, "extent"),
            (0x2c, 0x10, "extent"), (0x2c, 0xffffffff, "extent"),
            (0, 0x0a00000a, "unconditional"), (0, 0xeb00000a, "unconditional"),
            (0, 0xfa00000a, "unconditional"), (0, 0xe12fff10, "unconditional"),
            (0, 0x0a0000ea, "unconditional"),
            (0, 0xea000009, "branch"), (0, 0xea00000e, "branch"),
            (0, 0xeafffffe, "branch"), (0, 0xea800000, "branch"),
            (0, 0xea7fffff, "branch"),
        )
        for offset, value, error in cases:
            with self.subTest(offset=offset, value=hex(value)):
                payload = bytearray(self.arm_image())
                struct.pack_into("<I", payload, offset, value)
                self.set_arm_image(payload)
                with self.assertRaisesRegex(ValueError, error):
                    validate_sdk(self.sdk, "arm32", "debug")

    def test_arm_partial_destination_instruction_is_rejected(self):
        payload = bytearray(self.arm_image(64, 60)[:63])
        struct.pack_into("<I", payload, 0x2c, 0x40010000 + len(payload))
        with self.assertRaisesRegex(ValueError, "branch"):
            validate_arm32_image(payload)

    def test_arm_extra_or_missing_bytes_rejected(self):
        payload = self.arm_image()
        for altered in (payload + b"\0", payload[:-1]):
            with self.subTest(size=len(altered)), self.assertRaisesRegex(ValueError, "extent"):
                validate_arm32_image(altered)

    def test_arm_assembler_validates_new_raw_payload_before_publication(self):
        output = self.root / "image.bin"
        self.set_arm_image(self.arm_image())
        for payload, valid in ((self.arm_image(80, 76), True), (b"not an ARM image", False)):
            with self.subTest(valid=valid):
                def objcopy(args, check):
                    self.assertEqual(args[1:3], ["-O", "binary"])
                    Path(args[-1]).write_bytes(payload)
                output.write_bytes(b"previous image")
                with patch("kernel_sdk.subprocess.run", side_effect=objcopy):
                    if valid:
                        assemble_image(self.sdk / "image/kernel.elf", output, self.sdk, "arm32-linux-image", Path("objcopy"))
                        self.assertEqual(output.read_bytes(), payload)
                    else:
                        with self.assertRaisesRegex(ValueError, "truncated"):
                            assemble_image(self.sdk / "image/kernel.elf", output, self.sdk, "arm32-linux-image", Path("objcopy"))
                        self.assertEqual(output.read_bytes(), b"previous image")

    def test_arm_assembler_requires_objcopy(self):
        with self.assertRaisesRegex(ValueError, "objcopy"):
            assemble_image(self.sdk / "image/kernel.elf", self.root / "image.bin", self.sdk, "arm32-linux-image", None)

    def test_unknown_assembly_format_fails_before_running_tools(self):
        with patch("kernel_sdk.subprocess.run") as run, self.assertRaisesRegex(ValueError, "unsupported"):
            assemble_image(self.sdk / "image/kernel.elf", self.root / "image.bin", self.sdk, "unknown", Path("objcopy"))
        run.assert_not_called()

    def test_assembler_abi_flags_are_required(self):
        for invalid in (None, "-mabi=64", [64]):
            self.manifest["asflags"] = invalid
            self.save()
            with self.subTest(flags=invalid), self.assertRaisesRegex(ValueError, "asflags"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_matching_compiler_abi(self):
        with patch("kernel_sdk.subprocess.check_output", side_effect=["x86_64-elf\n", "14.2.0\n"]):
            validate_sdk(self.sdk, "x86_64", "debug", Path("g++"))

    def test_mismatched_compiler_abi(self):
        for triple, version in (("aarch64-elf", "14.2.0"), ("x86_64-elf", "13.3.0")):
            with self.subTest(triple=triple, version=version), patch(
                "kernel_sdk.subprocess.check_output", side_effect=[triple, version]
            ), self.assertRaisesRegex(ValueError, r"C\+\+ module ABI"):
                validate_sdk(self.sdk, "x86_64", "debug", Path("g++"))

    def test_missing_sdk_has_build_instruction(self):
        with self.assertRaisesRegex(ValueError, "kernel-sdk"):
            validate_sdk(self.root / "missing", "x86_64", "debug")

    def test_modified_headers_cannot_mix_with_old_library(self):
        (self.sdk / "include/ok/uapi/syscall.h").write_text("changed ABI")
        with self.assertRaisesRegex(ValueError, "checksum"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_reject_missing_boot_library(self):
        (self.sdk / "lib/libokernel_boot.a").unlink()
        with self.assertRaisesRegex(ValueError, "artifact is missing"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_reject_manifest_without_required_artifact(self):
        del self.manifest["files"]["lib/libokernel.a"]
        self.save()
        with self.assertRaisesRegex(ValueError, "missing artifacts"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_reject_path_escape(self):
        self.manifest["files"]["../secret"] = "0" * 64
        self.save()
        with self.assertRaisesRegex(ValueError, "escapes"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_elf_image_is_copied_without_conversion(self):
        elf = self.sdk / "image/kernel.elf"
        output = self.root / "image.bin"
        assemble_image(elf, output, self.sdk, "elf", None)
        self.assertEqual(output.read_bytes(), elf.read_bytes())

    def assemble_bios(self, payload):
        def objcopy(args, check):
            Path(args[-1]).write_bytes(payload)
        output = self.root / "image.bin"
        with patch("kernel_sdk.subprocess.run", side_effect=objcopy):
            assemble_image(self.sdk / "image/kernel.elf", output, self.sdk, "bios-disk", Path("objcopy"))
        return output.read_bytes()

    def set_extended_bios_loader(self, capacity=EXTENDED_BIOS_PAYLOAD_CAPACITY):
        boot = bytearray((self.sdk / "boot/boot16.bin").read_bytes())
        boot[0x1f0:0x1f8] = b"OKB2" + struct.pack("<I", capacity)
        (self.sdk / "boot/boot16.bin").write_bytes(boot)
        self.manifest["files"]["boot/boot16.bin"] = hashlib.sha256(boot).hexdigest()
        self.manifest["bios_payload_bytes"] = capacity
        self.save()

    def test_bios_sector_payload_and_padding(self):
        image = self.assemble_bios(b"payload")
        self.assertEqual(len(image), 512 + LEGACY_BIOS_PAYLOAD_CAPACITY)
        self.assertEqual(image[510:519], b"\x55\xaapayload")
        self.assertFalse(any(image[519:]))

    def test_bios_payload_overflow_fails(self):
        with self.assertRaisesRegex(ValueError, "too large"):
            self.assemble_bios(bytes(LEGACY_BIOS_PAYLOAD_CAPACITY + 1))

    def test_extended_bios_manifest_admits_8mib_payload(self):
        self.set_extended_bios_loader()
        self.assertEqual(validate_sdk(self.sdk, "x86_64", "debug")["bios_payload_bytes"],
                         EXTENDED_BIOS_PAYLOAD_CAPACITY)
        payload = bytes(LEGACY_BIOS_PAYLOAD_CAPACITY + 1)
        image = self.assemble_bios(payload)
        self.assertEqual(len(image), 512 + EXTENDED_BIOS_PAYLOAD_CAPACITY)
        self.assertEqual(image[512:512 + len(payload)], payload)

    def test_extended_bios_payload_overflow_fails(self):
        self.set_extended_bios_loader()
        with self.assertRaisesRegex(ValueError, "too large"):
            self.assemble_bios(bytes(EXTENDED_BIOS_PAYLOAD_CAPACITY + 1))

    def test_large_bios_manifest_admits_16mib_payload(self):
        # The 16 MiB loader (kernel smp-scaling WP7b) takes a payload the
        # 8 MiB one refused, up to its last byte, and refuses one byte more.
        self.set_extended_bios_loader(LARGE_BIOS_PAYLOAD_CAPACITY)
        self.assertEqual(validate_sdk(self.sdk, "x86_64", "debug")["bios_payload_bytes"],
                         LARGE_BIOS_PAYLOAD_CAPACITY)
        for size in (EXTENDED_BIOS_PAYLOAD_CAPACITY + 1, LARGE_BIOS_PAYLOAD_CAPACITY):
            with self.subTest(size=size):
                payload = bytes([0x5a]) * size
                image = self.assemble_bios(payload)
                self.assertEqual(len(image), 512 + LARGE_BIOS_PAYLOAD_CAPACITY)
                self.assertEqual(image[512:512 + size], payload)
        with self.assertRaisesRegex(ValueError, "too large"):
            self.assemble_bios(bytes(LARGE_BIOS_PAYLOAD_CAPACITY + 1))

    def test_reject_large_loader_with_8mib_manifest_extent(self):
        self.set_extended_bios_loader(LARGE_BIOS_PAYLOAD_CAPACITY)
        self.manifest["bios_payload_bytes"] = EXTENDED_BIOS_PAYLOAD_CAPACITY
        self.save()
        with self.assertRaisesRegex(ValueError, "loader and manifest"):
            validate_sdk(self.sdk, "x86_64", "debug")

    def test_reject_extended_manifest_with_legacy_loader(self):
        self.manifest["bios_payload_bytes"] = EXTENDED_BIOS_PAYLOAD_CAPACITY
        self.save()
        with self.assertRaisesRegex(ValueError, "loader and manifest"):
            validate_sdk(self.sdk, "x86_64", "debug")
        with self.assertRaisesRegex(ValueError, "loader and manifest"):
            self.assemble_bios(b"payload")

    def test_reject_versioned_loader_with_missing_or_wrong_manifest_extent(self):
        self.set_extended_bios_loader()
        for value in (None, LEGACY_BIOS_PAYLOAD_CAPACITY):
            if value is None:
                self.manifest.pop("bios_payload_bytes", None)
            else:
                self.manifest["bios_payload_bytes"] = value
            self.save()
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, "loader and manifest"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_reject_malformed_bios_payload_extent(self):
        for value in (0, 4 * 1024 * 1024 + 512, 12 * 1024 * 1024, 32 * 1024 * 1024, "16777216", None, True):
            self.manifest["bios_payload_bytes"] = value
            self.save()
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, "BIOS payload extent"):
                validate_sdk(self.sdk, "x86_64", "debug")

    def test_bios_invalid_signature_fails(self):
        (self.sdk / "boot/boot16.bin").write_bytes(bytes(512))
        with self.assertRaisesRegex(ValueError, "boot sector"):
            self.assemble_bios(b"payload")


if __name__ == "__main__":
    unittest.main()
