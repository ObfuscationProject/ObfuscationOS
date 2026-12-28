# Interactive BusyBox patches

These patches target the archive pinned in `../port.json`. Apply them in
recipe order. The insertion offsets in 0005 refer to vi **after** 0004.

## vi

0004 keeps file offsets in bytes. Insert mode must retain the byte boundary
after the last insertion, even before an existing zero-width mark. Command
mode and character motions use the start of the display character.
Continuous Replace consumes a character for the base, then chains each
zero-width suffix to the same undo operation. The start of the replacement
moves with the buffer when it grows.

0005 keeps the editor open on write errors and restores the terminal after
a fatal error. Run the controlling-PTY checks in
[INTERACTIVE_TOOLS.md](../../../docs/qualification/INTERACTIVE_TOOLS.md).

## ash

0006 uses musl cell widths when editing across a wrap, including combining
marks and supplementary characters.

0007 serializes immediate append and trim with `flock` on `$HISTFILE.lock`.
Leave this file in place. Renaming the trimmed history changes the history
inode, so locking the history itself would let a waiting shell append to the
old file. If the lock is unavailable the editor skips that save. A failed
read, temporary write, flush, sync, close or rename leaves the history with
its successful append. An existing temporary name is never truncated.
