# Running a command as the administrator

On a fresh desktop image, creating the first ordinary account also sets
the initial password for `root` (UID 0). The desktop runs as the ordinary
user. Anyone who knows the administrator password can use `admin`.
The installation example assumes a catalogue that contains Python.

```sh
admin pkg install python      # one command
admin                         # a shell; `exit` leaves it
```

## Disk requests

The ordinary user's Disks and `diskctl` connect to `/run/admin.sock` and
check for a root peer. The exact line `OKADMIN1 DISKS` selects a fixed
`/bin/disk-worker` process with the accepted socket as descriptor zero.
It takes no command arguments from the client. The worker verifies its
own effective UID and the socket peer. Ordinary users can list disks.
For changes the worker asks `sessiond` for `OKSESS1 LIST` and requires
the peer UID to own the active seat. It checks again after confirmation.
These operations need no administrator password. Any process running as
that user can request them. Confirmation in the client guards against
mistakes.

The local `OKD1` protocol in `apps/disks/protocol.h` uses native byte order,
a 48-byte request and 208-byte replies. After Ready, send one operation,
disk name, partition number and review generation. List leaves all target
fields empty. The worker alone chooses the device, extent, mount path and
owner. Each row or progress event precedes the final result. Only Confirm
expects an extra byte. A missing reply or anything other than `Y` within
ten seconds cancels before writing. A dropped connection during a write
does not guarantee cancellation. Refresh to check the outcome.

## Changing passwords

At first both accounts have the same password. Change yours in **Settings →
Password** or run `passwd` in Terminal. Enter your current password, then
the new password twice. Use 1–128 printable ASCII characters. Check the selected
keyboard layout. The change applies to your next unlock or login. The administrator
keeps the original password until changed separately.

Run `admin passwd NAME` to reset a named account, including `admin passwd root`
for the first administrator on a desktop installation. Give `admin` the
administrator's password, then enter the replacement twice. A reset needs
no password from the target user. An existing root shell can run `passwd NAME`
directly. Never put a password on the command line.

If saving is interrupted, try the new password at login. A login completes
a staged change. The console's `:passwd` still works with the selected
account's current password.

## Behaviour

- `admin` asks for the password on its terminal, without echo, up to three
  times. Enter alone, Ctrl+C or Ctrl+D gives up. A check takes about as long
  as a login; after one second it says that it is working on it.
- The command starts in the caller's working directory with `HOME=/root`,
  `USER` and `LOGNAME` `root`, `PATH=/bin:/usr/pkg/bin`, the caller's `TERM`
  and nothing else of the caller's environment, umask 022. A name without a
  slash is looked for in that `PATH` only.
- It has a terminal of its own. `admin` carries bytes and the window's size
  between it and the terminal it was started in, so full-screen programs work.
- Ended by a signal (SIGTERM, SIGHUP), `admin` puts its terminal back as it
  was before it goes.
- When the command ends, whatever it left in the background ends too. The same
  happens when `admin` is gone, for instance because its window was closed:
  first SIGHUP, three seconds later the kernel's kill of the whole job.
- Run as the administrator, `admin COMMAND` just runs the command.

| Status | Meaning |
| --- | --- |
| the command's | 128 + N when signal N ended it |
| 126, 127 | the command cannot be started, is not there |
| 125 | `admin` or the service failed, or the output could not be written; a sentence says how |
| 2 | wrong usage |
| 1 | no password was given or none was right |

## How it works

No file of the system has a set-id bit, and `admin` has no rights of its own.
It is a musl program of the desktop build (`tools/build_desktop.py`). `admind` is
a native one, as `login` and `sessiond` are. It shares their account stores and
needs the kernel's process jobs.
`admind` is a service that PID 1 starts as root (`config/services-desktop.conf`).
It listens on `/run/admin.sock`; the kernel names the peer (`SO_PEERCRED`).
System users (UID 1–999) are refused. Each connection gets a worker process,
at most 16 and at most four per user; more are answered with `busy`.

For a command, the worker reads the administrator's account under the lock,
checks the password without the lock and reads the store again before accepting
the result. A wrong password is answered a second after the check. A pending
administrator change must be completed by login before `admin` can run commands.

`admin` opens a pseudo-terminal and names its number. The worker accepts it
only if it is a terminal device that belongs to the caller, makes it the
controlling terminal of a new kernel session and starts the command there, in a
kernel job that is killed with its last descriptor. The descriptor is the
worker's alone, so a worker that dies takes the command along.

The protocol is in `apps/admind/protocol.h`: `AUTH`, then `RUN` with the
working directory, the terminal type and the arguments, then `EXIT`. The log
gets `OK_ADMIN event=authenticate|refused|ended` with the caller's UID, never
the command or the password.

[Package Manager](DESKTOP_APPS.md#wlpkg-appsguipackages) uses AUTH and RUN
for one reviewed change. It checks the service peer is UID 0 before sending
the password. A masked field accepts direct keys only. Losing focus clears
the field, and submission wipes it and the encoded request. The window
reports no keys or password frames. RUN names `/bin/pkg` with fixed options
and package selections. Repair uses `/bin/pkg --records recover` after the
same review and password check. The client resumes partial RUN writes
when the socket is writable. The private terminal only receives a stop request.
No shell or password argument is involved.

Settings and `passwd` use a separate one-request exchange on that socket.
`PASSWD` has no account selector. The worker looks up the peer UID and checks
the current password. Only a UID 0 peer may use `RESET` with a name. In
`admin passwd NAME` the command started by `admin` is that peer. Neither
request grants command execution. Both return just `OK` or an error code.
[Account transactions](native-users.md) describe the lock, verification and
recovery rules.

## Desktop controls

The **Network** button on the Settings home page saves policy through
an authenticated RUN of `/bin/netd --configure`. See [the network arguments](qualification/astra-net6os.md).
Task Manager and the **System** pages of Settings send one OKADMIN1 CONTROL line with secret=HEX
and a single request. A root peer uses secret=-. Other users must give
the administrator password, with the same verification, store recheck and
denial delay as AUTH. The worker clears the secret before forwarding.
It accepts PID1 START or STOP, netd address selection, timed ZONE or SYNC
and resolved DNS. It connects to fixed root services and waits for
acceptance. This path has no terminal, command line or reusable grant.
The GUI clears secrets on focus loss and submission and excludes password
keystrokes and frame digests from replay.

The worker checks that the requesting window is still connected after
authentication. For STOP, admind returns `ERROR code=required` before
contacting PID 1 for the administrator broker (`admind`), the desktop
chain (`devd`, `seatd`, `sessiond`, `compositor`) and the recovery console
(`console`). It also reserves `init` and `pid1`. PID 1 itself has no row in
the desktop service graph. This keeps a way to restart services available.
START and the root console's direct `service-ctl` interface are unchanged.

Logs uses `OKADMIN1 CONTROL secret=HEX LOG CURRENT` or
`OKADMIN1 CONTROL secret=HEX LOG PREVIOUS` with one final newline.
Each request authenticates separately. Only UID 0 can use `-`.
The worker accepts no path, offset, count or extra argument. It opens
`/var/log/system.log` or `/var/log/system.prev` without following links,
checks protected root-owned directories (0700 for log) and requires a
single-link regular root:root file of mode 0600 and size 0–8192.
Success returns the four bytes `LOG1`, a two-byte big-endian length and
exactly that many bytes. Failure returns the standard error line.

Keep the connection open for the reply. An explicit refusal reports
failure. A lost or invalid reply after submission can leave the outcome
unknown (`ERROR code=uncertain`). Check the current state before retrying.

## Limits

- It protects the system from mistakes and from other accounts, not from the
  caller's own programs. One of those can imitate the prompt, read the
  terminal, or type into the administrator's shell.
- The rule is the password, as with `su`. There are no roles, no list of allowed
  commands and no time during which the password is remembered.
- Only the desktop's image has it. Elsewhere log in as the administrator on the
  console.
- Programs with windows cannot be started with it: the session's display belongs
  to the ordinary user.
- A hidden prompt *inside* an administrator's shell is not recognised as one by the
  pinyin input method, because the outer terminal passes bytes only. Type
  passwords in English mode there. Direct `admin passwd NAME` keeps the
  outer terminal in hidden line mode for the reset.
- Killed with SIGKILL, `admin` cannot restore its terminal, which then stays in
  raw mode. Close that window.
- Job control stops (Ctrl+Z) are off for `admin COMMAND`; in the shell
  that `admin` alone opens they work.

## Tests

`tests/tools/test_admin_protocol.py` checks the protocol. With
`OK_TEST_KERNEL_SDK` pointing at a debug SDK, `tests/tools/test_passwd.py`
checks the clients, worker and store transactions with hosted peers.
`scripts/test_desktop_workflow.py` uses `admin` in the terminal of the running
desktop. It checks a wrong and a right password, command status, a shell,
an interrupted client, changes from Settings and Terminal, and a named reset. It ends the compositor through `admin` on the second boot.
