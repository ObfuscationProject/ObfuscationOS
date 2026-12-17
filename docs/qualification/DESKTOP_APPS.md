# Desktop applications qualification (WT3.3)

Design and limits: `docs/DESKTOP_APPS.md`. Receipts: ObfuscationEvidence
`receipts/ObfuscationOS@b60868d/feat/desktop-apps/`.

## First increment

### Inputs

- OS `feat/desktop-apps` at b60868d (desktop builds from 7b8dd8d; b60868d
  only changes how `tools/stage_rootfs.py` strips the staged programs), on
  `feat/compositor` c89bc37.
- Kernel `feat/linux-desktop-abi` 92af464 (validated at module ABI 88; takes
  90 at merge; UAPI 0.17.0): debug SDKs for the ten profiles exported in a
  detached kernel worktree and named explicitly. No kernel source is compiled
  by the OS build.
- musl 1.2.5 per profile, the mips64 binary128 runtime and the ppc clang
  18.1.3 frontend as in the compositor's qualification; BusyBox 1.37.0
  (`ports/busybox`) built for all ten profiles; the compositor built at this
  branch against the same SDKs; QEMU 10.2.0 from SysToolchain 0.1.0, ppc with
  `--native-profile`.

| Source | Version | SHA-256 | Independent check | Licence |
| --- | --- | --- | --- | --- |
| `freetype-2.14.3.tar.xz` | 2.14.3 | `36bc4f1cc413335368ee656c42afca65c5a3987e8768cc28cf11ba775e785a5f` | SHA-512 equals Alpine aports `main/freetype` | FTL or GPL-2.0-or-later (GPL elected) |
| `harfbuzz-15.1.0.tar.xz` | 15.1.0 | `0fc7c565443a5f4be7da65ac5ee5bd737d9b158dc908708b7689a0a5796b0c8d` | equals the GitHub release asset digest; SHA-512 equals Alpine aports `main/harfbuzz` | MIT-Modern-Variant |
| `NotoSans-Regular.ttf` | monthly 2026.12.01 | `478c558ea716033cd60c03438f628dfa75694dcf6b5f6d505a2f05fd2b4f3823` | git blob SHA-1 `f27f4ff5...` equals the tree entry at the tag | OFL-1.1 |
| `NotoSansMonoCJKsc-Regular.otf` | Sans 2.004 | `ec04cc376b34887cedbdf84074e2e226ed2761eeabdcb9173fc1dd7bfd153ef7` | git blob SHA-1 `5ff7011e...` equals the tree entry at the tag | OFL-1.1 |

Subsets (`xmake desktop-fonts`, manifest
`b0e0674c7e1b6c66157a562909382f6504585b829fef6d166804217f70c54086`): Noto
Sans 357 code points, 417 glyphs, 47,788 bytes; Noto Sans Mono CJK SC 4,685
code points, 4,703 glyphs, 1,028,124 bytes (from 16,393,784). Staged programs
(symbols removed): wlterm 1.52 MB (rv32) to 2.26 MB (mips64), wledit 1.54 to
2.28 MB, the compositor 0.39 to 0.68 MB. With BusyBox and its test suite the
full root tree is 8.0 MB (rv32) to 10.9 MB (mips64) on the 32 MiB journalled
image; the desktop programs, fonts and licences are 4.5-6.3 MB of it.

### Guest gate (scope=hardware, QEMU emulated devices)

`scripts/test_desktop_apps.py` at b60868d per profile, on the distribution
kernel with the journalled full-profile ext4 root, a virtio-gpu (640x480) and
a seat keyboard and mouse bound to its console. Boot 1: the terminal session
(`echo desk$((6*7))` printed `desk42`; `cat` of the CJK sample; `exit`), the
editor writing `/root/notes.txt` (two lines, Ctrl+S, Ctrl+Q), the editor
reopening it and opening the CJK sample through Ctrl+O; then QEMU killed
without a shutdown. On the host `e2fsck -fn` and `debugfs cat` of the
document. Boot 2: journal replay at mount and the editor reloading the same
32 bytes. Every frame either client reported was replayed by the reference
renderer (`tools/build_desktop.py host` at 7b8dd8d) with an equal digest;
six screendumps per profile equal the reference's frame inside the window
pixel for pixel; every window digest the compositor logged is a client
frame.

| Profile | Gate | Terminal frames (replayed) | CJK wide columns / ink widths (px) | Editor frames write+reopen+boot 2 | Compositor window digests matched/logged | Journal transactions replayed at boot 2 | e2fsck after the cut / at the end |
| --- | --- | --- | --- | --- | --- | --- | --- |
| i386 | passed (try 2) | 32 | 0,2,4,6,8,10 / 12,14,14,14,13,14 | 15+28+1 | 76/76 | 1 | 0 / 0 |
| x86_64 | passed (first try) | 30 | 0,2,4,6,8,10 / 12,14,14,14,13,14 | 12+21+1 | 64/64 | 1 | 0 / 0 |
| aarch64 | passed (try 2) | 35 | 0,2,4,6,8,10 / 12,14,14,14,13,14 | 17+34+1 | 87/87 | 1 | 0 / 0 |
| arm32 | passed (first try) | 35 | 0,2,4,6,8,10 / 12,14,14,14,13,14 | 17+23+1 | 76/76 | 1 | 0 / 0 |
| rv64 | passed (first try) | 40 | 0,2,4,6,8,10 / 12,14,14,14,13,14 | 10+32+1 | 83/83 | 1 | 0 / 0 |
| rv32 | passed (first try) | 41 | 0,2,4,6,8,10 / 12,14,14,14,13,14 | 16+30+1 | 88/88 | 1 | 0 / 0 |
| loongarch64 | passed (first try) | 30 | 0,2,4,6,8,10 / 12,14,14,14,13,14 | 10+35+1 | 76/76 | 1 | 0 / 0 |
| mips | passed (first try) | 37 | 0,2,4,6,8,10 / 12,14,14,14,13,14 | 19+29+1 | 86/86 | 1 | 0 / 0 |
| mips64 | passed (first try) | 36 | 0,2,4,6,8,10 / 12,14,14,14,13,14 | 20+33+1 | 90/90 | 1 | 0 / 0 |
| ppc | passed (try 3) | 37 | 0,2,4,6,8,10 / 12,14,14,14,13,14 | 16+26+1 | 80/80 | 1 | 0 / 0 |

Ten of ten profiles pass. On every profile the shell's output was the same
198 PTY bytes, the sample's first row put its six ideographs in columns 0-10
and `ABC` at column 13, the fullwidth row put `ＡＢＣ` at 6 and `abc123` at
25, and each ideograph's ink in the screendump is wider than one 7-pixel
cell. The final frames are bit-identical across the ten profiles: terminal
0x1521e94a, editor with the reopened document 0xccac442b, editor with the
CJK sample 0x7626c2ef. Frame counts differ with QEMU timing (how many key
echoes one frame coalesced).

The failed tries are host incidents, not desktop failures: i386 try 1 and
aarch64 try 1 (`OK_COMPOSITOR fail=client-exec errno=5`), ppc try 1 (the save
returned EIO) and ppc try 2 (`OK_STORAGE_HOUSEKEEPING failed=Virtio block
completion timed out`, then `fail=runtime-dir errno=5`) ran while the images
of other profiles were being built; the guests reported scheduling lateness
up to 10.5 s (`deadline_late_max_us`), and the OS Virtio block driver's 5 s
request deadline retired the disk. That is the open OS `fix/virtio-host-stall`
/ `fix/smp-stress-eio` problem. Each profile passed when rerun; ppc's third
try ran with no build on the host. An earlier full matrix on images staged
with `objcopy --strip-debug` (round g2) passed nine profiles with the same
digests; mips64's root did not fit (fixed in b60868d).

### Model (scope=model, hosted)

- `tests/desktop/run_host_tests.py` at 7b8dd8d (`xmake desktop-host-test`):
  122 unit checks (UTF-8, widths, VT parser and grid, keys, widgets, shaping
  with fallback, editor core with a fake file system); a terminal session on
  the host compositor (in-memory seat) running the host's `/bin/sh` (118
  frames, all equal to the reference, and the last frame dump equal to the
  reference pixel for pixel); editor sessions writing, reopening and opening
  the CJK sample (43+154 frames). Again under ASan, UBSan and LeakSanitizer:
  passed (123 and 34+149 frames).
- `tests/tools/test_desktop_tools.py` (14 tests): pins, licences, code point
  sets, the 31-byte name limit, FreeType configuration, admission, and the
  marker parsing both harnesses share. With `test_ports.py`,
  `test_compositor_tools.py` and the rootfs/staging suites at b60868d: 86
  tests, OK.
- CI's artifact-test discovery of `tests/tools` with the x86_64 SDK at
  7b8dd8d: 1477 tests, 35 skipped, one error: `test_native_pty_wrappers`
  timed out in its 90 s `xmake build` under host load and passed when rerun
  alone.

### Kernel, compositor and driver findings

No kernel call was missing for this increment. Found on the way:

1. AF_UNIX pathname sockets can only be created in the kernel's RAM
   namespace (`VirtualFileSystem::create_unlocked`: "socket creation requires
   this VFS's RAM namespace"). On the ext4 root `/tmp` is ext4, so the
   compositor's default `--runtime-dir /tmp/wayland-runtime` fails
   (`OK_COMPOSITOR fail=add-socket errno=2`); `/run` is in the RAM namespace
   and works. The gate passes `--runtime-dir /run/wayland`. Linux allows
   socket inodes on ext4; the compositor should default to `/run` (or
   `$XDG_RUNTIME_DIR`).
2. Path components longer than 31 bytes give ENAMETOOLONG on the ext4 root
   (the known P1 limit): `NotoSansMonoCJKsc-Regular-subset.otf` failed to
   open. Staged names are now checked against the limit at build time.
3. Unpaced input loses keys: a QMP burst of about 40 key events lost 10 of
   them before the compositor read them (the OS `virtio-input` module has a
   32-entry event queue refilled only when seat0 is serviced). The gate
   sends one key at a time and waits for the client's report of it; the
   kernel's per-device `dropped` counter was not read here.
4. The compositor logs only its first 64 frames, has no keymap, no
   `wl_data_device_manager` (no clipboard) and refuses `xdg_popup` (okgui
   draws menus inside the window); the gate checks the compositor's digests
   where they exist and otherwise the screendump against the reference.
5. Toolchain: the `mips64-elf` libgcc is built for another ABI than the n64
   programs (`__popcountsi2` refused at link; supplied by
   `tools/desktop/runtime/popcount.c`), and the `i386-elf` GCC's `size_t`
   (`unsigned long`) differs from musl's (`unsigned int`), so `%zu` warns
   under `-Werror` (the sources avoid it).

### Host incidents

Besides the Virtio block retirements above: an early gate try on x86_64 hit
the same `client-exec errno=5` during concurrent cross builds; one hosted
session test run reported its pass through a failing `tail` invocation of the
wrapper shell (the tests themselves passed). No python3 segfault, gcc ICE or
QEMU crash occurred in the final rounds.
