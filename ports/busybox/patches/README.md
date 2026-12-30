# Interactive BusyBox patches

These patches target the archive pinned in `../port.json`. Apply them in
recipe order.

## ash

0006 uses musl cell widths when editing across a wrap, including combining
marks and supplementary characters.

0007 serializes immediate append and trim with `flock` on `$HISTFILE.lock`.
Leave this file in place. Renaming the trimmed history changes the history
inode, so locking the history itself would let a waiting shell append to the
old file. If the lock is unavailable the editor skips that save. A failed
read, temporary write, flush, sync, close or rename leaves the history with
its successful append. An existing temporary name is never truncated.

0008 restarts system calls that SIGCHLD interrupts. A child that stopped or
went on made a write to the terminal fail, and musl drops what stdio had
buffered, so the prompt after `bg` was missing now and then.
