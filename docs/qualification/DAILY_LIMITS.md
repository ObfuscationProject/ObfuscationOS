# Daily desktop checks

Use a fresh x86_64 native desktop image and the matching hosted GUI
reference. The runner copies the image, enables client reporting only on
that copy and supplies its own keyboard, tablet and removable FAT32 disk.
Serial is output only. QMP uses standard I/O. The guest has no network
adapter. The host needs debugfs, dumpe2fs and e2fsck.

```sh
python3 -B scripts/test_daily_limits.py --qemu "$QEMU" \
  --kernel "$IMAGE/distro/kernel.bin" --rootfs "$IMAGE/rootfs.desktop.img" \
  --reference "$HOST_GUI" --out "$NEW_OUTPUT" --full
```

With `--full`, the first boot starts with zero free blocks on the desktop
volume. The test requires the enrollment form to return with no users.
After shutdown it checks the administrator record byte for byte, checks
for abandoned records and a home, and releases the space offline. The
next boot creates the account on the same volume. The full-disk fixture
requires at most 64 MiB of free space before filling. Hosted tests also
inject failures after staging and home preparation.

Use `--checks` followed by one or more names to narrow the run. The default
runs all five in one session.

| Check | What must happen |
| --- | --- |
| `repeat` | One key press produces repeats. The saved byte count matches the events through release. Both names still identify one inode and the other name reads back the typed text. |
| `logs` | The current log refuses a wrong administrator password and returns a snapshot for the right one. Private frames omit digests and replay omits password keys. |
| `zone` | Changing UTC to Beijing in Settings updates its own running clock and the panel. A new process sees +0800. An explicit TZ still wins. |
| `disks` | Hotplug a USB stick while Disks is open, mount the FAT32 partition, read a known file, unmount, unplug and check the inventory. |
| `language` | Change to Chinese, log out, select root and the ordinary user, then log in again. Check the two public language words on disk. |

The runner requires clean shutdown and a read-only filesystem check.
These checks cover emulated hardware. They do not qualify physical
devices, the other profiles or arbitrary programs that cache a time zone.
