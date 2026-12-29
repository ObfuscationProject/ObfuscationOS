# Installing ObfuscationOS

You need the live installation drive, a separate destination and a keyboard.
Use a screen of at least 1024 × 768. The live drive must be writable. Back up
the destination before starting. Disconnect drives you do not need, especially
if two have the same model and size.

## Install from the live desktop

1. Start the supplied installation kernel with the live drive attached.
   The **Installer** opens automatically. To open it again, click **Desktop**
   at the top left and choose **Installer** (安装器).
2. Select English or Simplified Chinese. Choose the US or UK keyboard and
   try the keys in the box. The UK option changes the ASCII punctuation keys.
   The test box shows what you type, so keep passwords out of it.
3. Choose a destination. Check its name, model, capacity and contents.
   A whole drive has a name like `vdb`. A partition has a number after
   a dash, such as `nvme32n1-2`. Names can change when you move a drive.
   Virtio disks show the device type in place of a hardware model.
4. **Whole disk** removes access to every partition and file on that drive.
   **Empty partition** preserves the partition table and the other partitions.
   An empty partition must already exist, be writable Linux data, contain only
   zero bytes and have at least 64 MiB. This check can take time. Unallocated
   space, a newly formatted filesystem and a partition with unrecognized data
   do not count as empty. The live system is always in use.
5. Select **Review**. Read the warning and check the destination again.
   Type its exact name, including any dash and partition number, then press
   **Erase and install**. To change the destination, go back before confirming.
6. Keep power and both drives connected. The percentage is for the current
   phase. The installer checks the source, writes the system and reads it
   back. It gives no time estimate. **Show log** displays the steps and
   errors. **Save log** creates `~/install.log` in the live user's home.
   Move a previous log before saving another one. Take the log with you
   before removing the live drive.
7. After **System verified and saved**, choose **Restart**. Remove the live
   drive once the machine stops. Start the ordinary distribution kernel
   with the installed drive first in the storage order. In a virtual machine
   the operator switches the kernel and attached disks between boots.

Use arrows to select, Tab or Shift+Tab to move between controls and Enter
to activate the focused control. Escape goes back where possible or hides
the log. F2 changes text size. F3 opens or closes the log. Ctrl+S saves it.
Ctrl+Q closes the installer while no installation is running.

## First start

Select the language and keyboard for the installed desktop. Choose UTC,
Beijing, Tokyo or London for the desktop clock, then choose a background.
The installer on the live drive keeps its own choices separate.

Enter your account name and a password twice. A name has 1–31 characters,
starts with a lower-case English letter or underscore, and can also contain
digits and hyphens. Choose a name other than `root` or a service name.
The password takes 1–128 printable ASCII characters. Use a long password
you can remember. **The administrator account `root` starts with the same
password.** Keep it private. See [accounts](native-users.md) to change it.

If the image includes networking, **Use DHCP** lets the network service try
to configure the wired connection automatically. **Skip network** finishes
without enabling that service. An image without the service offers only
the skip option. You can use the desktop offline. On an image with the
service, an administrator can enable it later by removing
`/etc/okgui/offline`. Once the account has been saved, the desktop opens.

## If something goes wrong

- **Too small, in use or unavailable** — select a different destination.
  Check connections and choose **Rescan**. The list comes from the drives
  detected at startup. Restart the live system after attaching new hardware.
- **Image check failed** — make a fresh live drive from a trusted build.
  **Write or verification failed** — check the connection and the drive,
  then run the installer again. Do not boot an unverified installation.
- **Power lost during installation** — boot the live system. A destination
  marked **Unfinished** can be selected again. Review and confirm it again
  to write the system from the beginning. This cannot recover old data.
- **Power lost during first start** — boot the installed system. Continue
  at the saved step. Re-enter the same name and password if asked. A
  completed account goes to the usual sign-in screen. Setup checkpoints
  never include the password.
- If the machine cannot restart automatically, use the desktop power menu.
  Keep the drives connected until shutdown finishes.

## Media and limits

The installed filesystem is a fixed 64 MiB journalled ext4 volume. A larger
destination keeps unused space beyond it. A whole-disk installation replaces
the partition layout with the volume itself. It does not securely wipe old
data. There is no resizing, partition creation or firmware bootloader setup.
The kernel is supplied separately on all ten profiles. See [storage](STORAGE.md)
for the primary MBR and GPT formats and [console recovery](PACKAGES.md#recovery-image-and-installer)
for the package bootstrap tools. The signed I/O offset limit on i386, arm32,
rv32, mips and ppc requires the **entire target disk** to be smaller than 2 GiB.

## Building and checking the media

Follow the [desktop build instructions](RUNNING_THE_DESKTOP.md) for the
matching exported SDK, architecture, build mode and compiler ABI. Rebuild
the desktop clients, storage modules and optional network services from
the same revision. Use the durable root writer and native PID1 control.
Use the ordinary desktop manifest pins, including the public package seed
for a release build. Both the native and Wayland desktop builds include
the shared setup code.

```sh
xmake -b setup_image
xmake -b distro_image
```

For a debug x86_64 build, set `B=build/x86_64/debug`. The live pair is
`$B/setup/kernel.bin` and `$B/rootfs.setup.img` (128 MiB). The installed
system uses `$B/distro/kernel.bin`. Keep `$B/setup.desktop.img` for the
independent readback check. Use a fresh writable copy of the live medium
for each user. The live desktop is a shared, passwordless installation
session. Run only trusted programs there.

Run the following guest check with an absolute QEMU path and a new output
directory in the evidence workspace. It writes only disposable disks,
enables GUI reporting on the test copies and saves console logs and screen
captures. The installed boot ends after reaching the desktop.

```sh
python3 scripts/test_setup.py --arch x86_64 --qemu "$QEMU" \
  --setup-kernel "$B/setup/kernel.bin" --live "$B/rootfs.setup.img" \
  --payload "$B/setup.desktop.img" --kernel "$B/distro/kernel.bin" \
  --out "$EVIDENCE/setup-virtio"
```

Repeat with a fresh output directory for `--partition mbr` and
`--partition gpt`. On machines with PCI storage also exercise
`--storage nvme` and `--storage ahci`. Check the offline choice and restart by hand. Interrupt a write on disposable media,
then check for **Unfinished** and reinstall. Interrupt first start after
each choice and during enrollment, then finish and log in again.

For hosted references, set `OK_TEST_DESKTOP_HOST` to a matching
`tools/build_desktop.py host` build and `OK_SETUP_PICTURES` to a new
directory outside the source tree. Run `python3 tests/tools/test_setup.py`.
It renders 1024 × 768 PNG pictures in both languages and text sizes using
the toolkit fonts. Without a hosted desktop build the flow and disk models
still run. These checks do not start a guest.
