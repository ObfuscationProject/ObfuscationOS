# Compositor qualification (WT3.2, first increment)

Design and limits: `docs/COMPOSITOR.md`. Receipts: ObfuscationEvidence
`receipts/ObfuscationOS@d1f7d39/feat/compositor/` (the final matrix ran at
d1f7d39).

## Inputs

- Kernel SDKs: kernel main 92d4885 (module ABI 88, UAPI 0.17.0), exported per
  profile in debug mode from a detached kernel worktree, named explicitly.
- Static musl 1.2.5 per profile (`tools/ports.py build --name musl`) with the
  kernel checkout's `*-elf` toolchains (ppc: `powerpc-eabi` with the `nof`
  multilib and the pinned clang 18.1.3 frontend); mips64 with the binary128
  runtime from GCC 14.3.0 (`tools/mips64_softfp.py`).
- `wayland` 1.26.0, `wayland-protocols` 1.50, `pixman` 0.46.4 at the pins in
  `ports/*/port.json`; host wayland-scanner from the same libwayland.
- QEMU 10.2.0 from SysToolchain 0.1.0; ppc runs with `--native-profile`.

## Guest gate (scope=hardware, QEMU emulated devices)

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

## Model (scope=model, hosted)

- `tests/tools/test_compositor_tools.py`: 16 tests, and `tests/tools/test_ports.py`
  updated for the three new ports. The whole artifact-test discovery against
  the x86_64 SDK ran 1462 tests with 35 skipped; its one failure was that
  ports test's old list, fixed in bbe5568, after which the compositor, ports,
  musl_cc, stage_rootfs and rootfs-profile suites pass (55 tests).
- `tests/compositor/run_host_tests.py`: the epoll shim unit test (45 checks),
  the session with the in-memory seat, the revocation scenario and the
  cross-built static musl x86_64 compositor and wlprobe on the host kernel;
  once more with ASan and UBSan (without the musl scenario).

## Host incidents

During development the host's python3 crashed twice with SIGSEGV (WSL crash
captures) inside xmake's calls to `tools/kernel_sdk.py`; the step was rerun.
Two development gate runs on rv64 and one on rv32 failed on a harness race (a
client line read before its end arrived); the harness now waits for whole
lines (7019b7f). The final matrix and its image builds needed no rerun.
Later commits (bbe5568 and the documentation) change only `tests/tools` and
`docs`, not any built artifact.
