# Desktop file operations at integration

## Joining feat/desktop-2

- Keep one shared reader and writer in `lib/gui/fileio.c`, including one
  `gui_read_tail` and one `gui_durable_write_result`. Publication includes
  creating a new name with `linkat`. Preserve the publication result even
  on a later unlink or directory sync error.
- Keep the target's stable settings lock across the whole per-key update.
  The directory lock here covers publication only. Keep the refusal of
  final links and the conflict message. Preserve the target's distinction
  between a failed replacement and a failed sync after publication in
  `names.c`, `wlsettings.c` and `prefs.c`.
- Combine the display handlers and queue reporting fields in `gui.h`.
  Keep the target's terminal changes and the locally scoped test substitute
  for `waitpid`. Combine hosted build inputs and dependencies, including
  `filejob.h`, the layer and Files client tests and the allocation, list
  and signal wrappers.

## Joining astra/native-desktop and astra/native-ime

- Keep the asynchronous file jobs, exit watches, timer, completion reports,
  shutdown drain, shared fonts and the editor's ordered operations. Bind
  each client's widgets and chrome to its native window. Preserve the
  drawn and presented discard warning even with reporting off. Keep the
  native deferred Close, paste ordering and explicit force choice.
- Combine event decoding, ordered input method decisions and dispatch
  acknowledgements with descriptor and timer delivery. Keep direct keys
  queued while loading. Defer native enrollment while a load, paste or
  direct save prevents the editor from reserving an edit safely.
- Adopt the four-argument edit callback, measurement cache and reserved
  undo storage. Reserve document, operation and history space before
  acknowledgement. Reservation must neither change text nor enqueue
  an edit. Apply the confirmed edit once before a forwarded Save. Release
  reservations on cancellation and teardown. Invalidate measurements on
  splice and document replacement. Preserve both in-flight and queued
  history positions through eviction, branching and history loss.
- In the native input method collect the previous writer before the final
  save. Use `apps/gui/ime/store.c` there too: one owner, private mode, parent
  sync retries, no overwriting of a foreign file.
- Selections are replaced on commit only. Both branches agree; keep it.

## Guest checks

Build all ten profiles against matching SDKs. Exercise slow initial loads,
repeated saves, undo, interleaved clipboard and input method edits, exhausted
memory and disk, Close, signals, display loss and explicit force. Verify
saved bytes, owner, group, mode, symlinks and directory persistence after
reboot. Race independent copies and saves in the same directory. Rename a
folder onto a free, an occupied and an empty directory name once the kernel
has `RENAME_NOREPLACE` on ext4 and FAT. Check hard-link support, advisory directory locks and the console under pressure.
Repeat with both window backends after integration.

The desktop reaps without blocking after SIGKILL. Sessiond still needs the
bounded recovery and resource isolation described in `docs/DESKTOP_SHELL.md`.
Test logout and power requests with an uninterruptible disk operation before
qualifying that path.
