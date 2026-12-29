# Running the desktop

For the live installation image and first start, see
[Installing ObfuscationOS](INSTALLING.md).

This page takes a checkout to a desktop in a QEMU window. Every architecture
works the same way; `x86_64` is the example. The first build takes some
minutes for BusyBox, Vim and the graphics libraries. Later builds reuse
unchanged inputs.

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

ppc also needs `--ppc-clang=/usr/lib/llvm-18/bin/clang`, and mips64 a soft-float
library ([COMPOSITOR](COMPOSITOR.md#ports)), for every one of these builds.

Rebuild the compositor and desktop when their recorded inputs change.
A new manifest pin alone cannot admit stale inputs. The graphical image
also checks the session protocols against the native sessiond and seatd.

Configure the image with the build directories and manifest hashes.
Supply BusyBox and Vim together. Omit the compositor and desktop builds
for a serial login with the same shell tools and editor.

```sh
xmake f -y -a x86_64 -m debug --systoolchain_dir=$TOOLCHAIN \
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

This links the boot image against the SDK, builds the root disk as needed
and opens the machine in a window at 1024x768. Use `--size=800x600` for a smaller window or choose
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

The network needs a QEMU with user networking. The packaged QEMU has none, and
the machine says at the start that it has no network. If the host has another
QEMU, name it: `--qemu=/usr/bin/qemu-system-x86_64`.

Sound is opt-in. Both `xmake qemu-desktop` and `xmake qemu-distro` take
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

The terminal the command runs in is the machine's serial console. It has a
login of its own for the same accounts. After graphical enrolment the
console switches to the login prompt automatically.

## Use

1. **The first start asks for an account**: a name, and a password twice. This
   is the account you work with; its files are in `/home/NAME`. The same start
   makes the administrator, `root`, with the same password. The
   name takes 1–31 characters. Start with a-z or _ and continue with
   a-z, 0-9, _ or -. The keyboard layout is US. Passwords use 1–128 ASCII
   characters, without pinyin. Ctrl+U clears the field. The button at the
   lower left switches the screen between English and Chinese. The language of
   this first form becomes the system's.
2. **The panel** is at the top. *Desktop* (桌面) at its left opens the launcher:
   Terminal, Files, Text Editor, Settings, Task Manager, Logs, Calculator, Screenshot,
   Picture Viewer, Package Manager and Help. Click **← Previous** or **Next →**, scroll
   or use Page Up and Page Down to change pages. Click an entry or choose
   one with the arrow keys and Enter. Every window has
   a button in the panel; clicking
   the button of the front window minimises it.
3. **At the panel's right** are the input method, the network, the clock and the
   power button, which locks, logs out, restarts or shuts down. Log out, restart
   and shut down ask first, and there Enter alone means *Cancel*.
4. **Chinese**: Ctrl+Space switches the input method to pinyin and back. Type
   the syllables, take the first candidate with Space or another by its number,
   turn the page with Page Up and Page Down. The engine learns what is chosen.
5. **Copy and paste**: Ctrl+C and Ctrl+V, in the terminal Ctrl+Shift+C and
   Ctrl+Shift+V. Double-click selects a word.
6. **Pictures**: open one in Files. PNG, JPEG, GIF, BMP, PGM and PPM files open
   in Picture Viewer whatever their name, up to 16 MiB and 64 million pixels.
   The wheel zooms at the pointer, dragging moves, Page Up and Page Down show
   the folder's other pictures, R rotates the view, F fits, 1 is actual size.
7. **A program that hangs** may still be saving a file. Wait, then select it
   in Task Manager and choose **End task**. Confirm the name. Use **Force end**
   only if you can afford to lose unsaved changes.
8. **Shut down from the panel.** The machine writes everything to its disk and
   the window closes. Closing the window is like pulling the plug: the file system
   recovers, but what was not saved is lost.

Language, wallpaper and the style of the programs' names are in Settings and
hold for your account. The lock screen follows those choices. The login
screen uses the system settings. Change its language with
`admin desktop-settings locale zh` (or `en`).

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

Help opens in Text Editor. Use Page Down and Page Up to read. Press Ctrl+F to
search. Press Ctrl+Q to close.

1 / First start

On a new desktop disk, choose a name. Use 1-31 characters. Start with a-z or
_. You can also use digits and - after that.

The names root, display, greeter and audio are reserved. Use the button at the
lower left to switch languages.

Type the same password twice. Choose Create account. Your files go in
/home/NAME. Replace NAME with your login name.

Use the US keyboard. Passwords take 1-128 printable ASCII characters. Ctrl+U
clears the password field.

The administrator, root, starts with the same password. Change it separately.

Next time, select your name. Enter your password and choose Log in. On the
lock screen choose Unlock.

2 / Desktop

Click Desktop on the top panel. Use Page Down or Page Up for more programs.
Pick one with the arrow keys and press Enter.

Click a window's panel button to bring it forward. Click again to minimise it.
This guide uses the default names.

3 / Files and text

In Files, select a folder, text file or picture in the list. Press Enter to
open it. Backspace goes up one folder.

Press Ctrl+N in Files. Replace the name in the field. Press F7 to create that
folder. To rename an item, select it first, change the name and press F2.

In Text Editor, press Ctrl+N for a new document. Ctrl+S saves. Ctrl+Shift+S
lets you choose a new name.

4 / Terminal

Open Terminal. Type pwd and press Enter to see your folder. Try ls to list
files. Type exit to leave the shell.

Select text. Use Ctrl+Shift+C to copy and Ctrl+Shift+V to paste in Terminal.
In Text Editor use Ctrl+C and Ctrl+V.

5 / Packages

Open Package Manager. Reload (F5) reads the local list. Choose Available.
Press Ctrl+F to search. Select a package and choose Install.

Under Updates, choose a package and click Update. To remove one, choose
Installed, select it and click Remove. Check the names, versions and space
needed.

Choose Continue. Enter the administrator's password. Wait for the result. Stop
safely can take time. Changes already made stay.

Check online needs a network and a repository. Some images have no catalogue.
Run installed commands in Terminal. Only some packages add a launcher entry.

To set a repository, replace HOST/PATH with its address. In Terminal run this
command.

admin pkg -r http://HOST/PATH update

6 / Accounts and passwords

In Settings choose Password. Enter your current password and the new one
twice. Choose Change password. Use the new one to unlock.

This leaves root's password alone. To change it, open Terminal. Run admin
passwd root. Enter the administrator's password. Type the new one twice.

To add another user, type :useradd at the serial console's Login: prompt. Give
the administrator's name and password. Follow the prompts.

7 / Network

Click the network indicator on the panel. Look for an address. The release
asks for one automatically using DHCP. A development image can start offline.

If you see "Waiting for an address." try again later. An address alone does
not mean you can reach an online store.

8 / Sound

In Settings choose Sound. Select Master. Adjust with -5% or +5%. Use Mute / on
to toggle sound. Choose Test sound.

"Sound unavailable." means the controls cannot reach playback. Check that the
machine was started with sound enabled.

9 / Keyboard and languages

Choose a language under Language in Settings. Auto follows the system. Reopen
programs to see the change.

In a text field, Ctrl+Space switches pinyin on or off. Type a syllable. Press
Space for the highlighted choice or type a candidate number.

Page Up and Page Down change candidate pages. Password fields use direct
input.

10 / Screenshots

On the native desktop, open Screenshot from Desktop. Choose Whole screen,
Active window or Rectangle. Click Capture.

For a rectangle, drag on the preview and choose Save. Look in ~/Pictures for
the PNG or choose Show in Files.

11 / A program stops responding or closes

Wait for any save to finish. In Task Manager select the stuck program. Choose
End task. Check the name before you confirm.

Use Force end only as a last resort. Unsaved work can be lost.

After a crash, choose Open again if offered. Otherwise start the program from
Desktop. Check the last saved file.

12 / Leaving safely

Click the power button on the right of the panel. Lock keeps your session. To
switch users, save your work and choose Log out.

Save your work. Close programs. Choose Shut down. Confirm with Shut down or
Ask to close. If you see Force exit, choose Cancel to check your work.

Wait for power off. Closing the machine window cuts power and can lose data.

13 / Alpha limits

Keep copies of important files outside this disk. Run only programs you trust.
They can read your files. Only one desktop is visible at a time. Network and
sound depend on the devices provided.

Screenshots are unavailable at login, while locked and on the Wayland desktop.
Press Ctrl+Q to close this guide.

14 / Disks

Open Disks and choose Refresh. Use the arrow keys to select a disk or a
numbered partition. Tab moves between actions. Press Enter to choose one.

Choose Mount, then enter the displayed path in Files. Close files and leave
that folder before you choose Unmount. Select the disk and choose Eject.
Wait for Done before you unplug it.

New table replaces all partitions with one empty partition. Formatting
erases the selected partition. Back up first. Check the disk name, model and
size before you choose Erase data.

You can cancel before writing starts. Keep the disk connected during writing
and flushing. If the disk disappears, refresh and check it before use.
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
Shift+Print starts a rectangle. These keys cannot reach the shell while an
ordinary application has focus. Capture is unavailable at login, on the
lock screen and in the Wayland build.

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
the terminal and give the administrator's password, which begins as your own:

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
  name or address. In the release, bare `sntp` needs an NTP server from DHCP.
  Only the test network supplies a static fallback.
- An x86 machine with a card that asks for a very large PCI window, such as a VGA
  or ivshmem device with 256 MiB, is not supported.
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
