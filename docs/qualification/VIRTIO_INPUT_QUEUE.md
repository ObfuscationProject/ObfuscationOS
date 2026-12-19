# virtio-input event queue (`fix/virtio-input-queue`)

Design: docs/DRIVER_MODULES.md (virtio-input). Receipts: ObfuscationEvidence
`receipts/ObfuscationOS@afaa55b/fix/virtio-input-queue/` (round 1) and
`receipts/ObfuscationOS@9362208/fix/virtio-input-queue/round2/` (round 2,
against kernel `fix/seat-input-queue`).

## Change

- **Before (08d39dd):** event buffers were reposted only when seat0
  serviced the device. QEMU drops an event that finds no posted buffer.
- **Now:** the driver has 64 buffers (QEMU's queue size), and the interrupt
  handler moves completed events into a 256-event SPSC staging ring and
  reposts each buffer at once. seat0 reads the staging ring through poll().

## Model (scope=model, hosted)

`tests/drivers/virtio_input_queue_tests.cpp` drives a model device that
drops events finding no buffer, through these cases:

- 200-record bursts harvested per event;
- the old repost-on-service policy losing 136 of 200;
- coalesced harvests;
- staging overflow, counted with the buffers still reposted;
- u16 index wrap over 70,000 events;
- a producer and consumer thread.

It passed under ASan and UBSan (xmake target `virtio-input-queue-test`, and
`tests/tools/test_virtio_input_queue.py` with the x86_64 SDK) and the
two-thread case under TSan.

## Guest (scope=hardware, QEMU emulated devices)

`scripts/test_input_burst.py` sends 100 QMP key events (letters, press and
release) to `seatprobe --input-burst=100`, which spins
`--input-busy-us` between reads. It requires all 100 to arrive, in order,
with the device's `dropped` counter at 0. Kernel main 92d4885, debug SDKs:

| Kernel seat0 queue | Driver | Profile, client spin | Received in order | Records dropped by the kernel |
| --- | --- | --- | --- | --- |
| 64 (main) | old (08d39dd) | x86_64, 0 / 2 / 5 / 20 ms | 49 / 45 / 32 / 64 | 102 / 110 / 136 / 72 |
| 64 (main) | new | x86_64, 0 / 2 / 5 / 20 ms | 69 / 40 / 40 / 40, 32 | 62 / 120 / 120 / 120, 122 |
| 64 (main) | new | arm32, 20 ms | 48 | 104 |
| 64 (main) | new | ppc, 0 / 20 ms | 32 / 32 | 136 / 136 |
| 512 (throwaway kernel) | old | x86_64, 0 / 20 ms | 100 / 100 | 0 / 0 |
| 512 (throwaway kernel) | new | x86_64, 0 / 20 ms | 100 / 100 | 0 / 0 |

Received events plus dropped records (two per key: the key and its SYN)
always account for the 100 events. **The loss is in the kernel:**

- seat0's input queue holds 64 records
  (`ok::display::input_queue_capacity`, ObfuscationKernel
  `include/ok/display/seat.hpp:29`);
- its service pass pulls up to 256 records from the driver and drops the
  oldest when the queue is full.

With a 512-record queue (a one-line throwaway change, not proposed here),
the burst arrives complete with either driver. The gate therefore passes
only on a kernel whose seat0 queue holds a burst. The kernel change touches
an exported header (a module ABI step).

## Round 2: kernel `fix/seat-input-queue` (scope=hardware, QEMU emulated devices)

ObfuscationKernel `fix/seat-input-queue` (df5bf52, on main 92d4885) raises
seat0's input queue to 512 records, two full service passes of 256, and
copies input reads out through a 64-record chunk instead of a queue-deep
stack array. It changes an exported header: validated at module ABI 88, it
takes ABI 93 over ext4-names-and-sockets' 92, and this branch requires 93
(refusing 84 to 92 and 94); UAPI stays 0.17.0. This branch needs no driver
change for it.

seatprobe's burst client now takes `--input-read-events=R` (1-512, default
16) and reports the most records one read returned (`max_read`);
`scripts/test_input_burst.py --read-events` passes it. With 512-record reads
and a 100 ms spin the reads that drain the burst return more than one
64-record kernel chunk, so the kernel's multi-chunk read path is exercised.

At 9362208 against that kernel's debug SDKs, on all ten profiles (ppc with
`--native-profile` and `--timeout 600`); every guest run below passed on its
first try (host python3 crashes in build steps were rerun, as the receipts
record):

| Client spin, read size | Profiles | Received in order | Records dropped by the kernel | Largest read (records) |
| --- | --- | --- | --- | --- |
| 20 ms, 16 records (default) | i386 x86_64 aarch64 arm32 rv64 rv32 loongarch64 mips mips64 ppc | 100 / 100 on each | 0 | 16 |
| 0, 16 records | the same ten | 100 / 100 on each | 0 | 16 |
| 100 ms, 512 records | the same ten | 100 / 100 on each | 0 | 110-200 |

The same runs pass `scripts/test_display_input.py` (the seat0 display and
input gate) and `xmake qemu-distro --fs=simplefs --require-native` on all ten
profiles. A first pass at 8419b61 (before the read-size option) gave the
same 100 / 100 with no drops for 20 ms and 0 spins on all ten profiles. The
burst gate therefore passes once the kernel change is merged;
against kernel main's 64 records it fails as round 1 measured.

## Distribution lane

The OS CI distro lane at afaa55b against kernel main 92d4885, for x86_64,
arm32 and ppc: 32 steps, all passed. The steps were kernel-sdk-check,
uapi-test, libc-test, compat-test (x86_64), distro_image,
linux-driver-compat, both root images, qemu-distro, tty-sessions and
persistent-ext4 (x86_64). On the loaded host, ppc's qemu-distro passed on
try 3 and its tty-sessions on try 2.
