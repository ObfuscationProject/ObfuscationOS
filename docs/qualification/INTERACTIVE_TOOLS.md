# Interactive shell and editor

Build BusyBox and Vim against the same pinned musl build as described in
[ports/README.md](../../ports/README.md). On a matching Linux host run

```sh
python3 -B tests/userland/interactive.py BUSYBOX/stage/bin/busybox VIM/stage/bin/vim
```

The test runs the target binaries on the host kernel with controlling
PTYs and private temporary homes. It checks Vim feature selection, editor
links, Unicode motions, filetype scripts, help, both tutors, resize and state
file modes. It interrupts and suspends Vim under ash, resumes it and
checks the last edit in a 10 MiB file.
For ash it checks completion, prompt width, job control, character boundaries
and history isolation. Two simultaneous shells exercise serialized history
trimming. A blocked temporary name checks that the last append survives a
failed trim.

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

## Guest Vim exercise

Use a full musl image with at least 32 MiB free on the writable disk.
Repeat in **Terminal** and on the **text console** in a UTF-8 terminal.
At the console login prompt enter your credentials, then start `sh -i`
from oksh. Use an ordinary account and a new scratch directory each time.

```sh
check=/usr/share/userland-tests/vim-check.sh
work=$(mktemp -d "$HOME/vim-test.XXXXXX")
cd "$work"
sh "$check" prepare
vim note.txt
```

1. Expect `ready`. Press **A**, type a space and `中文`, then **Esc**.
   In Terminal use Ctrl+Space for pinyin. On serial send UTF-8. Check
   motion with **h** and **l**. Type `:wq` and press Enter.
2. Reopen with `vim note.txt`. Verify both characters. Resize Terminal
   narrower and wider. Check redraw and `:set lines? columns?`. On a
   fixed-size serial PTY verify the reported size and Ctrl+L redraw.
3. Type `:while 1 | endwhile` and press Enter. Interrupt with Ctrl+C.
   Dismiss any message and press Ctrl+Z in Normal mode. At the shell run
   `jobs`, then `sh "$check" stopped`. Check for a stopped Vim and mode
   0600. Type `fg` to resume. Check redraw and leave with `:q`.
4. Open `vim large.txt` (10 MiB, 163840 lines). Press **G**, **$**,
   **r**, **X**, then save with `:wq`. Reopen with `view large.txt`,
   check the last character and quit. Run `sh "$check" verify` to check
   the saved bytes, size, viminfo mode and absence of adjacent state.
5. Run `vimdiff note.txt other.txt` with an empty second file.
   Check `:help :wq`, `:Tutor`, `:Tutor zh/vim-01-beginner`
   and syntax colours in a Python file in Terminal. Test a failed write on a
   disposable full volume and verify the unsaved buffer remains available.

## Cell widths

Both builds of wlterm use the utf8proc 2.12.0 width table. Check
U+1F972 and U+1F600 (two cells), U+2DE0 (zero), U+30000 (two)
and the supplementary variation selectors (zero). The ash line editor
still uses musl’s `wcwidth`. U+1F972 takes one cell there on musl 1.2.5.
Check cursor placement and erasure at a margin when these tables differ.

## Graphical programs

Repeat on both backends in English and Chinese.

- In Terminal, check `TERM=wlterm-256color` and `COLORTERM=truecolor`.
  Change directory and start a tab with Ctrl+Shift+T. Verify `pwd` in
  the new tab. Close the idle shell with a middle click. Repeat during
  a foreground job and verify the warning and Escape. Remove the current
  empty directory from another shell and open a new tab. Check for one
  notice and verify the new shell starts in the home directory.
- Check Vim, Neovim, tmux, htop and the full-screen editor when available.
  Verify colours, cursor shape, mouse actions, paste, focus and return to
  the shell after a resize. Zoom with Ctrl+wheel. Run continuous output
  in another tab while typing. Check both refusal and approval of a
  clipboard write and confirm that reads receive no clipboard bytes.
  Drag out of the grid and release over a tab with Shift down. Check
  that the program stops dragging. Repeat across a change of focus.
  Ctrl+click a long OSC 8 link and check the end of the address. Test
  Escape, then Ctrl+Shift+Y. A clipped question or preview must leave
  the clipboard alone. A target containing a newline must have no link.
- Open the 10 MiB fixture from Files and a long single-line file in a
  second editor tab. Exercise line navigation, syntax, comments, indentation,
  tab switches during pending input, undo and save. Reopen through Ctrl+E
  after exit and verify the caret, file contents and private history mode.
  Save a 10 MiB plain file as C. Start a block comment at the top, type
  and undo while colours update. Switch tabs and return. Check input
  responsiveness and the final colour of the last line.
  With an unsaved edit, try Reload twice before the warning is visible.
  Check that the edit survives. Repeat after seeing the complete warning
  and check that the file reloads. Check Ctrl+W on a second dirty tab.

## ash at a margin

When a wide glyph would straddle a row, the shell clears the spare cell
before wrapping. Moving left to replace that glyph returns to the spare
cell. Replacing it with one ASCII character then fills the previous row.
Zero-width suffixes move and delete with their base. Alt+D and
Alt+Backspace stop at the word boundary even with multiple marks.
The window-change handler counts columns and skipped cells on redraw.
