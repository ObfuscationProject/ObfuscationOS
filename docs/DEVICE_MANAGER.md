# Device manager: devd (WT3.5)

`devd` is a native (okcrt) root notify service that keeps an inventory of
the system's devices and applies the distribution's `/dev` policy. It is
`apps/devd` (scan, publication, policy) over `apps/devd/inventory.c` (pure
snapshot, difference, text and configuration model); `devctl` reads the
inventory.

## Inventory

Each scan collects:

- device nodes: the entries of `/dev`, `/dev/input` and `/dev/pts` with
  type (char, block, dir), inode, mode, owner and group;
- boot disks listed in `/run/disks`, with the [stable name](STORAGE.md),
  native logical block size, capacity in 512-byte sectors, selection flag
  and selected partition number (zero for the whole disk). This root-owned
  RAM file records boot discovery. It grants no disk access. SATA removal
  makes I/O fail but leaves the boot record in place until restart.
  When the bridge publishes `/run/removable`, devd reads `/media/.scan` to
  update USB capacity and omit vacant slots. The arrival counter distinguishes
  a replacement of identical size. A failed scan leaves the last snapshot intact.
- CPUs: every present CPU of `/sys/devices/system/cpu` with its online
  state;
- driver modules: the `*.okmod` files of the root's `/lib/modules`. On the
  journalled product root this is empty: the driver modules live in the
  boot archive, which the kernel mounts as the first root and leaves behind
  when the ext4 root takes over.

The snapshot is published atomically (write `devices.next`, rename) in
`/run/devd/devices`:

```text
OK_DEVD_SNAPSHOT 1 generation=G count=N
node path=/dev/seat0 type=char inode=2802 dev=unreported mode=0666 uid=0 gid=0
node path=/dev/pts type=dir inode=2 mode=0755 uid=0 gid=0
cpu id=1 online=1
module name=virtio-gpu
disk name=nvme32n7 logical_bytes=4096 sectors512=65536 selected=1 partition=0
END
```

`dev=` is the device number when the kernel reports one. The native stat
record (`struct ok_stat_v2`) carries none, so on this kernel every node reads
`dev=unreported`; nodes are identified by path, type and inode.

In the desktop manifest devd, seatd and the console start independently.
After a successful policy change it verifies the owner, group, mode and inode
before publishing the updated entry. The next scan therefore sees no change
from devd's own work. A failed verification lookup, a partial correction
or an inode or attribute mismatch discards the scan even after readiness.
Devd compares each verified scan with the last published inventory.
Devd notifies PID 1 after policy verification, before attempting the first
inventory write. The `OK_DEVD ready` diagnostic follows that attempt so it
can report the resulting generation. If publication fails, readers keep the
last complete list, or see no file until the first success. Devd reports
the first failure and retries the latest inventory at each complete scan,
even without new changes. A successful publication resets the warning.
Generation zero in the diagnostic means the first publication is still pending.

The generation increases when a changed inventory is published, and
each difference is reported on the console:
`OK_DEVD event=added|removed|changed kind=node|cpu|module|disk name=X generation=G`.
The kernel has no device event channel to user space, so hot changes are
seen by the next rescan (`interval-ms`, default 500): a PTY pair allocated
or released, a CPU taken offline or online through
`/sys/devices/system/cpu/cpuN/online`, a seat device attached.
For the eight permanent character nodes, a matching directory name and
inode let devd reuse the published metadata. Mutable devices still require
a lookup every pass. See [Idle wakeups](qualification/IDLE_WAKEUPS.md).

`devctl list` prints the snapshot; `devctl wait GENERATION [MS]` waits until
the generation exceeds GENERATION (a client's change notification without a
socket); `devctl hold-pty MS` allocates a PTY pair for MS milliseconds, a hot
device available on every profile.

## Policy: /etc/devd.conf

```text
OK_DEVD_CONFIG 1
node /dev/seat0 71 71 0600
interval-ms 250
```

This is a syntax example. Keep the [full policy](../config/devd-desktop.conf)
on a desktop. Each node rule gives path, UID, GID and octal mode.
`interval-ms` accepts 100 through 10000. A line such as `load virtio-rng`
requests a module at startup. The desktop uses no load rules.
Use printable ASCII and end every line with LF. A comment starts with
`#` in the first column. Trailing comments make a rule invalid.

The file is optional; when present it must be a root-owned regular file not
writable by group or others, and any malformed line refuses the whole file
(devd then exits and PID1 reports the failure). `node` rules are applied with
chown/chmod on every scan that finds a mismatch, even if the previous
attempt left the node unchanged. Readiness waits until the rules for present
seat, display and input event nodes are verified on a complete scan. Devd
retries interrupted lookups and skips entries that vanished (`ENOENT`).
Other lookup errors discard the scan, preserve the last published snapshot
and defer readiness until a later scan succeeds. Absent devices and refusals
on unrelated nodes do not hold up startup. Policy attempts are recorded as
`OK_DEVD policy path=X want=MODE:UID:GID have=MODE:UID:GID result=applied|refused errno=E`.
The kernel lets root change the seat's nodes (`/dev/seat0`, `/dev/display*`,
`/dev/input/event*`) and assign the optional playback node `/dev/audio0`
to `audio` (73). These nodes start as `root:root` 0600. The mixer keeps
mode 0600. A missing output does not delay the graphical session. The graphical image's
policy is `config/devd-desktop.conf` ([SEAT_SESSION](SEAT_SESSION.md)). `load` lines call the kernel
loader (`OK_SYS_LOAD_MODULE`) and record `OK_DEVD module name=X load=pass|fail errno=E`.

## Evidence

- Hosted (`tests/tools/test_devd_inventory.py`): sorting (numeric CPUs),
  differences (add, remove, change including inode), the published text,
  capacity, cpulist parsing and every configuration refusal. With an exported
  SDK, a simulated keyboard exercises failed ownership changes, replacement
  during verification, readiness and retries after startup.
- QEMU (`scripts/test_session_devices.py`): devd under PID1 with the policy
  above; cold inventory with the seat nodes, the applied seat0 policy, a PTY
  pair reported added then removed, and on x86_64, aarch64 and rv64 with two
  CPUs CPU 1 reported offline then online. Results:
  [SERVICES_COMPLETE](qualification/SERVICES_COMPLETE.md).

## Kernel interfaces still missing

- A device and module event channel (for example a readable
  `/dev/devevents` or `OK_SYS_DEVICE_EVENTS` with sequence numbers), and a
  module/device enumeration call (`OK_SYS_MODULE_INFO(slot, out)` in the
  style of `OK_SYS_MOUNT_INFO`), so devd need not poll and can see driver
  modules and devices that have no node.
- chmod/chown on device nodes other than seat and playback nodes (`DeviceFileSystem` nodes
  return "device nodes are fixed"), and on the nodes a module adds, which keep
  the mode the module chose.
- The device number in the native stat record (`ok_stat_v2`, st_rdev).
- A user-space attach request for a device a module published after boot
  (today only the boot glue calls `attach_module_scanout/input`), and native
  routing of `OK_SYS_LOAD_MODULE` (the native runtime answers ENOSYS), before
  devd can start driver modules on demand. The desktop relies on boot-time loading.
