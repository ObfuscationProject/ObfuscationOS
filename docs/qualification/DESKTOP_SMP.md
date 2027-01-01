# Desktop on two and four processors

## Release decision

Keep one processor by default on all ten profiles. The generated release
launchers accept `-smp 1`, `-smp 2` or `-smp 4` on x86_64, aarch64 and
rv64. Two and four are experimental. For example, use
`sh ./start.sh -snapshot -smp 2` or `start.cmd -snapshot -smp 4`.
The same choice applies with or without QEMU user networking.
All three two-CPU profiles lost input in at least one burst. On x86_64
and rv64 a loaded debug install also failed to power off. These findings
block a default change even though the day and shell gates passed on
rerun. One CPU is the previous release setting, not a zero-loss claim.

## Scope

These are guest runs on QEMU 10.2.0 with emulated devices. The release
desktop uses the Alpha 2 kernel and writable system disk from each
architecture's ZIP (kernel a51c2842, OS c6a6f255). Both file hashes were
checked against BUILD.json. The scripts are from OS a0c77332eb55 plus
the changes in this worktree. All runs use private disk copies. The
desktop reference is the host renderer from the same Alpha 2 build.

The host blocks local socket setup. A scratch adapter carried QMP over
QEMU pipe chardevs and the framed Ethernet traffic over two pipe chardevs
with filter-redirector. The scripted peer still served the guest's virtio
NIC. No external network, real LAN, physical machine, host display server
or Windows command interpreter was tested. Signals 7 and 11 in the wait
status of the **QEMU process** invalidate a run. The workflow deliberately
crashes a guest Files process to check recovery. The burst probe terminates
the emulator after the report.

Debug kernels are from 94845cb9fa5e with the timer fixture and shutdown diagnostics described below.
The second release build uses the available 8d622c59 SDK. Both consume
the architecture and mode specific SDK in the OS build with DHCP enabled.
For the graphical runs the debug kernel and native drivers booted copies
of the released userland. Only the stand-in service images have rebuilt
userland in both modes. A stand-in pass covers real authentication and
session services but no rendering. The published Alpha 2 files are unchanged.

## Checks

Each multi-CPU desktop boot must have one hardware SMP report for the
requested CPU count, a supported AP start method and a passing IPI check.
The shutdown sample after the disk seal must show user entries on each CPU,
the lock statistics and the kernel checks. Every assertion and violation
counter must be zero, with maximum lock depth at most 12. Contention is
allowed. Debug includes the RCU counters. Release omits them and cannot
establish that the debug checks passed. Reject a failure site even if a
later summary is clean. Process exit samples alone do not qualify shutdown.

The desktop workflow compares rendered frames, logs in, exercises files,
downloads, a busy shell and task manager, recovers applications, checks
credentials and reboots. The package gate checks refusal without admin,
installs Lua with admin, runs and verifies it, reboots and runs it again.
With `--load`, a concurrent worker repeatedly fetches the 49,152-byte
payload, compares it and renames it. At least one copy must complete.
Both reference and copy must match the HTTP peer byte for byte on disk
after reboot. Each of these boots must pass the filesystem check.

The device service gate checks every online CPU in devd's inventory, PTY
addition and removal, CPU 1 offline and online with advancing generations,
seat handover, termination and a sealed root. Its fixture adds the matching
Alpha 2 seatclient and seatprobe to a private disk and uses the test
service manifest. The burst fixture uses the serial oksh console.

## Reproduction

Run each command from the OS tree with the architecture, its QEMU,
matching kernel and disk, reference directory, a fresh output directory
per invocation and N equal to 2 or 4. Use the normal socket transport on
hosts that support it.

```sh
common=(--arch "$arch" --qemu "$qemu" --kernel "$kernel" --smp "$N")
desktop=("${common[@]}" --rootfs "$disk" --reference "$reference")
python3 -B scripts/test_desktop_workflow.py "${desktop[@]}" --out "$out/day"
python3 -B scripts/test_desktop_shell.py "${desktop[@]}" --out "$out/shell"
python3 -B scripts/test_product_packages.py "${desktop[@]}" --out "$out/pkg" \
  --load --package lua --version 5.4.9 --run 'lua -v' --answer 'Lua 5\.4\.9'
python3 -B scripts/test_session_devices.py "${common[@]}" --rootfs "$console" --out "$out/dev"
python3 -B scripts/test_input_burst.py "${common[@]}" --rootfs "$console" --out "$out/burst" \
  --events 180 --busy-us 40000 --read-events 128 --trace-queue-full
python3 -B scripts/test_desktop_services.py "${common[@]}" --rootfs "$standins" --out "$out/services"
```

The display probe also runs with the console image. Repeat the burst with
the three numeric workload flags omitted for the 100-key case. For a
standalone kernel boot, run the kernel script against the SDK image.

```sh
python3 -B scripts/test_display_input.py "${common[@]}" --rootfs "$console" --out "$out/display"
python3 -B scripts/qemu_test.py "${common[@]}" --timeout 120
```

For the debug SDK and the OS images, in their respective trees, use the
following commands. Set the triple to x86_64-elf, aarch64-elf or riscv64-elf.
Use the release SDK and mode for the second OS build.

```sh
nice -n 10 xmake f -P . -c -y -m debug -a "$arch" --systoolchain_dir="$tc/$triple"
nice -n 10 xmake -P . -y -j2 -b kernel-sdk
nice -n 10 xmake f -P . -c -y -m "$mode" -a "$arch" --systoolchain_dir="$tc/$triple" \
  --kernel_sdk="$sdk" --desktop_session=stand-ins --cxflags=-DOS_NET_DHCP=1
nice -n 10 xmake -P . -y -j2 -b distro_image
nice -n 10 xmake -P . -y -j2 -b rootfs-desktop
```

## Alpha 2 release runs

Counts show passes over completed attempts. Host signals are excluded.
Workflow and package counts each include two boots per pass. The first
package run on x86_64/4, aarch64/4 and rv64/2 had no parallel worker.
The copies column counts completed background downloads during successful
loaded installs. A failed test remains in the denominator after a fix.

| Profile | CPUs | Workflow | Shell | Packages | Copies | Devices | Display | 100 keys | 180 keys |
| --- | ---: | ---: | ---: | ---: | --- | ---: | ---: | ---: | ---: |
| x86_64 | 2 | 1/1 | 1/1 | 2/2 | 19, 19 | 2/2 | 1/1 | 0/2 | 2/2 |
| x86_64 | 4 | 1/2 | 1/2 | 2/2 | 16 | 3/4 | 1/1 | 2/2 | 2/2 |
| aarch64 | 2 | 1/1 | 1/1 | 2/2 | 20, 24 | 2/2 | 1/1 | 2/2 | 1/2 |
| aarch64 | 4 | 1/1 | 1/1 | 2/2 | 17 | 2/2 | 1/1 | 2/2 | 2/2 |
| rv64 | 2 | 1/1 | 1/1 | 2/2 | 20 | 2/2 | 1/1 | 1/2 | 1/2 |
| rv64 | 4 | 1/1 | 1/1 | 2/2 | 16, 18 | 2/2 | 1/1 | 2/2 | 0/2 |

QEMU received SIGSEGV on the four-CPU aarch64 workflow once, the
four-CPU rv64 workflow twice and the four-CPU rv64 package reboot once.
The interrupted gates passed on fresh disks.

## Rebuilt runs

Both rounds of debug SDK exports passed standalone QEMU boot on all six
configurations, including the hardware CPU count, IPI and boot hotplug
checks. The rebuilt debug desktop passed the full workflow, shell and
display tests on each configuration. The rebuilt release column below
covers service and input checks. The release graphical results above are
for the shipped image. The stand-in service test exercises the PID1 graph,
two account stores, wrong credentials, console login, lock and unlock,
user creation, permissions, process death, restart and clean shutdown.

| Profile | CPUs | Debug installs | Debug devices | Debug services | Debug 180 keys | Release devices | Release services | Release 180 keys |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| x86_64 | 2 | 3/4 | 3/3 | 3/4 | 1/2 | 1/1 | 2/3 | 2/2 |
| x86_64 | 4 | 3/3 | 3/3 | 2/3 | 2/2 | 1/1 | 2/2 | 2/2 |
| aarch64 | 2 | 2/2 | 2/3 | 2/5 | 1/2 | 1/1 | 2/4 | 0/2 |
| aarch64 | 4 | 2/2 | 3/3 | 2/4 | 1/2 | 1/1 | 3/4 | 2/2 |
| rv64 | 2 | 3/4 | 3/3 | 2/3 | 2/2 | 1/1 | 2/3 | 2/2 |
| rv64 | 4 | 2/5 | 3/3 | 2/2 | 2/2 | 1/1 | 2/2 | 1/2 |

The last completed run of every service configuration passed, including
aarch64/4 debug on a fresh disk after the host Python crash. Across the
two tables, 152 boots from successful workflow, shell, package, device
and service runs were independently checked again from serial output.
All 55 Alpha 2, 78 debug and 19 rebuilt release boots had the final
sealed-root checks and lock reports. The smallest cumulative per-CPU
user entry count in these snapshots was 101. This is a boot total and
does not measure simultaneous execution of any particular application.

Across the available native desktop and probe logs including unsuccessful
attempts, 4,142 debug and 3,700 release kernel check records had zero
assertion and violation counters. Debug maximum lock depth was 7.
No failure site was recorded in these logs. The kernel timer fixture
failure below was a separate boot test failure. The older graphics
fixture is excluded from these counts.

The debug install counts include only loaded runs. In table order,
successful installs made 19, 16 and 15 copies on x86_64/2, 13, 16 and 14
on x86_64/4, 25 and 23 on aarch64/2, 18 and 19 on aarch64/4, 19, 20 and
20 on rv64/2 and 19 and 19 on rv64/4.

QEMU received SIGBUS during the first x86_64/4 package attempt. Its
retry passed. An x86_64/2 scratch
copy with the wrong filename suffix was passed as a direct kernel instead
of a raw boot drive. It timed out before the service gate and is excluded.
An early display adapter error and a standalone socket setup error were
corrected before recording results. On one four-CPU aarch64 debug
service repeat the host Python process received SIGSEGV after logout.
The automatic retry failed at output directory creation. Neither the
guest nor QEMU failure counts include this interruption.

### Remaining guest failures

* On the first two-CPU debug installs on rv64 and x86_64 the worker
  completed 19 copies, Lua ran and verified, then sessiond reported
  poweroff refused and five refused halt attempts. The greeter returned.
  Neither boot produced a clean seal or a successful shutdown. PID1
  maps several preflight failures to the same unsupported reply. The
  debug kernel now logs the reason for refused power preparation and
  distinguishes a pool containing only closing TCP connections. The
  refusal has not recurred with that diagnostic. Later passes, including
  other 19-copy runs, do not explain the refusals. No shutdown condition
  was bypassed. The exact producer is unresolved.
* A four-CPU rv64 debug shell was stopped as unresponsive between its
  panel and background frames. Sessiond replaced PID 69 with PID 73.
  The launcher click never produced a menu. The window service considers
  an unread event five seconds old unresponsive. The log does not
  distinguish time spent painting from scheduling delay. No retry of a
  lost click or increase of the watchdog was added.
* The disk lane should note the failed shutdown preparations above and
  the enrollment delay. No ext4 latch, explicit failed seal or disk
  error identified a storage cause. A repeated fetch and rename workload
  ending in a clean filesystem does not rule out stalls. No block, journal
  or page cache code was changed.

## Failures and controls

* One x86_64 four-CPU device service repeat timed out at the shell. The
  serial log contained `oksh> NATIVE_PID1 ... event=simple-ready`. When
  both writes arrived together, `client_view` replaced the prompt space
  with a newline to keep the service report intact. The old matcher still
  required the space. `console_prompt` accepts that separator specifically
  before a recognized report. The regression includes both read orders,
  incomplete prompts and unrelated text. Two fresh four-CPU repeats passed.
* The release kernel prints a shorter `OK_SMP_KERNEL_CHECKS` record because
  the RCU loop is compiled only with `OK_LOCK_DEBUG`. The parser now checks
  the exact ordered fields for each mode. It rejects missing or repeated
  fields and nonzero checks. A probe must supply its own report.
* The older x86_64 debug graphics fixture's four-CPU log contains
  `held_asserts=1782` and a `SyscallOriginTable::resolve_linux_udp_immediate`
  failure site. A check for a standalone `violations=` field missed it.
  The current kernel already checks local admission for immediate socket
  resolution. The desktop gate rejects the old log. That fixture is
  separate from the native release desktop. Fresh two- and four-CPU runs
  of the older fixture reached clean poweroff but failed the assertion
  gate with 381 and 1,504 held-lock assertions respectively.

* In the x86_64 four-CPU workflow the session leader was stopped before it
  could log the answer to the power request. PID1 can also stop sessiond
  before its reply is logged. After the confirmed panel action, require
  the session ending for shutdown, PID1 quiesced and clean poweroff in
  order. Any recorded refusal still fails. The x86_64/2 rebuilt release
  service run also exited 0 with a clean verdict before the sessiond
  response was logged. Fresh runs of both gates passed.
* Separate QMP requests for pressing and releasing a key let the guest
  auto-repeat the last letter of `id` on x86_64/4. The shell gate now
  sends the ordered down and up events for a tap in one request. The
  rerun verified the actual terminal output. The burst test is unchanged
  in this respect.
* An rv64/4 debug package run reported a gap in the PTY log. A kernel
  report split a long hex record at the console write boundary. Rejoin
  the continuation only at that boundary and retain the report. The
  original trace then decoded 129 PTY writes covering 667 bytes. Another
  run had an inline `OK_NATIVE_CHILD_WAIT` at byte 256 without the
  leading newline. Preserve both complete reports at this boundary too.
  The second trace decoded 127 writes covering 666 bytes. Neither repair
  ignores an offset mismatch. Two subsequent loaded installs passed.
* The first aarch64/2 debug device boot failed in the kernel timer
  fixture before secondary CPUs started. A clock advance can end the
  sleep before pending callbacks are dispatched. Keep the observation
  period for cancellation, wait for callback completion and synchronously
  cancel to check that nothing remains pending. A hosted test advances
  the fake clock across both deadlines.
* The stand-in compositor speaks OKCOMP1. Building sessiond for the
  native compositor left the test greeter without a display. The stand-in
  build now selects the matching protocol and the test verifies it.
  Sending the first map alongside START also raced the login commit.
  The fixture now waits for the active session ID before reporting a
  surface. The gate requires the corresponding session-ready event.
* The idle console failed during graphical enrollment on x86_64/2 and
  aarch64/2 and /4 debug, and on aarch64/2 and rv64/2 release.
  PID1 reaped login with status 256 and restarted it. The replacement login
  prompt did not establish that the original form had detected enrollment.
  The console used the same 30-second lock wait for periodic checks as
  for answers. Injecting a busy store reproduced a fatal idle check.
  The new idle check defers only lock contention to the next poll. Input
  validation and publication still require the locked store. The older
  login did not report the specific errno, so the attribution to lock
  timeout on those boots is provisional. Fresh runs using the revised
  login passed on all affected profiles.
* On x86_64/4 debug a timer report fell exactly between the protocol
  announcement and a PID1 launch. The serial parser removed both
  newlines and the exact protocol check rejected the joined record.
  Preserve the line break before a PID1 or netd report. The original
  protocol line and a regression with the same three records pass.

### Busy seat reader

The unpaced 180-key test sends one QMP event per press or release. Each needs
a key record and a SYN record. The gate still requires the complete sequence,
in order, with zero losses and no recovery. There are two different limits.

1. An rv64 four-CPU repeat delivered 43/180, with 257 records discarded
   by the driver, 16 by the seat and no QEMU queue-full trace. Harvesting
   continued while the seat reader was busy. The 257th unread record
   invalidated the 256-record backlog. The driver now stages 512 records
   per device, the capacity of the seat queue. The model test delays all
   reads for 180 keys but harvests every 20 keys, keeping the device
   supplied throughout. Smaller-ring overflow and recovery tests remain.
2. QEMU has 64 posted buffers. A separate rv64 four-CPU run delivered
   106/180. The trace showed six full-queue events. Six key/SYN pairs
   never reached the driver. The driver discarded 64 records on exhaustion,
   and the seat invalidated 72 more. Those 148 records account for the 74
   missing keys. Even a full ring without a trace is ambiguous to the
   guest. A release could have been lost, so dropping the backlog and
   resetting key state remains necessary. A larger staging ring cannot
   recover missing device events. The one-CPU controls also lost keys on
   aarch64 (71/180) and rv64 (133/180, 15 full-queue traces). The x86_64
   one-CPU control passed. These are failed input tests, separate from
   emulator process crashes.


After the staging change, x86_64/2 debug delivered 135/180. Three QEMU
queue-full events plus 64 driver and 20 seat records account for all 45
missing keys. The two aarch64 debug failures had 7 and 37 full-queue
events. The aarch64/2 rebuilt release runs had 4 and 139. The failed
rv64/4 rebuilt release run exhausted the queue without a QEMU drop
trace, with 64 driver and 118 seat records discarded. The conservative
reset also fails the zero-loss gate.

## Older graphics fixture

The separate x86_64 graphics fixture used the supplied ABI 110 image,
reference tools and bootstrap probe. The Linux driver path was exercised
on this image only. Run with N equal to 2 and 4.

```sh
python3 -B scripts/test_linux_desktop.py --arch x86_64 --qemu "$qemu" \
  --kernel "$high/img4/distro/kernel.bin" --rootfs "$high/img4/rootfs.desktop.img" \
  --reference "$high/ref" --probe "$high/probe/bootstrap.elf" --out "$out" \
  --smp "$N" --network-driver --load 30
```

## Focused checks

Run the following in the OS tree. The launch tests render all ten
profiles and use a mock QEMU for shell argument and status checks.
Batch checks inspect generated text. The login tests used a scratch
copy with the sanitizer options removed and ROOT set to this OS tree. Set SDK to the exported
x86_64 debug SDK and use a scratch output path.

```sh
export PYTHONPATH=tests/tools
python3 -B -m unittest test_build_release.ReleaseTests.{test_processor_option_is_profile_specific,test_the_scripts_start_the_tested_machine_on_every_architecture,test_start_sh_probes_and_preserves_arguments_and_status,test_batch_probes_parse_files_after_a_single_expansion,test_a_package_holds_what_starting_and_the_licences_need} \
  test_smp_stress_runner test_display_input_harness.SmpTests \
  test_display_input_harness.InterjectionTests test_qemu_desktop
python3 -B -m unittest test_workflow_gate test_desktop_shell_tools.MarkerTests test_documentation
PYTHONPATH="$scratch" nice -n 10 python3 -B -m unittest login_test.NativeLoginMainTests.{test_idle_console_rechecks_after_a_busy_graphical_commit,test_an_account_made_on_the_display_ends_the_form,test_store_transactions_hold_the_account_lock_and_prompts_do_not}
nice -n 10 c++ -std=c++23 -O1 -Wall -Wextra -Werror -pthread -I"$SDK/include" -I. \
  tests/drivers/virtio_input_queue_tests.cpp -o "$out/queue"
"$out/queue"
```

The two tool groups passed 44 and 17 tests. All three focused login
tests passed. The input model failed with the old 256-record capacity
and passed 70,059 checks with 512. In the kernel tree,
`nice -n 10 python3 -B scripts/test_kernel_tasks.py` passed the hosted
model and race test. These results cover model behavior separately
from the guest runs.
