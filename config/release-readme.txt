ObfuscationOS @VERSION@ (@ARCH@)
================================

An operating system with its own kernel, desktop and programs. This is a test
release: it runs in QEMU, it will have faults, and nothing on its disk should be
the only copy of anything. Do not put it on a real computer.

Start
-----

1. Install QEMU. The program needed is @QEMU@. This package was tested with
   QEMU @QEMU_VERSION@.
     Debian, Ubuntu:  sudo apt install qemu-system
     Fedora:          sudo dnf install qemu
     Arch:            sudo pacman -S qemu-full
     macOS:           brew install qemu
     Windows:         https://www.qemu.org/download/#windows
2. Unpack this package and run start.sh (Linux, macOS) or start.cmd (Windows).
3. A window opens. The first start asks for a name and a password, twice. The
   button at the lower left of that screen switches to Chinese.

The machine needs 512 MB of memory. The terminal that ran the script is its
serial console, with a login of its own. disk.img is the machine's disk: what
you do is kept there. Unpack the package again to start over.

Use
---

- "Desktop" at the left of the panel opens the programs: Terminal, Files, Text
  Editor, Settings, Task Manager and Logs.
- Ctrl+Space switches pinyin input on and off.
- Ctrl+C and Ctrl+V copy and paste; in the terminal, with Shift as well.
- The button at the right of the panel locks, logs out, restarts and shuts down.
  Shut down there: closing the window is like pulling the plug.

Known limits
------------

- It was tested in QEMU only, with one processor and the devices the scripts
  give it. Other devices, and real computers, are not supported yet.
- The first account is the administrator (root). There is no other separation
  between you and the system in it.
- There is no web browser, no sound, no printing and no graphics acceleration.
- The screen has one size, 1024x768.
- The network is IPv4 and IPv6 over QEMU's own network. Programs cannot reach
  servers on the machine itself (localhost) yet.
- Writing much data at once can stop the picture for a moment.
- On the ppc and loongarch64 machines the clock starts wrong. `sntp` in the
  terminal sets it from the network.

Report a fault
--------------

https://github.com/ObfuscationProject/ObfuscationOS/issues
Say which package you ran, your QEMU version, what you did and what happened,
and add what the terminal printed.

Licences and source
-------------------

The kernel, the desktop and the system's own programs are free software under
the GNU General Public License, version 3 (LICENSES/ObfuscationOS). LICENSES
holds the licences of the other software in this package and SOURCES.txt lists
it. The complete source is in the file ObfuscationOS-@VERSION@-sources.tar, which
is published beside this package, and was built from:

  @KERNEL@
  @OS@

There is no warranty.
