# Installing ObfuscationOS

You need the live installation drive, a separate destination and a keyboard.
Use a screen of at least 1024 × 768. The live drive must be writable. Back up
the destination before starting. Disconnect drives you do not need, especially
if two have the same model and size.

## Try the installer in QEMU

For x86_64 on Linux, make a new, empty folder. Copy `start.sh` from the
matching x86_64 release into it. Copy the [live pair](#building-and-checking-the-media)
there as `kernel.bin` (the setup kernel) and `disk.img` (a writable copy
of `rootfs.setup.img`). Keep the distribution kernel elsewhere.

Run these commands in the new folder. They create a blank 256 MiB target
and attach it as a second Virtio disk. Stop if either command fails.

```sh
dd if=/dev/zero of=target.img bs=1M count=256 oflag=excl &&
  sh ./start.sh -no-reboot \
    -drive file=target.img,format=raw,if=none,id=targetdisk \
    -device virtio-blk-pci,drive=targetdisk
```

Check for `vdb` at 256 MiB. Leave `vda` alone. Follow the steps below.
**Restart** exits this machine. In another empty folder put `start.sh`,
the distribution kernel as `kernel.bin` and a copy of the verified
`target.img` as `disk.img`. Run `sh ./start.sh` there.

Avoid `-snapshot`. The developer launcher's `--extra-disk`, `--usb-storage`
and `--usb-uas` also use temporary writes for those disks.

## Install from the live desktop

1. Start the supplied installation kernel with the live drive attached.
   The **Installer** opens automatically. To open it again, click **Desktop**
   at the top left and choose **Installer** (安装器).
2. Select English or Simplified Chinese. Choose the US or UK keyboard and
   try the keys in the box. The UK option changes the ASCII punctuation keys.
   The test box shows what you type, so keep passwords out of it.
   Select a city or UTC for the live drive. This leaves the installation
   image on the destination unchanged.
3. Choose a destination. Check its name, model, capacity and contents.
   A whole drive has a name like `vdb`. A partition has a number after
   a dash, such as `nvme32n1-2`. Names can change when you move a drive.
   Virtio disks show the device type in place of a hardware model.
4. Choose how to use the space. Allow **128 MiB** for the system.

   - Choosing the whole disk replaces all partitions and data with a GPT and one
     Linux partition. Use a drive of at least **130 MiB** for the partition
     and the space around it. This also works on a blank drive.
   - **Empty** uses an existing writable Linux data partition. The installer
     reads the entire partition to make sure it contains only zero bytes.
     A formatted filesystem is already in use, even if it has no files.
   - **Free space** creates a Linux partition in the largest suitable gap on
     a GPT disk. The number in the name is the proposed partition number.
     This option needs a free table entry and 128 MiB after alignment.
     Existing partitions stay in place and keep their sizes and contents.

5. Select **Review**. Read the warning and check the destination again.
   The cursor starts in the box. Type the exact name, including any dash
   and partition number. Only a match enables **Erase and install** or
   **Create and install** for free space. Press Enter to confirm. Go back
   before confirming to change the destination.
6. Keep power and both drives connected. The percentage is for the current
   phase. The installer checks the source, writes the system and reads it
   back. It gives no time estimate. **Show log** displays the steps and
   errors. **Save log** creates `~/install.log` in the live user's home.
   Move a previous log before saving another one. Take the log with you
   before removing the live drive.
7. After **System verified and saved**, choose **Restart**. Remove the live
   drive once the machine stops. Follow [Starting the installed system](#starting-the-installed-system)
   below. The installed disk needs a separate kernel.

Use arrows to select, Tab or Shift+Tab to move between controls and Enter
to activate the focused control. Escape goes back where possible or hides
the log. F2 changes text size. F3 opens or closes the log. Ctrl+S saves it.
Ctrl+Q closes the installer while no installation is running.

## Starting the installed system

Remove the live drive and its setup kernel. Keep the installed disk first
among the system disks. The distribution kernel looks for Virtio, then NVMe,
then AHCI, then USB. On the selected partitioned disk it prefers the newest
completed installation. A restart may close the virtual machine.

Use the **matching architecture and build**. Keep a backup of the original
images. In a separate unpacked release directory, use the installed whole
disk image as writable `disk.img` next to the matching `kernel.bin`. Run
`./start.sh` on Unix or `start.cmd` on Windows. These launchers attach
`disk.img` as Virtio with 512-byte logical sectors. Keep the same sector size
as during installation. For 4096-byte sectors, use the local launcher below with
`--storage nvme --sector-size 4096`.

For a local build, set `ARCH` to the profile, `QEMU` to its full executable
path and `DISK` to the existing installed whole disk image. From the source
directory, run the following command for a debug build. Substitute `release`
for `debug` for that mode. Keep `--rootfs` and `--disk` pointed at the same
existing file and omit `--fresh`. Use `--storage nvme` or `--storage ahci`
for the corresponding controller with ordinary 512-byte sectors.

```sh
python3 scripts/qemu_desktop.py --arch "$ARCH" --qemu "$QEMU" \
  --kernel "build/$ARCH/debug/distro/kernel.bin" --rootfs "$DISK" --disk "$DISK"
```

The launcher supplies the following boot settings and the desktop devices.

| Profile | Executable | How the separate kernel starts |
| --- | --- | --- |
| i386 | `qemu-system-i386` | PC BIOS boots the first IDE drive `kernel.bin` with `-boot c -cpu max` |
| x86_64 | `qemu-system-x86_64` | PC BIOS boots the first IDE drive `kernel.bin` with `-boot c` |
| aarch64 | `qemu-system-aarch64` | `-M virt -cpu cortex-a57 -kernel kernel.bin` |
| arm32 | `qemu-system-arm` | `-M virt -cpu cortex-a15 -kernel kernel.bin` |
| rv64 | `qemu-system-riscv64` | `-M virt -bios none -kernel kernel.bin` |
| rv32 | `qemu-system-riscv32` | `-M virt -bios none -kernel kernel.bin` |
| loongarch64 | `qemu-system-loongarch64` | `-M virt -kernel kernel.bin` with QEMU 9.1 or later |
| mips | `qemu-system-mips` | `-M malta -kernel kernel.bin` |
| mips64 | `qemu-system-mips64` | `-M malta -cpu MIPS64R2-generic -kernel kernel.bin` |
| ppc | `qemu-system-ppc` | `-M ppce500 -cpu e500v2_v22 -smp 1 -accel tcg,thread=single -kernel kernel.bin` with QEMU 10.2 or later |

The system drive cannot boot by itself. No profile needs an MBR boot partition
on the system drive. Both x86 releases use a separate BIOS disk built with
the SDK's `boot/boot16.bin`. There is no UEFI loader or supported UEFI
handoff in this build. Copying `kernel.bin` to a FAT partition will not boot it.

## First start

Select the language and keyboard for the installed desktop. Choose UTC
or type the first letters of a city's English name. Use the arrows or
Page Up and Page Down to browse the bilingual list. Press Enter, then
choose a background.
Settings offers the same three backgrounds. The live drive keeps its
own choices separate.

Enter your account name and a password twice. A name has 1–31 characters,
starts with a lower-case English letter or underscore, and can also contain
digits and hyphens. Avoid `root`, `display`, `greeter` and `audio`.
The password takes 1–128 printable ASCII characters. Use a long password
you can remember. **The administrator account `root` starts with the same
password.** Keep it private. See [accounts](native-users.md) to change it.

If the image includes networking, **Use DHCP** lets the network service try
to configure the wired connection automatically. **Skip network** finishes
without enabling that service. An image without the service offers only
the skip option. You can work offline. To enable automatic networking
later on an image with the service, open **Settings → Network**. Leave
the IPv4 address and router blank. Choose **Save**, type the administrator
password and choose **Save network**. Check **Status**.

## If something goes wrong

- **Too small**, **In use** or **Unavailable** — select a different destination.
  Check connections and choose **Rescan** on the destination page or
  **Scan again** after failure. The list comes from the drives
  detected at startup. Restart the live system after attaching new hardware.
- **Image check failed** — make a fresh live drive from a trusted build.
  **Write failed.** or **Verification failed.** — check the connection and the drive,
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

The journalled ext4 filesystem fills its partition in 4 KiB blocks, up to
**128 GiB** (1,024 groups of at most 128 MiB in the kernel's durable writer).
Extra capacity in a larger partition stays unused. Newly created partitions
start and end on 1 MiB boundaries. Whole-disk installs replace the layout.
They do not securely wipe old data. The installer never moves or shrinks
partitions to make room. See [storage](STORAGE.md) for GPT and MBR support
and [console recovery](PACKAGES.md#recovery-image-and-installer) for the
package bootstrap tools. The signed I/O offset limit on i386, arm32, rv32,
mips and ppc requires the **entire target disk** to be smaller than 2 GiB.

## Building and checking the media

Follow the [desktop build instructions](RUNNING_THE_DESKTOP.md) for the
matching exported SDK, architecture, build mode and compiler ABI. Rebuild
the desktop clients, storage modules and optional network services from
the same revision. Enable `--desktop_session=y`, the durable root writer and native PID1
control. Leave startup acceptance off.
Use the ordinary desktop manifest pins, including the public package seed
for a release build. Both the native and Wayland desktop builds include
the shared setup code.

```sh
xmake -b setup_image
xmake -b distro_image
```

For a debug x86_64 build, set `B=build/x86_64/debug`. The live pair is
`$B/setup/kernel.bin` and `$B/rootfs.setup.img` (128 MiB). The desktop
tree must fit the 64 MiB seed before packing it into the live volume.
The installed system uses `$B/distro/kernel.bin`. Keep `$B/setup.desktop.img` for the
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

Use a fresh output directory for each run. Test existing empty partitions
with `--partition mbr` and `--partition gpt`. Use `--partition gap` to
create one alongside existing data. On machines with PCI storage exercise
`--storage nvme`, `--storage nvme --sector-size 4096` and `--storage ahci`.

Check the offline choice and restart by hand. Interrupt a write on disposable
media, then check for **Unfinished** and reinstall. Interrupt first start
after each choice and during enrollment, then finish and log in again.
On a larger disk, write enough files to use the second block group, sync,
restart and read them back. Shut down cleanly before running `e2fsck -fn`
on the extracted partition.

For hosted references, set `OK_TEST_DESKTOP_HOST` to a matching
`tools/build_desktop.py host` build and `OK_SETUP_PICTURES` to a new
directory outside the source tree. Run `python3 tests/tools/test_setup_tools.py`.
It renders 1024 × 768 PNG pictures in both languages and text sizes using
the toolkit fonts. Without a hosted desktop build the flow and disk models
still run. These checks do not start a guest.
