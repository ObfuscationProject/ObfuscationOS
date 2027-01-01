# Desktop applications qualification (WT3.3)

Design and limits: `docs/DESKTOP_APPS.md`. Receipts: ObfuscationEvidence
`receipts/ObfuscationOS@b60868d/feat/desktop-apps/` (first increment) and
`receipts/ObfuscationOS@f35b4ac/feat/desktop-apps/` (second increment),
`receipts/ObfuscationOS@c042448/feat/desktop-apps/` (third increment),
`receipts/ObfuscationOS@0a6b759/feat/desktop-apps/round4-plain-default/`
(fourth increment),
`receipts/ObfuscationOS@eb3e079/feat/desktop-apps/round5-lark-names/`
(fifth increment).

## Clock

The [Clock checks](../DESKTOP_APPS.md#wlclock-appsguiclock) used the
x86_64 debug SDK at module ABI 110. The native musl desktop build produced
25 programs. The stripped `wlclock` in `rootfs.desktop.img` matched the
target after stripping and the image contained `clock.desktop`.

- `clock_tests` passed for both languages, including leap February,
  seasonal city offsets, local clock steps, zone changes, countdowns,
  cancellation and stopwatch laps.
- `desktop_client_tests` passed the peer, quiet history and idle cases.
  The model recorded 11 wakes in 600 seconds including ten panel minutes
  with no reminders. `shell_tests` passed 411 checks.
- `tests/desktop/repaint_programs.py --program wlclock --program wldesktop
  --seeds 1 --steps 120` matched all 92 Clock and 42 desktop frames.
- `scripts/test_clock.py` passed on the xmake `distro_image` and
  `rootfs-desktop` in QEMU. The panel calendar and stopped stopwatch
  matched the hosted pixels. After Clock closed, a four-second countdown
  and a daily alarm each posted the expected message. The WAV capture
  contained two sounds with 3,711 non-silent frames each. Only the alarm
  remained on reopening. Logout and login cleared the list. The guest
  powered off cleanly.

The preliminary run on a copy of the supplied image timed out sending a
shortcut before the reopened window had focus. The gate waits for the
window's first frame and the panel's focus report on every launch.
The host socket model used connected pairs and simulated credentials.
The guest used the session socket. This run covers native x86_64 debug
only. The Wayland path had a syntax and build inventory check.

## Re-qualification at module ABI 97

Both gates passed again on the ten profiles; the table is in
`docs/qualification/COMPOSITOR.md`.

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
| `freetype-2.14.3.tar.xz` | 2.14.3 | `36bc4f1cc413335368ee656c42afca65c5a3987e8768cc28cf11ba775e785a5f` | SHA-512 equals Alpine aports `main/freetype` | FTL (distribution choice) |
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
   `$XDG_RUNTIME_DIR`). (It defaults to `/run/wayland` since feat/ds-base.)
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

## Second increment: Files, Logs and display names

### Inputs

- OS `feat/desktop-apps` at f35b4ac: wlfiles, wllogs, desktop-settings and
  the display-name registry (docs/NAMING.md, decision 0007); desktop builds
  and images from f56614a (f35b4ac and 0d15b6b change only the gate's and the
  reference renderer's host code). The gate ran from a throwaway tree with
  OS `origin/fix/smp-stress-eio` merged in (the Virtio block 120 s deadline;
  not part of this branch).
- Kernel: a throwaway merge of `feat/linux-desktop-abi` 92af464 and
  `fix/ext4-names-and-sockets` b0838de (cc19d8e), debug SDKs for the ten
  profiles named explicitly. With it the ext4 root takes 255-byte names and
  AF_UNIX sockets. Later commits on the kernel branch (up to 373c240) change
  tests and one RAM lookup check only.
- Fonts rebuilt with every registry character (manifest
  `1a2e32a48620944c407f287031654f9937671574183d6716b4cdbc50a296888d`;
  Noto Sans Mono CJK SC 4,686 code points: 小呓's 呓 is outside GB 2312
  level 1).

### Guest gate (scope=hardware, QEMU emulated devices)

The first increment's sessions, then in boot 1:

- **wlfiles** on `/root`, over a compositor socket bound on ext4
  (`--runtime-dir /tmp/wayland-ext4`). It copies `notes.txt` to
  `scratch.txt` (a durable write) and renames the copy to a 57-byte name.
  It makes and deletes a folder, and opens `notes.txt` in wledit (a second
  client, which loads 32 bytes). The pointer then clicks back into Files.
- **wllogs** following a file that a background shell appends to once a
  second (six lines followed), then the Kernel log source.
- **desktop-settings names plain**, then a new wllogs window titled
  "Logs".

After the power cut, the host reads three things on the image with
debugfs: the 57-byte name with the original content, no folder, and
`names = plain` in `/etc/okgui/settings.conf`. Boot 2 keeps the plain
title, and `desktop-settings names fun` turns it back to "Sleeptalk". The
terminal's default title is "Fauxminal" (fun, en). For every client frame,
the reference renderer replays the session with an equal digest, and the
screendumps equal the reference's last frame pixel for pixel.

| Profile | Gate | Terminal / editor frames | Files frames, operations | Logs follow lines, kernel log | Titles fun > plain > after cut > fun | Compositor digests matched/logged | Replayed at boot 2 | Disk after the cut |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| i386 | passed (first try) | 38 / 17+26+1 | 84, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 151/151 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| x86_64 | passed (first try) | 39 / 18+32+2 | 88, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 157/157 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| aarch64 | passed (first try) | 37 / 23+35+2 | 94, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 161/161 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| arm32 | passed (try 3) | 39 / 19+30+2 | 94, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 158/158 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| rv64 | passed (first try) | 39 / 20+36+2 | 90, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 163/163 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| rv32 | passed (first try) | 42 / 19+30+1 | 94, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 158/158 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| loongarch64 | passed (try 2) | 37 / 18+38+2 | 89, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 162/162 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| mips | passed (first try) | 36 / 20+32+1 | 87, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 157/157 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| mips64 | passed (first try) | 38 / 20+32+1 | 85, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 158/158 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| ppc | passed (try 3) | 37 / 20+30+1 | 94, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 155/155 | 1 | e2fsck 0/0, long name yes, names=plain yes |

Ten of ten profiles pass. Every Files operation returned 0, and the kernel
log source shows the same final frame on every profile (0x46da7d3f: "Kernel
log unavailable"). Window digests logged by the compositor include frames of
both clients of the Files session.

Failed tries:

- arm32 try 1: the console shell was restarted by PID1 right after boot, so
  the gate's first command never ran.
- loongarch64 try 1: QEMU died of SIGSEGV in boot 2 (host).
- arm32 try 2 and ppc tries 1-2: a gate bug, fixed in f35b4ac. The Files
  checks parsed the live serial view, which can end inside a line the
  client is still writing.

The gate traceback is now saved in result.json.

### Model (scope=model, hosted)

- `tests/desktop/run_host_tests.py` at 0d15b6b passed:
  - 185 unit checks, adding Files with a fake tree, Logs (OKLR1 decoding,
    tails, sources) and the registry and settings parsing;
  - the terminal session (112 frames) and the editor sessions;
  - a wlfiles session: copy, then a 57-byte rename, 97 frames, with the
    last dump equal to the reference;
  - a wllogs session following three appended lines;
  - the title flip with desktop-settings (plain "Logs", fun "Sleeptalk").

  Under ASan, UBSan and LeakSanitizer: passed (terminal 119, editor 34+176,
  files 99 frames). The first sanitizer run found a leak of the terminal's
  default title in the reference renderer (fixed in 0d15b6b).
- `tests/tools/test_desktop_tools.py` (16 tests, adding the registry checks:
  five fields, unique ids, every id in docs/NAMING.md and every character in
  the CJK subset; `app_script`; partial lines). With `test_ports`,
  `test_compositor_tools` and the rootfs and staging suites: 88 tests, OK.

### Findings

1. **No userland kernel log.** The kernel has no `syslog(2)`/`klogctl` and
   no `/dev/kmsg`, and writes `/tmp/kernel.log` into the RAM tree, which the
   ext4 root covers. wllogs therefore says the kernel log is unavailable.
   The missing interface is a kernel read of its log ring: a `/dev/kmsg`
   node or `syslog(SYSLOG_ACTION_READ_ALL)`.
2. **logd cannot be launched by hand** on the maintenance image ("invalid
   service launch"). The gate follows a file, and OKLR1 decoding is covered
   by host tests.
3. **Key bursts lose events in the kernel**, not in the device (see OS
   `fix/virtio-input-queue`). seat0's queue holds 64 records and drops the
   oldest. The gate still paces keys.
4. **The compositor's default runtime directory** belongs under /run
   (docs/DESKTOP_APPS.md, notes for the compositor).

## Third increment: the 朱印夜墨 look and the Settings window

### Inputs

- OS `feat/desktop-apps` at c042448. The look comes from `lib/gui/theme.h`
  and the client chrome (docs/design/ART_DIRECTION.md, decision 0008).
  `wlsettings` is new.
- The same gate tree (with `fix/smp-stress-eio`), kernel SDKs (cc19d8e) and
  fonts (manifest 1a2e32a4...) as the second increment. Desktop builds and
  images come from 4b8a09d; c042448 changes only the gate.

### Guest gate (scope=hardware, QEMU emulated devices)

The second increment's sessions run with these changes:

- Every window carries the chrome, and every frame report carries its focus.
- `desktop-settings names plain` is replaced by the Settings window. Right on
  the 整活名 / 正常名 toggle saves plain names (result 0), and then a new
  wllogs window is titled "Logs".
- Every checkpoint screendump is also read for the theme's own pixels:
  - the ink border, left and bottom;
  - the 3 px focus line (cinnabar when the reported frame is focused,
    otherwise none);
  - the aged title bar and its aged-line rule;
  - the cinnabar close square;
  - the body: paper, or #1B2030 for the terminal.

  That is 10 screendumps per profile, 8 points each. Every replayed frame
  still equals the reference renderer's.

| Profile | Gate | Terminal / editor frames | Files frames, operations | Logs follow lines, kernel log | Titles fun > plain > after cut > fun | Compositor digests matched/logged | Replayed at boot 2 | Disk after the cut |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| i386 | passed (first try) | 33 / 15+29+2 | 70, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 147/147 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| x86_64 | passed (first try) | 39 / 22+31+3 | 86, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 162/162 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| aarch64 | passed (first try) | 36 / 18+29+2 | 77, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 153/153 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| arm32 | passed (try 2) | 41 / 19+35+2 | 87, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 165/165 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| rv64 | passed (first try) | 34 / 18+28+2 | 76, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 150/150 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| rv32 | passed (first try) | 34 / 13+36+2 | 63, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 153/153 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| loongarch64 | passed (first try) | 32 / 17+18+2 | 63, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 137/137 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| mips | passed (first try) | 36 / 20+30+2 | 89, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 157/157 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| mips64 | passed (first try) | 39 / 24+37+2 | 97, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 169/169 | 1 | e2fsck 0/0, long name yes, names=plain yes |
| ppc | passed (first try) | 38 / 16+33+2 | 85, copy/rename/mkdir/remove 0/0/0/0 | 6, unavailable | Fauxminal > Logs > Logs > Sleeptalk | 157/157 | 1 | e2fsck 0/0, long name yes, names=plain yes |

Ten of ten profiles pass, and every checkpoint showed a focused window.
These final frames are identical on all ten profiles:

- Settings after the toggle: 0xc20160d1;
- the kernel log source: 0x614d5069.

arm32 try 1 failed on the gate, not on the apps. It searched the serial
view for the editor's load line before the line was complete, and c042448
waits for whole lines. An earlier full start of this round was stopped by
hand at 4b8a09d. It had passed every check except the focus-line point,
which was read inside the 2 px border; in 4b8a09d the line was moved over
the border so that all 3 px show.

### Model (scope=model, hosted)

- `tests/desktop/run_host_tests.py` at 4b8a09d passed:
  - 224 unit checks, adding `test_theme`, the Settings core and the
    segmented toggle. `test_theme` covers the contrast of 14 text pairs,
    the chrome's pixels focused and unfocused, rounded boxes and shadows;
  - terminal 114 frames, editor 35+159, files 98, logs 5;
  - a Settings session: the toggle saves `names = plain`, 3 frames;
  - the title flip.

  Under ASan, UBSan and LeakSanitizer: passed.
- `tests/tools` suites: 89 tests, OK. They add the token values in
  `theme.h`, a check that no app source has a colour literal, and the
  Settings marker parsing.

### Gaps recorded

- **Titles:** no serif CJK face ships, so titles use emboldened sans.
- **Terminal font:** 14 px, not 15, so that 80 columns fit the 640x480
  display.
- **Rounding:** the 1.5 px borders are drawn 2 px (windows) and 1 px
  (controls).
- **Status-bar text:** a darker muted step on aged keeps 4.5:1.
- **Corners and shadows:** window corners and hard shadows wait for the
  compositor's decorations.
- **Desktop background:** the compositor's background is still its own,
  not ink.

## Fourth increment: plain names by default (decision 0009)

### Inputs

- OS `feat/desktop-apps` at 0a6b759: the registry's kinds (`app`,
  `platform`, `reserved`), `names = plain` by default, wlsettings with
  正常名 selected and its title following the toggle (docs/NAMING.md).
- Gate tree: a throwaway merge of 0a6b759 with OS `fix/smp-stress-eio`
  (9a72476), as before. Kernel SDKs: the same throwaway merge cc19d8e
  (`feat/linux-desktop-abi` 92af464 + `fix/ext4-names-and-sockets`
  b0838de), fonts manifest 1a2e32a4... and compositor builds as the third
  increment. Desktop builds and images are new.

### Guest gate (scope=hardware, QEMU emulated devices)

The third increment's sessions run, with the names part changed:

- boot 1: the fresh install's terminal is titled "Terminal". wlsettings opens
  as "Settings" with 正常名 selected; Left chooses 整活名, saves it
  (result 0) and retitles the window "Upsettings". The checkpoint
  screendump, title bar included, equals the reference renderer's frame.
  A new terminal is "Fauxminal";
- the power cut: debugfs reads `names = fun` from the image;
- boot 2: a terminal is still "Fauxminal". wlsettings opens as "Upsettings"
  with 整活名 selected; Right chooses 正常名 and "Settings" (checkpoint as
  above). A new terminal is "Terminal".

| Profile | Gate | Terminal titles: fresh > after Settings > after cut > after Settings | Settings titles: boot 1, boot 2 | Settings frames (boot 1 / boot 2) | Terminal / editor frames | Compositor digests matched/logged | Replayed at boot 2 | Disk after the cut |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| i386 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 37 / 20+34+2 | 167/167 | 1 | e2fsck 0/0, names=fun yes |
| x86_64 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 4 / 4 | 35 / 25+25+2 | 164/164 | 1 | e2fsck 0/0, names=fun yes |
| aarch64 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 44 / 27+22+2 | 171/171 | 1 | e2fsck 0/0, names=fun yes |
| arm32 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 41 / 20+39+3 | 175/175 | 1 | e2fsck 0/0, names=fun yes |
| rv64 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 39 / 25+21+2 | 163/163 | 1 | e2fsck 0/0, names=fun yes |
| rv32 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 41 / 19+36+3 | 174/174 | 1 | e2fsck 0/0, names=fun yes |
| loongarch64 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 36 / 25+21+2 | 160/160 | 1 | e2fsck 0/0, names=fun yes |
| mips | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 36 / 19+31+2 | 164/164 | 1 | e2fsck 0/0, names=fun yes |
| mips64 | passed (try 2) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 36 / 28+33+2 | 175/175 | 1 | e2fsck 0/0, names=fun yes |
| ppc | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 37 / 19+34+2 | 165/165 | 1 | e2fsck 0/0, names=fun yes |

Ten of ten profiles pass. The final Settings frames are identical on all ten
profiles and in the hosted run: 整活名 / "Upsettings" 0xcefb5cf1, 正常名 /
"Settings" 0xc0eda37b. mips64 try 1 was a host crash, not a failure of the
gate: qemu-system-mips64 died with SIGSEGV during the first terminal
session. Try 2 passed. One image step (x86_64 `distro_image`) was retried
after xmake's `execv` of python3 failed on the host.

### Model (scope=model, hosted)

- `tests/desktop/run_host_tests.py` at 0a6b759 passed: 384 unit checks
  (`test_names`: plain without a settings file, platform names the same in
  both styles, every entry in zh and en; the Settings core's default and
  titles); terminal, editor, files and logs sessions; Settings on a fresh
  install, Settings > Upsettings > Settings with `names = fun` then
  `names = plain` on disk; `desktop-settings`: no file "Logs", fun
  "Sleeptalk", plain "Logs", with `shell` and `maliang` unchanged. Under
  ASan, UBSan and LeakSanitizer: passed.
- `tests/tools`: the registry's kinds, zh/en fields and NAMING.md rows, and
  the Settings titles in the reference script.

## Fifth increment: root names after HarmonyOS (decision 0010)

### Inputs

- OS `feat/desktop-apps` at eb3e079: 6906e25 changes only data, docs and
  tests (the desktop entry is plain only, 桌面 / Desktop; new platform
  entries 葫芦UI / LArkUI, 葫芦编译器 / LArk Compiler, 哄蒙内核 /
  Obfuscation Kernel; the desktop's former proper name removed), and
  eb3e079 fixes a leak in okgui's window (below). The fix changes shipped
  code, so the gate ran on all ten profiles, not only a sample.
- Gate tree: a throwaway merge of eb3e079 with OS `fix/smp-stress-eio`
  (9a72476), as before. Kernel SDKs: the same throwaway merge cc19d8e;
  fonts manifest 1a2e32a4... and compositor builds as before. The new
  registry's CJK code points equal the font build's (4869 code points,
  listing SHA-256 329480...): every new character is in GB 2312 level 1.
  Desktop builds and images are new.

### Guest gate (scope=hardware, QEMU emulated devices)

The fourth increment's sessions, unchanged:

| Profile | Gate | Terminal titles: fresh > after Settings > after cut > after Settings | Settings titles: boot 1, boot 2 | Settings frames (boot 1 / boot 2) | Terminal / editor frames | Compositor digests matched/logged | Replayed at boot 2 | Disk after the cut |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| i386 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 4 / 4 | 35 / 19+30+2 | 164/164 | 1 | e2fsck 0/0, names=fun yes |
| x86_64 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 33 / 24+16+2 | 147/147 | 1 | e2fsck 0/0, names=fun yes |
| aarch64 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 40 / 29+37+2 | 182/182 | 1 | e2fsck 0/0, names=fun yes |
| arm32 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 4 / 3 | 39 / 15+35+2 | 160/160 | 1 | e2fsck 0/0, names=fun yes |
| rv64 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 38 / 29+30+2 | 172/172 | 1 | e2fsck 0/0, names=fun yes |
| rv32 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 39 / 20+35+2 | 171/171 | 1 | e2fsck 0/0, names=fun yes |
| loongarch64 | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 4 / 4 | 37 / 27+33+2 | 175/175 | 1 | e2fsck 0/0, names=fun yes |
| mips | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 4 | 36 / 19+30+2 | 162/162 | 1 | e2fsck 0/0, names=fun yes |
| mips64 | passed (try 3) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 3 | 38 / 27+32+2 | 173/173 | 1 | e2fsck 0/0, names=fun yes |
| ppc | passed (first try) | Terminal > Fauxminal > Fauxminal > Terminal | Settings > Upsettings, Upsettings > Settings | 3 / 4 | 41 / 19+31+2 | 168/168 | 1 | e2fsck 0/0, names=fun yes |

Ten of ten profiles pass. The final Settings frames are the fourth
increment's on all ten profiles and in the hosted run (整活名 / "Upsettings"
0xcefb5cf1, 正常名 / "Settings" 0xc0eda37b): the registry change shows
nowhere the gate looks, as intended. mips64 tries 1 and 2 were host
crashes, not failures of the gate: qemu-system-mips64 died with SIGBUS
(the kernel log reports fatal signal 7), once in boot 1's editor session
and once in boot 2. Try 3 passed. Image steps were retried when xmake failed to start
python3 (`execv` or `runv` failed(-1)), twelve tries in all: `configure` on
i386, aarch64, mips64 and rv32, `distro_image` on rv64, loongarch64 and
mips64 (twice), `rootfs-ext4` on loongarch64, and the first rv32 run, which
failed all three `distro_image` tries and was rebuilt before its gate.

### Model (scope=model, hosted)

- `tests/desktop/run_host_tests.py` at eb3e079 passed: 422 unit checks
  (`test_names`: the five platform entries and the reserved one the same in
  both styles, the plain-only desktop, 22 entries in zh and en), the
  terminal, editor, files, logs and Settings sessions, and
  `desktop-settings name` for `desktop` ("Desktop" in every style),
  `okgui` ("LArkUI"), `toolchain` ("LArk Compiler"), `kernel`
  ("Obfuscation Kernel"), `maliang` and the removed `shell` (no entry).
  Under ASan, UBSan and LeakSanitizer: passed.
- `tests/tools` (desktop, compositor, ports, qemu_distro,
  display_input_harness, rootfs_policy, kernel_sdk): 205 tests OK,
  including the registry's kinds, the plain-only convention, the 葫芦 /
  LArk entries and LArk's capitalization, and the removed name appearing
  only in decision records.

### Findings

- **okgui leaked a frame callback (fixed in eb3e079).** The sanitized
  hosted run at 6906e25 failed once: LeakSanitizer reported wlterm's
  `wl_surface.frame` callback (96 bytes) still allocated at exit. A window
  that closes while a frame is in flight never gets that frame's done
  event, and only the done handler destroyed the proxy. The window now
  keeps the pending callback and `gui_window_close` destroys it. The leak
  is timing dependent (the fourth increment's sanitized run did not hit
  it); the sanitized run at eb3e079 passed.

### Host incidents

python3 segfaulted once in each of the two tools runs (both retried and
passed); gcc 13 crashed with internal compiler errors (segmentation faults)
in two sanitized host builds at 6906e25 (`apps/gui/logs/main.c`,
HarfBuzz); qemu-system-mips64 died with SIGBUS twice; xmake could not
start python3 in twelve image-step tries. Every crashed step was rerun and
is recorded in the receipts; none counts as a pass. A first three-profile
run at 6906e25 was stopped (x86_64's gate mid-run) once the leak fix
changed shipped code; it is superseded and not counted.
