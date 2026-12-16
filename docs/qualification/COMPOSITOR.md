# Compositor qualification (WT3.2)

Design and limits: `docs/COMPOSITOR.md`.

## Second increment: on the kernel desktop ABI

Receipts: ObfuscationEvidence `receipts/ObfuscationOS@4c3c85f/feat/compositor/`
and `receipts/ObfuscationKernel@92af464/feat/linux-desktop-abi/`.

### Inputs

- Kernel `feat/linux-desktop-abi` 92af464 (validated at module ABI 88; takes
  90 at merge after `feat/shared-loader-support`; UAPI 0.17.0), its debug
  SDKs for the ten profiles exported from that head and named explicitly.
- The first increment's musl 1.2.5 builds, mips64 binary128 runtime, ppc
  clang frontend, port pins and SysToolchain 0.1.0 QEMU 10.2.0; ppc runs with
  `--native-profile`.

### Guest gate (scope=hardware, QEMU emulated devices)

`scripts/test_compositor.py` at OS 4c3c85f on the compositor fixture image,
per profile. The compositor (static musl, Linux personality) acquires the
seat0 lease itself, leases `virtio-gpu0` (640x480), maps its dumb buffer and
opens every seat input device (the column counts them: virtio-input, plus
PS/2 on the PC and Malta and USB HID where the board has it); session 1 runs
wlprobe (patterns A, B, C; KEY_A, a relative motion, BTN_LEFT, KEY_ESC),
session 2 wlgrow (patterns D, E, F at pool offsets 0, 307200 and 614400 of an
unsealed memfd pool grown to 307200, 614400 and 922600 bytes, the last no
multiple of the page; KEY_SPACE twice, KEY_ESC).

| Profile | Machine | Gate | Seat input devices | Vblank sequences A-F | Presents (wlprobe + wlgrow) |
| --- | --- | --- | --- | --- | --- |
| i386 | pc | passed (first try) | 6 | 20, 42, 65, 101, 189, 211 | 5 + 5 |
| x86_64 | pc | passed (first try) | 6 | 19, 41, 62, 96, 118, 141 | 5 + 5 |
| aarch64 | virt | passed (first try) | 2 | 18, 40, 61, 102, 125, 148 | 5 + 5 |
| arm32 | virt | passed (first try) | 2 | 18, 39, 61, 98, 120, 143 | 5 + 5 |
| rv64 | virt | passed (first try) | 2 | 17, 39, 60, 98, 121, 144 | 5 + 5 |
| rv32 | virt | passed (first try) | 2 | 16, 37, 59, 94, 115, 138 | 5 + 5 |
| loongarch64 | virt | passed (first try) | 4 | 16, 38, 59, 95, 117, 139 | 5 + 5 |
| mips | malta | passed (first try) | 6 | 20, 42, 65, 105, 128, 150 | 5 + 4 |
| mips64 | malta | passed (first try) | 6 | 23, 45, 67, 110, 133, 157 | 5 + 5 |
| ppc | ppce500 (native profile) | passed (first try) | 4 | 21, 43, 65, 105, 127, 150 | 5 + 5 |

Ten of ten profiles pass, each on its first run. On every profile the six
digests are 0x141c2fa5, 0x444cfbe5, 0x736e4bc5, 0xc77130a5, 0x429f40c5 and
0x32818bc5: for each pattern the client's digest equals the digest computed
from the pattern definition and the compositor's digest of the window
rectangle in the frame it presented, and the QMP screendump shows the
pattern's quadrants inside the 320x240 window at (160,120), its white border
and the background outside. Both sessions end with the client and the
compositor exiting 0 and `OK_COMPOSITOR release=pass`; the second session
takes a fresh lease (generation 2). The presents column counts vblank-paced
presents; on mips the wlgrow session's last repaint (after the unmap)
completed after the release and is not counted.

The same gate passed ten of ten at kernel b947654 (OS 4c3c85f, `g3`), the
branch head before 92af464, which only reorders `PollRequest`'s fields for
the kernel's hosted tests.

### Model (scope=model, hosted)

- `tests/compositor/run_host_tests.py` at 4c3c85f: the compositor with the
  in-memory seat backend (host compiler, the same pinned sources) runs the
  wlprobe session, the wlgrow session (the pool grows on the host's `mremap`),
  the revocation, and the cross-built static musl x86_64 wlprobe and wlgrow
  from the final build (the musl compositor needs seat0 and runs only in a
  guest); once more with ASan, UBSan and LeakSanitizer (without the musl
  scenarios), which found the backends' event sources left at exit (fixed in
  4c3c85f).
- `tests/tools/test_compositor_tools.py` and `tests/tools/test_ports.py`: 37
  tests; the harness's D, E and F digests are pinned to the values the C
  client printed.
- CI's `distro` lane at 4c3c85f against the 92af464 SDKs on x86_64, arm32 and
  ppc: kernel-sdk-check, uapi-test, libc-test, compat-test (x86_64),
  distro_image, linux-driver-compat, rootfs-simplefs, rootfs-ext4,
  qemu-distro, tty-sessions and persistent ext4 (x86_64) pass, 32 of 32 steps
  on their first try. Its `artifact-test` step (the unittest discovery of
  `tests/tools` with the profile's SDK) ran directly with visible output:
  1463 tests, OK with 35 skipped, on each of x86_64, arm32 and ppc.

### What this increment removed

`apps/seatbridge` (the native lease holder and its record protocol),
`lib/epoll-shim` (epoll, eventfd and flock emulated over poll and pipes) and
its unit test, and libwayland patches 0002 (pool growth without `mremap`)
and 0003 (binding the socket with the terminator in the address length).
Only patch 0001 (no libffi) remains. No fallback is kept for main's SDK:
against kernel main the compositor stops at `OK_COMPOSITOR fail=acquire`
(the Linux personality has no seat0 there), so this branch merges together
with the kernel branch.

### Host incidents

- The distro lane's first artifact-test try (through xmake, kernel b947654)
  failed with rc=255 without showing the unittest output; the lane was
  stopped and the discovery rerun directly at 92af464 (above).
- The arm32 discovery died twice with SIGSEGV in python3 (WSL crash
  captures, at different points of the run and alongside other python3
  crashes on the host) and passed on a third run with `-X faulthandler -v`.
- Kernel hosted suite: `test_ext4_durable.py` exceeded its 3600 s limit under
  host load and passed when rerun with 7200 s; one
  `test_native_syscall_origin.py` run hit a gcc internal compiler error
  (segfault) on an unchanged file and passed when rerun.

## First increment

Design and limits: `docs/COMPOSITOR.md`. Receipts: ObfuscationEvidence
`receipts/ObfuscationOS@d1f7d39/feat/compositor/` (the final matrix ran at
d1f7d39).

### Inputs

- Kernel SDKs: kernel main 92d4885 (module ABI 88, UAPI 0.17.0), exported per
  profile in debug mode from a detached kernel worktree, named explicitly.
- Static musl 1.2.5 per profile (`tools/ports.py build --name musl`) with the
  kernel checkout's `*-elf` toolchains (ppc: `powerpc-eabi` with the `nof`
  multilib and the pinned clang 18.1.3 frontend); mips64 with the binary128
  runtime from GCC 14.3.0 (`tools/mips64_softfp.py`).
- `wayland` 1.26.0, `wayland-protocols` 1.50, `pixman` 0.46.4 at the pins in
  `ports/*/port.json`; host wayland-scanner from the same libwayland.
- QEMU 10.2.0 from SysToolchain 0.1.0; ppc runs with `--native-profile`.

### Guest gate (scope=hardware, QEMU emulated devices)

`scripts/test_compositor.py` on the compositor fixture image, per profile.
Every profile presents through `virtio-gpu0` (640x480, the driver's first
mode) and reads the seat keyboard and the seat mouse through `virtio-input`
(bound to the GPU console; the virt boards' first keyboard and mouse stay with
the kernel rescue console). The bridge also forwards the board's other seat
devices (PS/2 on the PC and Malta, USB HID on the PCI profiles), which the
gate does not drive.

| Profile | Machine | Gate | Seat keyboard / mouse | Vblank sequences A, B, C | Frame digests A, B, C | Presents |
| --- | --- | --- | --- | --- | --- | --- |
| i386 | pc | passed (first try) | virtio-input0 / virtio-input1 | 26, 48, 71 | 0x141c2fa5, 0x444cfbe5, 0x736e4bc5 | 5 |
| x86_64 | pc | passed (first try) | virtio-input0 / virtio-input1 | 22, 45, 68 | 0x141c2fa5, 0x444cfbe5, 0x736e4bc5 | 5 |
| aarch64 | virt | passed (first try) | virtio-input1 / virtio-input0 | 27, 50, 73 | 0x141c2fa5, 0x444cfbe5, 0x736e4bc5 | 5 |
| arm32 | virt | passed (first try) | virtio-input1 / virtio-input0 | 26, 88, 112 | 0x141c2fa5, 0x444cfbe5, 0x736e4bc5 | 5 |
| rv64 | virt | passed (first try) | virtio-input1 / virtio-input0 | 24, 47, 70 | 0x141c2fa5, 0x444cfbe5, 0x736e4bc5 | 5 |
| rv32 | virt | passed (first try) | virtio-input1 / virtio-input0 | 31, 54, 78 | 0x141c2fa5, 0x444cfbe5, 0x736e4bc5 | 5 |
| loongarch64 | virt | passed (first try) | virtio-input0 / virtio-input1 | 21, 44, 67 | 0x141c2fa5, 0x444cfbe5, 0x736e4bc5 | 5 |
| mips | malta | passed (first try) | virtio-input0 / virtio-input1 | 22, 45, 69 | 0x141c2fa5, 0x444cfbe5, 0x736e4bc5 | 5 |
| mips64 | malta | passed (first try) | virtio-input0 / virtio-input1 | 29, 53, 78 | 0x141c2fa5, 0x444cfbe5, 0x736e4bc5 | 5 |
| ppc | ppce500 (native profile) | passed (first try) | virtio-input0 / virtio-input1 | 26, 49, 73 | 0x141c2fa5, 0x444cfbe5, 0x736e4bc5 | 5 |

Ten of ten profiles pass, each on its first run, at OS d1f7d39.

Each row: wlprobe's digest of patterns A, B and C equals the digest computed
from the pattern definition, the compositor's composed-rectangle digest and
seatbridge's read-back from the dumb buffer after the present (and the
compositor's whole-frame digest equals the read-back one); the QMP screendump
shows each pattern's quadrants inside the 320x240 window at (160,120), its
white border and the compositor's background outside; KEY_A
(`wl_keyboard.key`), a relative motion (`wl_pointer.motion`), BTN_LEFT
(`wl_pointer.button`) and KEY_ESC reach wlprobe through seatbridge and the
compositor; wlprobe, the compositor and seatbridge exit 0 and the lease is
released.

No profile lacks a display device in QEMU for this gate: all ten have
`virtio-gpu` (virtio-gpu-device on the Arm and RISC-V virt boards, PCI
elsewhere) and `virtio-input`. ramfb (seven fw_cfg profiles, not Malta or
ppce500) is attached to seat0 too but the gate leases `virtio-gpu0` only.

### Model (scope=model, hosted)

- `tests/tools/test_compositor_tools.py`: 16 tests, and `tests/tools/test_ports.py`
  updated for the three new ports. The whole artifact-test discovery against
  the x86_64 SDK ran 1462 tests with 35 skipped; its one failure was that
  ports test's old list, fixed in bbe5568, after which the compositor, ports,
  musl_cc, stage_rootfs and rootfs-profile suites pass (55 tests).
- `tests/compositor/run_host_tests.py`: the epoll shim unit test (45 checks),
  the session with the in-memory seat, the revocation scenario and the
  cross-built static musl x86_64 compositor and wlprobe on the host kernel;
  once more with ASan and UBSan (without the musl scenario).

### Host incidents

During development the host's python3 crashed twice with SIGSEGV (WSL crash
captures) inside xmake's calls to `tools/kernel_sdk.py`; the step was rerun.
Two development gate runs on rv64 and one on rv32 failed on a harness race (a
client line read before its end arrived); the harness now waits for whole
lines (7019b7f). The final matrix and its image builds needed no rerun.
Later commits (bbe5568 and the documentation) change only `tests/tools` and
`docs`, not any built artifact.
