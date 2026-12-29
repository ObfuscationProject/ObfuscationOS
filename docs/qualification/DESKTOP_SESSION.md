# The desktop session, from power on to shut down

`feat/desktop-session` at ca7dede on kernel `feat/desktop-session` at 7360f70
(module ABI 97, UAPI 0.19.0). Everything below without another mark was run in
QEMU guests with emulated devices (`scope=hardware`); nothing was run on real
machines. The hosted suites are model tests and are listed apart.

## The workflow gate

`scripts/test_desktop_workflow.py` boots the distribution's graphical image
(`rootfs-desktop` with the BusyBox, compositor, desktop and network builds) from
a cold disk with one CPU, a virtio-gpu, a virtio keyboard, mouse and
tablet, and a scripted network (DHCP, DNS, SNTP, HTTP). Nobody types on the
serial console to get to the desktop. In one run:

| Step | What must be seen |
| --- | --- |
| account | the greeter; the first account's form, two different passwords refused; the account is made and logged in |
| desktop | the panel and the wallpaper, compared with the reference renderer |
| network | an address from DHCP; the panel shows the network as up |
| clock | the panel's time is the machine's clock, which is set 5 h 17 min off the host's |
| fetch | a file of 49152 bytes over HTTP by name in the terminal; a word selected and copied |
| chinese | the editor from the launcher; 我爱北京天安门 composed with the input method; the word pasted; saved, closed, opened again |
| runaway | a busy loop started in the terminal; the task manager ends it |
| lock | the clipboard is not offered to a window of the locked session; a wrong password is refused, the right one unlocks |
| ordinary-account | an account added on the serial console, where a program of the administrator is left in the background |
| ordinary | log out; the new user logs in (uid 1000); may not signal that program, read the keyboard's or the display's node or the administrator's document; the task manager says that it may not end it |
| shut-down | from the panel; the machine switches itself off, `e2fsck -fn` finds nothing |
| second-boot | the same disk; login; the document is as it was saved |

The first half uses the mouse, everything from the task manager on the tablet.
Frames of the greeter, the desktop and the editor are drawn again by the hosted
reference renderer and compared; the second number in the table is how many.

| Profile | Result | Frames shown (compared) | Seconds: first boot, second boot |
| --- | --- | --- | --- |
| i386 | pass | 331 (226) | 441, 66 |
| x86_64 | pass | 365 (258) | 436, 70 |
| aarch64 | pass | 345 (241) | 456, 65 |
| arm32 | pass | 363 (253) | 605, 75 |
| rv64 | pass | 406 (297) | 573, 110 |
| rv32 | pass | 376 (262) | 492, 70 |
| loongarch64 | pass | 337 (229) | 421, 56 |
| mips | pass | 341 (235) | 491, 69 |
| mips64 | pass | 388 (278) | 686, 87 |
| ppc | pass | 375 (264) | 578, 83 |

The RISC-V machines have no slot for a mouse beside the tablet, so there the
tablet does everything, as in `xmake qemu-desktop`.

i386 passed in its second run. In the first the gate took one two-second sample in
which PID1 (30 ticks) had more time than the loop (20) for a sign that the loop
was not the busiest program; it now looks again for up to a minute. That and
later commits change gates, documents and a check in `xmake qemu-desktop`, not
what is in an image.

Those ppc and loongarch64 runs checked only network time. The current
workflow requires the initial offset clock on all ten profiles and checks
ppc and loongarch64 again after `admin sntp`.
Seconds are wall-clock seconds of a loaded host and say nothing about speed.

The same gate also passed on x86_64 at 1024x768 (381 frames shown, 268 compared)
and with 1024 MiB of memory (372, 265).

## The parts' own gates

On the same two heads:

| Gate (`scripts/test_*.py`) | x86_64 | ppc |
| --- | --- | --- |
| `compositor` | pass, 15 s | pass, 15 s |
| `compositor_session` | pass, 39 s | pass, 46 s |
| `desktop_services` | pass, 265 s | pass, 322 s |
| `desktop_shell` | pass, 240 s | pass, 346 s |
| `desktop_apps` | pass, 156 s | pass, 169 s |
| `desktop_clipboard` | pass, 87 s | pass, 111 s |
| `input_method` | pass, 54 s | pass, 47 s |
| `input_method_lock` | pass, 40 s | pass, 36 s |
| `tablet_input` | pass, 18 s | pass, 16 s |
| `seat_broker` | pass, 14 s | pass, 10 s |
| `session_devices` | pass, 10 s | pass, 7 s |

| Other checks | Where | Result |
| --- | --- | --- |
| kernel `xmake test` (scope=model) | ten profiles | pass |
| `xmake qemu-distro --fs=simplefs --require-native` | ten profiles | pass |
| `xmake tty-sessions-test` | ten profiles | pass |
| SDK check, UAPI and libc tests | ten profiles | pass |
| the CI's musl userland boot and `xmake musl-shell-test` | x86_64, arm32 | pass |
| `scripts/test_persistent_ext4.py`, the frozen renderer fixture | x86_64 | pass |
| OS tool suite (`tests/tools`) with the x86_64 SDK | host | pass, 1608 tests, 35 skipped |

`test_linux_stat_oracle` has no tests in this configuration. Python itself crashed
(SIGSEGV) in two modules of the tool suite, twice in
`test_native_pipe_inherited_bounds` and once in `test_native_pipe_write`; both
passed when run again. `scripts/test_getty_login.py` was not run: it needs a
pinned Linux image for the journal's activation, which was not at hand. The
gates that the table above has no column for were run by the branches that wrote
them, on older heads.

Also passed, from the same images: `compositor`, `desktop_apps`,
`desktop_clipboard`, `input_method_lock` and `tablet_input` on arm32, and the
last three of them on mips64.

The build commands of [RUNNING_THE_DESKTOP](../RUNNING_THE_DESKTOP.md) were run as
written in two fresh clones (x86_64). They stopped at the image: the last
configuration lacked `--systoolchain_dir`. With it, `xmake qemu-desktop` with a
hidden window reached the greeter and an address from DHCP.

## Hosted suites (scope=model)

With address and undefined-behaviour sanitizers, from the same sources:

| Suite | Result |
| --- | --- |
| `tests/compositor/run_host_tests.py --sanitize` | pass |
| `tests/desktop/run_host_tests.py --sanitize` | pass |
| `tests/desktop/run_shell_tests.py`, and with `--mode 1024x768 --locale zh` | pass |

## Found here

- PID1 waited for a program left in the background at the console until its
  deadline and then held the machine: it did not switch off. PID1 now ends what
  is left before a power action.
- sessiond called itself busy until the process that made the first account was
  reaped, although it had answered: the login that follows was refused.
- The console's form for the first account did not notice an account made on the
  display.
- sessiond gave a session as long as the desktop gives its programs, and killed
  the desktop while it was exiting.
- logd gave up when opening its store took 2.5 s, which it does while every
  service of the graph syncs its own files; it was started again up to four
  times. It now has 25 s of PID1's 30, and so have timed and resolved.
- A process may have 64 descriptors now; the distribution's POSIX check still
  asked `poll` to refuse 33, which failed `qemu-distro --require-native`.
- The image had no `kill` program, and the shell has none without job control.

## Limits

- One CPU. A machine with more was not run with the desktop.
- Memory as `xmake qemu-desktop` gives it (256 MiB to 2 GiB by profile), and
  1024 MiB on x86_64.
- A disk flush halts the CPU in the kernel: with a slow disk the desktop stands
  still while `fsync` or a journal commit runs. No time limit of a gate was
  raised for it: the workflow gate allows 50 minutes a boot. This round was
  started with a limit of 100, and its longest run took 13 for both boots.
- A key pressed before a menu is on the screen goes to the window that has the
  focus, so the gates wait for a menu's first frame. A shell gate without that
  wait lost the keys (x86_64).
- Every machine with a virtio network card reports
  `OK_SMP_KERNEL_ASSERT site=bind_platform_irq` (the first failed check, repeated
  in each of the kernel's reports): the driver binds its interrupt without the
  kernel lock. It was so before this branch.
- On these emulated machines PID1 uses 6 to 10 % of the CPU, and logd, timed and
  resolved 2 to 3 % each, while nothing is asked of them (x86_64, aarch64, ppc).
- On this build ordinary accounts were absent from `/etc/passwd` and
  `id -un` printed 1000. See [ordinary account names](../native-users.md)
  for the subsequent change.
- The first account is uid 0, so its desktop runs as root.
