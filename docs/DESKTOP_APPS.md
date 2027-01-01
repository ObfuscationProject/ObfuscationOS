# Desktop applications

The [desktop shell](DESKTOP_SHELL.md), greeter and applications are separate
static musl programs. They share okgui, FreeType, HarfBuzz, subset Noto fonts
and [one theme](design/ART_DIRECTION.md). The [name registry](NAMING.md)
supplies plain names by default and optional fun names.

The distribution uses [native windows](#native-programs) and
[pinyin](NATIVE_IME.md) by default. The process example below uses the
alternative [Wayland compositor](COMPOSITOR.md) with `wlime`. Select that
image with `--desktop_backend=wayland`. See the
[original application results](qualification/DESKTOP_APPS.md) and the
[current system map](ARCHITECTURE.md).

The [live installer](INSTALLING.md) is `wlinstall` on either backend.
Its pages and first-start screens share `apps/gui/installer`. The window
runs as the live user. Only `setupd` opens the raw installation targets.
The fixed local protocol has no caller-supplied paths or write offsets.
Installation requires a fresh list ticket and the exact displayed name.
Review focuses the confirmation field. Until the name matches, the install
button is disabled and skipped by Tab. Free space creates a GPT partition.
On the installed image only the greeter can save first-start choices.

## Launcher commands

These are the ordinary image entries under `apps/gui/entries`. Both
backends use the same program names. The launcher starts them in the
account's home directory. The live image adds Installer.

| Plain name | Command |
| --- | --- |
| Terminal | `/bin/wlterm` |
| Files | `/bin/wlfiles .` |
| Text Editor | `/bin/wledit notes.txt` |
| Settings | `/bin/wlsettings` |
| Task Manager | `/bin/wltasks` |
| Logs | `/bin/wllogs` |
| Clock | `/bin/wlclock` |
| Calculator | `/bin/wlcalc` |
| Screenshot | `/bin/wlshot` |
| Picture Viewer | `/bin/wlviewer /usr/share/desktop-apps/ridge.ppm` |
| Music | `/bin/wlmusic` |
| Disks | `/bin/wldisks` |
| Package Manager | `/bin/wlpkg` |
| About | `/bin/wlabout` |
| Help | `/bin/wledit --guide` |

## Processes

```
 /bin/compositor --runtime-dir /run/wayland --exit-with-client -- CLIENT
   |  Wayland over AF_UNIX ($XDG_RUNTIME_DIR/wayland-0), wl_shm buffers
   +-- /bin/wlterm ---- PTY master /dev/ptmx
   |                      `-- /bin/sh (BusyBox ash, musl) on /dev/pts/N, session leader
   +-- /bin/wldisks ---- admind (disk-worker)
   +-- /bin/wlclock ---- wldesktop (session reminders)
   +-- /bin/wlcalc
   +-- /bin/wlpkg ---- /bin/pkg (read), admind (changes)
   +-- /bin/wledit PATH  (durable save: temporary, fsync, publish, directory fsync)
```

These clients and the compositor are static Linux-personality musl
executables. The compositor holds the seat0 lease. The compositor's runtime directory is `/run/wayland`
by default (`--runtime-dir`): `/run` is in the kernel's RAM namespace on the
ext4 root and on the boot-archive root, so its sockets never outlive a boot.

## okgui (lib/gui)

Use [AppKit 1](APPKIT.md) for new programs. Its opaque C handles own
the window, fonts and controls. Calculator, Clock and Settings use its internal
control and frame helpers while retaining their own event loops and replay
hooks. The gallery and hosted input tests share the same view construction.
See the [AppKit frame comparison](qualification/APPKIT.md).
The lower-level C11 toolkit remains available in [gui.h](../lib/gui/gui.h).

| File | Content |
| --- | --- |
| `canvas.c` | XRGB8888 canvases (native-endian `0x00RRGGBB`, the wl_shm convention of the compositor and its clients), clipped fills, frames, exact-rounding 8-bit coverage blending, the frame digest (FNV-1a as `apps/compositor/frame_digest.h`) |
| `utf8.c` | incremental UTF-8 decoding with U+FFFD per maximal subpart (Unicode 15 section 3.9), encoding, Unicode 18.0.0 extended grapheme boundaries, general toolkit widths from libc `wcwidth`. Terminal uses the utf8proc table in `widths.h` |
| `text.c` | font sets with per-grapheme fallback, HarfBuzz shaping of each run (26.6 positions, monotone clusters), FreeType rasterization at the pixel size, a bounded glyph cache (4096 glyphs, flushed when full), caret positions by cluster, nominal-glyph drawing for terminal cells |
| `find.c` | shared find bar, literal UTF-8 matching on cluster boundaries, match offsets and navigation |
| `edit.c` | the word under a double click (letters and digits, ideographs, kana, punctuation, blanks), the shared editing shortcuts, and the cleaning of text from outside |
| `keymap.c` | evdev key codes to key symbols and text using US or UK ASCII punctuation, with modifiers from `wl_keyboard.modifiers` (XKB default masks) |
| `appkit.c`, `kit_loop.c`, `kit_files.c` | Views, table and tree navigation, overlay and split controls, timer and worker dispatch, file and settings services |
| `widget.c` | label, button (primary or secondary, hard shadow), text entry, list, scroll view, menu (inline on Wayland, a popup on native windows), segmented toggle, password field (no selection, never copied); selection, cut, copy and paste in the entry; keyboard focus with Tab/Shift+Tab, Enter/Space activation, pointer press, release and cancellation, wheel scrolling |
| `chrome.c` | the client-drawn window chrome: title bar with the cinnabar focus line, "<name> — <document>" title, minimise and close squares, the ink border, the status bar |
| `theme.h` | the 朱印夜墨 tokens: colours and metrics, dependency-free for the compositor too |
| `native/` | the default program backend on `/dev/windows`, including shared pictures, input, clipboard and frame pacing |
| `window.c` | the Wayland client: `wl_compositor`, `wl_shm` (one sealed memfd pool, two buffers), `xdg_wm_base`/`xdg_toplevel`, `wl_seat` keyboard and pointer, frame callbacks, and a `poll` loop that also watches application descriptors; the title bar moves the window; double and triple clicks |
| `textinput.c`, `preedit.c` | the window's text input on `zwp_text_input_v3` 1, and the preedit as the widgets draw it; see below |
| `clipboard.c` | the window's clipboard on `wl_data_device_manager` 3: offers and reads `text/plain;charset=utf-8`, `UTF8_STRING` and `text/plain`; see below |
| `report.c` | marker lines written with one `write(2)` each |

Widgets dispatch on their kind in one `switch` (a closed set), with no
per-widget function tables. A window draws a frame only when a redraw was
requested and the previous frame callback completed, so a client draws at
most one frame per compositor vblank. On pointer leave, windows and shell
layers cancel presses and drags without invoking a release action.

Files, Text Editor, Picture Viewer and the shell share `lib/gui/filewatch.h`.
On both backends the existing poll loop accepts a nonblocking, close-on-exec
inotify descriptor. A single-file subscription filters names in the parent
directory so that replacing the file does not lose the watch. Failure to
create or register a watch is silent. Applications keep their manual
operations and the shell can still check periodically.

Editor, Files, Picture Viewer and Logs each allow one main filesystem
request at a time. Files also permits one background thumbnail decode.
If it cannot start that worker, the generic icon stays in place.
A musl thread works on a snapshot and closes a pipe when it finishes.
Both window backends watch the pipe with `gui_window_watch`. Only the
window thread installs a result or changes widgets. The first frame,
input and close can proceed during a read, directory listing, copy or
sync. If the pipe, watch or thread cannot be created, the window
thread does the work immediately. It may block until the disk answers.
Picture Viewer reports an error instead, because a decode takes longer.
Both paths report the same completion. Closing can interrupt reads
and listings. During a save or a Files change the window stays open
and shows that it is waiting for disk. Repeating Close keeps waiting.
Esc cancels the close and leaves the work running. Once this wait was
announced, Ctrl+Shift+Q forces termination for as long as work is
outstanding, even after a refused key and without any memory left. It can
lose the pending change and leave a temporary file. A failed write keeps
the window open. In Files a refusal that began nothing (no permission, the
name exists, a folder that is not empty) does not.

Editor and Files also finish writes on SIGTERM, SIGHUP and SIGINT,
including a queued save. While the display remains available, a failed
last write keeps the window open for retry, even after a second signal
or foreground fallback. The editor also asks about text typed after the last
save, as for Close, instead of discarding it on a signal.
Ctrl+Shift+Q can force Files to quit after failure.
After shutdown drains the writes, the last requested write determines
exit status (0 for success, 1 for failure), even on display loss. Without
a write the display loop supplies the status. The session can still kill a program after
its logout grace period. On native windows that holds for log out and power
off from the panel, which ask every window first. An administrator's
`sessionctl terminate`, `shutdown` or `reboot` ends the desktop at once:
queued writes finish, but nothing asks about unsaved text. If the display connection breaks, the program
tries to report the wait and its PID. In the editor, Files and the input
method one thread writes the console messages, so a full pipe holds up
neither files nor keys. Up to 64 KiB wait, whole messages that do not fit
are dropped, and exit waits at most 200 ms for the rest. Signal handlers are installed before the first file
job. When no exit pipe can be watched, the window checks a lock-free
flag every 100 ms. Send SIGQUIT to the waiting PID
to force termination. There is no automatic deadline that discards work.

Local editor keystrokes repaint the text viewport and any changed status
text. Shaped marks can extend beyond the line metrics, and the editor
does not retain old glyph bounds. Scrolling and changes to document
height can also require the scrollbar and chrome to be repainted. The terminal compares the visible cells, cursor, selection,
preedit and title with the previous request. A single grid raster per
window avoids drawing unchanged glyphs when several damage rectangles
merge or a second buffer needs repair. Above four million pixels or on
allocation failure the view draws directly into the damaged region.
Output with no visible effect
can advance the byte count without a new picture. Both use the same
clipped drawing functions as a full render. Each buffer starts with a full
paint and accumulates the damage it missed while idle or in use by the
server. Only changes since the last commit go to the compositor. The list
holds 16 rectangles and falls back to full damage on overflow.
The [native window probe](WINDOW_COMPOSITOR.md#native-client) and the
[native programs](#native-programs) share buffer ownership, damage and
frame pacing through `lib/gui/native.h`. Both backends use the same
canvas repair code as the hosted tests and the reference renderer.

A cancelled grab clears pressed buttons and ends selection drags without
activating anything. Clearing a visible press repaints the control. Ending
a drag with the same selection needs no frame. Keyboard activation and
confirmation require a fresh press. Text and navigation can repeat, but
adding Ctrl or Alt to a held character cannot turn it into a shortcut.
Both backends stop repeat when the original menu or text field changes,
including when a pointer press dismisses a menu.

## Selection and clipboard

Every text (entries, wledit, wlterm) selects by mouse: a drag by clusters, a
double click by words, a triple click by lines; dragging on after a double or
triple click keeps the unit. Entries and wledit also extend the selection
with Shift and the arrows, Home, End and the page keys. The caret, deletion
and selections move by whole clusters: a letter with its marks, a joined
emoji, a flag. Ctrl+A/C/X/V, Ctrl+Insert, Shift+Insert and Shift+Delete work
in both; in wlterm Ctrl+C is the program's, so it copies with Ctrl+Shift+C or
Ctrl+Insert and pastes with Ctrl+Shift+V or Shift+Insert.

A paste without any usable text is a failure and leaves the selection in
place. A program that ends before writing its text looks the same.

A cut removes the selection only if the clipboard accepts the copy.
A missing clipboard or failed copy leaves the selection in place and
reports the failure. On Wayland success means the client offered the text.
The protocol has no acknowledgement of ownership. Each window has one
outstanding paste. A new request replaces an unanswered one, including
an undelivered error, and only the latest requester gets the result.

On both backends a paste finishes at its original field before later
input or Close can run. Wayland keeps polling the display and transfer
descriptors while later input stays queued. The receive deadline is five
seconds from the request, including a slow trickle of bytes. The native window service and the
Wayland compositor keep the last item in the session after the copying
window closes. The clipboard is hidden during lock and discarded at logout.
There is no history. Wayland keeps a copy only if its pipe reaches EOF
while the owner is still connected. Up to eight pastes from that copy can
run independently.

A paste over 1 MiB is refused (EFBIG), as is one that would take a document
past 10 MiB. An entry takes at most 4 KiB. Pasted text loses every control
character but tab and line ends, and bytes that are not UTF-8 become U+FFFD.
wlterm queues what it writes to its PTY (at most 2 MiB) and polls for room,
so a program that does not read cannot stop the window.

## Text input (textinput.c, preedit.c)

A window whose handlers answer `text_state` (where the text around the caret,
the caret's rectangle and the field's purpose are) and `text_edit` takes part
in `zwp_text_input_v3`. These fields include the editor's text and path,
the file manager's name entry and the search fields in Editor, Logs and
Terminal. The toolkit sends up to 256 bytes on each side of the
caret or the selection, at most 1024 bytes of it, cut at characters. It
applies each `done` as one edit: delete, commit, preedit. The preedit is drawn
inline, underlined, at the caret. It is no part of the document, undo or the
selection, and goes with the focus. A selection is replaced by the commit,
not while composing. If memory for a part of an edit is missing, none of it
is applied and the editor reports refused input. A commit undoes as typing
does. The PTY has an input method field only on the native backend, bound by the kernel to
the program that reads ([native input method](NATIVE_IME.md#recipients-and-stream)).
On Wayland nothing can protect a hidden line, so its keys stay direct. Passwords and open menus never supply a field.

## Text stack

FreeType is compiled from an explicit source list with a generated
`ftoption.h` (no zlib, LZW, SVG, environment properties, Mac fonts or
incremental loading) and `ftmodule.h` (TrueType, CFF, SFNT, PSAux, PSHinter,
PSNames, smooth). HarfBuzz is the amalgamated `src/harfbuzz.cc`, C++11
without exceptions, RTTI, thread-safe statics or `__cxa_atexit`, with
`HB_NO_MT`. The `*-elf` toolchains ship only freestanding libstdc++ headers;
`tools/desktop/cxx` adds the hosted `<cassert>`, `<cerrno>`, `<cmath>`,
`<cstdio>`, `<cstring>` and `<cstdlib>` on musl's C headers. The objects need
no libstdc++ and contain no `.ctors`. On mips64, whose `mips64-elf` libgcc is
built for another ABI, `tools/desktop/runtime/popcount.c` supplies the two
popcount helpers HarfBuzz's sets use.

Fonts: `/usr/share/fonts/okgui/NotoSans-Regular-subset.ttf` and
`NotoSansMonoCJKsc-subset.otf` (names within the desktop stager's 31-byte path
component limit), licences under `/usr/share/licenses`, sample text under
`/usr/share/desktop-apps`. HarfBuzz positions glyphs in its own OpenType
tables at a 26.6 scale. The pen, horizontal positions and rounding use
64-bit arithmetic even on 32-bit profiles. This covers a single line of
full-width characters at 256 px within the editor limit. FreeType
rasterizes the glyphs. Both compute in integer or
fixed point on these paths, which is why the guest's frames equal the host
reference's frames bit for bit on every profile.

Each file has one size-checked allocation. The shell shares the immutable bytes
across sizes. The font set reads the OpenType line metrics up front, including
fallback metrics, so switching scripts cannot move a baseline. A coverage
lookup opens HarfBuzz faces in order until a glyph is found. Only drawing a
glyph opens its FreeType face. Both are reused at that size. Only a fully
initialized raster face is cached. If opening or sizing it fails, the next
glyph draw retries without reopening the font set.

The CJK subset holds the 6763 hanzi of GB 2312 (both levels), so that every
character the input method can write is drawn. It also supplies the Greek
and mathematical symbols in the DEC graphics set. Terminal draws the four
scan lines and six control pictures missing from the font directly in the
cell. Each ordinary application reads the two font files once. The content,
bold title and status faces share those bytes until the window closes.
Terminal looks in the monospaced face
first and falls back to the shared UI face for missing letters such as
Greek έ. It fits wide outlines to the column. Controls that need bold
text still use the title face.

### Pasted text and font budget

Both subsets come from the same OFL-1.1 archives described in
[decision 0006](decisions/0006-desktop-text-stack.md). The sizes below
measure the two installed font files. They exclude the renderer, the
licences and the generated segmentation table.

| Installed file | Previous bytes | Current bytes |
| --- | ---: | ---: |
| Noto Sans Regular | 47,788 | 249,352 |
| Noto Sans Mono CJK SC | 1,852,400 | 2,143,012 |
| Total | 1,900,188 | 2,392,364 |

The subsets include combining accents, Greek, Cyrillic, kana, box drawing
and symbols where the source faces have them. HarfBuzz decomposes modern
Hangul syllables and selects conjoining jamo through the CJK face's
`ljmo`, `vjmo` and `tjmo` features. The subset omits the 11,172 individual
syllable outlines. A nominal cmap lookup alone cannot test this path.

Common emoji have original monochrome designs in `lib/gui/pictograms.h`.
A flag shows its two region letters. A joined sequence uses one picture or
a hexadecimal code box. Selectors and skin tones stay in copied text.
Some variants share a picture. Unsupported bases, including most Hebrew
and Arabic letters, show their hexadecimal scalar in a frame. Fields and
the editor use the [AppKit directional model](APPKIT.md).
Selections retain logical UTF-8 order. The model does not implement
Unicode bidirectional embeddings or isolates. Terminal retains the PTY's
column order. On long lines the editor computes visual arrow movement
within a 1024-byte window around the caret.

### Rebuilding and checking grapheme data

The shared decoder implements UAX #29 extended graphemes. Its streaming
state carries Indic linker context, pictographic joiners and flag parity
across writes. A backward seek finds a definite break before replaying
the rules. Width and locale do not decide boundaries.

Use the extracted `ports/utf8proc` 2.12.0 pin as `U` and an existing
scratch directory as `T`. The generated ranges contain Unicode 18.0.0
properties. The desktop stages the notice from `ports/utf8proc/LICENSE.md`.
The comparison checks all four-scalar combinations of 25 representatives
against utf8proc. The hosted desktop's `unit_tests FONT_DIR --text` also
checks explicit rule examples, byte offsets, drawing and application edits.

```sh
nice -n 10 cc -O2 -std=c11 -I"$U" -c "$U/utf8proc.c" -o "$T/utf8proc.o"
nice -n 10 cc -O2 -std=c11 -I"$U" tools/desktop/grapheme_data.c "$T/utf8proc.o" -o "$T/generate"
"$T/generate" > "$T/grapheme_data.h"
cmp "$T/grapheme_data.h" lib/gui/grapheme_data.h
nice -n 10 cc -O2 -std=c11 -Ilib/gui -I"$U" tests/desktop/grapheme_rules.c lib/gui/utf8.c "$T/utf8proc.o" -o "$T/grapheme_rules"
"$T/grapheme_rules"
```

## Finding text

Editor, Logs and Terminal share a find bar. Type or paste a single line
(up to 4096 bytes), or compose it with the input method. Only committed
text changes the results. The counter shows the current match and total.
Enter in Find or F3 goes forward, Shift+Enter or Shift+F3 goes back.
The arrow buttons do the same. Navigation wraps at both ends.
Use **Aa** or Alt+C to toggle case sensitivity. Esc or **×** closes the
bar. Tab and Shift+Tab move between controls.

Matches are literal and non-overlapping. The default folds ASCII letters
only. Other characters, including Chinese, match exactly. A match must
start and end on text cluster boundaries. An empty query has no matches.
The matcher builds a prefix table for the query, scans the text in linear
time and keeps byte offsets for subsequent steps.

## wlterm (apps/gui/terminal)

`wlterm [--cols N] [--rows N] [--font-size PX] [--font-dir DIR] [-- PROGRAM ARGS]`,
default 80x18 cells of 7x22 pixels at 14 px (window 576x442), `/bin/sh`.

- Ctrl+Shift+T, the plus sign or a middle click on the grid opens a
  shell in the current directory. The terminal uses the child’s
  `/proc/PID/cwd` link or the OSC 7 directory reported by the prompt.
  If the folder is gone or inaccessible, the child tries the home
  directory and then `/`. A single line announces the fallback.
  Each of six tabs has its own PTY, history, title and zoom. Click a tab,
  use Ctrl+Tab with optional Shift, or Ctrl+PageUp and Ctrl+PageDown.
  Middle-click a tab, press Ctrl+Shift+Q or use Close to close that tab.
  An idle shell closes directly. A foreground job or a separate program
  needs a fresh Ctrl+Shift+Q after the complete warning has been shown.
  Escape cancels. Ctrl+Q resumes output after Ctrl+S.
- The session leader opens the slave as its controlling terminal. The
  master sets `TIOCSWINSZ` on launch, resize and Ctrl+wheel zoom. The child
  has `TERM=wlterm-256color`, `COLORTERM=truecolor` and no `COLUMNS` or
  `LINES` override. The terminfo source is `wlterm.terminfo` in the app
  directory. Compile with `tic -x` for the extended capabilities.
- A poll reads at most 2 KiB per ready PTY and drains replies every
  512 bytes. Input stays live between reads. A 16 ms timer groups output
  before searching and comparing cells. Repaints between ticks use the
  last grid and cursor covered by the damage report. The parser honours synchronized
  output (2026) with a one-second escape from an unfinished update.
  The SIGCHLD pipe reports exit even when the last slave has already
  closed. After a confirmed hangup a program can
  keep its tab for at most two more seconds.
- The VT model accepts UTF-8 with seven-bit escape sequences. DECSTBM sets
  vertical margins. With DECOM (6), absolute row addresses and cursor reports
  start at the top margin. Relative motion stops at the margin approached
  from inside. Only full-screen scrolling on the primary screen adds history.
  Insert and replace, background-colour erase, settable tabs, delayed wrap,
  G0–G3 ASCII, UK and DEC graphics and application cursor keys are supported.
  DECSC and DECRC save and restore position, pending wrap, origin, autowrap,
  character sets and rendition separately on each screen. Mode 47 retains
  the alternate screen, 1047 clears it on exit and 1049 saves the primary
  cursor and clears the alternate screen on entry.
- Reports include DA, DSR, CPR, DECXCPR, DECRQM, character dimensions
  (CSI 18 t), DECRQSS for margins, rendition and cursor shape, and default
  colour queries (OSC 10 and 11). Replies have 4 KiB per drain. CSI accepts
  32 fields with values capped at 65535. An extra field discards the command.
  REP repeats at most 1024 glyphs per command. OSC and DCS share a fixed
  4112-byte buffer. An oversized string is discarded through its terminator.
- SGR supports the theme's 16 colours,
  the xterm cube and greys, 24-bit RGB, bold, italic, reverse, strike
  and single, double, curly, dotted and dashed underline. DECSCUSR selects
  a block, underline or bar. Styles 1, 3 and 5 blink while focused, with
  500 ms per phase. Styles 0, 2, 4 and 6 are steady. Mode 12 controls
  blinking independently.
- Widths come from the pinned utf8proc port. Run
  `tools/desktop/terminal_widths.c` against that port to regenerate
  `widths.h`. Each leading cell stores up to ten scalars. Longer sequences
  keep one cursor stop but lose the excess suffix in grid output and Copy.
  A double-width grapheme occupies two columns and wraps whole, including
  when a late selector or keycap changes its width. The primary
  screen reflows soft wraps together with up to 256 history rows. Alternate
  screen coordinates stay fixed. The grid is at most 256 by 128 cells.
  Use Shift+PageUp, Shift+PageDown or the wheel for history.
- Programs can request press-only mouse events (9), clicks (1000), drag
  motion (1002) or all motion (1003). Classic mouse reports clamp coordinates
  to 223. SGR reports (1006) cover the full grid. Programs can also request
  focus reports (1004) and bracketed paste (2004). Shift keeps
  new mouse actions local. A drag already reported to a program ends
  at the nearest cell even outside the grid, during Find or with Shift
  held. Cancelling the drag, losing focus or switching tabs also sends a
  release. Motion reports require a cell change and pause with 4 KiB of
  input waiting. A reported press reserves queue space for its release.
- OSC 0 and 2 set the title with controls removed, up to 127 bytes at
  UTF-8 boundaries. CSI 22 and 23 t save and restore up to eight titles.
  OSC 7 directories
  and OSC 8 links must be valid UTF-8 without controls, line separators
  or direction overrides. Ctrl+click an underlined link from the last
  32 targets to inspect a fixed copy of the address. The address wraps
  over the grid. Enlarge the window if the address or question cannot fit.
  Ctrl+Shift+Y copies only after the whole preview has been presented.
  Escape cancels. OSC 52 has a separate question with the same keys.
  It accepts writes up to 3072 decoded bytes of UTF-8 text, allowing tabs
  and line breaks. Reads and replacements of pending requests are ignored.
- Selection (`select.c`, pure): cells of the scrollback and the screen, by
  line numbers that stay while output scrolls. Wrapped lines are joined,
  blanks after a line's text dropped, wide characters taken whole; words
  include `-._/~:@%+=`. Output that changes the selected text ends the
  selection. A paste sends line ends as Return and, when the program set
  mode 2004, is bracketed; its text can hold no ESC, so it cannot end the
  bracket.
- On native windows Ctrl+Shift+P toggles **Private input**. This keeps
  keystrokes away from the input method. The setting is inherited by
  a new tab. See [terminal input](NATIVE_IME.md).
- Ctrl+= or Ctrl++ enlarges the text. Ctrl+- reduces it.
- Ctrl+Shift+M starts keyboard selection at the cursor. Move with the
  arrows, Home, End, Page Up or Page Down. Hold Shift to extend the
  selection. Ctrl+Shift+C copies it. Enter also copies unless the moving
  end is on a link, where it opens the link preview. Ctrl+Shift+Y copies
  the displayed link. Escape cancels the preview or selection.
- Ctrl+Shift+F or a right click in the grid opens Find. It starts with
  the newest match in the retained history and current screen. Search
  joins soft wraps using the same rules as Copy. It scrolls to and selects
  the matching cells, including both halves of wide characters. New
  output refreshes the results. Ctrl+Shift+C copies the selected match.
  Find takes typing and paste while open. Close the bar to resume program
  input. Ctrl+F still goes to the program with the bar closed.
- Keys: printable text, Ctrl+letter, Alt as ESC prefix, Enter `\r`
  (`\r\n` in newline mode 20),
  Backspace DEL, Alt+Backspace ESC DEL, Tab/Shift+Tab, arrows/Home/End in normal or application
  cursor mode, Insert/Delete/PageUp/PageDown, F1-F12 (xterm sequences).

The hosted table in `tests/desktop/terminal_spec.c` exercises ECMA-48
section 8.3, DEC VT100/VT220 controls, XTerm Control Sequences and the
limits above. It checks the same bytes split at every byte boundary and in
one write. For live 44 by 10 screens the recorder compiles the shipped
entry with `tic -x` and passes PTY queries and replies through the same
model. With the six host programs installed, run from the repository root

```sh
mkdir -p .codex-tmp
export TMPDIR="$PWD/.codex-tmp"
nice -n 10 cc -std=c11 -D_POSIX_C_SOURCE=200809L -O2 -Ilib/gui \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    tests/desktop/terminal_spec.c apps/gui/terminal/vt.c apps/gui/terminal/select.c \
    lib/gui/utf8.c lib/gui/edit.c -o .codex-tmp/spec
.codex-tmp/spec
nice -n 10 python3 -B tests/desktop/record_terminal.py --check .codex-tmp/spec
```

Pass any subset of `vim nvim tmux htop less nano` after the binary to
select programs. The checks compare sample text, editor filler lines,
pane and status text, pager position or meter and key labels. Values
such as memory use vary between runs.

The hosted `program_tests FONT_DIR` checks work per frame, PTY input
under sustained output and recorded 44 by 10 screens from Vim, Neovim
and htop. Split panes and a full-screen editor have synthetic fixtures.
For another capture run `tests/desktop/record_terminal.py` with Python and
the program plus arguments, redirecting stdout to a binary file. The
single argument `tmux` starts a session with a fixed status line on hosts
that support its local socket. Run `program_tests STREAM EXPECTED` with
ten UTF-8 rows of independently expected text, omitting trailing blanks.

## wlpkg (apps/gui/packages)

`wlpkg [--font-dir DIR]` runs as the desktop user. Both backends use
the `pkg` name and ink parcel icon. The [user guide](RUNNING_THE_DESKTOP.md#package-manager)
covers the controls. Only [pkg](PACKAGES.md#desktop-records) reads package
state, orders versions, verifies downloads and runs transactions.

The window reads a child through a nonblocking pipe and checks its exit
with WNOHANG. It discards an incomplete listing even if it received valid
rows. A confirmed change uses [admind](ADMIN.md) and a private PTY.
A timer services the socket and output in bounded chunks. After EXIT the
window drains pending records, checks the completed package count and
rereads the catalogue. A lost command or service leaves the window usable.
The client retains unsent RUN bytes across timer turns, including a full
128-package review. It distinguishes a busy service, a rejected password
and a command failure after authentication. Cancelling a review restores
the catalogue warning. Close when done exits only after a successful exit
and all expected completions. A failure leaves the result in the window.
The Repair action uses the same review and password path to run
`pkg --records recover`. Only that action counts recovery as completion.
Search folds ASCII letters in all fields. The window preserves UTF-8 in
descriptions and licence labels and substitutes `?` for invalid bytes
and controls.

The hosted `packages_tests` exercises both languages, review, password
clearing, the protocol with a model peer, partial records and interrupted
commands. Repaint tests drive both clients. The desktop workflow compares
the opening list or error screen with the reference renderer. Only opening
records and frames are replayed. The window never reports keys.

## wldisks (apps/gui/disks)

Disks shows each disk above its numbered partitions. The bar uses physical
offsets, with gaps for unused space. Select a row with the arrow keys and use
Tab and Enter for the actions. The disk row offers **Eject** and **New table…**.
Partition rows offer **FAT32**, **exFAT** and **ext4**. Mount and Unmount follow the volume.
A dash means that a fact was unavailable. Refresh follows the same disk name and partition number if still present.
Disks checks for USB changes while idle. A new drive notice offers Open
and Eject. Open mounts the first supported volume and starts Files.
Eject flushes an idle, unmounted drive. Use Disks to unmount first if needed.
After a pull the desktop reports whether writes were pending at the bridge.
Files releases its watch and returns home when the folder disappears. Changes require an unused removable disk outside the system drive.

A destructive action opens a separate review with the disk name, model,
total bytes, scope of erasure and the requested format. Cancel has focus.
After Erase data, the window keeps Cancel available during checks and
for another 1.5 seconds at the worker's confirmation point. The worker
finishes a started write even if the window closes. The progress bar marks
stages, without estimating remaining time. See [storage](STORAGE.md#removable-media)
and the [administrator service](ADMIN.md#disk-requests).

Reference pictures from the AppKit model show the [partition view](design/disks/disks.png)
and [confirmation in Chinese](design/disks/disks-review-zh.png).
Run the hosted `disk_pictures FONT_DIR OUTPUT_DIR` to regenerate them.

### Open a mounted volume in Files

Use Disks for Mount, Unmount and Eject. In Files, press Ctrl+L and enter
the mount path shown by Disks. Leave that folder before unmounting.

The [Files sidebar](#wlfiles-appsguifiles) lists places you can open. It has
no disk controls.

## wlabout (apps/gui/about)

About presents the same three lines as the console `about` command, followed
by the lines of `/etc/os-release` in a scrollable list and a Done button.
They are in `apps/about/content.h`. The release fields below them give
the image version. The console command prints only the three fixed lines.
The historical About screenshot in `docs/gui` is a separate fixture.

## wlclock (apps/gui/clock)

`wlclock [--size WxH] [--font-size PX] [--font-dir DIR]` draws a bilingual
calendar, daily alarms, countdown timers, stopwatch and city clocks.
Use the [launcher or panel calendar](RUNNING_THE_DESKTOP.md#clock) for
reminders. A separate command started by a terminal has no Clock launcher
identity. It can still use the calendar, stopwatch and world clocks.

The [desktop shell](DESKTOP_SHELL.md#notifications) keeps four alarms
and four timers in memory. A daily alarm follows the current local time.
Setting one for the current minute starts it tomorrow. A forward jump over
an alarm on the same day rings it on the next panel check. A repeated
hour does not ring it twice. A city change adopts the new local time
without playing missed hours. World clocks use the same
[city rules](time-service.md#system-time-zone) as Settings.

Countdowns run for one second through 99:59:59. They and the stopwatch
use elapsed monotonic milliseconds, independent of wall time. The shell
uses its existing minute checks and only shortens its wait for an earlier
timer deadline. The window refreshes displayed minutes, running countdowns
and stopwatch tenths. It retains the four latest lap readings. There is
no background Clock process or reminder file.

`tests/desktop/clock_tests.c` checks civil dates, transitions, timer
deadlines, lap readings and both languages. The shell client model checks
peer lookup, quiet delivery and reopening. `scripts/test_clock.py` drives
the native x86_64 desktop in QEMU. It compares the panel calendar and
paused stopwatch with the hosted renderers, checks both notifications
after closing the window, records audio and checks a fresh login. Use a
new output directory and the matching native host build as REFERENCE.

```sh
python3 scripts/test_clock.py --qemu QEMU --kernel BUILD/distro/kernel.bin \
    --rootfs BUILD/rootfs.desktop.img --reference REFERENCE --out OUT
```

## wlcalc (apps/gui/calc)

`wlcalc [--size WxH] [--font-size PX] [--font-dir DIR]` runs as the desktop
user. Both backends use the same keypad, expression line and history.
The default content is 580 by 390 pixels, the minimum 480 by 360. Include
the 32 px client title bar in the height on Wayland. The default font is
14 px (12–17). The launcher and title follow the registry in [NAMING](NAMING.md).

- Enter or = evaluates. The number pad works too. Type a number to
  start again, an operator to
  continue from the displayed result, or move the caret to edit. Ctrl+C
  copies the result unless text is selected. Ctrl+V pastes an expression.
  The display groups decimal thousands with commas. Input and copied
  results use a dot and no grouping. Full-width ASCII, ideographic space,
  minus (−), × and ÷ work in typed, pasted and committed text.
- The last 24 successes stay in this window. Click a visible row or use Up
  and Down in the entry to restore its expression, mode and result. Clicking
  the space below the rows leaves the expression unchanged. An ellipsis
  marks a shortened row. Recall restores the complete value. Enter
  evaluates it again with the current `Ans`. Math and programmer modes
  have separate last answers. Errors leave them alone. Closing with
  unevaluated text asks first. After the warning appears, Ctrl+Q or
  Discard confirms, Esc or Keep returns to the expression.
- Tab and Shift+Tab move focus. Enter or Space activates a button.
  Use the arrow keys on the mode selector. F2 alternates keypads,
  F3 switches radians (initially) and degrees, F4 cycles the five modes.
- Math accepts `+`, `-`, `*`, `/`, remainder `%` (sign of the dividend),
  parentheses, unary signs and right-associative power `^` above unary
  minus. `-2^2` gives −4. Use explicit multiplication. Constants are
  `pi` and `e`. Names ignore case. The entry accepts 4096 UTF-8 bytes
  and up to 64 nested parser calls.
- The calculator uses 40 significant decimal digits internally and rounds
  results and answers to 34, nearest with ties to even. The leading
  digit's decimal exponent ranges from −999 to 999. Literals accept
  exponent notation such as `1.2e-7`. Integer powers use decimal
  multiplication and reciprocal, with exponents up to nine digits.
  `sqrt` has the same precision. `sin`, `cos`, `tan`, `asin`, `acos`, `atan`,
  `ln` (natural), `log` (base ten) and fractional powers use double precision and
  return up to 15 significant digits. These are approximations. Accuracy
  drops near singularities and for large angles. Trigonometric inputs in
  radians must have magnitude below 10^13. Tangent reports an error
  within 10^−15 radians of a pole. Inverse trig returns
  the selected angle unit. Out-of-range inputs and undefined results
  produce a message.
- BIN, OCT, DEC and HEX select unsigned 64-bit programmer arithmetic.
  Changing base after evaluation converts the result. Arithmetic wraps
  modulo 2^64 and division truncates. From low to high precedence use
  `or` (`|`), `xor` (`^`), `and` (`&`), logical shifts `<<` and `>>`,
  addition and subtraction, multiplication, division and remainder,
  then unary signs and `not` (`~`). Shift counts run from 0 to 63 in
  the selected base. Use spaces around words. Prefixes `0x` and `0o`
  override the base. `0b` selects binary except in HEX where B is a digit.

The hosted tests run `calc_tests`, compare 5,000 expressions with Python
`decimal` and replay `OK_CALC` frames in both languages on Wayland.
The native and Wayland repaint tests compare complete and incremental
drawings. The desktop workflow launches the calculator, checks the sum
of 0.1 and 0.2, replays its frames and compares the window pixels.

## wledit (apps/gui/editor)

Ctrl+T creates an empty tab. Ctrl+O and Open take a path and select an
existing tab or open the file in one of six tabs. Click a tab or press
Ctrl+Tab or Ctrl+Shift+Tab to switch. Middle-click or Ctrl+W closes a
tab. Confirm discarding edits separately for each affected document.
Ctrl+E lists six recent files. Use Tab, Shift+Tab, arrows, Home,
End or the page keys to select a row. Typing the first letters matches
the filename. Enter reopens at the saved byte offset. A click or a
number from 1 to 6 also reopens the file. Escape returns to the editor. On exit, paths and offsets go to the private file
`$HOME/.wledit-recent`. Undo history stays in memory with the tab.

The gutter numbers lines. The current line and a matching pair of
brackets are highlighted. The bracket scan skips strings and comments
and looks up to 64 KiB away with a depth limit of 1024. The line tokenizer recognises C, C++,
Python, shell, Lua, JSON, Markdown and INI by extension. Each token
records its outgoing state so recolouring can stop as soon as the
unchanged text has the same state. Opening, editing and changing file
type with Save As start a pass of at most 64 KiB. A 4 ms timer continues
at token boundaries between events. Each tab keeps its own progress.
Unfinished text uses the normal colour and bracket matching waits for
the relevant tokens. Edits and undo during a pass carry forward any
unfinished range. The file worker builds the first index. Edits update
nearby line checkpoints and shift the suffix.
The visible run of a long line is limited to 1024 bytes for shaping.
Alt+D switches the document and its syntax colours between light and
dark paper. Alt+Z toggles soft wrap. Both switches are in File and apply
to all tabs in the window. Wrapping keeps the original line numbers
and file bytes. Up, Down, Home, End, page movement, pointer selection
and input method placement use display rows. Go to line always uses
the numbers in the gutter.

Wrapping caches font advances and stores only continuation offsets and
row numbers. Editing a long line reflows the nearby rows and reuses
distant breaks. A row near the edge of that region can end early.
A text cluster over 1024 bytes may split at a code point boundary.

With text selected, Tab indents the touched lines and Shift+Tab removes
one leading tab or up to four spaces. A selection ending at the start
of a line leaves that line alone. Each shift keeps the selection and
undo restores its original direction and endpoints. Without a selection
Tab moves focus. Enter carries up to 4096 bytes of indentation forward. An opening brace, parenthesis,
square bracket or Python colon can add a level. Ctrl+/ toggles comments
on the current or selected lines in one undo step. JSON has no comments.
Tab actions, indentation and comment changes use the same ordered queue
as typing, conversion, paste, undo and save.

The status bar shows the file encoding. New documents use UTF-8.
The editor recognises UTF-8 and both byte orders of UTF-16 by their
byte-order marks. Without a mark, it tries UTF-8 first, then GB18030.
For an automatic reload it keeps GB18030 for a GB18030 tab and rejects
invalid UTF-8 in a UTF-8 tab. Save and Save As preserve the encoding
and mark. Conversion runs on the file worker using tables generated
from Python’s GB18030 codec at build time. The 10 MiB limit applies
both to disk bytes and to the decoded UTF-8 document. Conversion and
size checks precede writes. A missing
path starts a new file. Other read failures preserve the current document,
save destination and undo history.

`wledit [--size WxH] [--font-size PX] [--font-dir DIR] PATH|--guide[=ID]`, 560x400 at
15 px: a File menu (Save, Reload, Find, Replace, Go to line, Save As, New, Soft wrap, Dark paper, Quit), a path field with Open, the text in
a scroll view with a caret, and a status line. Ctrl+S saves, Ctrl+O focuses
the path field and Ctrl+Q quits. A close request or Ctrl+Q on a dirty
document shows a warning. Only a fresh Ctrl+Q after presentation of the
complete instruction can discard it. Further close requests leave it open.
The same rule applies to Ctrl+W, New, Reload, replacing an existing file
and answering a disk conflict. A partial redraw outside the status bar
cannot confirm any of these actions. F10 opens
the menu. Enter on Quit acts on press. Losing keyboard focus dismisses the
menu. Ctrl+Z undoes and Ctrl+Y or Ctrl+Shift+Z redoes. A run of typing or
erasing is one step, split at 64 KiB. Typing over a selection and continuing
the replacement forms one step. The editor keeps up to 512 steps or 4 MiB per tab, always retaining the newest step. An edit
whose undo step finds no memory is refused, so undo never goes back past
it. Going back to the saved text clears the
modified mark. The core (`editor.c`) uses `editor_io` for file access.

- An external change to a clean document reloads it quietly, preserving
  the caret line and column and the scroll offset within the new bounds.
  With local edits the status bar offers **Reload** (Ctrl+R) and **Keep mine**
  (Ctrl+K) once. Typing during a reload also keeps the edits. Saving the
  retained version uses the Save As replacement question and requires
  confirmation before overwriting the changed file. The writer pins its
  own new inode before the window processes the rename notification.
- Ctrl+N starts an untitled document. Repeat New to discard unsaved edits.
  Ctrl+S on an untitled document and Ctrl+Shift+S on any document switch the
  path field to Save As. It starts in the previous file's folder. Enter saves
  and Esc cancels. If the name exists, confirm with another Enter after the
  warning appears. The writer checks the same pinned destination, permissions
  and link rules as Save. Only success changes the document's save path.
  With the text focused in a named document, Ctrl+S cancels Save As and
  saves to the current path. A refused Save As leaves the modified mark
  and the saved undo position unchanged.
- Help in the launcher runs `wledit --guide`. The native program menu
  passes the launcher ID, for example `wledit --guide=files`. The editor
  scrolls to the numbered topic in either language. An unknown ID or
  missing heading opens the top of the guide. Ctrl+F searches the whole
  document. Help does not add a recent file.
  The build extracts the quick guide from the single marked block in
  [Running the desktop](RUNNING_THE_DESKTOP.md#quick-guide). Each English
  paragraph, joined with single spaces, needs one tab-separated Chinese
  translation in [guide.zh.tsv](../apps/gui/editor/guide.zh.tsv). Duplicate
  keys, missing or extra rows and values without Chinese text fail the build.
  The editor opens `guide-en.txt` or `guide-zh.txt` in
  `/usr/share/desktop-apps`. Rootfs staging checks both digests against the
  generated text when installing Help. The Chinese page keeps short mixed
  lines together so the repository command fits on one line. Rebuild the
  desktop after edits. The native reader appends the current shortcut rows
  in the selected language when it opens the guide.
  [Hosted checks](../tests/tools/test_desktop_tools.py) also cover the
  launcher, shortcuts, glyphs and missing or stale pages.
- Ctrl+F opens Find and Ctrl+H opens Replace. Find selects the first
  match from the current selection or caret, wrapping if needed. **Word**
  or Alt+W requires both ends to fall on word boundaries, using the same
  character classes as double-click selection. Letters, digits and
  underscores stay together. **Aa** or Alt+C toggles case sensitivity.
  Both options affect the count and replacements. Tab from
  Find reaches the replacement. Enter there or **Replace** changes one
  match. Ctrl+Enter in either field or **All** replaces every match.
  An empty replacement deletes matches. Each action is one undo step.
  Replace All builds the changed span once, without searching inserted
  text. If it would exceed 10 MiB, the whole action is refused.
- Ctrl+G opens Go to line. Enter a line number starting at 1 and press
  Enter or click **Go**. The last empty line after a line break counts.
- The status bar shows LF, CRLF or Mixed for the opened file. New files
  use LF. A CRLF pair moves and deletes as one line break. Enter and
  pasted line breaks use CRLF in a CRLF file. Mixed files retain existing
  line endings and use LF for new ones. Both bytes of CRLF count toward
  the size limit. The editor indexes line counts by KiB and shapes a
  window of very long lines to keep distant matches visible.
- load: a regular file through exactly 10 MiB. Only an extra byte exceeds
  the limit. A missing new path starts a document. If the current file
  disappears, Reload reports an error. Any failed open keeps the document,
  its save path, selection and history. Even an empty untitled document
  stays editable by mouse and keyboard. One 4 MiB queue orders document
  keys, selection, input method edits, clipboard commands, Save and Close
  during loading, writing and ordinary use. Each Save seals a typing run.
  Paste asks only after earlier commands and blocks later operations until
  the reply or failure. Copy and Cut in the path field are refused while
  document input waits, so an earlier paste cannot get their text.
  Display loss fails pending pastes. Refused input,
  including buffer overflow, prevents automatic close and suppresses the
  saved message. Esc acknowledges the error and cancels a waiting close.
  One input method replacement either applies both the deletion and the
  insertion or leaves the text intact.
  If the open fails, typed or pasted text remains available to copy or save under another name. Edits to the path field survive
  completion without changing the document's save path.
  With unsaved changes, repeat Open
  or Reload for the same path to discard them. Editing cancels confirmation
  and prevents a pending load from replacing the changed document.
- The shared writer in `lib/gui/fileio.c` creates a short exclusive
  temporary in the destination directory. It writes, syncs and closes
  the file before publication and syncs the directory afterwards.
  New documents use 0644 subject to umask. Create-only writes and
  replacement of a missing file use `linkat` with zero flags, then
  remove the temporary. An occupied name always wins. The temporary is
  published and removed only while its name still is the file made there.
  Replacement requires a writable regular file without set-ID bits.
  The temporary starts at 0600. The writer restores and verifies owner,
  group and mode and fails before publication if it cannot keep them.
  Cooperating writers lock the directory across the final device, inode,
  owner, group and mode check and `renameat`. A mismatch means a conflict.
  **Checking then renaming cannot guarantee protection against foreign
  programs.** They can change the name between calls. The editor also
  checks size and modification time before publishing. Without a write
  notification, in-place edits that preserve both can go undetected.
  The editor keeps the displayed path and resolves its target at open.
  Relative links start in the containing directory. Traversal is bounded
  by `realpath`. Loops, dangling links and links to unwritable or
  non-regular targets fail to open. A save rechecks the original path,
  the pinned parent, leaf and opened identity before publishing in the
  target directory. It leaves the links intact and reports a conflict
  on redirection. A file created by someone else after opening a new
  document also causes a conflict. Reload to accept a changed destination.
  For a document with multiple hard links, the editor locks the directory
  and inode, then syncs a private `.okedit-backup-INODE` and its directory
  before writing the shared inode. The file and its directory must belong
  to the caller and disallow group and other writes. Failure before that
  write leaves the text untouched. A write or sync failure triggers rollback.
  If recovery cannot be confirmed, keep the backup and use Save As.
  Readers can observe intermediate writes. Noncooperating writers are
  outside these locks.
  Settings and learned words refuse final symbolic links.
  A failed Save to the current path invalidates the clean undo position
  until a successful save or open. Publication may already have succeeded.
  Only the current, fully synced version gets a saved message.
  A write of zero bytes with data outstanding fails with `EIO` and
  leaves the destination intact.
  An interrupted save may leave a temporary file. Later writers skip
  occupied names and fail after 128 attempts. Save takes a snapshot
  at each Ctrl+S. While a request runs, only the newest waiting snapshot
  is kept. It runs even if the preceding request fails. Saving the
  current document during Open cancels the switch to the other file.
  Without memory for a snapshot, Save writes the document directly
  in the foreground. If another operation must finish first, later edits
  remain queued until the direct save finishes.
  Later edits remain modified. A close during a save waits for success
  and keeps the window open if the document has changed.

Explicit line-ending conversion and autosave recovery remain unimplemented.

## wlime (apps/gui/ime)

The following describes the Wayland program. The optional
[native pinyin engine](NATIVE_IME.md) shares its dictionary and ranker.
The native engine owns the candidate window. The kernel routes keys and
recovers undecided input when the engine stalls or exits.

`wlime [--dict PATH] [--font-dir DIR] [--learned PATH|-] [--trace]`: the
pinyin input method, one per session, started by `wldesktop`
(docs/plans/DESKTOP_CONTRACT.md, "Input method"; the compositor's side is in
docs/COMPOSITOR.md). It is a client with the input-method and virtual-keyboard
protocols: its keyboard grab brings every key of the focused text field, the
keys it does not use go back.

| Keys | |
| --- | --- |
| Shift alone, Ctrl+Space, a click on the panel's label | Chinese and English; what was typed stays as letters |
| a to z, `'` | pinyin; `v` is ü; an apostrophe forces a cut (`xi'an`) |
| Space, 1 to 7, a click | choose a candidate; the rest of the letters goes on |
| Up, Down; Page Up, Page Down, Left, Right, `-`, `=`, the wheel, the arrows in the window | highlight; pages |
| Backspace; Escape; Enter | erase a letter (and open the choice before it); drop all; commit the letters |
| punctuation | the first candidate, then ，。？！：；（）《》【】、“”‘’……——￥～·; `.` and `:` after a digit stay |

- `engine.c`, `dict.c`, `learn.c` and `panel.c` are pure. The letters are cut
  into syllables in every way the 406 syllables allow; an initial alone
  stands for its syllables (`zhg`: 中国), and so does an unfinished last one.
  Candidates are the words from the start of the letters, the longest first,
  then by frequency. The best sentence comes first. At each cut the decoder
  retains up to six paths with distinct final word classes. It considers
  up to eight homophones per dictionary reading in the sentence search.
  Costs combine word frequency and a smoothed part-of-speech bigram. The
  transition adjustment discounts the marginal probability of the new class.
  Learned words and untagged phrases use the unigram. Costs are integers with
  total orders and the search has a step budget, so every profile offers the
  same list. The ranking does not use the surrounding text.
- Pointer choices wait for presentation of the current candidate page.
  Editing or paging invalidates the old hit targets immediately. If resizing
  the pool fails, the input method hides the old picture and retries after
  one second while composition continues.
- Learning: a chosen word, and a sentence of up to eight characters as a
  word of its own, gets cheaper with each use; at most 4096 entries, the
  least recently used go first. `$HOME/.config/okgui/pinyin-learned` (mode
  0600) is text with a CRC-32, replaced durably two seconds after a change
  and at the end. Replacement resets even an older shared file to 0600.
  One input method owns the file through `pinyin-learned.lock`; another
  keeps its words in memory. A file that someone else replaced or changed
  is not overwritten: this input method then stops saving and logs
  `error=conflict`.
  Failed writes log an error and retry after two seconds even when idle,
  and again at exit. A retry repeats outstanding directory syncs. Only success reports `OK_IME saved`.
  A damaged or oversized file is renamed to `pinyin-learned.bad`, or
  `.bad1` to `.bad9` if that name is taken. None is replaced.
- Fields for digits, numbers, telephones, addresses, dates and times get
  their keys unchanged. Hidden or sensitive hints, PIN and password purposes
  also bypass the engine. Traditional characters are outside the dictionary.
  See the [user guide](USER_GUIDE.md#language-and-chinese-input) for the
  spelling, width, punctuation and learning options.
- The dictionary `/usr/share/okgui/pinyin.dat` (935453 bytes, 96716 records,
  little-endian, checksummed, read in place) is compiled by
  `tools/desktop/pinyin_dict.py` from the readings of Unihan 16.0.0
  (Unicode-3.0) and the word frequencies and numeric POS tables of jieba 0.42.1
  (MIT), both pinned
  under `ports/`, with two lists written here: readings of common words with
  polyphonic characters, and everyday phrases.
- The input method names keys only with both `--trace` and the report
  marker. The learned file has its own policy.
- An engine that hangs keeps the keys of the focused field until it is
  killed. When it dies the field gets its keys back. The engine has no
  launcher entry, so the shell offers no Open again action for it.

## wlfiles (apps/gui/files)

`wlfiles [--size WxH] [--font-size PX] [--font-dir DIR] [--editor PATH] [--viewer PATH] [--music PATH] [--select NAME] [DIRECTORY]`,
with a 560 by 420 content area. Native windows and Wayland build the same
application. The [launcher guide](RUNNING_THE_DESKTOP.md#quick-guide) lists
the keyboard commands in both desktop languages.

The sidebar starts with Home, Trash and `/`. It adds existing Desktop,
Documents, Downloads, Pictures, Music and Videos folders under Home,
then `/mnt` and `/media` where available. The worker also reads
`/proc/mounts` for selected filesystem types.
Tab visits controls, the arrows move the cursor and Enter opens an item.
Type the beginning of a name to jump to it in either view.
Ctrl+1 selects the list, Ctrl+2 the icon grid. The grid requests visible
pictures on a separate worker. It caches up to 32 thumbnails of at most
48 by 48 pixels, including failed probes, and discards stale results when
the listing changes. Ctrl+S cycles between bytewise name order, largest
file first and reverse name order. Folders come first. Ctrl+H toggles dot
files. Ctrl+I reports the numeric owner, octal permissions and total file
bytes under the cursor, without following links.

Shift extends selection, Ctrl+click toggles items and Ctrl+A selects all.
Ctrl+arrows move the cursor independently and Space marks items.
Double-click opens. Drag to a folder, Up or a sidebar place to move.
Holding Ctrl at drop copies. Screenshot can put PNG data on the native
clipboard. The file selection for Ctrl+C, Ctrl+X and Ctrl+V stays in the
current window and carries source paths and file identities.

Ctrl+N focuses the name field. F2 renames, F7 makes a folder and F5 and
F6 copy and move. A single target may be a new path. End an existing
folder path with / to keep the name. A multiple selection takes a folder.
Choose Replace, Keep both or Skip when a name exists, optionally for all
remaining conflicts. Focus starts on Cancel. Tab, Shift+Tab and arrows
cycle through the answers. Enter and Space take the focused action.
The progress bar tracks the current phase. Esc
requests cancellation. Already completed items stay in place. Ctrl+Z
reverses up to 16 recent rename, move and Trash batches in the window.
Undo skips an item that changed or disappeared and goes on with the
rest. An item that fails for another reason, such as an occupied old
path, stays in the history behind the older batches and does not block
them. A cancelled undo comes next again. Ctrl+V after a stopped move
continues with the items that did not move. Replacing a
regular file discards its previous contents. Replacing a nonempty folder
moves the previous folder to Trash first.

Delete asks before moving the selection into a private mode 0700
`$HOME/.Trash-UID` directory. Each item gets a unique directory with
its original absolute path synced before the move. Trashing or purging
a tree checks ownership throughout, including for root. Ctrl+T opens
Trash. Enter restores to the recorded path without overwriting another
item. Empty asks for a second activation before removing the contents.
Missing parents and occupied names leave the item in Trash. Empty goes on
past an item that it cannot erase, then names the first one left and
counts the others. It opens folders that their owner closed, and it also
erases the remains of a copy into Trash that a crash cut off.

When Trash cannot take an item (a full or read-only disk, no room for the
copy from another file system), a second question names the item and
offers permanent deletion. Delete confirms. Esc, another command or
another selection withdraws the question. Files never deletes permanently
by itself, and Ctrl+Z cannot bring such an item back.

A symbolic link is an item of its own. Trash, deletion, move, copy and
archives take the link, never what it names. Enter follows it, to a
folder too. Files works on the real path of the open folder, also when a
part of that path, such as the home directory, is a link.

`operations.c` walks trees without following links and checks available
space before staging a copy. Regular files stream in 32 KiB pieces.
A copy keeps permission bits, access and modification times. A move across
file systems keeps the owner as well when root does it. Devices, pipes and
sockets move by rename only.
A tree may contain up to 65,536 entries on one file system. A move tries
rename first. On EXDEV it copies, syncs and publishes the destination,
syncs the parent, then checks both names and rechecks the source tree
before removing it. A late failure can leave both copies or part of the
source tree. The operation is not atomic across file systems. Cancellation
stops before publication or between items. The final removal of a
successfully copied source runs to completion.

Enter shows archive names and sizes. F8 writes a selection as ZIP
(DEFLATE, or Store with Shift+F8), tar or tar.gz according to the new
name. F9 extracts into a fresh folder, by default the archive name plus
`.out`. `lib/archive` reads classic single-disk ZIP and POSIX tar,
including gzip, extended path records, global headers and GNU long names.
Input, encoded output and expanded data are each bounded to 64 MiB, with
at most 4,096 members. ZIP64, encryption, hard links, special files,
duplicate or conflicting paths, absolute paths and parent traversal are
refused, and so is a symbolic link whose target is absolute or outside the
archive. Packing such a link is refused too. Colons and backslashes are
ordinary bytes of a name. Archives carry the permission bits. Extraction
gives group and others no write permission, and its owner always read and
write. It validates the archive before writing and opens each component
relative to the staging directory. On error, Files attempts to remove its own
unpublished staging files.

The follow-up listing runs separately from a mutation. A failed refresh
reports the error alongside the operation result. Failure to build any row
clears the entire listing. File commands use a snapshot and wait for the
refresh. Later edits to the name and path fields survive. Delete requires
fresh confirmation after refresh. Hosted checks in `tests/desktop`
exercise independent archive readers and writers, real directories with
injected storage failures, worker completion and window input.

Files watches the open directory for creation, removal, moves and size
changes. The first event starts a 300 ms delay. A burst or a queue overflow
requires just one new listing. Files waits for a presented frame, so
minimising the window or locking the session defers the scan until the
window is shown again. It watches again before reading. The selected
entry and the top visible entry follow their names independently, and
edits in the name and path fields survive. Moving or removing the directory
itself gives the usual missing-directory view at the original path.

Open checks content. Files previews archives, sends pictures to the viewer
and opens audio in Music using the signatures in `lib/media/probe.c`.
It accepts UTF-8 text up to 10 MiB with tabs, line endings and
form feeds but no other control characters. The default text and log
readers in Settings choose between Text Editor and Logs after this check.
Files applies the same checks to marked UTF-16 and GB18030 after
conversion. It reports unsupported content and oversized text. Text Editor and
Logs take document paths of up to 499 bytes. Picture Viewer accepts the
full 1,023 bytes. The native panel records folders but skips the virtual
Trash location.

## wlviewer (apps/gui/viewer)

`wlviewer [--size WxH] [--font-dir DIR] [PICTURE]`, 560x400: buttons for the
previous and next picture, fit, actual size, zoom and rotation, the picture,
and a status line with its size, the zoom and the name. Without an argument it
shows the first picture of the current directory. The launcher opens the
sample `/usr/share/desktop-apps/ridge.ppm`.
When the picture is replaced, the worker reads and decodes the new file.
A replacement during an animation waits for the current decode to finish.
Navigation transfers the watch to the new picture.

| Action | Keys | Mouse |
| --- | --- | --- |
| Previous, next picture of the folder, by name and round the ends | Page Up, Page Down | Prev, Next |
| Fit to window | F or 0 | Fit |
| Actual size | 1 | 1:1 |
| Zoom | + and - | the wheel, at the pointer; + and − |
| Rotate a quarter turn, in the view only | R | Rotate |
| Move | arrow keys | drag |
| Close | Escape or Ctrl+Q | the frame |

Formats, all recognized by content:

- PNG: every colour type and depth, interlaced, transparency, `eXIf`.
  Checksums must match.
- JPEG: baseline and progressive Huffman coding with 8-bit samples; grey,
  YCbCr, RGB, CMYK and YCCK; EXIF orientation. No arithmetic coding and no
  embedded colour profiles.
- GIF: 87a and 89a, interlaced, transparency, animation with its repeat count.
  Delays below 20 ms become 100 ms, as browsers do. A single frame is never
  repeated.
- BMP: 1 to 32 bits per pixel, bit fields. No run-length encoding.
- PGM and PPM: text and binary, up to 16 bits per sample.

Limits: 16 MiB per file, 64 Mi pixels (67,108,864, for example 8192x8192) and
16384 pixels per side. A larger picture is refused before any pixel memory is
allocated. A picture above 2 Mi pixels is reduced by 2, 4 or 8 while it is
decoded and marked *Preview* in the status line; 1:1 then enlarges the preview
to the original size. Colours are averaged, but GIF frames take one sample per
cell, so that frames that change only a part stay aligned. The reduced picture
takes at most 8 MiB and the sums another 16 MiB while decoding. A GIF may keep
a second and a third copy, for its frames and for "restore to previous". JPEG
is decoded one block row at a time in all of its at most 64 scans, so a
progressive picture needs no more memory than a baseline one.

The decoders are this project's own, in `lib/image`: five formats in about
1900 lines without a dependency, where libpng, zlib, a JPEG and a GIF library
would be four ports on ten profiles that all want whole pictures in memory or
a second reduction step. They read bytes only, so byte order and alignment do not
matter, and allocate only after the dimensions were checked.

Reading and decoding run on the worker. The window answers meanwhile; a second
Previous or Next waits for the running decode. Closing does not wait: the
worker only reads and ends with the process. A damaged file shows an error and
Next goes on from it.

`tests/desktop/image_tests.py` generates PNGs with its own filters and
interlacing, JPEGs from Java ImageIO, GIF, BMP and PNM files with their
expected pixels, truncates and mutates them (PNG also behind a corrected
checksum) and feeds them to `tests/desktop/image_tests.c`.
`tests/desktop/viewer_tests.c` drives the real `main.c` with its worker.

## wlmusic (apps/gui/music)

Run `wlmusic [--size WxH] [--font-dir DIR] [FILE | FOLDER]` or open a track
in Files. The default content area is 608 × 400. The path field accepts
a file or folder. Music scans up to 8,192 directory entries without
recursing, keeps up to 128 supported tracks and shows them in filename
order. Adding the first track starts playback.

| Action | Keys | Mouse |
| --- | --- | --- |
| Add a file or folder | Ctrl+O, the path, Enter | Add |
| Play or pause | Space or the media keys | Play or Pause |
| Previous or next track, wrapping at the ends | Page Up, Page Down, the media keys | Prev, Next |
| Seek | Left or Right by 5 s | click or drag the timeline |
| Choose, play, remove a track | Up, Down, Enter, Delete | click, double click, Remove |
| Move a track | | drag |
| Repeat the queue, shuffle what follows | R, S | Repeat, Shuffle |
| Volume of this program | - and = | − and + |
| Close | Ctrl+Q | the frame |

The focused window receives the media keys. The volume keys control
the mixer. Shuffle moves the current track to the front and shuffles the
rest once. The window reads `~/.config/okgui/music-queue` when started
without a path. It restores the queue paused, omits missing files and
saves changes at exit. Starting with a path leaves that file alone.

Only the native desktop runs audiod. A file worker reads folders, tags
and covers. A decoder thread fills a ring of up to 100 packets, each
holding up to 20 ms. A second thread sends samples through libokaudio
once 25 packets are ready or the queue ends. Consecutive tracks use
one stream. Pausing closes it and retains up to four packets to
compensate for discarded audio. The exact device position can differ.
The window watches a nonblocking pipe for playback updates. It can
still handle input while a write or drain waits on the mixer.

### Formats (lib/media)

The decoders identify files by content and use integer arithmetic.

| Format | Supported | Not supported |
| --- | --- | --- |
| WAV | PCM of 8 to 64 bits, float of 32 and 64 bits, extensible headers, streams without a true length | compressed WAV |
| FLAC (RFC 9639) | 4 to 32 bits, all predictors and channel modes, CRC of every frame | Ogg FLAC |
| MP3 | MPEG 1, 2 and 2.5 layer III, variable rate, joint and intensity stereo, encoder delay and padding from the Info header | layers I and II, free format |
| Ogg Vorbis I | mono and stereo, both floors and all residues, blocks to 8192, first and last granule | more channels, chained streams after the first |

WAV and FLAC accept up to eight channels and play the first two.
Music reads WAV LIST/INFO, Vorbis comments, ID3v1 and ID3v2.2–2.4.
It filters control characters and directional overrides, bounds the
UTF-8 text and falls back to the filename. Only import attempts cover
decoding through `lib/image`. The playback worker skips the artwork.

Files are limited to 64 GiB and sample rates to 384 kHz. The reader uses
a 32 KiB window. Metadata has a 4 MiB budget per tag format. Vorbis
limits packets to 4 MiB and codebooks to 262,144 nodes and 524,288 values.
Recoverable frame damage can insert silence. Seeking uses byte offsets
for PCM, a sparse frame index and reservoir reconstruction for MP3, and
bisection for FLAC and Vorbis. The timeline requires a known duration.
`media_play` passes 48 kHz samples through and converts other rates
with a windowed sinc filter.

`tests/desktop/media_tests.py` checks samples, seeking, tags, damage
and conversion using generated streams and short encoded test tones.
Some Ogg mutations recompute the page checksum to exercise packet
parsing. `tests/desktop/music_tests.c` covers controls, queue state,
edits during playback and a mixer that can stall or refuse a stream.
The [guest check](qualification/DESKTOP_AUDIO.md#music-from-files)
opens a file and compares the QEMU capture.

## wlshot (apps/gui/screenshot)

Screenshot (截图) runs as the signed-in user. Both builds have the chooser,
names and launcher entry. Capture is native only. The Wayland compositor has
a separate session and launch protocol with no private frame handoff.
A standalone invocation can display the chooser but cannot obtain pixels.

Choose the screen, the active window or a rectangle and either Now or In 3
seconds. Tab moves between controls, arrows change the selection and Enter
captures. The chooser minimises before the timer starts. The active window
is the focused toplevel at capture time. Its visible bounds include its
frame, clipped to the screen. If there is none the request fails.

For a rectangle, drag on the frozen preview or move the selection with
arrows. Shift changes the size and Ctrl steps ten pixels. Enter saves. A
cancelled drag restores the old rectangle. Escape, Ctrl+Q or Close asks
before discarding an unsaved picture. A failed save offers Retry. A close
during a write waits for the worker, with Escape to stay and Ctrl+Shift+Q
to force exit.

The user process encodes RGB8 with the Sub filter and fixed Huffman DEFLATE
in `lib/image/png_encode.c`. It creates `~/Pictures` privately if absent and uses
`gui_private_create_at` to publish a synced mode 0600 file. Local time gives
`YYYY-MM-DD_HH-MM-SS.png`, with `-1`, `-2` and so on before the extension on
collision. The eight-second notice offers **Show in Files**, which opens
Pictures with that name selected. Native clipboard SET accepts `image/png`
up to 1 MiB and requires the newest press on the same connection. The
program tries the chooser or Save press. If the shell received the key or
the press expired, **Copy PNG** supplies a fresh press for a fitting image.

See [capture authority](WINDOW_COMPOSITOR.md#screenshots) for the limits
on Print. Hosted reference replay uses the chooser only. Frame reports
contain neither captured pixels nor a digest of the preview.

## wllogs (apps/gui/logs)

`wllogs [--size WxH] [--font-size PX] [--font-dir DIR] [--interval MS] [--source N] [FILE...]`,
600x420: sources at the left (Kernel log, System log, Previous log, then the
regular files named), the newest 400 lines of the source on the right (its last
8 KiB), and the follow toggle. The kernel log is the first readable of
`/dev/kmsg`, `/proc/kmsg` and `/tmp/kernel.log`; this kernel has none on the
ext4 root (it writes `/tmp/kernel.log` into the RAM tree the root covers and
offers no `syslog(2)` or `/dev/kmsg`), so the viewer says so. Reads open
nonblocking and check the open descriptor. Only the two kernel log paths
admit streams. An idle FIFO or terminal cannot hold up a document load,
a copy or the log viewer. The system log
is logd's `/var/log/system.log`: OKLR1 records (apps/logging/protocol.c) are
decoded to sequence, time, PID and payload. On the current and previous
system log, Ctrl+U asks for the administrator password to read one
[snapshot](ADMIN.md). Follow pauses. Each new privileged read needs
another password. Replay omits password input and private frame digests.

Ctrl+F or **Find** opens Find and Filter together. Ctrl+L focuses Filter.
Filter keeps only displayed lines containing its text. Find searches
within those lines, including the decoded fields of system records.
**Aa** applies to both. An empty filter shows all lines. Closing the bar
restores the full tail. The next open remembers the field contents.
Updates and source changes reapply the filter and refresh the match count.

Follow mode (on by default, Ctrl+Shift+F or the Follow button) checks the source's size every interval (okgui's window timer) and
rereads it when it changed, keeping the newest line in view. A source without
a readable file shows an error in the status bar and logs it once. Follow
mode sleeps between retries for one interval, two, four and so on up to
sixteen, even if a failed read left the file size unchanged.
Ctrl+R or choosing the source requests a fresh read. If a read is in
progress its result is discarded and the latest request runs next.
Kernel streams return available bytes without waiting for EOF. Follow
checks them every interval even when their reported size stays zero.
Turning off Follow stops
the timer until Follow is enabled again.

## wltasks (apps/gui/taskmgr)

`wltasks [--size WxH] [--font-size PX] [--font-dir DIR] [--interval MS] [--proc DIR]`,
600x452: the processes with name, PID, user, state, CPU and memory, a search
field, task controls, four history plots and totals in the status bar.
The foreground sampling interval starts at two seconds (`stat`, `meminfo`, `uptime` and each `PID/stat`; the kernel's
docs/modules/procfs.md): shares are of all CPUs since the previous sample, so
the first shows none, and memory is the resident size (what is shared with
another process counts in both).

- Search (Ctrl+F) matches name and user in any case, and the beginning of a
  PID. Down or Enter goes from there to the first process found. A paste into Search stops at the last complete cluster within 4 KiB,
  including in the replay report. A click on a column's title or Ctrl+1 to Ctrl+6 sorts; again turns
  the order round. Up, Down, Page and Home/End select. With focus on
  the list, type the first letters of a process name to select it.
- Ctrl+G cycles through online processors. Each has its own 48-sample
  history. Memory shows used space. Network and disk show combined traffic
  in bytes per second. An absent or reset counter leaves a gap. The sampler
  reads net/dev and diskstats when available, with [Virtio counters](DRIVER_MODULES.md#traffic-counters)
  as the fallback for the live system.
- Ctrl+T toggles tree order. Search still finds children of filtered parents.
  The selection shows the parent PID, threads, open descriptor count and start
  time since boot. Only the selected PID incurs directory and I/O reads on
  the next sample. Per-process disk bytes require the read_bytes and
  write_bytes fields in `/proc/PID/io`. Without them the figures are unavailable.
- Ctrl+P asks to stop or continue the selected process. The safe answer
  has focus. Root processes have an additional warning.
- Ctrl+S switches to [services](native-init.md). Choose a service with the
  arrows and Tab to Start or Stop. Confirm the named operation, giving the
  administrator password when asked. Esc backs out. The service list polls
  only while visible and freezes during confirmation. The
  [administrator service](ADMIN.md#desktop-controls) refuses to stop
  services needed to recover the desktop and Task Manager explains why.
  If confirmation is lost, check the refreshed service state before retrying.
- Ending asks first: Delete or End task, then "End task" in the question.
  The question's focus is on Cancel, so Enter alone, or a held key, ends
  nothing. The task gets SIGTERM. One that is still there after three
  seconds is offered "Force end" (SIGKILL), which Shift+Delete asks for at
  once. Neither action raises a [program fault notice](DESKTOP_SHELL.md#program-faults).
- PID 1, an ended process, the kernel's own records and a process this user may not signal
  (`kill(pid, 0)`) are refused with the reason; the kernel's own check
  decides in the end. A changed start time cancels a pending operation.
  The client rechecks immediately before signalling. PID lookup and signal
  delivery remain separate system calls.

The window speaks the configured language, English or Chinese.

Each sample budgets 125 ms of delay per millisecond spent sampling or
charged to the process between samples, whichever is greater. Loss of
focus multiplies the delay by four. This targets 0.8% of one CPU. Guest
CPU accounting is needed to check the actual share.
The sampler stops once the needed records are complete, avoiding a second
procfs generation just to read EOF. Partial lines still require another read.
A PID stat record needs a newline after a parseable suffix through RSS,
since names can contain both closing parentheses and newlines.
It passes typed rows directly to the core. The signal check and the PID and
start-time check still run. On a stable list only the graphs, changed visible rows,
details and totals need painting. List size or control changes can redraw
the window. An unchanged event still waits for the latest event that
requested a redraw, even when the window has no free buffer.

Replay alone serializes the totals and rows (tasks.h). Markers include
`OK_TASKS ev=N sample=HEX`, `io=kill pid= signal= result=` and
`frame=... tasks= shown= selected= step= focus= digest=`.
Above 16 rows, numbered
`part=N index=I bytes=B data=HEX` records precede one `ev=N sample-parts=K`
event. Replay rejects missing, truncated or out-of-order parts. The task
manager applies the typed snapshot before formatting any trace output.
With `--proc` the hosted test reads a directory listing only its own processes.

## Display names

Window titles come from the registry (`gui_display_name`) and the chrome
draws them. Plain names are the default (decision 0009): a fresh install,
with no settings file, shows "Terminal", "Settings", "Logs". The Settings
window (`wlsettings`) offers Fun / Plain (整活名 / 正常名, Plain by default)
and the language on segmented toggles, saving each change at once;
`desktop-settings names plain|fun` and `desktop-settings locale zh|en|auto` do the same from
the command line. Both replace the user's settings file durably
(`gui_settings_set`, one key per action, for root the system's `/etc/okgui/settings.conf`, for
others `$HOME/.config/okgui/settings.conf`, docs/DESKTOP_SHELL.md); applications read it at start (docs/NAMING.md).
Every window's own text follows the language too (`gui_text(en, zh)`): a
window keeps the one it opened with, and its `ready` marker says which
(`language=0|1`), for the replay. The terminal reports the language of its search and close controls with the frame. Text from the system (file names, log records) is never translated.
Platform names (纯血, 混血层, 葫芦UI …) are the same in both modes, and
the desktop (decision 0010) and Disks keep their plain names in both modes.

## wlsettings (apps/gui/settings)

The native **Desktop keys** page lists accessibility switches, the virtual
desktop count and the active bindings from `lib/gui/shortcuts.h`.
Select a row and press Enter. To change a binding press the new chord
or Escape to cancel. A duplicate or unsupported key leaves the old value
in place and displays a sentence. Ctrl+Alt+N and F8 are reserved for
notifications and Shift+F10 for the launcher menu. Reset shortcuts
restores all defaults.
The `shortcuts` setting contains one four-digit hexadecimal value per
row, with the modifier mask above an eight-bit physical key code.
Capture and dispatch reject larger codes. An invalid or duplicate table
falls back to the defaults as a unit.

The page refreshes its rows on focus without changing the selection.
Each accessibility toggle, desktop-count step or shortcut edit reads
the latest value under the settings lock. Shortcut conflicts are checked
against that table, so editing one row preserves other windows' changes.

The `desktops` setting defaults to two. `access` combines reduced motion
(1), larger text (2) and high contrast (4). Reduced motion pauses automatic
picture animation, keeps pressed buttons stationary and omits transient
placement overlays. The native
panel reloads its fonts and okgui programs take the larger font size
(two additional pixels) on reopening. They refresh the high-contrast
palette and bindings when focused. Pixel content such as photographs
keeps its own colours. Applications outside okgui control their own
fonts and colours. See [native controls](DESKTOP_SHELL.md#native-desktop-controls).

`wlsettings [--size WxH] [--font-size PX] [--font-dir DIR]`, 440x420: the
display names, the language and the wallpaper as segmented toggles (Left/Right
or a click chooses and saves; the desktop follows at once), a primary Done button, the save result in the status
bar. A failure before replacement restores the previous selection and
title. If directory sync fails after replacement, the window keeps the
visible choice and warns that sync failed. The save marker uses a positive
errno before replacement and its negative after replacement for replay.
The title changes to "Settings" for plain names or "Upsettings" for fun
names in English. The window updates its chrome and xdg toplevel title.
The core (`prefs.c`) is pure. The replay markers include
`OK_PREFS ready ... style=N title=HEX titles=FUNHEX,PLAINHEX` (the reference
renderer takes both titles from it), `io=save`, `retitle=HEX`, `ev=`,
`frame=... names= locale= wallpaper= focus= digest=`.

**System** opens Network, Date and time, Keyboard, Mouse, Storage, About
and Defaults. Use arrows and Enter to open a page, Tab between controls
and Esc to go back. Apply sends one request. Network and clock controls use
[admind](ADMIN.md#desktop-controls). The connection summary comes from netd
and the active resolver configuration. The summary can show an IPv6 DNS
server. The temporary override accepts IPv4 or a blank for automatic DNS.
Saving the Network settings ends it.
Reopen to see the outcome of DHCP or
clock synchronisation. A fixed address can interrupt a DHCP attempt.
Date and time refreshes while open. Search the city list in English or
Chinese. Down moves from the search field to the results. Alternatively
enter a fixed number of minutes east of UTC. Apply saves the
[system zone](time-service.md#system-time-zone) across restarts.
An interrupted sync is shown if timed restarts during a check. Check
the current state after an unconfirmed request before applying again.

[Seat preferences](SEAT_SESSION.md#seat-preferences) select QWERTY or
QWERTZ (swap Y and Z, retaining US or UK punctuation from setup), repeat off, normal or fast, and wheel direction
and steps. Files opens text and .log files independently in Text Editor or
Logs. Pictures continue to use Viewer. Storage shows filesystem capacity,
the boot disks with the system disk marked, and logical file sizes by kind
under Home. If the boot inventory is absent, Storage uses devd. A scan
stops at 1,024 entries or five subdirectory levels, skips links and marks
partial results. About reads the release, hardware inventory and installed
licence directory.

**Network** on the Settings home page saves policy across restarts.
It has Status, IPv4, IPv6 and Save tabs. Status refreshes once a
second and lists the addresses, routers and name servers published by netd.
Edit the address with its prefix, the router and a DNS server on each family
tab. The IPv6 tab also controls automatic configuration and temporary
addresses. Save authenticates through admind. Network and Password pages
suppress key reports and frame digests. See [network settings](qualification/astra-net6os.md)
for live IPv6 changes, duplicate address checks and older kernel support.

**Sound** shows the native mixer's output format and active programs.
Select Master or a program and use the five-point buttons or mute.
When the selected program exits, the selection clears. Choose another
row before adjusting the level or mute again.
Mute preserves the level. Test sound respects master volume and mute
even when notices are disabled. The controls refresh every half second
and are disabled when playback is unavailable. The [mixer](qualification/DESKTOP_AUDIO.md)
saves sound preferences separately for each user.

**Password** opens three masked fields for the current password and the
new password twice. Enter advances or submits. Escape goes back. Leaving
the page, losing focus or submitting clears the fields. The window waits
for [admind](ADMIN.md) through the event loop. Password keys are omitted
from reports and the page reports `password-frame` without a digest.
Terminal reports key delivery without key codes or modifiers.

**Display** lists the sizes advertised by the compositor, with the current
size and the host suggestion marked. Select with the pointer or arrow keys
and press Enter or **Try size**. The status bar reports a refused size or a
failed save. **Keep** becomes available only when the frame containing
the current trial's question has been presented. It saves the choice for the machine. **Revert**, Escape,
closing Settings or leaving the trial unanswered for 15 seconds restores
the previous size. The countdown and the result come from the lease
holder through `ok_display_v1` on Wayland or the [native display
socket](WINDOW_COMPOSITOR.md#settings) with `OK_DESKTOP`.
The page stays visible with disabled controls on an older compositor.
If a layer cannot allocate buffers before its first frame, the shell exits
with an error so the session service can restart the greeter or return to
login. After a frame has been shown, the layer retries once a second.
A new configure replaces the pending size immediately, including on rollback.

## Notes for the compositor

- The runtime directory belongs under `/run` (the RAM namespace, like
  Linux's `$XDG_RUNTIME_DIR` on tmpfs), so the compositor's default is
  `/run/wayland`. The desktop gate passes `--runtime-dir /tmp/wayland-ext4`
  for the file manager's session to exercise sockets on ext4.
- Window titles carry display names with spaces and UTF-8 (for example
  "Text Editor", "文本编辑器"); the compositor's `toplevel=mapped title=...`
  marker prints them in trace mode with reports enabled, so its readers
  match up to ` app_id=`.

## Markers and the reference renderer

Guest application reports are off by default, including file paths, keys,
composition, clipboard bytes, terminal output and frame digests. To enable
them on a disposable disk, as guest root create an empty regular file
`/etc/gui-reports` before starting the session. Use owner root and mode
0644 in the root-controlled `/etc`. Each program caches its decision at
first use. Links, non-root ownership, group or world write permission and
nonempty files fail the check. An environment variable cannot enable it.

The guest harnesses install this marker with debugfs on their private copy
before boot. The RAM compositor fixture carries its own marker and the
hosted test clients use `OKGUI_TRACE=1` for reference replay. In the guest,
even the input method's `--trace` requires the marker. Ordinary failures can
still log an operation and an error without paths, program IDs or payloads.
Treat test transcripts as private user data. Hex encoding preserves the original content.

Editor, Files and Logs report `async` after `ready`. A numbered `refresh`
in Editor or Files replays a filesystem notification. Files reports an
initial selection with `reveal`, the resolved folder and sidebar with
`cwd` and `place`, and lost focus with `blur`. Batch results, properties
and archive member names and sizes precede completion. The reference
renderer can show the preview without reading the archive. Picture Viewer reports
one `tick` per picture or frame it installed, and the harness supplies the bytes. A worker result
takes effect at the numbered `complete` event following its file records.
Replay can therefore draw a pending operation and apply intervening input
in order. Older reports apply file results synchronously.

With reports enabled the clients describe what determines their pixels: wlterm every chunk read
from the PTY (`OK_TERM pty offset=O hex=...`), wledit every input event and
file result (`OK_EDIT ev=...`, `OK_EDIT io=...`; a paste with its bytes up to
8 KiB, pointer motion only while it selects), and both every presented
frame with its digest, the input it shows and the keyboard focus its title
bar shows (`focus=F`), wlterm also the selection (`select=LINE,COL-LINE,COL`); the ready lines carry the display name
(`title=HEX`) the chrome draws. `tests/desktop/reference.c`
(host only) replays a session through the same toolkit and application cores
and recomputes every digest; it also writes the last frame as a PPM. The
guest gate and the hosted session test compare: client digest = reference
digest for every frame, the compositor's digest of each window it drew
is a client digest, and the window in the QMP screendump (or the hosted
compositor's frame dump) equals the reference's frame pixel for pixel.
An event can leave the current picture unchanged. The widget clients
report `unchanged=N drawn=M` when event N needs no redraw. A checkpoint
still waits for the frame through M. Releases and modifiers stay in the
replay stream. Terminal selection releases finish the selection without a
frame and PTY output only sends a title when it changes.
While Find is open, `OK_TERM find=` precedes each frame with the bar's
language, focus, pressed button, case setting, entry selection and scroll,
match index, composition and query. Replay searches the reported PTY
stream and checks the selected cells before comparing the pixels.
wlterm also reports the rows that changed in each frame (UTF-8 and the
columns of wide cells), which the gates read for the screen contents.
`scripts/desktop_session.py` holds the parsing shared by both harnesses.
The replay uses the reported copy result to decide whether a cut changed
the text. A `cancel` event ends a pointer grab. In the editor, `blur` records
a menu dismissal on focus loss and `close` records a window close request.

## Native programs

[Native windows](plans/NATIVE_WINDOWS.md), step 4. Select the backend at
build time for `wlterm`, `wlfiles`, `wledit`, `wlsettings`, `wltasks`, `wllogs`,
`wlshot`, `wlcalc`, `wlclock`, `wlabout`, `wlviewer`, `wlmusic`, `wlpkg`,
`wldisks`, `diskctl`, `disk-worker`, `wldesktop`, `wlgreeter`, `desktop-settings`, `admin`, `passwd` and the setup-only
`wlinstall`. Wayland adds `wlime` for 23 programs. Native adds `pinyin`,
`audiod`, `audioctl` and `wavplay` for 26. They use the Linux personality
and musl on the same ten profiles. The image uses this build by default;
`desktop-build` itself wants `--backend=native`, and builds the Wayland one without it.

```sh
xmake desktop-build --backend=native --kernel-sdk=SDK --arch=A --mode=debug \
    --musl-build=MUSL --toolchain=TC --archives=ARCHIVES --fonts=FONTS \
    --fonts-manifest-sha256=$(sha256sum FONTS/manifest.json | cut -d' ' -f1) --out=NATIVE
xmake desktop-host-test --backend=native --kernel-sdk=SDK --archives=ARCHIVES \
    --fonts=FONTS --output=OUT
```

The same two options work with `tools/build_desktop.py build` and `host`.
Use the usual `--ppc-clang` on ppc and the soft-fp build and pin on mips64.
Both builds validate the exported SDK and require a hashed
`include/ok/uapi/window.h` and `include/ok/uapi/input.h`. The target checks the requested architecture,
mode and compiler. The hosted model can use any validated profile. The
manifest records the SDK and header digests. With the existing font subsets,
supply the FreeType, HarfBuzz, Unihan and jieba archives. Both desktops
stage the same pinyin dictionary and licences. The native build needs
no Wayland scanner or protocol generation. The [Wayland bridge](../apps/wayland-bridge/README.md)
remains a separate optional package.

The target stages the programs in `stage/bin` and fonts, licences, launchers,
samples and the names registry in `stage/share`. The desktop build lists
the launcher files explicitly. Rootfs staging checks each launcher against
its recorded source digest before installing the programs. Keep this build separate from the
Wayland image's `--desktop_build`. A native image takes it as `--desktop_build`
with `--desktop_backend=native` and the [window compositor](WINDOW_COMPOSITOR.md)
as `--compositor_build`; [sessiond](SEAT_SESSION.md#native-windows) then starts
each program as the desktop's user with `OK_DESKTOP` set to its nonzero decimal number. Each
toplevel opens a nonblocking, close-on-exec connection to `/dev/windows`.
Its popups use that connection and its poll loop.

- The compositor draws the frame. The service handles title dragging and
  button hits. The native application build sets `OK_GUI_SERVER_FRAME` so content starts at
  y = 0 and the client skips its own title drawing and hit tests. Editor,
  Files and Logs send the display name with the current filename, directory
  or source when the title changes. Use task activation to restore minimized windows.
  The backend fits drawable sizes to GET_BUDGET and reduces them
  again if a permanent allocation limit changes. The draw callback gets the
  resulting dimensions and mapped XRGB8888 stride.
  Fixed layouts set minimum dimensions even when they draw their own
  controls, as Installer does. Terminal accepts size changes
  on both backends and reflows the primary grid.
  The terminal uses the text cursor and widgets select text, hand or arrow
  over their fields, buttons and other content.
- A redraw needs both a completed frame and a writable buffer. The
  [probe and applications](WINDOW_COMPOSITOR.md#native-client) share the same
  damage, buffer age and retry code. Only `BUFFER_RELEASED` permits reuse or
  retirement. A resize invalidates all three ages. Each present answers the
  last configure read. A draw can request the next redraw. On `ENOSPC` or
  `ENOMEM` during creation, mapping or present, keep the displayed picture
  and retry after 25 ms, doubling the delay. After six failures wait
  for damage, configure or release. The initial allocation uses the
  current pair allowance across the PID. A replacement uses the remaining
  single-picture allowance. A new size resets the delay.
  A failed mapping releases its buffer. If a suitable buffer comes back
  during the delay, the next attempt can reuse it even at quota.
  Configure and release retire idle obsolete sizes even when minimized.
  Allocation pressure also trims spare pictures across the connection.
  Input, watched descriptors and timers keep running while drawing waits.
- The editor's File menu uses a parent-relative popup. Its keys still go
  to the editor. The toolkit grabs with the opening press and
  waits for fitted geometry before allocating the first picture. Only
  the matching nonzero token completes a move. Unsolicited refits still
  update size and position. Popup configures carry position
  separately from toplevel state. A stale present waits for the newer
  size. Earlier queued keys keep their target through dismissal. The
  parent consumes the matching outside press wherever it lands.
  Menu rows ignore keys and clicks until the popup or inline picture
  is accepted (committed on Wayland). Escape can still cancel.
  An expired opening press cancels the menu without ending the connection.
  Refusal of a popup slot or first buffer for lack of space selects the
  inline menu. Shell popups and their limits are described
  in [Desktop shell](DESKTOP_SHELL.md#native-windows).
- The selected keymap and repeat code handle direct text entry. A late
  release cannot stop a newer repeat or click with a different press
  serial on the same desktop. Focus loss and
  `SYNC_LOST` stop repeat, cancel grabs and pending pastes and invalidate
  the press serial. Leaving the window cancels the pointer press. A matching
  release inside supplies the last drag position even after coalesced
  motion. An outside release cancels even if the leave has not arrived.
  The manager alone receives `LOCKED`. The service requires a fresh press
  for copy and checks focus for paste. Paste completes before later key, button
  or wheel input. Ordered Close follows earlier input and completes any pending paste first. A failed cut retains its selection. The limit is 1 MiB.
  An ended desktop, hangup or lost toplevel ends dispatch with an error.
  A compositor restart alone leaves the connection open.
- [Native text input](NATIVE_IME.md) handles the editor, Files and ordinary
  widget entries. The kernel authenticates each socket peer before text
  exchange. Passwords, the greeter desktop and PTYs stay direct.
  A rejected conversion keeps the selection and spelling. Neither a
  rejected choice nor a cancelled proposal teaches the engine a word.
  sessiond starts a replacement only after reaping the old engine.
  An inherited file lock covers any surviving learning snapshot.

Run `python3 tests/tools/test_screenshot.py` with `OK_TEST_KERNEL_SDK` set
to the validated debug SDK. The sanitizer models exercise the private
stream, shortcut and rectangle handling, and collision-safe publication.
Python checks PNG chunk CRCs, inflates the data, reverses the Sub filter
and compares every RGB sample.

The native hosted test runs the program and shell units, client tests
and `tests/desktop/native_tests.c`. The scripted service checks request
records, delayed releases, refused presents, resize, focus, clipboard and
lost connections. `tests/desktop/repaint_native.c` runs the desktop programs
from main through their actual native backend on a model of the node.
It compares both each shared picture and the screen updated by the
submitted damage with a complete draw. The models exercise neither kernel
code nor scanout. Use `--sanitize` for ASan and UBSan.

## Build and tests

This example builds the Wayland clients and matches them to a Wayland
image. For the default desktop, follow [the native build](RUNNING_THE_DESKTOP.md#build).

```sh
python3 tools/ports.py fetch --name freetype --dir ARCHIVES   # also harfbuzz, noto-sans, noto-sans-mono-cjk,
                                                             # wayland, wayland-protocols, pixman, busybox,
                                                             # unihan, jieba, vim, ncurses, libxkbcommon, xkeyboard-config
xmake port-build --name=vim --arch=A --mode=debug --archives=ARCHIVES --musl-build=MUSL --toolchain=TC --out=VIM
xmake desktop-fonts --archives=ARCHIVES --out=FONTS
xmake desktop-build --backend=wayland --arch=A --mode=debug --musl-build=MUSL --toolchain=TC [--ppc-clang=...] \
    [--softfp-build=SOFTFP --softfp-manifest-sha256=HEX] --scanner=SCANNER --archives=ARCHIVES \
    --fonts=FONTS --fonts-manifest-sha256=$(sha256sum FONTS/manifest.json | cut -d' ' -f1) --out=DESKTOP
xmake f -c -y -m debug -a A --systoolchain_dir=STC --kernel_sdk=SDK \
    --vim_build=VIM --vim_manifest_sha256=HEX \
    --userland_build=BUSYBOX --userland_manifest_sha256=HEX \
    --compositor_build=COMPOSITOR --compositor_manifest_sha256=HEX \
    --desktop_backend=wayland --desktop_build=DESKTOP --desktop_manifest_sha256=HEX
xmake -y -b distro_image && xmake -y -b rootfs-ext4
python3 tools/build_desktop.py host --backend wayland --scanner SCANNER --archives ARCHIVES --fonts FONTS --out REFERENCE
python3 scripts/test_desktop_apps.py --arch A --qemu QEMU --kernel build/A/debug/distro/kernel.bin \
    --rootfs build/A/debug/rootfs.ext4.img --reference REFERENCE --out OUT [--native-profile]
python3 scripts/test_input_method.py ...   # the same arguments: Chinese typed in wledit, saved, a power cut
python3 scripts/test_input_method_lock.py --package COMPOSITOR_BUILD/stage ...   # no --reference: a locked session and the input method
xmake desktop-host-test --archives=ARCHIVES --fonts=FONTS --scanner=SCANNER --output=OUT2 [--sanitize]
```

The desktop image stages the compositor and applications including
`/bin/wlterm`, `/bin/wledit`, `/bin/wlcalc`, `/bin/wlclock` and `/bin/wlpkg` (staging hashes private copies
before `objcopy --strip-all` removes symbols and debug sections) and
`/usr/share/{applications,fonts/okgui,licenses,desktop-apps,okgui}`
into the full maintenance tree, so `rootfs-ext4` (the journalled root) carries
them; default images are unchanged. Model tests (scope=model): the unit tests
and the hosted sessions of `tests/desktop/run_host_tests.py`, also under ASan
and UBSan, and `tests/tools/test_desktop_tools.py` (build configuration,
pins, code point sets, the shared marker parsing). Guest test
(scope=hardware, QEMU devices): `scripts/test_desktop_apps.py`, and
`scripts/test_desktop_clipboard.py` with the same options. That one copies a
word and a line of Chinese by double click and drag from wlterm into wledit,
saves, and reads the file on the disk image after a power cut; then wltasks
refuses PID 1, ends one busy shell with SIGTERM and one that ignores it with
SIGKILL. It fails when the debug kernel's lock counters are not zero. With
`--procps BUSYBOX` (a static BusyBox with `ps`, `top`, `free` and `pidof`,
which the distribution's port does not select yet) those run on the kernel's
`/proc` first.

`tests/desktop/repaint_programs.py` runs 14 windowed applications, including
About, Disks and the live Installer, plus the greeter and shell on both backends.
The installer sees a model live session without a setup service. The terminal
keeps its shell while the test drives the PTY. Each run compares partial
frames with complete drawings. Only the terminal must reach at least one
twentieth of the requested steps. The default is six seeds of 800 steps
per program.
Use `--seeds N` for more coverage after changing a program's damage tracking.
