ObfuscationOS @VERSION@ (@ARCH@)
================================

An operating system with its own kernel, desktop and programs. This is a test
release: it runs in QEMU, it will have faults, and nothing on its disk should be
the only copy of anything. Do not put it on a real computer.

Start
-----

1. Install a graphical build of @QEMU@ with GTK, SDL or Cocoa.
   The launcher requires QEMU @MIN@ or newer. Tested with QEMU @QEMU_VERSION@.
     Debian, Ubuntu:  sudo apt install qemu-system
     Fedora:          sudo dnf install qemu
     Arch:            sudo pacman -S qemu-full
     macOS:           brew install qemu
     Windows:         https://www.qemu.org/download/#windows
   A distribution may supply an older one: check with @QEMU@ --version.
2. Unpack the whole package into a new folder. Keep the old folder intact.
   If you have an alpha 2 disk, read "Upgrade" below before starting.
   Open a terminal in the extracted folder and run
     Linux or macOS       sh ./start.sh
     Windows PowerShell   .\start.cmd
     Command Prompt       start.cmd
   To choose another executable, set the QEMU environment variable to its
   full path without flags. For example, on Linux or macOS run
     QEMU="/path/to/@QEMU@" sh ./start.sh
3. A window opens. The first start asks for a name and a password, twice. The
   name takes 1 to 31 characters. Start with a-z or _ and continue with
   a-z, 0-9, _ or -.
   The names root, display, greeter and audio are reserved.
   This is your own account. The administrator, root, starts with the same
   password. If you create the first account at the serial console instead, it
   is an administrator; add an ordinary one there with `:useradd`.
   The desktop uses a US keyboard layout. Passwords use 1 to 128 ASCII
   characters without pinyin input. Check punctuation if
   your keyboard has another layout. Ctrl+U clears the password field.
   The lower-left button switches to Chinese. Account creation can take
   several minutes under emulation. After creation the serial console
   switches to Login automatically.

The machine needs @RAM@ of memory. The terminal that ran the script is its
serial console, with a login of its own. disk.img is the machine's disk: what
you do is kept there. Keep it writable and run only one instance per disk.
For a temporary session put -snapshot first after the script name. Changes
are discarded on exit. Unpack a fresh copy to start over.

Upgrade
-------

Only for alpha 3 packages with SYSTEM.json and upgrade.pyz. On Linux use
Python 3.10+, e2fsprogs and 600 MiB free. Check the ZIP checksum first.
Shut down alpha 2. Copy its disk.img into this fresh folder as alpha2.img
beside disk.img. Run sh ./start.sh. After an interruption run it again.
Log in with your old password. Back up upgraded/disk.img and its kernel.bin.
Keep the old folder for recovery. Check any .new files in /etc.

仅适用于含 SYSTEM.json 和 upgrade.pyz 的 alpha 3 版本。请先校验压缩包。
在 Linux 上安装 Python 3.10 或更高版本和 e2fsprogs，预留 600 MiB 空间。
关闭 alpha 2，保留原文件夹。把旧 disk.img 复制到新解压的文件夹中，
命名为 alpha2.img，与新 disk.img 并排。运行 sh ./start.sh。
如遇中断，请再次运行。用原密码登录。请备份 upgraded 文件夹。

@PROCESSORS@

Use
---

- Click Desktop on the left of the panel. Open Help for the handbook.
  Ctrl+F searches all topics. F3 finds the next match. Esc ends search.
  For help with a built-in program, right-click it in Desktop and choose Help.
  在“桌面”菜单中右击程序，选择“帮助”即可查看用法。
  按 Ctrl+F 搜索，F3 查找下一处，Esc 退出查找。
  Page Up and Page Down move through the launcher. It includes Terminal,
  Files, Text Editor, Settings, Task Manager, Logs, Calculator, Screenshot,
  Picture Viewer, Music, Disks, Clock, Package Manager and About.
- Ctrl+Space switches pinyin input on and off.
- Ctrl+C and Ctrl+V copy and paste; in the terminal, with Shift as well.
- `admin COMMAND` in the terminal runs a command as the administrator, `admin`
  alone a shell.
- The button at the right of the panel locks, logs out, restarts and shuts down.
  Shut down there: closing the window is like pulling the plug.

Changing passwords
------------------

Open Settings, choose Password, or run passwd in Terminal. Enter your
current password, then the new one twice. Use 1 to 128 printable ASCII
characters. Your next unlock or login uses the new password. If saving
was interrupted, try the new password at login.

The administrator (root) starts with the same password as the first user.
Changing yours leaves root's password alone. Run admin passwd root to
change it, or admin passwd NAME to reset another account. Enter the
administrator's password, then the new password twice. Never put a
password in the command itself.

Installing programs
-------------------

Run `pkg search` to see the signed offline catalogue. `admin pkg install NAME`
asks for the administrator's password and installs a program; `pkg verify NAME`
checks it. `admin pkg upgrade`, `admin pkg rollback NAME` and
`admin pkg remove NAME` work in the same way. For a compatible signed repository
use `admin pkg -r URL update` with its HTTP directory URL. Subsequent
`admin pkg update` refreshes that index.
If recovery fails at boot, only the serial console starts. Log in there as
root, run `pkg recover` and then `service-ctl reboot`.

Known limits
------------

- The supported setup uses one processor in QEMU with the supplied devices.
  Other devices, and real computers, are not supported yet.
- A program you start can do all that you can: read your files, and read what
  you type in a terminal, the administrator's password included.
- Open WAV, FLAC, MP3 or Ogg Vorbis in Files. In Music use Ctrl+O to add
  a folder, Space to pause and Left or Right to seek.
- The launchers use Virtio sound when available and fall back to silence
  when no host audio backend starts. On rv32 and rv64 the network uses
  the last device slot. Set OK_OFFLINE=1 before starting for sound there.
- Expect no web browser, printing or graphics acceleration.
- The display starts at 1024x768. See Display in Settings for available sizes.
- The network is IPv4 and IPv6 over QEMU's own network. Without QEMU user
  networking the machine starts offline.
- Pinyin input stays out of an ordinary hidden password prompt. Within an
  administrator's shell, a remote login or a program that reads single keys it
  does not: press Ctrl+Shift+P first, the title then says "Private input".
- Only the administrator may read the system's log: `admin cat
  /var/log/system.log`.
- If making an account is interrupted, log in again as an administrator at the
  console to finish it. If its home folder could not be made, for example on a
  full disk, `:canceladd` at the login prompt takes the account back.
- Writing much data at once can stop the picture for a moment.
- `admin` cannot start programs with windows. The login screen uses the
  system's language; `admin desktop-settings locale en` (or `zh`) changes it.
- If the clock is wrong, run `admin sntp SERVER` in Terminal, replacing SERVER
  with a reachable NTP host name or address. `admin sntp` alone uses a server
  supplied by DHCP, if there is one.

Report a fault
--------------

https://github.com/ObfuscationProject/ObfuscationOS/issues
Say which package you ran, your QEMU version, what you did and what happened,
and include only a short excerpt of the serial console that you have
reviewed and redacted. Remove names, passwords and other private data.
Never post a qualification log or a disk image.

Licences and source
-------------------

The kernel, the desktop and the system's own programs are free software under
the GNU General Public License, version 3 (LICENSES/ObfuscationOS). LICENSES
holds the third-party notices. ObfuscationOS-@VERSION@-sources.tar, published
beside this package, contains the third-party inputs listed as included in
SOURCES.txt and the two repositories at these commits:

  @KERNEL@
  @OS@

The toolchain supplies libgcc separately. Its source is outside this archive.
See SOURCES.txt for its GCC version, terms and source URL.

There is no warranty.
