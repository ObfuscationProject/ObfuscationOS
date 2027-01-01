# Running the desktop

For the optional BusyBox, Vim and Wayland build inputs, see
[pinned image stages](IMAGE_STAGES.md).

For the live installation image and first start, see
[Installing ObfuscationOS](INSTALLING.md).

This example builds the native desktop for x86_64 and starts it in QEMU.
Use the matching architecture, SDK, compiler and build mode for each
of the ten profiles. Later builds can reuse
unchanged inputs. For first-frame timings, memory accounting and a
128 MiB release run, see [Measuring startup](STARTUP.md).

You need xmake, Python 3, a C compiler for the host, bison, the expat headers
(`libexpat1-dev`), `mke2fs`, `debugfs` and `e2fsck` (e2fsprogs), and two checkouts side by side: `ObfuscationKernel` and
`ObfuscationOS`.

## Build

First the kernel's SDK, which the OS links:

```sh
cd ObfuscationKernel
xmake f -y -a x86_64 -m debug
xmake -y -b kernel-sdk
cd ../ObfuscationOS
xmake f -y -a x86_64 -m debug
```

Then the programs. The sources are downloaded once and checked against the
hashes in `ports/`:

```sh
TOOLCHAIN=$(xmake toolchain-dir | tail -1)
SDK=$PWD/../ObfuscationKernel/build/sdk/x86_64/debug
D=$PWD/build/desktop
A=$D/archives
pin() { sha256sum $D/$1/manifest.json | cut -d' ' -f1; }
mkdir -p $A
for name in musl busybox vim ncurses freetype harfbuzz noto-sans noto-sans-mono-cjk unihan jieba; do
  python3 tools/ports.py fetch --name $name --dir $A
done
xmake port-build --name=musl --arch=x86_64 --mode=debug --archive=$A/musl-1.2.5.tar.gz \
  --toolchain=$TOOLCHAIN --out=$D/musl
xmake port-build --name=busybox --arch=x86_64 --mode=debug --archive=$A/busybox-1.37.0.tar.bz2 \
  --toolchain=$TOOLCHAIN --musl-build=$D/musl --out=$D/busybox
xmake port-build --name=vim --arch=x86_64 --mode=debug --archives=$A \
  --toolchain=$TOOLCHAIN --musl-build=$D/musl --out=$D/vim
xmake desktop-fonts --archives=$A --out=$D/fonts
xmake window-compositor-build --arch=x86_64 --mode=debug --musl-build=$D/musl --toolchain=$TOOLCHAIN \
  --kernel-sdk=$SDK --archives=$A --fonts=$D/fonts --out=$D/compositor
xmake desktop-build --backend=native --kernel-sdk=$SDK --arch=x86_64 --mode=debug --musl-build=$D/musl \
  --toolchain=$TOOLCHAIN --archives=$A --fonts=$D/fonts --fonts-manifest-sha256=$(pin fonts) --out=$D/desktop
python3 tools/build_net_services.py --arch x86_64 --mode debug --musl-build $D/musl \
  --toolchain $TOOLCHAIN --out $D/net
```

For ppc follow the [toolchain notes](CI.md#optional-store) and use the
pinned Clang frontend for the target builds. For mips64 build the
[binary128 supplement](qualification/MIPS64_COMPILER_RUNTIME.md)
and pass `--softfp-build` and `--softfp-manifest-sha256` to the builds
that link it. See [compositor ports](COMPOSITOR.md#ports).

Rebuild the compositor and desktop when their recorded inputs change.
A new manifest pin alone cannot admit stale inputs. The graphical image
also checks the session protocols against the native sessiond and seatd.

Configure the image with the build directories and manifest hashes.
Supply BusyBox and Vim together. Omit the compositor and desktop builds
for a serial login with the same shell tools and editor.

```sh
xmake f -y -a x86_64 -m debug --kernel_sdk="$SDK" --desktop_backend=native \
  --systoolchain_dir="$TOOLCHAIN" \
  --vim_build=$D/vim --vim_manifest_sha256=$(pin vim) \
  --userland_build=$D/busybox --userland_manifest_sha256=$(pin busybox) \
  --compositor_build=$D/compositor --compositor_manifest_sha256=$(pin compositor) \
  --desktop_build=$D/desktop --desktop_manifest_sha256=$(pin desktop) \
  --net_services_build=$D/net --net_services_manifest_sha256=$(pin net)
```

## Start

```sh
xmake qemu-desktop
```

This task needs the toolchain directory and the BusyBox, Vim, compositor
and desktop builds above. It builds `distro_image` and `rootfs-desktop`
and starts QEMU with SDL at 1024x768. Use `--display=gtk` for GTK.
Use `--size=800x600` for a smaller window or choose
1280x720, 1280x800, 1366x768, 1600x900 or 1920x1080. GTK can report
640x480 before its window is sized, which starts the guest at 1024x768.
The pointer follows yours without being captured.

Open **Settings → Display** to see the available sizes and any new size
suggested by the host window. Choose **Try size**, then **Keep** within
15 seconds to save it for all users of this disk. Escape or **Revert**
undoes the change. A saved size takes precedence over the launch size.
If the compositor stops during the trial, its replacement restores the
previous size. If the driver lacks memory for that size, the system tries
again after 10 seconds, then less often. You can choose another size while
waiting. If the screen switches but the desktop cannot allocate its buffers,
automatic retries stop to avoid flashing. At startup the system tries
smaller buffers down to 640x480.

The default is one CPU on all ten profiles. On x86_64, aarch64 and rv64,
use `xmake qemu-desktop --smp=2` or `--smp=4`. The Python launcher,
`scripts/test_desktop_workflow.py` and `scripts/test_input_burst.py` accept
`--smp N`. Above one CPU the tests require the kernel to report all N CPUs
online and a successful IPI check on each boot, including the workflow's
second boot. The result JSON records the requested count and the reports.

The machine has 512 MiB of memory (256 MiB on mips, mips64 and ppc, 2 GiB on
loongarch64). `--memory=1024M` changes that. The kernel uses up to 1 GiB on x86
and aarch64 and 256 MiB on arm32, mips, mips64 and ppc; it says at the start
what it leaves unused.

The machine's disk is `build/x86_64/debug/desktop-disk.img`. It is made from
the image on the first start and then kept, with its accounts, documents and
settings, and also with its programs: after a rebuild, `xmake qemu-desktop
--fresh` starts over with the new image and **loses what was on the old disk**.
`--disk=FILE` names another one, so that several machines can exist.
On a [PCI profile](STORAGE.md), select `--storage=nvme` or
`--storage=ahci` to attach the same image through a different controller.
Virtio remains the default. The Python runner accepts additional snapshot
disks with `--extra-disk ahci=FILE` or `--extra-disk nvme=FILE`.

For a USB test on x86_64, set `QEMU` to the executable path and `STICK`
to a raw disk image. Run this after the first launch and a clean shutdown.

```sh
B=build/x86_64/debug
python3 -B scripts/qemu_desktop.py --arch x86_64 --qemu "$QEMU" \
  --kernel "$B/distro/kernel.bin" --rootfs "$B/rootfs.desktop.img" \
  --disk "$B/desktop-disk.img" --usb-storage "$STICK"
```

Changes to the USB image disappear when QEMU exits. See
[using a stick](USER_GUIDE.md#use-a-data-stick).

The network needs a QEMU with user networking. If it is missing, the
launcher reports that the machine is offline. If the host has another
QEMU, name it: `--qemu=/usr/bin/qemu-system-x86_64`.

Sound is opt-in for development images. Both `xmake qemu-desktop` and `xmake qemu-distro` take
`--sound=none` for a silent device, `--sound=sdl` to select an installed
host backend or `--sound-wav=FILE` to capture stereo at 48 kHz. Use
[QEMU 8.2 or newer](https://www.qemu.org/2023/12/20/qemu-8-2-0/) with the
[Virtio sound model](https://www.qemu.org/docs/master/system/devices/virtio/virtio-snd.html)
and the requested backend enabled. The RV32 and RV64 desktop requires
`--no-network` with sound. Its eight MMIO slots otherwise fill before the
sound device can attach. The default desktop retains networking and both
rescue input devices. On the native desktop, open **Settings → Sound** or
click the panel speaker. From the graphical Terminal, play a signed 16-bit
PCM WAV with `wavplay FILE.wav`. Use `audioctl` to list levels,
`audioctl 60 wavplay` to set the player's level and `audioctl notices off`
to silence notices. See the [desktop playback check](qualification/DESKTOP_AUDIO.md#guest-gate)
and the separate [maintenance probe](qualification/AUDIO_PLAYBACK.md).

On PCI profiles, `scripts/qemu_desktop.py` also accepts `--usb-hub`,
`--usb-storage RAW`, `--usb-uas RAW`, `--usb-tablet`, `--usb-audio` and
`--intel-hda hda-duplex` or `--intel-hda hda-output`. USB disks use
temporary snapshot overlays. The hub carries the tablet, USB audio
and bulk-only disk. UAS keeps a separate root port. Use
`--pc-backend sdl` to listen, or leave the default silent backend.
See [PC device qualification](qualification/PC_DEVICES.md).

The terminal the command runs in is the machine's serial console. It has a
login of its own for the same accounts. After graphical enrolment the
console switches to the login prompt automatically.

## Use

1. **First start** on a fresh desktop image opens **Create your account**.
   After an [installation](INSTALLING.md) there are extra choices for
   language, keyboard, time zone, wallpaper and networking. Enter a name
   and a password twice. Your files go in `/home/NAME`. The administrator,
   `root`, starts with the same password. Names take 1–31 characters.
   Start with `a-z` or `_` and continue with `a-z`, `0-9`, `_` or `-`.
   Avoid `root`, `display`, `greeter` and `audio`. Passwords take 1–128 printable
   ASCII characters, without pinyin. Ctrl+U clears the field. The button at
   the lower left of the usual account form switches between English and
   Chinese. The initial choice sets the system language.
2. **The panel** is at the top. *Desktop* (桌面) at its left opens the launcher:
   Terminal, Files, Text Editor, Settings, Task Manager, Logs, Calculator, Screenshot,
   Picture Viewer, Music, Disks, Package Manager, About and Help. Use the page buttons,
   scroll or use Page Up and Page Down to change pages. Click an entry or choose
   one with the arrow keys and Enter. Every window has
   a button in the panel; clicking
   the button of the front window minimises it.
3. **At the panel’s right** are the input method, the network, the clock and the
   power button, which locks, logs out, restarts or shuts down. Log out, restart
   and shut down ask first, and there Enter alone means *Cancel*.
4. **Chinese**: Ctrl+Space switches the input method to pinyin and back. Type
   the syllables, take the highlighted candidate with Space or another by its number,
   turn the page with Page Up and Page Down. The engine learns what is chosen.
5. **Copy and paste**: Ctrl+C and Ctrl+V, in the terminal Ctrl+Shift+C and
   Ctrl+Shift+V. Double-click selects a word.
6. **Pictures**: open one in Files. PNG, JPEG, GIF, BMP, PGM and PPM files open
   in Picture Viewer whatever their name, up to 16 MiB and 67,108,864 pixels.
   Each side can have up to 16,384 pixels. Large pictures are scaled down.
   The wheel zooms at the pointer, dragging moves, Page Up and Page Down show
   the folder's other pictures, R rotates the view, F fits, 1 is actual size.
7. **Music** opens WAV, FLAC, MP3 and Ogg Vorbis from Files. In Music press
   Ctrl+O, type a file or folder path and press Enter. Space pauses or resumes,
   Page Up and Page Down switch tracks, Left and Right seek and - and + change volume.
8. **A program that hangs** may still be saving a file. Wait, then select it
   in Task Manager and choose **End task**. Confirm the name. Use **Force end**
   only if you can afford to lose unsaved changes.
9. **Shut down from the panel.** Save work first. Choose **Ask to close**
   if offered. Check for unsaved work before forcing any program to exit.
   Wait for shutdown. Closing the QEMU window cuts power.

Language, wallpaper and the style of the programs' names are in Settings and
hold for your account. The lock screen follows those choices. The login
screen starts in the language of the last desktop. Selecting a user
switches to that user's language. The fallback is the system language,
set with `admin desktop-settings locale zh` (or `en`).

On watched folders, Files updates the list as other programs work, and
Picture Viewer shows a replacement picture automatically. Text Editor
reloads a changed file if you have no unsaved edits. Otherwise choose
**Reload** with Ctrl+R or **Keep mine** with Ctrl+K. If you keep your
version, confirm before saving over the other program’s changes.

## Edit a file in Terminal or at the console

Type `vim hello.txt` and press Enter. Press **i** to insert text, then
type a few words. Press **Esc**, type **`:wq`** and press Enter to save
and quit. Run `vim hello.txt` again to read it. **Esc** followed by
`:q!` and Enter discards unsaved changes.

Inside Vim, try `:help`, `:Tutor` for English or `:Tutor zh/vim-01-beginner`
for Chinese. Use `view hello.txt` for read-only mode and `vimdiff a b`
to compare files. The login shell and Terminal default both `EDITOR` and
`VISUAL` to `vim`. Terminal handles copy and paste with its usual shortcuts.

## Quick guide

Open **Help** in the launcher to read the following handbook in English or
Chinese. The build installs just the marked section. It uses the default
application names. The development build above omits the optional
[package seed](PACKAGES.md).

<!-- guide -->
Desktop quick guide

Page Down and Page Up scroll. Ctrl+F finds. Ctrl+Q closes.

1 / First start

After installing, choose language, US/UK keys, time zone and background.

Names take 1-31 characters. Start with a-z or _. Digits and - may follow.

Reserved names include root, display, greeter and audio.

Type your password twice. Choose Create account.

Use 1-128 printable ASCII characters. Ctrl+U clears the field.

If asked, choose Use DHCP or Skip network.

Select your name. Type your password to log in or unlock.

2 / Desktop

Desktop lists apps. Page Down and Page Up turn pages. Use arrows and press
Enter.

Panel buttons raise or minimise windows.

Native defaults follow. Super opens Desktop, Super+P the panel. Tab or
arrows move. Press Enter or Esc. Super+L locks.

Right-click or Shift+F10 opens pin options. Panel menus move pins and
reopen files. Click the clock for dates.

Alt+Tab previews, Shift reverses. Release Alt to switch, Esc to cancel.
Super+D hides/restores.

Click desktop numbers to switch. The window menu offers On all desktops.

Super+Up maximises, Super+Down restores. Drag to an edge to tile.

Right-click the clock (click on Wayland) for notifications. Ctrl+Alt+N in
apps or F8 in menus also works. Arrows browse up to 16.

Press Enter to reopen if offered, Delete dismisses, Esc closes. D toggles
Do not disturb.

3 / Files and text

In Files double-click or press Enter to open. Backspace goes up. Tab
reaches the sidebar. Alt+Home goes home. Ctrl+L edits the path.

Ctrl+1 list, Ctrl+2 icons, Ctrl+S sort, Ctrl+H hidden, Ctrl+I owner,
permissions and size, Ctrl+R refresh.

Shift selects ranges. Ctrl-click toggles items. Try Ctrl and arrows then
Space. Ctrl+A selects all. Drag to move, hold Ctrl to copy.

Ctrl+C copies, Ctrl+X cuts, Ctrl+V pastes in this Files window. R
replaces, K keeps both, S skips. A first applies to all. Esc cancels.

Ctrl+N edits the name. Replace it, then F2 renames, F5 copies, F6 moves or
F7 creates a folder.

Delete twice moves to Trash. If asked to delete permanently instead, press
Delete again or Esc to keep.

Ctrl+T opens Trash. Press Enter to restore, Delete twice empties forever.
Ctrl+Z undoes rename, move or trash.

F8 packs a .zip, .tar or .tar.gz. Shift+F8 stores ZIP without compression.
F9 extracts to a new folder. Esc closes preview.

In Text Editor Ctrl+N starts a file, Ctrl+S saves, Ctrl+Shift+S saves as.

Ctrl+T new tab, Ctrl+W close, Ctrl+O open. Ctrl+E lists recent files. Type
a number to resume.

You can keep typing during highlighting. Press Enter to indent. Ctrl+/
toggles comments. Ctrl+Z undoes.

4 / Terminal

Type pwd and press Enter for your folder, ls for files, exit to quit.

Ctrl+Shift+C copies, Ctrl+Shift+V pastes. Text Editor uses Ctrl+C and
Ctrl+V.

Ctrl+Shift+T opens a shell here or in your home folder. Ctrl+Shift+Q
closes a tab. Repeat after a warning to confirm. Native Ctrl+Shift+P
toggles Private input.

Ctrl+Tab switches tabs in both apps. Shift reverses. Middle-click a tab to
close it.

Hold Ctrl and scroll to zoom. Shift selects in mouse apps. Ctrl-click a
link for its full address.

Ctrl+Shift+Y copies, Esc cancels. These also approve or deny clipboard
changes.

5 / Packages

In Package Manager F5 reloads. Under Available use Ctrl+F, select a
package and choose Install.

Update from Updates, remove from Installed. Check names, versions and
space.

Choose Continue, type the administrator password, then Apply. Stop safely
keeps completed changes.

Check online refreshes a saved index. Update all ignores search filters.
Some packages add commands only.

In Terminal replace HOST/PATH with your repository.

admin pkg -r http://HOST/PATH update

6 / Accounts and passwords

Settings > Password needs your old password and the new one twice. Choose
Change password.

root starts with the first desktop user's password. Run admin passwd root
to change it separately.

Add users at the serial Login: prompt with :useradd and administrator
credentials.

7 / Network

Click the network icon for addresses. Allow time for DHCP.

For temporary changes open Settings > System. Use arrows and press Enter.
Tab moves. Choose Apply.

Network offers DHCP, Fixed (IPv4/prefix and optional gateway) or DNS
(blank resets).

Date and time saves a city for everyone. Sync now needs a server.

Settings > Network saves for all users. Leave IPv4 blank for DHCP or
include /prefix. Manual DNS overrides auto. Choose Save, give the
administrator password, then Save network.

IPv6 Auto and On accept router advertisements. Check Status after saving.

8 / Sound

In Settings > Sound > Master use -5%, +5%, Mute / on and Test sound.

Music: Ctrl+O adds a folder, Space plays or pauses, Left or Right seeks.

9 / Keyboard and languages

In Settings > Language, Auto follows the system. Reopen apps.

Ctrl+Space toggles pinyin. Try nihao. Space or 1-7 picks. Page Up and
Page Down turn pages. Esc cancels.

Shift+Space changes width. Ctrl+. switches marks. Ctrl+Alt+I/F/L
toggle initials/fuzzy/learning. Ctrl+Shift+Delete clears learning.

System sets key repeat, Y/Z order, scrolling and default readers.

Use native Desktop keys for 2-8 desktops, reduced motion, larger text
(reopen apps) and high contrast.

Select a shortcut, press Enter and type keys. Check warnings. Native Help
lists current bindings.

10 / Screenshots

In native Screenshot choose Whole screen, Active window or Rectangle.
Click Capture.

Print captures, Alt+Print targets windows, Shift+Print areas. Confirm in
apps.

Drag in preview and Save. See ~/Pictures for the PNG or choose Show in
Files.

11 / Stuck or closed apps

In Task Manager Ctrl+T toggles the tree, Ctrl+G cycles CPUs. Delete
requests End task. Ctrl+P stops or continues a task.

Ctrl+S opens Services. Tab to Start or Stop. Give the administrator
password if asked. Esc returns.

Logs: Ctrl+U opens the system log (admin password).

Save first. Check the name before End task.

Use Force end last. It risks data loss.

After crashes use Open again or restart from Desktop. Check saved work.

12 / Leaving safely

Use the top right power menu. Lock keeps your session. Save and Log out to
switch users.

Close apps. Confirm Shut down or Ask to close. At Force exit choose Cancel
to check work.

Wait for power off. Closing the machine window risks data loss.

13 / Alpha limits

Back up elsewhere. Only run trusted apps. They can read your files. Real
hardware is untested.

No screenshots at login, when locked or on Wayland. Ctrl+Q closes Help.

14 / Disks

Plug in USB. Choose Open in the notice, or select a volume in Disks. Tab
then press Enter.

Choose Mount. In Files use Ctrl+L for the path, e.g. /media/usb0. Close
files and leave the folder. Unmount, select the disk and Eject. Wait for
Done before unplugging.

New table… replaces all partitions. Formatting erases one. Back up and
check the disk before Erase data. Stay connected until done.
<!-- /guide -->

## Change your password

Open **Settings → Password** or type `passwd` in Terminal. Enter your current
password, then type the new one twice. Use 1–128 printable ASCII characters
on the selected keyboard layout. In Settings, Enter advances through the fields and
submits the last one. Escape clears the form and goes back. Switching away
clears the fields too. In Terminal, Ctrl+C cancels a prompt.

The next unlock or login needs the new password. Changing yours leaves
the administrator's password unchanged. If a save was interrupted, try
the new password at login to finish it.

### Screenshots

On the native desktop, open **Screenshot** (截图) from the launcher. Choose
Whole screen, Active window or Rectangle and optionally In 3 seconds.
Click Capture or press Enter. With the launcher or chooser focused, Print
takes the screen immediately, Alt+Print takes the active window and
Shift+Print starts a rectangle. With a native okgui application or a
bridged window focused, press Enter in the desktop prompt to confirm the
requested mode. Escape cancels. The shell checks the requesting process
and waits for the prompt to appear before accepting the press. Capture is
unavailable at login, on the lock screen and in the Wayland build.

Drag on the preview or use arrows to move and Shift+arrows to resize.
Hold Ctrl for ten-pixel steps. Press Enter to save or Escape to cancel.
The message names the PNG in `~/Pictures`. Choose **Show in Files** to
locate it. When automatic copy needs a new press, choose **Copy PNG**.
The clipboard holds images up to 1 MiB.

### Package Manager

Open **Package Manager** (软件包管理器) or run `wlpkg`. Choose Available,
Installed or Updates. Search filters names, descriptions, commands and
notice paths, ignoring case for ASCII letters. Select a row for details. Tab moves between controls,
Left and Right change tabs, Down moves from search to the list and
Enter on a row focuses the scrollable details. Ctrl+F returns to search.

Reload (F5) reads the local list. To choose an online repository for the
first time, run `admin pkg -r http://HOST/PATH update` in Terminal with
your repository address. After Reload, Check online can refresh that
list. It fetches the index and its signature. Download-only packages
may lack a description, licence and commands until their archive is local.

Choose Install or Update, or Remove on the Installed tab. Update all
includes every pending update, even those hidden by search. Review the
names, versions and extra space. Each package shows whether it is local
or how many bytes it needs to download. Continue asks for the
administrator’s password. Esc cancels. Stop safely can wait for a transfer
or the current transaction. Completed changes stay in place.
Ctrl+Q during a change offers to close after success. If it fails, the
window stays open with the result. If an interrupted change prevents
loading the list, choose Repair and confirm with the administrator’s
password to finish or undo that change.

Run installed commands by name in Terminal. Packages that declare launcher
entries also appear in the menu. The open menu updates automatically.
If file notifications are unavailable, reopen it for an immediate check.

### Calculator

Open **Calculator** (计算器) from the panel or run `wlcalc`. Type
`0.1+0.2` and press Enter to get `0.3`. Try `Ans*10000`. The display
shows `3,000` and Ctrl+C copies `3000`. Ctrl+V pastes an expression.
Click a history row or use Up and Down to bring it back.

Choose **Fn** for scientific functions. F3 switches between radians and
degrees. In degrees, `sin(30)` gives `0.5`. Choose **HEX**, type
`FF and F` and press Enter. Choosing **DEC** now shows `15`. **Bits**
opens the bitwise keypad. F2 changes keypad and F4 cycles modes.
[Calculator details](DESKTOP_APPS.md#wlcalc-appsguicalc) cover precision
and limits.

### Recover a terminal

Run `stty -a` to inspect the terminal and `stty sane` to restore line
editing and echo. Type `reset` and press Enter to reset the full screen
and leave alternate-screen mode. If Enter does nothing, try Ctrl+J.

## The administrator

Changes to the system need the administrator. Put `admin` in front of the command in
the terminal and give the administrator's password. It starts as the first
graphical user's password. The first example assumes the repository includes Python.

```sh
admin pkg install python
admin sntp pool.ntp.org
admin
```

The last line opens a shell as the administrator. Type `exit` to leave it.
Use `admin passwd NAME` to reset another account, or `admin passwd root`
to change the administrator's password. Give the administrator's password
and the new password twice. See [ADMIN](ADMIN.md).

## More accounts

On the serial console (`exit` first if you are logged in there) answer `Login:`
with `:useradd`, then the administrator's name, `root`, and password, and the new
account's. It is an ordinary account: its files are in `/home/NAME`, it cannot read
another's or end another user's programs. The login screen lists it.
At that same prompt, `:passwd` still changes a password after you enter the
account name and its current password.

## Known limits

- Without a network time client running, the clock is the machine's own. The ppc
  and loongarch64 machines have a clock the kernel cannot read. With working
  networking, run `admin sntp SERVER` with a reachable NTP host
  name or address. In the release, `admin sntp` without a server needs an NTP server from DHCP.
  Only the test network supplies a static fallback.
- On x86 the driver must fit each PCI resource into a supported window.
  See [PCI placement](VIRTIO_BLOCK.md) for the tested configurations.
- One person uses the screen at a time; logging in as somebody else means
  logging out.

What each part does is in [DESKTOP_SHELL](DESKTOP_SHELL.md),
[DESKTOP_APPS](DESKTOP_APPS.md) and [WINDOW_COMPOSITOR](WINDOW_COMPOSITOR.md);
`scripts/test_desktop_workflow.py` exercises the desktop on all ten
architectures. Its Package Manager step opens the window from the launcher,
compares the local list or error message with the reference and closes it
without changing the store. Test changes with a signed seed and an
administrator account separately. The Screenshot step compares the chooser against the
reference. On native windows it also checks a whole-screen save, Show in
Files and the PNG on disk after shutdown. Check the shortcuts, window
crop, delay, lock and rectangle controls separately.
