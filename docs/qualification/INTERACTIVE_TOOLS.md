# Interactive shell and editor

Build BusyBox once per profile with the pinned port recipe in
[ports/README.md](../../ports/README.md). The generated applet list supplies
both `/bin/sh` and `/bin/vi` as links. Compare the byte size of
`stage/bin/busybox` in two release builds with matching toolchains and musl.
Do not count either applet as a second copy.

On a matching Linux host, run
`python3 -B tests/userland/interactive.py BUILD/stage/bin/busybox`.
The test uses real controlling PTYs, two temporary homes, a narrow window
and both prompt styles. Seeded edits compare vi's saved bytes and ash's
echoed arguments with a list of characters and their combining suffixes.
Invalid file bytes survive vi edits. The shell ignores invalid input bytes.
A host C compiler builds the key encoder for Alt+Backspace. Its output
drives ash through the PTY. Two simultaneous shells exercise serialized
history trimming. A blocked temporary name checks that the last append
survives a failed trim. This covers the programs on the host kernel.

## Guest checks still required

Repeat on i386, x86_64, aarch64, arm32, rv64, rv32, loongarch64, mips,
mips64 and ppc. Run the full image's sh acceptance and BusyBox suite
as in [the Linux personality gate](LINUX_PERSONALITY_GATE.md).

- Log in on serial with a UTF-8 terminal set to 80x24 (getty's PTY size).
  Run `sh -i`. Also open wlterm. Check the authenticated home, user,
  package path, terminal type and locale. Type accented text, CJK and
  four-byte characters across a margin. Move left and right across the
  break, insert, delete, backspace, complete with Tab and recall with Up.
- Exit ash and log out. Check recall and private history permissions on
  return and after a clean reboot. Repeat with another ordinary account
  and check that neither can see the other's entries. Open two terminals
  with the same 512-line history. Append in both and check that the last
  128 entries include both commands. Repeat with just enough free space
  for the append. A failed trim must preserve the extended history.
- Interrupt a pipeline, stop a foreground sleep, inspect `jobs`, resume
  with `bg` and `fg`, then interrupt. Check echo, terminal ownership,
  logout with background jobs and a fresh login.
- In vi open, insert, search, undo, save, quit and reopen. Check redraw
  and SIGWINCH on a resizable PTY. Try a read-only file, a full scratch
  volume and interruption during a save. Check the error, unsaved buffer,
  on-disk bytes and terminal state before retrying.

## Cell widths

wlterm, vi and the ash line editor all use musl's `wcwidth`. Check U+1F972
(one cell on musl 1.2.5) and U+2DE0 (zero) as well as U+1F600 (two).
The BusyBox port also passes characters above U+2FFFF to libc, including
U+30000 and the supplementary variation selectors.
Hosted renderers use their linked libc, whose Unicode version can differ.
Run the desktop PTY model against musl to check the distribution tables.

## vi character boundaries

The port patch keeps file and undo offsets in bytes. It uses musl to decode
a character and measure columns, groups trailing zero-width marks with
their base for movement and deletion, and repaints multibyte rows without
splitting a glyph at either edge. Long lines scroll horizontally as in
BusyBox vi. Invalid bytes display as a question mark and keep their file
bytes. A leading zero-width character also paints as a single question
mark and occupies one cursor column. Full grapheme segmentation and
bidirectional layout are out of scope. The PTY tests exercise multibyte
insertion before an existing leading mark, motion, deletion, continuous
Replace with combining suffixes, undo and horizontal scrolling at a wide margin.

The `l` and Space motions count whole characters for delete, change and
yank. For `w`, `b` and `e`, vi treats high-bit bytes like letters. Adjacent
ideographs form one word. `E` still uses whitespace as the delimiter.
`f`, `F`, `t` and `T` match a complete UTF-8 character. Repeat with
`;` or `,`. On mixed lines `r` accepts Enter and Tab as on ASCII lines.

## vi write errors

While editing, fatal BusyBox errors restore the saved terminal mode.
The hosted check opens a sparse file larger than the address space limit
and compares the PTY settings before and after vi exits.

A hosted file-size limit forces a short write. Check that `:wq` reports the
failure, the old tail remains and `:q` still warns. The port checks truncate,
file sync and close, and defers Ctrl+C until the descriptor is closed.
This is still an in-place save. A failed write can change a prefix. There
is no rollback or guarantee against power loss.

## ash at a margin

When a wide glyph would straddle a row, the shell clears the spare cell
before wrapping. Moving left to replace that glyph returns to the spare
cell. Replacing it with one ASCII character then fills the previous row.
Zero-width suffixes move and delete with their base. Alt+D and
Alt+Backspace stop at the word boundary even with multiple marks.
The window-change handler counts columns and skipped cells on redraw.
