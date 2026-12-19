# Services complete (WT3.5)

`feat/services-complete` against kernel main 92d4885 (module ABI 88, UAPI
0.17.0), debug kernel SDKs exported from a detached kernel worktree, single-CPU
QEMU 10.2 TCG unless noted. The services are documented in
[SEAT_SESSION](../SEAT_SESSION.md), [DEVICE_MANAGER](../DEVICE_MANAGER.md),
[PERSISTENT_SERVICES](../PERSISTENT_SERVICES.md) and
[NATIVE_LOGGING](NATIVE_LOGGING.md). Hosted tests and guest gates are kept
apart: hosted controls exercise the actual policy code without a kernel, the
guest gates boot the distribution and are emulated-device execution, not
physical hardware.

## Round 2: kernel branches that close three gaps

Against three kernel branches from main 92d4885 (module ABI 88; none
merged yet), each validated with the kernel's build-and-test on ten profiles
before its OS gate:

| Kernel branch | Closes | OS result |
| --- | --- | --- |
| `fix/module-load-credentials` | `OK_SYS_LOAD_MODULE` had no credential check: the table handler now admits only an effective root (or the kernel), EPERM otherwise | drivers-as-modules boot path (`qemu-distro --fs=ext4 --require-native`) 10/10 with the module loads unchanged |
| `fix/durable-persistent-sync` | `OK_SYS_SYNC_PERSISTENT` on the durable ext4 writer (the clean-seal barrier: commit, checkpoint, empty log, FLUSH) | `test_log_rotation.py` on the default durable root: 10/10 PASS (was 10/10 BLOCKED): logd ready under PID1 with the rotation policy, 30 messages as sequences 1 to 30, four bounded contiguous generations, the second boot continued at 31 to 33, HALT sealed the root after each boot, e2fsck -fn clean |
| `feat/platform-power` | power-off and reset backends on all ten profiles, discovered at boot; SDK backend names | `test_power_actions.py` 10/10 PASS: power-off sealed the root and QEMU exited by itself with status 0, reboot sealed it and booted the same disk again in the same QEMU process; e2fsck -fn clean (loongarch64 on its second attempt: QEMU exited before the first boot's prompt; earlier single runs on all profiles but ppc, mips64 and rv32 also passed) |

`tools/kernel_sdk.py` admits the platform backend names (each profile's own
name only, `unsupported` for older kernels; the explicit x86_64 policies keep
theirs). The backends per board:

| Profile | Power-off | Reboot |
| --- | --- | --- |
| i386, x86_64 | ACPI PM1a S5 (`x86-acpi-pm1-s5-v1`) | 8042 pulse; QEMU's pc FADT declares no reset register (`x86-acpi-reset-8042-v1`) |
| aarch64, arm32 | PSCI SYSTEM_OFF over HVC | PSCI SYSTEM_RESET |
| rv64, rv32 | FDT syscon test finisher 0x5555 | 0x7777 |
| loongarch64 | FDT syscon to the ACPI GED sleep control | GED reset 0x42 |
| mips, mips64 | PIIX4 PM S5 after programming PMBA | Malta FPGA SOFTRES 0x42 |
| ppc | e500 gpio-poweroff line | GUTS RSTCR HRESET_REQ |

## Results (round 1, kernel main)

Guest gates (each run boots a private copy of the image; QEMU 10.2 from
SysToolchain 0.1.0; ppc on the native e500v2 profile):

| Gate | Profiles | Result |
| --- | --- | --- |
| `test_power_actions.py`, default SDKs | 10 | 10/10 BLOCKED as designed: no SDK names a terminal backend; poweroff and reboot refused with `ERROR code=unsupported` (EOPNOTSUPP from PREPARE) before the graph changed, `service-ctl status` unchanged, then HALT sealed the root; e2fsck -fn clean after both boots |
| `test_power_actions.py`, x86_64 SDK with `native_pc8042_reboot` and `native_qemu_piix4_poweroff` | x86_64, 3 runs | 3/3 PASS: poweroff sealed the root and QEMU exited with status 0 by itself (0.0 s after the kernel's report, `--exit-timeout` 30 s), reboot sealed it and the same QEMU process booted the same disk again without a journal replay and read both markers, final poweroff exit 0; e2fsck -fn clean |
| `test_seat_broker.py` (seatd under PID1) | 10 | 10/10 PASS: 3 switches, 1 forced revocation (the ignoring client killed after 2 s; its zombie gave `exit-unconfirmed` and the next ACQUIRE succeeded), lease generations 1,2,3,4, every handover after the previous release, QMP screendumps red/green/blue/red, REVOKE, `service-ctl restart seatd`, clean halt, e2fsck clean |
| `test_session_devices.py` (devd, seatd, sessiond under PID1) | 10 | 10/10 PASS: devd inventory 12 to 16 nodes, 1 CPU, 0 modules on the journalled root; seat0 policy refused (errno 95); `/dev/pts/0` added then removed; two sessions, `sessionctl activate 2` switched seat0, `terminate 2` handed it back (`holder-killed` on 9 profiles, the exiting process still answered `kill(pid, 0)`; `holder-exited` on ppc), `terminate 1` removed `/run/user/0`; clean halt |
| `test_session_devices.py --smp 2` | x86_64, aarch64, rv64 | 3/3 PASS, plus CPU 1 offline then online reported by devd |
| `test_log_rotation.py`, durable root | 10 | 10/10 BLOCKED: `logd: failed errno=95` (no `OK_SYS_SYNC_PERSISTENT` on the durable writer), PID1 kept restarting logd with backoff, the console stayed usable, HALT sealed the root |
| `test_log_rotation.py --journal-root mounted-metadata` | x86_64, arm32, ppc | 3/3 PASS (x86_64 on its second attempt; the first timed out waiting for the shell prompt and its log was not kept): 30 messages acknowledged as sequences 1 to 30, `system.log`, `system.prev`, `system.prev.2`, `system.prev.3` only, every file at most 1024 bytes, contiguous generations; the second boot continued at 31 to 33 and retained 16 to 33; e2fsck clean after offline replay |
| `test_net_services.py --require-dhcp --supervised` | 10 | 10/10 PASS, 11/11 steps: PID1's netd bound the DHCP lease at boot, ip, DNS, SNTP and three HTTP fetches, `service-ctl restart netd`, the new instance acquired the lease again (the peer counted two DISCOVER/OFFER/REQUEST/ACK exchanges) |

Hosted (actual code, host compiler with ASan/UBSan, not guest evidence):
`tests/tools/test_seat_broker_policy.py`, `test_session_table.py`,
`test_devd_inventory.py`, `test_logging_rotation.py`, together with the
existing logging, time, control, halt, kernel SDK and net-services suites:
122 tests OK. The full `tests/tools` discovery (what `xmake artifact-test`
runs): 1450 tests, 35 skipped, 1 failure in
`test_fat_media_runner.test_synthetic_abnormal_exit_after_success_is_refused`
(its fake QEMU was killed with -9 under host load), which passes when the
suite is run again alone.

Overlap with open OS PR #25 (`fix/shutdown-stop-nic`): none; this worktree
does not touch `modules/system-gui` or `SystemGuiRuntime`.

On the mounted-metadata lane, a boot of a disk whose journal e2fsck -fy had
replayed offline made logd fail its first append with errno 14 (EFAULT); the
gate therefore boots the disk as the guest left it and replays only a copy.
That lane is retained, not the product root.

## Generic shutdown backends: blocked on kernel main (round 1)

The OS cannot supply a platform power action. PID1 reserves the action with
`OK_SYS_POWER_PREPARE`, retires the service graph and queues it with
`OK_SYS_POWER_COMMIT`; the kernel then seals storage at its outer boundary and
performs the final action through a backend compiled into the kernel
(`ok::arch::TerminalBackend<Architecture>` in `src/arch/terminal_power.cpp`,
behind `ok::arch::preflight_terminal_power_action` and
`ok::arch::terminal_power_action`). Only x86_64 has optional backends
(`native_pc8042_reboot`, `native_qemu_piix4_poweroff`); every other profile
uses `CpuHoldBackend`, which supports HALT only. The module export table
(`src/core/module_exports.cpp`, `module/exports.txt`) has no power hook, so a
distribution driver module cannot provide one either. Every OS-side piece is
in place: `service-ctl poweroff|reboot`, PID1's lifecycle, the storage
callbacks (which admit HALT, REBOOT and POWEROFF through the selected
backend) and `scripts/test_power_actions.py`, which passes as soon as an SDK
names a backend (shown on x86_64 with the two opt-in policies).

The kernel needs, per profile, a `detail::TerminalPowerBackend`
implementation (`preflight_poweroff`, `request_poweroff`, `preflight_reboot`,
`request_reboot`) and the SDK manifest names in `terminal_poweroff_backend`
and `terminal_reboot_backend` (the OS `tools/kernel_sdk.py`
`validate_terminal_poweroff_backend` then admits the new names):

| Profile | QEMU board | Mechanism | Kernel primitive missing |
| --- | --- | --- | --- |
| x86_64 | pc | ACPI PM1a_CNT SLP_TYP=S5 and the FADT reset register (today: PIIX4 PM by PCI discovery and the 8042, opt-in) | an FADT reader beside `boot::parse_acpi_madt` (`parse_acpi_fadt`: PM1a_CNT, RESET_REG, the DSDT `\_S5` type); default-on selection |
| i386 | pc | same as x86_64 | the same, and the x86_64-only guards (`OK_NATIVE_PC8042_REBOOT`, `OK_NATIVE_QEMU_PIIX4_POWEROFF` reject non-x86_64) |
| aarch64 | virt | PSCI SYSTEM_OFF (0x84000008) and SYSTEM_RESET (0x84000009), HVC conduit | a PSCI call backend using the conduit `boot::parse_fdt_cpus` already records (`psci_hvc`/`psci_smc`) |
| arm32 | virt | PSCI SYSTEM_OFF / SYSTEM_RESET, HVC conduit | the same for arm32 |
| rv64, rv32 | virt (`-bios none`) | the kernel runs in M-mode with no SBI below it (`src/arch/rv64/smp.cpp`), so not SBI SRST: the board's test finisher (`syscon-poweroff`/`syscon-reboot` device-tree nodes, 0x5555 off, 0x7777 reset) | an FDT reader for the syscon power nodes and a backend writing them; SBI SRST only if the kernel moves to S-mode under OpenSBI |
| loongarch64 | virt | ACPI GED sleep control (SLP_TYP=S5, SLP_EN) and reset (0x42) registers named by the hardware-reduced FADT | the FADT reader and a GED register backend |
| mips, mips64 | malta | reset: the Malta FPGA SOFTRES register (0x1f000500, write 0x42); poweroff: PIIX4 PM S5 through the Malta ISA I/O window | a Malta board backend (both registers) |
| ppc | ppce500 (`--native-profile`) | reset: GUTS RSTCR (CCSR + 0xe00b0, HRESET_REQ); poweroff: the MPC8XXX GPIO line QEMU wires to its `gpio-pwr` device (device-tree `gpio-poweroff`) | a GUTS/GPIO backend and the CCSR mapping it needs |

## Other kernel interfaces still missing

The persistent-sync entry, the `OK_SYS_LOAD_MODULE` credential check of the
devfs entry and the shutdown backends above are closed on the round-2 kernel
branches; they stay open on kernel main until those merge. The rest stays
open (seat0 broker revoke, lease query and node access control, the devd
event channel, devfs chmod/chown and the stat device number).

- `OK_SYS_SYNC_PERSISTENT` is not implemented by the durable ext4 writer:
  `PosixService::sync_persistent` reaches the VFS default (EOPNOTSUPP) for
  its nodes; only the retained mounted-metadata provider
  (`Ext4MountedPolicy::ordered_data_dirty_noatime`) implements it. logd's
  store acknowledges a record only after that barrier, so logd cannot start
  on the default journalled root (`logd: failed errno=95`), and neither can
  the other services built on persistent sync (accounts, time, login) on that
  root. Log rotation is therefore qualified on the mounted-metadata lane.
- seat0: no broker revoke (`OK_SEAT_IOC_REVOKE`), no lease query, no access
  control on the seat nodes, no Linux-personality access
  ([SEAT_SESSION](../SEAT_SESSION.md)).
- devfs: chmod/chown refused on device nodes (observed errno 95); no device
  number in `ok_stat_v2`; no device/module event channel or enumeration call;
  no user-space attach; `OK_SYS_LOAD_MODULE` has no credential check
  ([DEVICE_MANAGER](../DEVICE_MANAGER.md)).

## Not done in this worktree

- `login` (WT2.2) does not register sessions with sessiond yet; sessions come
  from `sessionctl launch` (the login executable is part of the console-login
  product's exact admission inventory).
- The console-login product still runs the okcrt `resolved`; netd is
  supervised in the net-services fixture manifest (`config/services-net.conf`),
  not in the product manifest.
- Per-service stdout/stderr collection into logd.
- Release-mode guests, SMP beyond the devd CPU hotplug run, physical
  machines.
