# How ObfuscationOS runs

Follow a login on a release desktop. The boot image contains the kernel and
the drivers needed to reach the disk. The disk contains the programs. Two
processes are especially useful when reading a trace. Root `/init` supervises
system services. Root `sessiond` owns the graphical login and starts the
user's programs. The process that paints the display can restart independently
of both.

This tour follows the **native window backend**, the default in
[xmake.lua](../xmake.lua). Here “native” has two distinct uses. A native
**executable** uses the kernel's own syscall ABI. A native **window** uses
`/dev/windows`. Even the native window compositor is a musl program using
Linux system calls. There is one kernel.

To trace a failure, start at the boundary where you saw it.

* For a boot or login failure, check [the disk](#images-mounts-and-persistent-state),
  [the service graph](#pid-1-and-the-service-graph) and [accounts](#accounts-sessions-and-administration).
* For a blank screen or an application exit, follow [a frame](#native-windows-and-what-draws-them)
  or [a keystroke](#text-input-and-sound).
* For missing hardware or programs, check [devices](#devices-and-networking),
  [the store](#packages-and-the-store) and [the build](#how-the-two-userlands-and-the-boot-image-are-built).

## From reset to a login screen

```mermaid
flowchart TD
    B["Machine loads kernel.bin"] --> K["SDK boot code and kernel + OS boot extension"]
    K --> A["Embedded boot archive"]
    A --> M["Kernel module loader and device probes"]
    M --> D["Disk selection, ext4 root and runtime mounts"]
    D --> I["/init (PID 1)"]
    I --> P["pkg recover"]
    P -->|success| G["Service graph"]
    P -->|failure| C["getty on serial console"]
    G --> C
    G --> V["devd"]
    G --> S["seatd"]
    S --> L["sessiond"]
    V --> L
    L --> W["window-compositor"]
    L --> Mx["audiod"]
    L --> U["wlgreeter"]
    U -->|login request| L
    L -->|authenticated| H["wldesktop, pinyin and applications"]
```

The arrows through the services show **ordering**. PID 1 starts the
compositor. Sessiond starts the greeter and user jobs. The console does
not wait for graphics.

1. The machine-specific entry and kernel live in the independent Kernel SDK.
   [The launcher](../scripts/qemu_distro.py) gives x86 a BIOS disk for a
   `.bin` boot and supplies the root disk separately. See each board's
   `command_for` branch for the loader and devices. The filename alone
   does not say whether the boot image is a BIOS disk, ELF or Linux-format
   kernel image.
2. [Distribution sources](../xmake/arch.lua) add a **statically linked**
   extension via [extension.cpp](../modules/boot/extension.cpp), boot archive,
   storage, entropy and module glue. [DistributionRuntime](../modules/boot/distribution.cpp)
   writes the startup message, supplies the network link and participates in
   shutdown. Its `OK_DISTRIBUTION boot=complete` marker establishes neither a
   mounted user disk nor a login. All of this runs with kernel privilege,
   outside the service supervisor.
3. [Storage policy](../modules/boot/storage.cpp) preloads modules while
   `/lib/modules` in the archive is visible. It probes the block device and
   mounts the system volume at `/`. On a product boot, failure to mount ext4
   or find a regular executable `/init` stops boot with a serial diagnostic.
   This path never formats a disk. The kernel starts user code at `/init`.
4. [Rootfs staging](../tools/stage_rootfs.py) selects `init-login.elf` as
   `/init` for the desktop. In [main.c](../apps/init/main.c) PID 1 waits for
   `/bin/pkg recover` before admitting logins. Failed recovery restricts
   startup to serial login. A fixture can omit the tool if both package
   directories are absent. Otherwise expect a diagnostic if the tool is missing.
5. The supervisor starts services from `/etc/services.conf`. The greeter
   draws on its own desktop. Successful authentication creates the user's
   desktop. Sessiond waits for the shell's picture and switches what is
   shown. A new disk first needs account creation.

Follow a real boot with [the desktop guide](RUNNING_THE_DESKTOP.md) and
[scripts/test_desktop_workflow.py](../scripts/test_desktop_workflow.py).
Look for an actual interaction such as creating a file and reading it on
the next boot. An ELF header, process record or successful exec channel
cannot demonstrate that interaction.

## Images, mounts and persistent state

Paths below are relative to `build/ARCH/MODE`. [xmake/targets.lua](../xmake/targets.lua)
selects the staging profile and [mkext4.py](../tools/mkext4.py) builds the
ordinary ext4 volumes.

| Build | Boot and disk |
| --- | --- |
| Release desktop, `rootfs-product` | `distro/kernel.bin` embeds `boot.product.okar` with drivers and their directories. `rootfs.product.img` is the 256 MiB journalled release tree without acceptance programs. [Release records](../tools/release_records.py) name the pair `kernel.bin` and `disk.img`. |
| Development, `rootfs-desktop` | Full tree in the 64 MiB journalled `rootfs.desktop.img`. Configuration selects a graphical session, test stand-ins or console login. [qemu_desktop.py](../scripts/qemu_desktop.py) keeps a writable disk across launches. A rebuilt template does not replace it automatically. |
| Maintenance and tests | `rootfs-ext4` is journalled. `rootfs-ext4-legacy` and the smaller program inventory of `rootfs-release` use the non-journalled format. `rootfs-ext4-journalled` is a separate Linux-activated test path. |
| Rescue and recovery | Development `boot.okar` includes okcrt rescue programs plus modules. `rootfs-simplefs` packs a reduced rescue tree without modules. The separate [recovery image](../xmake/packages.lua) can expose a raw disk at `/disk` or mount the target at `/target`. |

In the ordinary boot path the SDK supplies VFS and filesystem implementations.
A volume with a journal selects the durable ordered writer with replay and
orphan recovery. A volume without one uses the legacy writer. Mount errors
do not switch writers. The boot layer supplies page memory and registers
commit-by-age housekeeping for the durable root. Save and sync before power
off. Replay cannot recover edits still in a process.

The [setup image](INSTALLING.md) pairs `setup/kernel.bin` with the
128 MiB `rootfs.setup.img`. Its tagged live volume holds a packed 64 MiB
desktop seed. Both live and installed trees add the independent root service
`setupd` to the graph. Only the live session gets the installer launcher.
The release ZIP uses a separate build without these setup markers.

If a development boot finds no supported root it can retain the archive.
A supported whole-volume FAT32 or exFAT disk can then appear at `/media`.

* `/bin` holds commands and services. BusyBox applets can displace overlapping
  native tools into `/rescue`. Desktop assets and launcher entries live under
  `/usr/share`. Package commands appear under `/usr/pkg/bin`.
* The disk holds policy and accounts in `/etc`, home directories in `/home`
  and `/root`, and state such as `/var/log`, `/var/pkg` and `/var/audio`.
* The boot layer mounts RAM at `/run`, device nodes at `/dev`, CPU information
  at `/sys` and process information at `/proc`. Sockets, lease files and
  `/run/user/UID` belong to this boot. Restarting a process does not remount
  these filesystems.

See [storage](STORAGE.md), [FAT media](FAT_MEDIA.md) and [releases](RELEASES.md).
Hosted checks include `tests/tools/test_stage_rootfs.py`, `test_mkext4.py`,
`test_build_release.py` and `test_native_shutdown_storage.py` in that directory.
Guest checks include `scripts/test_durable_ext4.py`, `test_persistent_ext4.py`,
`test_fat_media.py` and `test_installer.py`.

## PID 1 and the service graph

[The native supervisor](../apps/init/native_supervisor.c) validates the
manifest, forks, applies GID and UID, and executes each service directly.
[Version 2](../apps/init/service_manifest.h) adds numeric UID and GID to
the five fields of version 1. Dependencies must be ready before launch.
A missing manifest leaf selects `getty` in a login build or `oksh` in
maintenance. A rejected manifest puts PID 1 in a diagnostic hold. There
is no parent supervisor here to replace PID 1.

PID 1 watches a close-on-exec error pipe and reaps children, including
adopted descendants. A **simple** service reaches readiness on exec
confirmation. A **notify** service also writes `R` to the pipe named by
`OK_SERVICE_READY_FD`. A **oneshot** must exit successfully. These are
start conditions, not continuing health checks. For example, the native
compositor signals on seat broker registration, before it has a screen.

[The graph](../apps/init/service_graph.h) tracks each launch by generation.
Loss of a dependency retires dependents. It stops consumers before their
providers and starts them again in dependency order. Long-running services
restart even on clean exit, with a bounded retry delay and burst cooldown.
An ordinary application exit never enters this graph.

The rows below follow [services-desktop.conf](../config/services-desktop.conf)
after `desktop_service_config` in the stager has selected the backend and
optional network service. Numeric service IDs equal their GIDs. The fixed
accounts come from [system_users.def](../apps/login/system_users.def).
Socket paths here use local Unix streams.

| Service and identity | Responsibility and interface | Effect of exit and where to look |
| --- | --- | --- |
| `console`, root, simple | [getty](../apps/getty/main.c) bridges the leased serial console and a PTY for login. | The next instance starts a fresh login. No graphics dependency. See [native init](native-init.md) and `scripts/test_getty_login.py`. |
| `devd`, root | Scans devices, applies [node policy](../config/devd-desktop.conf) and publishes `/run/devd/devices` for `devctl`. | The snapshot can go stale. Restart also cycles sessiond and its dependents. See [devd](../apps/devd/main.c), [device manager](DEVICE_MANAGER.md) and `tests/devd_policy_tests.c`. |
| `seatd`, root | [Broker](../apps/seatd/main.c) on `/run/seatd.sock`, [OKSEAT1](../apps/seat/seat_protocol.h). Root or display can register. Root controls switching and revocation. | The session service and downstream processes restart. See [seat and session](SEAT_SESSION.md) and `tests/seat_broker_tests.c`. |
| `sessiond`, root, after devd and seatd | [OKSESS1](../apps/session/session.c) on `/run/sessiond.sock` for login, registration, events and session control. Holds graphical jobs and window manager rights. | Losing the job handles ends their members. PID 1 also retires compositor and mixer. See [sessiond](../apps/sessiond/main.c) and `tests/sessiond_desktop_tests.c`. |
| `compositor`, display 71, after sessiond | [window-compositor](../apps/window-compositor/main.cpp) takes the lease and presents the kernel scene. | Its replacement can redraw surviving windows. See [window compositor](WINDOW_COMPOSITOR.md) and `scripts/test_window_compositor.py`. |
| `audiod`, audio 73, simple, after sessiond | [Mixer](../apps/audiod/main.c) serves `/run/audio/playback` on native windows. | Streams break. The graphical session survives. See [desktop playback](qualification/DESKTOP_AUDIO.md) and `tests/tools/test_audio_mixer.py`. |
| `admind`, root | [Command and password service](../apps/admind/main.c) on `/run/admin.sock`, OKADMIN1. | New requests fail until restart. Each worker owns its command job. See [administration](ADMIN.md) and `tests/admin_protocol_tests.c`. |
| `logd`, root | [OKL1](../apps/logging/protocol.c) from root peers on `/run/logd.sock`. [Store](../apps/logging/store.c) appends to `/var/log/system.log` and rotates to `system.prev`. | Unacknowledged submissions can be lost. The next instance reopens the store. See [logging](qualification/NATIVE_LOGGING.md) and `tests/logging_rotation_tests.c`. |
| `timed`, root | [OKT1](../apps/time/protocol.c) on `/run/timed.sock`. `timectl` reads status. Only root may set realtime. | Kernel time survives, the daemon's manual update counter does not. See [time service](time-service.md) and `tests/time_service_tests.c`. |
| `resolved`, root | [OKR1](../apps/resolver/protocol.c) on `/run/resolved.sock` serves status, IPv4 literals and hosts aliases to `resolvectl`. | The local lookup socket is unavailable until restart. See [local resolver](qualification/NATIVE_RESOLVER.md) and `tests/resolver_service_tests.c`. |
| `netd`, root, simple, with network build | [DHCP client](../apps/net/netd.c) configures the interface and publishes lease state. | Renewal pauses and state can become stale. The new client configures again. See [network services](qualification/NET_SERVICES.md) and `tests/tools/test_net_services.py`. |

With native control enabled, [service-ctl](../apps/service-ctl/main.c)
uses [OK_INIT_CONTROL 1](../apps/init/native_control_protocol.h) on
`/run/init.sock`. PID 1 checks peer credentials for start, stop, restart, quiesce and
power requests. The native panel can ask windows to close before leaving the session. Sessiond handles the
confirmed session operation and passes power requests to PID 1. If poweroff
is unsupported it can request halt. [Control](../apps/init/native_control.c)
prepares a kernel power token before shutdown. PID 1 stops the graph, drains
children, escalates TERM to KILL as needed and only commits after successful
completion with no remaining children. The distribution extension participates
in device shutdown and storage sealing. Acceptance of a request alone cannot
prove power loss was safe.

See [service configuration](PERSISTENT_SERVICES.md),
`tests/native_supervisor_tests.c`, `tests/service_graph_tests.c`,
`tests/native_halt_supervisor_tests.c`, `scripts/test_desktop_services.py`
and `scripts/test_power_actions.py`.

## Accounts, sessions and administration

The [login code](../apps/login) shares account formats with
[sessiond's account workers](../apps/sessiond/accounts.c) and
[admind](../apps/admind/change.c). The administrator is in `/etc/accounts.db`.
Ordinary users in `/etc/users.db` start at UID 1000 with matching GID.
Staging supplies fixed identities in `passwd` and `group`. The account
code refreshes those files with committed ordinary names for libc lookups.
Login checks credentials in the databases. Writers coordinate through
`/run/accounts.lock`, stage updates and check recovery state. Password
verification uses salted PBKDF2-HMAC-SHA256. Interrupted updates may need
a login with the new password.

* **Graphical login.** [wlgreeter](../apps/gui/greeter) runs as greeter 72.
  It sends account requests to sessiond. On an unconfigured disk, graphical
  enrolment creates root and the named ordinary user with the same initial
  password. Changing one does not rotate the other. Login supplies a home
  and the user's credentials. Lock shows the greeter desktop and leaves
  the user's programs running. A failed greeter is retried without unlocking.
* **Serial login.** PID 1 controls the console input epoch. Getty gives
  [login](../apps/login/main.c) a controlling PTY. Console enrolment can
  establish the administrator separately. Login sets up terminal ownership,
  home and account credentials, attempts `OKSESS1 CREATE tty=console` and
  execs `/bin/oksh`. Sessiond binds console records to peer identity and
  checks leader lifetime. This login path can operate without the desktop.
* **Elevation.** [admin](../apps/admin/main.c) runs as its caller. For an
  ordinary caller it opens a PTY and sends `AUTH`, then `RUN` with terminal
  number and command data. [The worker](../apps/admind/main.c) checks
  `SO_PEERCRED`, refuses system users, verifies the administrator password
  and checks the terminal owner. It runs the command as root in a separate
  job. Client disconnect triggers hangup and a grace period. Closing the
  worker's kill-on-close job ends remaining descendants. The listener and
  workers are separate processes. [passwd](../apps/passwd) and Settings
  use `PASSWD` with the current password. A named `RESET` requires a root peer.

Read [accounts](native-users.md) and [administrator service](ADMIN.md).
Tests include `tests/tools/test_native_login_main.py`, `test_native_login_home.py`,
`test_admin_client.py`, `test_sessiond.py`, `tests/desktop/password_tests.c`
and `scripts/test_tty_sessions.py`.

## Native windows and what draws them

```mermaid
flowchart LR
    S["sessiond (root)"] -->|MANAGER| K["Kernel window service"]
    S -->|start and designate| D["wldesktop and pinyin"]
    D -->|private launch request| S
    S -->|job fork and exec| A["Application with libokgui"]
    A -->|PROGRAM, buffers and PRESENT| K
    D -->|SHELL and INPUT_METHOD| K
    K -->|scene and damage| C["window-compositor (71)"]
    C -->|FRAME_DONE| K
    C -->|display PRESENT| V["Kernel seat and display driver"]
    V -->|input| K
    K -->|events| A
```

The exported `include/ok/uapi/window.h` is the interface to the kernel's
window service. A client opens `/dev/windows` and selects one role with
`OK_WINDOW_IOC_CONNECT` version 3. Requests use fixed-width native-endian
records with sizes. Programs poll and read whole events. The kernel owns
desktops, stacking, focus, input routing, window buffers, clipboard requests
and lock enforcement. A program needs the desktop's UID. While the compositor
is connected, seat input goes to windows and raw event reads deliver no input.

**Session policy.** [desktop.c](../apps/sessiond/desktop.c) takes the sole
manager connection. For a shell or input method, the child first reports
`R` on a private stream. The manager designates that PID's next open and
replies `G`. The child connects and signals `S`. The greeter itself takes the shell
role on the greeter desktop as UID 72. The ordinary shell and engine run as the user.
[process.c](../apps/sessiond/process.c) sets credentials, home,
`OK_DESKTOP` and `XDG_RUNTIME_DIR`. [members.c](../apps/sessiond/members.c)
keeps the graphical processes in kernel jobs. Logout ends the desktop and
drains the job. Kernel desktops can outlive a manager connection, so a new
manager reconciles old desktops at startup.

**Shell.** [wldesktop](../apps/gui/desktop) paints the background, panel,
launcher and popups, manages tasks with the shell role and reads
[desktop entries](../apps/gui/entries) plus installed package entries.
[The private command stream](../apps/gui/session/native.h) carries launch,
lock, logout and power requests to sessiond. Replies are `+` or `-`.
The shell asks for a program by entry ID and command. Sessiond launches it
as the user and reaps it. Selected fatal signals produce a best-effort log
and a `!` event with the entry ID. **Open again** starts a new instance.
There is no general app restart or document recovery. A shell crash triggers
a delayed shell restart while other application windows stay alive.

**One frame.** [okgui](../lib/gui) is linked into each program. Its
[native backend](../lib/gui/native) handles window calls and events. Widgets,
text shaping, drawing, shortcuts and application state live in the client.
The client maps a kernel buffer with `MAP_SHARED`, draws and presents it.
It must wait for buffer release before reusing it. The holder of the seat
lease acquires the compositor role, reads the scene, maps pictures, draws
frames, titles and pointer and submits the composed buffer to
`/dev/displayN`. Display completion drives `FRAME_DONE`. Seatd coordinates
`ENABLE` and `DISABLE`. The compositor itself acquires and releases the
lease on `/dev/seat0`. Lease loss ends that compositor. A new one can
take over the existing scene.

**Two special clients.** [Terminal](../apps/gui/terminal/main.c) runs
`/bin/sh` by default with a controlling PTY. The shell's text travels
through the PTY, independent of the serial console. [Screenshot](../apps/gui/screenshot)
gets a one-use connection to the compositor from sessiond after a native
shell launch. It requests a capture mode and receives extent and XRGB
pixels. A locked or hidden user desktop is ineligible. Display settings
use `/run/wayland/display` and manager registration at `display-users`.
The directory name also occurs in native builds.

**Other built-in programs.** A launch from the panel gives an application
the logged-in account's rights. The account can run more programs itself.
For example, a viewer started by Files is its child. Terminating an app
can lose its unsaved state. Other clients and the shell can continue.

| Program and source | What it uses | Models in [tests/desktop](../tests/desktop) |
| --- | --- | --- |
| [Files](../apps/gui/files/main.c), [Text Editor](../apps/gui/editor), [Picture Viewer](../apps/gui/viewer) | Files starts `wledit`, `wllogs` or `wlviewer` according to the file and the reader preferences. They use the user's file permissions. [File I/O](../lib/gui/fileio.c) handles checked reads and saves. Help uses the same editor with `--guide` and a language-specific installed file. | `files_client_tests.c`, `editor_client_tests.c`, `viewer_tests.c`, `fileio_tests.c` |
| [Settings](../apps/gui/settings) | Saves appearance choices through [names and settings](NAMING.md). Password, network, display and sound changes use the corresponding services. | `password_tests.c`, `desktop_client_tests.c` |
| [Task Manager](../apps/gui/taskmgr/main.c) and [Logs](../apps/gui/logs) | Task Manager samples `/proc` and can send STOP, CONT, TERM or KILL to permitted targets. Its Services page uses the administrator service for changes. Logs reads accessible files and decodes system records. A user can lack access to the system log. | `proc_read_tests.c`, `task_client_tests.c`, `logs_client_tests.c` |
| [Clock](../apps/gui/clock) | Shows dates and city times. The desktop shell keeps reminders for the session. | `clock_tests.c` |
| [Calculator](../apps/gui/calc) | Evaluates expressions in the client. | `calc_tests.c` |

[Disks](../apps/gui/disks) uses the same worker as `diskctl` through
[admind](ADMIN.md#disk-requests). [About](../apps/gui/about) reads
`/etc/os-release`. See the [launcher commands](DESKTOP_APPS.md#launcher-commands)
for the complete set of ordinary image entries.

See [desktop shell](DESKTOP_SHELL.md), [applications](DESKTOP_APPS.md) and
[frame and capture protocols](WINDOW_COMPOSITOR.md). Model checks live in
`tests/window_compositor/` and `tests/desktop/` (including `native_session.py`,
`shell_tests.c` and `screenshot_tests.c`). Guest checks include
`scripts/test_desktop_shell.py`, `test_desktop_clipboard.py` and
`test_desktop_workflow.py`.

### Text input and sound

[Pinyin](../apps/gui/ime/native_main.c) is a separate user process with the
input-method role and a candidate window. The client registers a text field.
Key routing belongs to the window service. Preedit, context and committed
text use [version 3 messages](../lib/gui/textinput_protocol.h) on a private
Unix stream at `$XDG_RUNTIME_DIR/ime.sock`. Password fields bypass composition.
The engine reads `/usr/share/okgui/pinyin.dat`. A lock retires the active
field. If the engine exits, direct input remains and sessiond retries with
backoff. See [native text input](NATIVE_IME.md), `tests/desktop/native_ime.py`,
`scripts/test_input_method.py` and `scripts/test_input_method_lock.py`.

[Sessiond](../apps/sessiond/audio.c) controls the active playback generation
on `/dev/audio0`. It supplies an inherited capability via `OK_AUDIO_FD` to
eligible children and publishes the mixer grant at `/run/audio.grant`.
[lib/audio](../lib/audio) sends versioned binary requests, including a
token, to the mixer. Audiod checks the peer UID, token and active generation.
It mixes streams for 48 kHz stereo playback and keeps levels under
`/var/audio`. Lock revokes playback. Logout also discards the capability.
The mixer can restart independently. A missing output device leaves
the desktop usable. See [playback](qualification/DESKTOP_AUDIO.md),
[the separate direct device probe](qualification/AUDIO_PLAYBACK.md),
`tests/audio/`, `tests/drivers/virtio_sound_tests.cpp` and
`scripts/test_audio_playback.py`.

### Three other graphics paths

* **Optional compatibility package.** At a non-root native login, sessiond
  can create a private Wayland listener if the installed
  [wayland-bridge](../apps/wayland-bridge/README.md) is executable. It
  starts the bridge on demand as a user job member. The bridge is a normal
  window client. Its death loses connected Wayland clients. Later connections
  can trigger another start, subject to backoff and a repeated-failure limit.
  See `scripts/test_wayland_bridge.py`.
* **Alternative desktop build.** With `--desktop_backend=wayland`,
  [apps/compositor](../apps/compositor) runs as 71. It serves Wayland
  clients and speaks OKCOMP1 to sessiond over `/run/wayland/control`.
  The [private shell protocol](../protocols/ok-shell-v1.xml) supplies layers
  and tasks. The shell launches its own children, including `wlime`.
  Loss of the compositor or session leader ends that graphical session.
  See [Wayland compositor](COMPOSITOR.md), `tests/compositor/` and
  `scripts/test_compositor_session.py`.
* **Frozen renderer.** Only `system-gui-fixture-image` links
  [modules/system-gui](../modules/system-gui). Its views run in kernel
  context. See [fixture documentation](GUI.md) and `tests/gui/`.

## Devices and networking

[Driver glue](../modules/boot/driver_modules.cpp) calls the kernel's native
module loader on `/lib/modules/NAME.okmod`. These are relocatable ELF
objects. [The packager](../tools/kernel_sdk.py) links each set with
`ld -r`, checks the descriptor name and ABI and checks imports against
`module/exports.txt`. Probe code publishes typed devices. Boot glue acquires
references, attaches seat and playback devices and checks code publication.
Drivers run in kernel context. There is no driver PID to restart. An absent
optional device can leave a feature unavailable. Other load errors can abort
storage setup. A retained device reference constrains unloading and shutdown.

| Source | What crosses the boundary | Documentation and checks |
| --- | --- | --- |
| [drivers/virtio](../drivers/virtio) | Block, entropy and Ethernet devices. The OS supplies PCI or MMIO transport and queue logic. | [Block](VIRTIO_BLOCK.md), [network](VIRTIO_NET.md), `tests/drivers/virtio_*_tests.cpp`, `scripts/test_virtio_block.py`, `scripts/test_virtio_net.py` |
| [Display](../drivers/display/README.md), [input](../drivers/input/README.md), [USB](../drivers/usb) and [audio](../drivers/audio) | Scanout, input events, host controller and HID, playback. Available modules depend on the profile. Device policy grants display 71 the listed seat nodes and audio 73 the output node, mode 0600. | [Modules](DRIVER_MODULES.md), `tests/drivers/driver_inventory_tests.cpp`, `scripts/test_display_input.py`, `scripts/test_usb_hotplug_guest.py` |
| [compat/linux](../compat/linux/README.md) | Hosted PCI adapter and ABI snapshot models. No Linux driver loader or running service. | `tests/compat/`, `tests/run_compat_tests.py` |

The kernel supplies sockets and the network stack. The distribution
extension connects it to the selected [wired NIC](qualification/WIRED_NICS.md) or Virtio. A graphical network build enables
`OS_NET_DHCP`. [netd](../apps/net/netd.c) uses UDP port 68 and Linux
interface ioctls for lease probing, IPv4 addresses and classless routes.
It merges DHCP and live IPv6 router data into `/run/netd/state` and
`/run/netd/lease.conf`. The stager links `/etc/resolv.conf` to
`/run/netd/resolv.conf`, which selects lease.conf or the manual DNS
override. The panel and Settings read the state file. Settings uses admind
to replace the system policy in `/etc/net.user`. The boot extension reads
the IPv6 switches from that file. See [dual-stack networking](qualification/astra-net6os.md).
[Release policy](../config/netd-product.conf)
has no static fallback. [Development policy](../config/netd.conf) can fall
back to 192.0.2.2/24. A running netd does not imply connectivity.

Keep the two resolution paths distinct. [Network tools](../apps/net)
can use literals, hosts and DNS A/AAAA queries over UDP. The native
`resolved` service only handles local IPv4 lookups. Likewise, `sntp`
uses a network time sample and the realtime setter directly. It is not a
permanent network client inside `timed`. These commands return an error
to their caller on failure. See [network checks](qualification/NET_SERVICES.md),
`tests/net/`, `scripts/test_net_services.py` and `scripts/test_clock_drift.py`.

## Packages and the store

[Package Manager](../apps/gui/packages/client.c) is an ordinary application.
It reads `/bin/pkg --records catalog` over a pipe and goes through admind
for privileged changes. The same [pkg](../apps/pkg/pkg.c) handles command
line requests. No store daemon is needed.

1. [The host tool](../tools/oap.py) builds archives and a signed index.
   [The guest parser](../lib/oap) checks the format. The guest verifies
   `INDEX` and `INDEX.sig` against trusted keys in `/etc/pkg/keys`, the
   architecture, serial and archive identities. Release desktop staging requires a signed
   seed in `/var/pkg/repo`. A configured HTTP repository can supply updates.
2. A store install stages a version in `/var/pkg/store/NAME/VERSION` and
   switches the relative `cur` symlink. Commands in `/usr/pkg/bin` point
   through that link into `files/bin`. [The shell](../apps/gui/desktop/store.c)
   also reads declared launcher entries. Installation grants no special
   execution privilege. System packages use a separate root installation
   path and records in `/var/pkg/system`.
3. A killed writer may leave `/var/pkg/txn`. Recovery uses the recorded
   transaction to finish or undo the interrupted change. A later change or
   the boot recovery pass can do this. A batch may already have committed
   earlier packages.

See [format and recovery](PACKAGES.md), [recipes](STORE.md),
`tests/tools/test_package_manager.py`, `test_package_startup.py`,
`test_package_seed.py`, `tests/desktop/packages_tests.c`,
`scripts/test_product_packages.py` and `scripts/test_store_package.py`.

## How the two userlands and the boot image are built

[Build instructions](../CONTRIBUTING.md) cover setup and choosing tests.
The split is visible in [the target definitions](../xmake/targets.lua).

* **okcrt** uses freestanding C, the per-architecture startup and syscall
  assembly in [lib/okcrt](../lib/okcrt), native headers, `-nostdlib`,
  `_start` and `user.ld`. This builds init, login, rescue, existing native
  services and probes. [The native shell](../apps/oksh/README.md) can
  execute programs of either personality.
* **New applications and services** target musl over the Linux personality.
  [Ports](../ports/README.md) pins the inputs. [musl_cc.py](../tools/musl_cc.py)
  links against the target musl sysroot and checks the static executable
  before marking ELF OSABI 3. BusyBox supplies `/bin/sh` and utilities.
  [Desktop](../tools/build_desktop.py), [compositor](../tools/build_window_compositor.py),
  [network](../tools/build_net_services.py) and [packages](../tools/build_packages.py)
  have separate builders. Staging checks manifest pins and inventories.
  The [application SDK](APP_SDK.md) is a separate export for developers.
  Shared musl and loader [tests](qualification/SHARED_MUSL_LOADER.md) have
  their own build path. Neither syscall selection nor a library confers UID 0.
* **Kernel boundary.** The OS consumes an independent export. The
  [validator](../tools/kernel_sdk.py) requires manifest schema 1, module
  ABI 111, UAPI 0.25.0, window interface 3, matching architecture, mode,
  triple, feature profiles and hashed artifacts. `kernel-sdk-check` checks
  the export. The distribution build additionally supplies the actual
  compiler for `-dumpmachine` and `-dumpfullversion` comparison and requires
  the FAT filesystem headers. It takes flags and definitions from the SDK.
  A mismatch fails the build. No kernel checkout supplies fallback headers.
  The C++23 distribution image links `libokernel_boot.a` and `libokernel.a`
  with the exported linker script and the OS extension. Assembly verifies
  the embedded SDK identity. The manifest digest also enters compilation
  so changing exports invalidates objects.

[Architecture definitions](../xmake/arch.lua) and the validator agree on
these targets in debug and release. Each profile is a build target. Guest and physical
machine results need separate evidence.

| Profile | Compiler triple | Profile | Compiler triple |
| --- | --- | --- | --- |
| i386 | i386-elf | x86_64 | x86_64-elf |
| aarch64 | aarch64-elf | arm32 | arm-none-eabi |
| rv64 | riscv64-elf | rv32 | riscv32-elf |
| loongarch64 | loongarch64-elf | mips | mips-elf |
| mips64 | mips64-elf | ppc | powerpc-eabi |

Boundary checks include `tests/tools/test_kernel_sdk.py`,
`test_rootfs_profiles.py`, `test_ports.py`, `test_app_sdk.py`,
`scripts/test_musl_userland.py` and `scripts/test_musl_shell.py`.
Use the [documentation index](README.md) for the per-slice test notes.
