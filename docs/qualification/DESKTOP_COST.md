# Desktop drawing and input costs

The same workload ran as a hosted x86_64 program and as a static musl
program inside one x86_64 ObfuscationOS guest. The comparison starts at
`a0c77332`. Counts are **executed x86 instructions estimated from QEMU
translation blocks**. They describe user-space rendering and event code.
They do not predict milliseconds on a particular machine.

The largest saving for a keystroke came from repainting less of the
editor. Down including paint fell from 14,236,317 to 501,124 instructions
on the host and from 13,889,238 to 502,956 in the guest. For a 64 KiB
burst, Terminal parsing, damage and paint together fell by 34% and 48%
respectively. Full composition fell by 73% on both. The small caret
remains a trade-off. Composing those 40 pixels costs 93 more instructions
on the host and 98 more in the guest.

## Frames and input

Each row measures one operation. A frame is a warm draw, except that
Terminal has just received new output. Down and wheel rows exclude paint.
The scroll paint is a separate draw after both events, so add the wheel
and scroll paint rows for the cost of handling a step and drawing that
state. Text Editor paints Down before scrolling. Only the editor key,
panel clock and Task Manager sample paint rows use the damage reported by
the corresponding event. The compositor gets its own explicit rectangles.

| Operation | Hosted before | Hosted after | Guest before | Guest after |
| --- | ---: | ---: | ---: | ---: |
| Empty region | 4 | 4 | 3 | 3 |
| Panel frame | 1,649,539 | 1,155,654 | 1,673,808 | 1,205,303 |
| Launcher Down | 74 | 74 | 75 | 75 |
| Panel wheel | 29,537 | 2,638 | 30,013 | 4,456 |
| Panel scroll paint | 1,650,602 | 1,263,369 | 1,675,051 | 1,303,932 |
| Clock change | 59,056 | 22,695 | 59,936 | 25,900 |
| Clock paint | 139,364 | 82,473 | 139,086 | 84,247 |
| Toolkit list frame | 2,757,803 | 1,005,177 | 2,739,440 | 1,005,018 |
| Toolkit list Down | 176 | 176 | 173 | 173 |
| Toolkit list wheel | 90 | 90 | 93 | 93 |
| Toolkit list scroll paint | 2,704,520 | 1,051,365 | 2,686,183 | 1,047,399 |
| Files frame | 4,458,872 | 1,707,808 | 4,432,678 | 1,708,024 |
| Files Down | 12,975 | 475 | 13,004 | 504 |
| Files wheel | 118 | 121 | 116 | 119 |
| Files scroll paint | 4,412,941 | 1,789,790 | 4,386,842 | 1,786,563 |
| Files clamped wheel | 114 | 117 | 112 | 115 |
| Task Manager frame | 4,800,345 | 1,608,378 | 4,757,984 | 1,624,444 |
| Task Manager Down | 148,891 | 2,933 | 223,825 | 2,960 |
| Task Manager wheel | 220 | 220 | 220 | 220 |
| Task Manager scroll paint | 5,842,741 | 2,669,222 | 5,743,208 | 2,662,295 |
| Task Manager sample | 447,174 | 115,203 | 447,036 | 40,101 |
| Task Manager sample paint | 1,920,916 | 522,155 | 1,865,483 | 539,180 |
| Task Manager minute (30 samples with paint) | 71,458,778 | 18,835,163 | 69,817,960 | 17,085,231 |
| Text Editor frame | 14,650,586 | 11,047,502 | 14,301,805 | 10,770,403 |
| Text Editor Down | 19,752 | 20,714 | 22,080 | 23,286 |
| Text Editor Down paint | 14,216,565 | 480,410 | 13,867,158 | 479,670 |
| Text Editor wheel | 266 | 266 | 266 | 266 |
| Text Editor scroll paint | 6,851,482 | 3,467,780 | 6,799,622 | 3,474,913 |
| Terminal output (64 KiB) | 15,040,870 | 8,633,990 | 10,007,244 | 3,371,726 |
| Terminal damage | 345,617 | 172,214 | 307,630 | 139,616 |
| Terminal frame | 7,405,954 | 6,250,894 | 6,266,127 | 5,116,199 |
| Terminal Down | 56 | 56 | 52 | 52 |
| Terminal wheel | 360,348 | 179,449 | 300,153 | 124,817 |
| Terminal scroll paint | 7,698,816 | 6,468,970 | 6,571,569 | 5,346,921 |
| Compositor frame | 4,885,476 | 1,324,368 | 4,887,896 | 1,323,634 |
| Caret difference | 436 | 436 | 454 | 454 |
| Caret compose | 1,031 | 1,124 | 1,092 | 1,190 |
| Scroll difference | 437 | 437 | 454 | 454 |
| Scroll compose | 2,236,031 | 512,381 | 2,236,772 | 511,687 |
| Clock difference and composition | 43,476 | 11,410 | 43,592 | 11,395 |

- The toolkit list has 80 English and Chinese labels. This and the three
  document, directory and process views use a 720 × 480 canvas. The panel
  is 1024 × 34 with 18 tasks. Down moves in its launcher. Scrolling moves
  the visible task strip. The clock moves from 00:00 to 00:01.
- Files already has 5,000 entries named `report-0000.txt` through
  `report-4999.txt`. Down moves a single unmarked selection. The last
  wheel event tries to move above row zero. Its handler costs three extra
  instructions but leaves the view clean, avoiding the ensuing frame.
- Text Editor holds 10 MiB of plain text, 163,840 lines of 63 ASCII
  letters and a newline. Down moves from byte 0 to 64. The extra checks
  in the handler allow a repaint of the two lines and changed status.
  Selection, preedit, bracket matching, horizontal cropping, edits and
  viewport movement retain wider damage.
- Terminal warms an 80 × 24 grid with 4 KiB, then takes 64 KiB in one
  write, 1,024 lines of 62 printable characters plus CRLF. Down encodes
  bytes only. The wheel compares the old picture with a view three rows
  back. The frame includes the cell cache. There is no PTY transport or
  shell echo in these counts.
- Task Manager has 256 sleeping processes in stable order. The snapshot
  advances uptime and total ticks by 200. History and graph damage still
  change. A process moving to a different slot falls back to matching
  PID and start time.
- The compositor draws one framed, opaque 720 × 480 surface on a
  1024 × 768 screen. It receives client damage in place of raw keys and
  wheel events. Difference and composition are separate for a 2 × 20
  caret and a 620 × 360 scrolled region.

## Idle second

These figures divide a simulated minute of core work by 60, rounded to
the nearest instruction. The clock rows above supply one change and one
clipped draw. Its actual rectangle goes to an opaque panel in the
compositor scene. Task Manager applies and paints 30 consecutive snapshots
at the default focused two-second interval. Its adaptive budget can
stretch the interval, especially in the background.

| Core work per idle second | Hosted before | Hosted after | Guest before | Guest after |
| --- | ---: | ---: | ---: | ---: |
| Toolkit list | 0 | 0 | 0 | 0 |
| Panel | 3,307 | 1,753 | 3,317 | 1,836 |
| Compositor with panel | 725 | 190 | 727 | 190 |
| Files | 0 | 0 | 0 | 0 |
| Text Editor | 0 | 0 | 0 | 0 |
| Terminal | 0 | 0 | 0 | 0 |
| Task Manager | 1,190,980 | 313,919 | 1,163,633 | 284,754 |

Zero means there is no call to draw or handle input during a settled
minute. This assumes no file changes, outstanding layout or syntax work,
terminal traffic, selection animation or external invalidations. The
compositor row includes the panel clock alone. Task Manager's own drawing
is reported separately. These are independent scenarios.

This does **not** count every idle instruction of a running desktop.
It excludes event-loop waits, the shell's one-second removable-media
check, filesystem watches, network and clock queries, process collection,
IPC, kernel code, display submission and scanout. Polling policy is
unchanged. See [idle wakeups](IDLE_WAKEUPS.md) for the separate wait
models. In particular, the hosted shell test with media polling disabled
reports 11 wakes, 10 clock updates and no network reads in 600 seconds.

## Why the costs change

The toolkit fills spans in groups, mirrors corner insets and blends red
and blue in independent 16-bit lanes with the same rounding. Each font set
remembers at most 128 short shapes, each limited to 96 bytes and 96
glyphs. Entries allocate on demand, up to about 400 KiB per full set on
x86_64. Byte comparison and direction checks protect mutable strings and
hash collisions. The public shaping API still hands ownership to the
caller. Terminal also reuses ASCII glyph metrics.

Files tracks the mark count so an ordinary cursor move skips the directory
scan. Task Manager updates selection controls without filtering and
sorting the table again. Terminal handles contiguous single-width ASCII
in the normal printer state and combines adjacent changes on each row.
Wide cells, insert mode, wrapping, partial UTF-8 and graphics use the
general printer. The compositor groups opaque loads and stores, retaining
the high-byte mask and the separate alpha path.

## Reproduction

Use the same two probe sources on both revisions. The measurements used
the native desktop objects from `tools/build_desktop.py` (`host` and
`build`), Noto data, FreeType 2.14.3 and HarfBuzz 15.1.0. The supplied
desktop source directories matched the baseline. Only changed objects,
the probes and the scene needed recompilation. The SDK was x86_64 debug
with module ABI 110. No probe is staged in a distribution build.

For a matching desktop build directory `D`, set `SDK` to the validated
export and `OUT` to a fresh scratch directory. Run the following Bash
commands once per build. For the guest also set `GUEST=1` and `TC` to
the x86_64-elf toolchain root. Keep assertions enabled. The host used GCC 13.3
and the guest used the x86_64-elf GCC 14.2 musl driver.

```bash
o=$D/objects
flags=(-O2 -DOK_GUI_NATIVE -DOK_GUI_SERVER_FRAME -I"$SDK/include" -Ilib/gui
       -Iapps/gui/{desktop,files,taskmgr,editor,terminal} -I"$D/generated")
cpp=(-std=c++23 -fno-exceptions -fno-rtti -fno-threadsafe-statics)
cc=(cc -DOK_HOSTED_GUI_TEST)
cxx=(c++)
ld=(c++ -no-pie)
tail=(-lm)
if [[ ${GUEST:-0} == 1 ]]; then
    cc=(python3 -B tools/musl_cc.py "$D/driver.json")
    cxx=("${cc[@]}")
    ld=("${cc[@]}")
    tail=()
    inc=$TC/x86_64-elf/include/c++/14.2.0
    cpp+=(-isystem tools/desktop/cxx -isystem "$inc" -isystem "$inc/x86_64-elf")
fi
nice -n 10 "${cc[@]}" -std=c11 -D_POSIX_C_SOURCE=200809L "${flags[@]}" \
    -c tests/desktop/drawing_cost.c -o "$OUT/probe.o"
nice -n 10 "${cxx[@]}" "${cpp[@]}" "${flags[@]}" \
    -c tests/window_compositor/drawing_cost.cpp -o "$OUT/scene_probe.o"
nice -n 10 "${cxx[@]}" "${cpp[@]}" "${flags[@]}" \
    -c apps/window-compositor/scene.cpp -o "$OUT/scene.o"
nice -n 10 "${ld[@]}" "$OUT"/{probe,scene_probe,scene}.o \
    "$o"/editor-core/{editor,syntax}.o "$o"/terminal-core/{search,select,view,vt}.o \
    "$o"/tasks-core/tasks.o "$o"/files-core/{archive,files,jobs,operations,view}.o \
    "$o"/desktop-core/{panel,popups,entries}.o "$o"/image/{gif,image,inflate,jpeg,png}.o \
    "$o"/image-probe/probe.o "$D"/lib/lib{okgui,harfbuzz,freetype}.a "${tail[@]}" -o "$OUT/cost"
begin=$(nm "$OUT/cost" | awk '/ T cost_begin$/ {print $1}')
end=$(nm "$OUT/cost" | awk '/ T cost_end$/ {print $1}')
```

On the host, stream the single-thread trace from QEMU 8.2.2. The reader
counts instruction starts in each translated block, looks up that block
on each execution and accumulates from entry to `cost_begin` until entry
to `cost_end`. Disabling chaining keeps block executions visible.

```bash
set -o pipefail
nice -n 10 cc -O2 tests/desktop/count_trace.c -o "$OUT/trace"
nice -n 10 qemu-x86_64 -d op,exec,nochain "$OUT/cost" "$D/stage/share/fonts/okgui" \
    2>&1 >"$OUT/run" | "$OUT/trace" "$begin" "$end" >"$OUT/counts"
paste <(grep -vE '^(pixels |cost complete)' "$OUT/run") "$OUT/counts"
```

For the guest, use the addresses from the unstripped guest probe.
Set `ROOTFS` to the desktop image. Use a **private copy** of the
matching desktop rootfs with fonts. Install the stripped binary and
replace the service manifest only in that copy.

```bash
nice -n 10 cc -O2 -shared -fPIC tests/desktop/count_guest.c -o "$OUT/counter.so"
"$TC/bin/x86_64-elf-strip" -o "$OUT/test" "$OUT/cost"
cp "$ROOTFS" "$OUT/disk.img"
printf 'OK_SERVICE_MANIFEST 2\nservice console simple /bin/cost - 0 0\n' >"$OUT/services"
printf 'rm /etc/services.conf\nwrite %s/test /bin/cost\nwrite %s/services /etc/services.conf\n' \
    "$OUT" "$OUT" | debugfs -w -f - "$OUT/disk.img"
```

Boot the matching distribution `kernel.bin` with the argument list from
`scripts/qemu_distro.py` (`command_for`, x86_64, display mode `none`,
512 MiB, one CPU). Append `-plugin "$OUT/counter.so,$begin,$end"` to
QEMU system 8.2.2. Collect `count` lines from stderr and stop after
`cost complete` on the serial console. The plugin adds the translated
instruction count on each block execution in the probe's static
address range `[0x40000000, 0x41000000)`. It relies on a single service
and CPU and does not distinguish processes at the same address.

Both methods include the counter gates, reported by the empty row.
Block counts can overcount an interrupted block and count repeated
string instructions multiple times. Library and compiler differences
also affect the totals. Compare within a build type. The guest boot
exercises the probe in user mode without an interactive session.

## Pixel checks

All four runs reached the completion marker and agreed on the ten
client canvas digests. Eight AppKit pixel digests also matched the
baseline. Native `tests/desktop/repaint_programs.py` compared 14,900
partial frames byte for byte against complete redraws. Seeds 1–3 ran
450 steps across Editor, Files, Tasks, Terminal, Desktop, Calculator
and Settings. Seeds 4–12 ran 800 steps across the first four.
An additional guest run returned identical counts in all 40 regions.
A comparison of the old and new VT models matched screen digests,
cursor state, repeated character, wrap state and byte and history counts
after 8,192 mixed input chunks. A mask test checked every combination
of source channel, destination channel and coverage against rounded
division by 255. The isolated compositor drawing model passed 2,570,417
checks.
The broker and service socket tests could not run successfully in
the sandbox. No live desktop integration result is inferred here.
