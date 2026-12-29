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

wlterm and the ash line editor use musl's `wcwidth`. Check U+1F972
(one cell on musl 1.2.5) and U+2DE0 (zero) as well as U+1F600 (two).
The BusyBox port also passes characters above U+2FFFF to libc, including
U+30000 and the supplementary variation selectors.
Hosted renderers use their linked libc, whose Unicode version can differ.
Run the desktop PTY model against musl to check the distribution tables.

## ash at a margin

When a wide glyph would straddle a row, the shell clears the spare cell
before wrapping. Moving left to replace that glyph returns to the spare
cell. Replacing it with one ASCII character then fills the previous row.
Zero-width suffixes move and delete with their base. Alt+D and
Alt+Backspace stop at the word boundary even with multiple marks.
The window-change handler counts columns and skipped cells on redraw.
