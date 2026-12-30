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
2. Unpack the whole package. Open a terminal in the extracted folder and run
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

Use
---

- Click Desktop on the left of the panel. Open Help for the handbook.
  Page Up and Page Down move through the launcher. It includes Terminal,
  Files, Text Editor, Settings, Task Manager, Logs, Calculator, Screenshot,
  Picture Viewer, Disks, Package Manager and About.
- Ctrl+Space switches pinyin input on and off.
- Ctrl+C and Ctrl+V copy and paste; in the terminal, with Shift as well.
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
If recovery fails at boot, log in on the console and run `pkg recover`
before using installed programs.

Known limits
------------

- It was tested in QEMU only, with one processor and the devices the scripts
  give it. Other devices, and real computers, are not supported yet.
- A program you start can do all that you can: read your files, and read what
  you type in a terminal, the administrator's password included.
- The launchers start without a sound device. Expect no web browser,
  printing or graphics acceleration.
- The display starts at 1024x768. See Display in Settings for available sizes.
- The network is IPv4 and IPv6 over QEMU's own network. Programs cannot reach
  servers on the machine itself (localhost) yet. Without QEMU user
  networking the machine starts offline.
- Writing much data at once can stop the picture for a moment.
- On the ppc and loongarch64 machines the clock starts wrong. With working
  networking, run `admin sntp SERVER` in Terminal, replacing
  SERVER with a reachable NTP host name or address. Bare `sntp` uses a
  server supplied by DHCP, if available.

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
