# Using ObfuscationOS

This is a test release. Keep a copy of your work outside the system.
Use QEMU, a program that runs a computer in a window. The desktop has
been tested on virtual machines. Real computers, their firmware, graphics,
network cards, sound devices and USB controllers are unverified.

## Choose the right image

- **Release ZIP** containing `start.sh`, `start.cmd`, `kernel.bin` and
  `disk.img` — [start it directly](#start-the-release). You need no stick
  or installer.
- **Live installation pair** containing `setup/kernel.bin` and
  `rootfs.setup.img` — use these to try the [Installer](#use-the-installer).
  You also need a separate destination and the matching
  `distro/kernel.bin` for the installed system.

For a first look use the ZIP. The profile is the kind of computer QEMU
will run. For example, the x86_64 ZIP needs `qemu-system-x86_64`. Keep
the original ZIP so you can start over.

**Neither disk image starts a PC on its own.** There is no USB firmware
installer or UEFI loader in this release. The kernel starts separately.
Writing the live volume to a stick only prepares the data part of the pair.

### Write the live volume to a stick

Skip this step for QEMU with image files. Only do this if you have a test
setup that can start the matching kernel and present the stick to it.

1. Use a spare writable stick of at least 128 MiB. Back it up.
   **Writing the image destroys the old contents.** Disconnect other
   removable drives. Check the image against its trusted checksum if supplied.
2. On Linux run `lsblk -o NAME,SIZE,MODEL,TRAN,MOUNTPOINTS` before and
   after plugging it in. Match the new device by model and capacity.
   Unmount all its partitions. Stop if you cannot identify it.
3. In a disk image writer choose `rootfs.setup.img` as the source.
   Select the **whole stick** as the destination. Check both names again.
   Write the raw image from the start of the drive. Copying the file into
   a folder will not work.
4. Let the writer finish and verify the copy. Eject the stick safely.
   Decline any offer to format it. Keep the matching setup kernel separately.

### Use the Installer

Start the setup kernel with the writable live volume and a spare target
already attached. For a virtual machine see the
[two-disk example](INSTALLING.md#try-the-installer-in-qemu).
Use a screen of at least 1024 × 768. The live desktop opens without a
password. Keep private files off it.

1. **Installer** opens automatically. If you close it, open **Desktop**
   at the top left and select **Installer**.
2. Pick a language and keyboard. Test the keys with ordinary text.
   The box shows every character. Choose a time zone for the live system.
   Type the first letters of a city or use the arrows.
3. Check the name, model and size of the destination. Selecting a whole
   disk replaces all its partitions. Allow at least 130 MiB for this.
   **Empty** means an existing Linux partition filled with zeroes.
   **Free space** creates a partition in a gap on a GPT disk.
   Both need at least 128 MiB. On i386, arm32, rv32, mips and ppc the
   entire destination disk must be smaller than 2 GiB.
   See [disk limits](INSTALLING.md#media-and-limits).
4. Choose **Review**. Check the target again. Type its exact name,
   including the partition number if shown. Choose **Erase and install**
   or **Create and install**. Leave both drives connected.
5. Wait for **System verified and saved**. Choose **Restart**. Once the
   machine stops, detach the live volume. Start the installed disk with
   the matching distribution kernel. If the installer opens again, check
   which kernel and disk you started.

### Start the release

1. Unpack the whole ZIP into a writable folder. Read `README.txt` there.
   Install the graphical QEMU it names. Use version 8.2 or newer,
   at least 9.1 for loongarch64 and 10.2 for ppc.
2. Open a terminal in that folder. On Linux or macOS run `sh ./start.sh`.
   In Windows PowerShell run `.\start.cmd`. Leave that terminal open.
   It is also the machine's serial console.
3. Work in the new graphical window. Changes are saved in `disk.img`.
   Open only one machine per disk. For a disposable session add
   `-snapshot` immediately after the script name. Everything you change
   in that session disappears when you exit.

### Move from alpha 2 to alpha 3

Use a Linux host with Python 3.10 or newer, e2fsprogs and at least 600 MiB
free after unpacking. This applies to the x86_64 release with `SYSTEM.json`
and `upgrade.pyz`. Shut down the old machine and keep its whole folder.

1. Check the new ZIP against the published checksum. Unpack into a fresh folder.
2. Copy the old `disk.img` into the **new** folder as `alpha2.img`, alongside
   the new `disk.img`. Keep both names.
3. Run `sh ./start.sh` there. After an interruption run the same command
   again. Log in with your old password and check a document and a package.

The new working pair is in `upgraded/`. Keep using the new folder's launcher.
Changed system settings under `/etc` may have a shipped copy ending in
`.new`. Review it before merging. If startup fails, keep both folders and
start the old machine from its original folder. It has no later edits
from the new machine. See [upgrade and recovery](design/UPGRADE.md).

## First start and accounts

The release opens **Create your account**. Use the button at the
lower left to change language. The release starts with a US keyboard layout.
Create your account in the graphical window. The serial console can
create an administrator alone. Leave its first prompt untouched.

Login starts in the last desktop's language. Select an account to
switch to its language. An account without a saved choice uses the
system language. If setup runs out of space, free space and retry.

After an installation you first choose language, US or UK keys, time zone
and background. Use the arrow keys and Enter. F2 changes text size.
These choices are separate from the ones on the live drive.

1. Enter a name such as `sam`. Use 1–31 characters. Start with a lower-case
   English letter or `_`. You may also use digits and `-` after that.
   The names `root`, `display`, `greeter` and `audio` are reserved.
2. Type your password twice. Use 1–128 printable ASCII characters.
   Check punctuation on your keyboard. Ctrl+U clears a password field.
   Choose **Create account**.
3. If asked, choose **Use DHCP** for automatic wired networking or
   **Skip network** to work offline. Wait for the desktop. Account
   creation can take several minutes in QEMU.

**The administrator is called `root`. Its first password is the same as
yours.** Change it separately. Open **Desktop → Terminal** and run

```sh
admin passwd root
```

Enter the original administrator password, then the new one twice.
Keep it safe. Never put a password in a command. Anyone who knows it
can use `admin`. Run only programs you trust. A program running as you
can read your files and may read what you type.

- Change your own password in **Settings → Password**. Type the old one
  and the new one twice. Choose **Change password**. You can also run
  `passwd` in Terminal. This leaves the other password unchanged.
- Next time select your name, enter your password and choose **Log in**.
  On a locked screen choose **Unlock**.
- To add a person, use the serial console at `Login:`. Type `:useradd`.
  Give the administrator name and password, then follow the prompts.
  There is room for 16 ordinary accounts. Each starts with a private home folder.
  Log out of the desktop before switching users.

## Find a program

Click **Desktop** at the top left. Scroll or use Page Down and Page Up.
Click a program or select it with the arrows and press Enter.
**Help** opens the short guide in Text Editor. Ctrl+F searches it.
Ctrl+Q closes it.

Click a window’s panel button to bring it forward. Click again to minimise.
On the default native desktop, tap Super (often the Windows key) for the
launcher. Alt+Tab switches windows when you release Alt. Super+E opens
**Files**. Super+L locks. **Settings → Desktop keys** lets you change
shortcuts. The end of Help lists the current bindings.

- **Terminal** runs shell commands. Try `pwd` to see your folder,
  `ls` to list files and `exit` to leave. Use Ctrl+Shift+C and Ctrl+Shift+V
  to copy and paste. Ctrl+C can interrupt a running command.
- **Calculator** accepts expressions. Try `0.1+0.2` and press Enter.
- **Picture Viewer** opens pictures. Scroll to zoom. Press F to fit.
  R turns the view without changing the file.
- **Music** plays WAV, FLAC, Ogg Vorbis and MP3 on the native desktop.
  Open a track in Files or press Ctrl+O in Music, type a folder path
  and press Enter. Use Up and Down to choose a track and Enter to play.
  Space pauses or resumes. Page Up and Page Down switch tracks. Left
  and Right seek five seconds. Use - and + to adjust Music's volume.
- **Screenshot** on native windows saves PNG files in your Pictures
  folder. Choose **Whole screen**, **Active window** or **Rectangle**,
  then **Capture**. For a rectangle, drag in the preview and save it.
  Capture is unavailable at login, while locked and on Wayland.
- **Logs**, **Task Manager** and **About** help identify problems.
  In Logs select the current or previous system log and press Ctrl+U.
  Enter the administrator password for one snapshot. Follow pauses.
  **Settings** changes the desktop. Reopen programs after a language
  change. This guide uses the plain program names.

## Change the time zone

Open **Settings → System → Date and time**. Search for a city in English
or Chinese and choose a row. Give the administrator password and choose
**Apply**. This saves the zone for everyone. The listed cities follow
2026 rules. To use a fixed offset, enter minutes east of UTC instead.
For example, enter `330` for UTC+05:30. Fixed offsets have no summer time.

New Terminal commands follow the system unless you set `TZ` yourself.
Some programs already running may need to be restarted.
For example, `export TZ=UTC0` keeps that shell on UTC. Run `unset TZ`
to follow the system again.

## Connect to a network

The release tries DHCP automatically. QEMU must have user networking.
The OS uses one Ethernet interface. There is no Wi-Fi setup.
The optional [wired drivers](qualification/WIRED_NICS.md) cover specific
Intel and Realtek devices. They are off in the default build.

Click the network symbol on the panel. Open **Settings → Network → Status** for addresses, routers and DNS servers. An address alone does
not tell you if a server is reachable.

- For automatic setup, leave the **IPv4** address and router blank.
  Set **IPv6** to **Auto** and clear manual entries. This also works
  after **Skip network** if the image has the network service.
- For a fixed address ask your network operator for the address, prefix,
  router and DNS server. Include the prefix, as in `192.0.2.8/24`.
  That is an example. A manual DNS server overrides automatic DNS.
- Choose the **Save** tab, enter the administrator password and choose
  **Save network**. This affects everyone and survives restart.
  Check **Status** again. Saving does not guarantee a connection.
- **Settings → System → Network** is a different page. Use **Apply**
  there to try a temporary IPv4 or DNS change. A restart clears it.

## Make and move files

Your home is `/home/NAME`, where `NAME` is your account name.

1. Open **Text Editor**. The launcher opens `notes.txt`. Press Ctrl+T for
   a new tab. Type a few words. Press Ctrl+S, enter a filename in the
   path field and press Enter. Ctrl+Shift+S saves under another name.
   Wait for the save to finish. Text files can be up to 10 MiB.
   Saving a file with several hard links updates all its names. If the
   editor cannot protect the old text, use Ctrl+Shift+S with a new name.
   After an interruption check for a hidden `.okedit-backup-` file
   beside the document. Keep it until you have verified your text.
2. Open **Files**. Alt+Home takes you home. Double-click a folder or
   file to open it. Backspace goes up. Ctrl+L lets you enter a path.
   Ctrl+H shows hidden names. Ctrl+R refreshes the list.
3. To make a folder press Ctrl+N. Replace any text in the name field.
   Press F7. To rename an item, select it first. Press Ctrl+N, replace
   its name and press F2. Esc returns focus to the file list.
4. Select a file in the list. Use Ctrl+C to copy or Ctrl+X to move. Open the
   destination **in the same Files window**. Press Ctrl+V. If a name
   is taken, choose **Keep both** to avoid replacing the other file.
5. Press Delete. Read the question. Press Delete again to move the
   item to **Trash**.
   If Trash fails, another Delete can erase the file permanently.
   Esc cancels. Ctrl+T opens Trash. Select an item and press Enter to
   restore it. **Empty** discards the contents permanently.

## Use a data stick

The standard launchers do not pass a real stick through to the guest.
Plugging it into your computer does not make it appear in Files.
The [developer launcher](RUNNING_THE_DESKTOP.md#start) can attach a USB
disk image on i386, x86_64, loongarch64, mips, mips64 and ppc.
Its `--usb-storage` and `--usb-uas` options discard writes on exit.
Do not use them for backups. The aarch64, arm32, rv64 and rv32 boards
lack the PCI mapping for this USB controller.

A supported USB disk can be connected before or after start. A notice
offers **Open** and **Eject**. Use a spare drive. Only one removable volume can be mounted at once.

1. Open **Disks**. Choose **Refresh**. Check the model and size.
   Select the partition, or the disk itself for a volume without partitions.
2. Choose **Mount**. In **Files** press Ctrl+L and enter the path shown
   by Disks, for example `/media/usb0`. Press Enter.
3. Finish copying. Close files, leave the folder in Files and in Terminal,
   then choose **Unmount** in Disks. Select the disk row and choose
   **Eject**. Wait for **Done** before unplugging it.
4. Plug the stick in again to use it again. For a card reader that
   stays connected, unmount before changing cards. Then refresh.

Only some FAT32, exFAT and non-journalled ext4 volumes work.
ISO 9660 is read-only where supported. See [format limits](STORAGE.md#filesystem-support).
**New table…** replaces all partitions. Formatting erases a partition.
Neither is needed to open a supported volume. Cancel if unsure.

## Install and update programs

The release includes a signed offline catalogue. Development images may
lack packages. **Package Manager** shows what this image can install.

1. Choose **Available**. Ctrl+F searches. Select a row and choose
   **Install**. Review the name, version, space and any download.
2. Choose **Continue**, give the administrator password and choose
   **Apply**. Wait for the result. **Stop safely** keeps completed changes.
3. Look in **Desktop** for a new launcher. Some packages only add
   commands. Run those by name in Terminal. **Installed** lists installed
   packages and offers **Remove** where allowed.

**Reload** (F5) reads the local list. There is no default online server.
If you have a compatible signed repository, replace `HOST/PATH` with its
HTTP directory and run

```sh
admin pkg -r http://HOST/PATH update
```

This fetches the index. It does not upgrade programs. Reload the list.
Use **Check online** for later refreshes. On **Updates**, select one
package and choose **Update**. **Update all** includes hidden search
results. Check the list before continuing.

In Terminal replace `NAME` with a package name.

| Command | What it does |
| --- | --- |
| `pkg search` | List the catalogue |
| `pkg list` | List installed packages |
| `admin pkg install NAME` | Install one package |
| `admin pkg update` | Refresh the saved online index |
| `admin pkg upgrade NAME` | Upgrade an installed package |
| `pkg verify NAME` | Check installed files |
| `admin pkg rollback NAME` | Return to the previous version if retained |
| `admin pkg remove NAME` | Remove the package |

These commands update packages. For a new OS release, shut down first.
Copy the old `disk.img` and `kernel.bin` together to a safe place. Unpack
the new release in another folder. Keep its kernel and disk together.
For a supported pair follow [the import steps](#move-from-alpha-2-to-alpha-3).

## Language and Chinese input

Choose English, 中文 or **Auto** under **Language** in **Settings**.
Auto follows the system. Reopen programs. The input method is separate.

1. Click in Text Editor. Press Ctrl+Space to switch to pinyin.
2. Type `nihao`. Choose a candidate by number (1–7) or press Space for
   the highlighted one. Up and Down change the highlight. Page Up and
   Page Down or - and = turn pages. Home and End jump to the first and
   last choices.
3. Use `v` for ü and an apostrophe to separate syllables, as in `xi'an`.
   Esc cancels the spelling. Enter keeps the letters. Ctrl+Space switches
   back. A capital starts a literal word, so you can type `Linux` followed
   by a comma and continue in Chinese.

These shortcuts work in Chinese mode for the rest of the session.

| Keys | Effect |
| --- | --- |
| Ctrl+Alt+I | Toggle initials, initially on. Try `nh` for 你好 or `zhg` for 中国. |
| Ctrl+Alt+F | Toggle fuzzy spelling, initially off. Try `zongguo` for 中国. |
| Ctrl+Alt+L | Pause or resume learning. Existing words remain available. |
| Ctrl+Shift+Delete | With no spelling in progress, clear all learned words. This cannot be undone. |
| Ctrl+. | Switch Chinese and ASCII punctuation. |
| Shift+Space | Switch half and full width for literal letters, numbers, symbols and spaces. |

The candidate footer shows the page and changes from the defaults.
The engine remembers up to 4096 words of up to eight characters each in
`$HOME/.config/okgui/pinyin-learned`. Wait for the save or log out normally
after clearing. Damaged files previously set aside as `.bad` are separate.

Password boxes use direct keys. In native Terminal, Ctrl+Shift+P toggles
private input. Use it before entering secrets in programs that cannot
signal a hidden prompt. Wayland Terminal sends shell input directly.

## Leave safely

Save work, finish package changes and eject removable disks. Open the
power menu at the top right. **Lock** keeps your session. **Log out**
returns to login. **Restart** starts again. **Shut down** turns off the
machine where supported.

**Cancel** starts selected. Choose **Ask to close** if offered. Check
each window for unsaved work. A second warning may appear even when the
panel is empty. Choose **Cancel** to go back. Choose **Force exit** only
when you are ready to lose any unsaved work.
Wait for shutdown. Closing the QEMU window cuts power.

## If something goes wrong

| Problem | What to try |
| --- | --- |
| The launcher stops | Read its message. Check the QEMU version, graphical display support and both image files. Close any other machine using the disk. |
| Login fails | Check the selected name and keyboard. Clear the field with Ctrl+U. After an interrupted change try the new password. An administrator can use `admin passwd NAME` to reset another account. |
| Only `root` appears after an interrupted setup | Choose **Create account** if offered. Use the existing root password twice. For a pending account change see [account recovery](native-users.md#login-and-session-entry). |
| Setup stopped | Resume with the same name and password. For an unfinished disk installation see [installer recovery](INSTALLING.md#if-something-goes-wrong). |
| No network | Check the launcher for an offline message. Wait for DHCP. Check **Status** and try `ip addr` and `ip route` in Terminal if installed. |
| Wrong time | Check **Settings → System → Date and time**. **Sync now** needs a configured time server. With a reachable server use `admin sntp SERVER`. The initial clock can be wrong on ppc and loongarch64. See [Change the time zone](#change-the-time-zone). |
| No sound | The launcher falls back to silence if QEMU cannot use host audio. On RISC-V set `OK_OFFLINE=1` before starting for sound. Check **Settings → Sound** and try **Test sound**. |
| An app hangs or closes | Let saves finish. Check the name in **Task Manager** before **End task**. Use **Force end** only if you can lose the work. After a crash try **Open again** and check the saved file. |
| A stick is missing or busy | Check boot attachment and format. Close programs using the drive. Refresh Disks. If unmount fails, keep the drive connected. |
| A package change was interrupted | Use **Repair** if offered. If startup allows only the serial login, log in as the administrator, run `pkg recover` and check the result before rebooting. |

For the release number, read `VERSION_ID` in **About** below the
introduction. For a fault report, include that version, machine profile,
QEMU version, steps and exact error. Remove private data from any excerpt. Never
publish passwords, disk images or complete console logs.
