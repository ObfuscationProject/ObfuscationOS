# Running a command as the administrator

The first start makes two accounts: the administrator `root` (UID 0) and the
ordinary account of the person at the machine. The desktop runs as the
ordinary account. `admin` runs one command as the administrator for whoever
knows the administrator's password:

```sh
admin pkg install python      # one command
admin                         # a shell; `exit` leaves it
```

At first both accounts have the same password. `:passwd` at the console's
login prompt changes that of either.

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
a native one, as `login` and `sessiond` are: it reads their account store and
needs the kernel's process jobs.
`admind` is a service that PID 1 starts as root (`config/services-desktop.conf`).
It listens on `/run/admin.sock`; the kernel names the peer (`SO_PEERCRED`).
System users (UID 1–999) are refused. Each connection gets a worker process,
at most 16 and at most four per user; more are answered with `busy`.

The worker reads the account store under its lock, never writes it, derives
the password without the lock and reads the store again before it believes the
result. A wrong password is answered a second after the check. While an
account change is unfinished nobody becomes the administrator this way: a login
completes the change first.

`admin` opens a pseudo-terminal and names its number. The worker accepts it
only if it is a terminal device that belongs to the caller, makes it the
controlling terminal of a new kernel session and starts the command there, in a
kernel job that is killed with its last descriptor. The descriptor is the
worker's alone, so a worker that dies takes the command along.

The protocol is in `apps/admind/protocol.h`: `AUTH`, then `RUN` with the
working directory, the terminal type and the arguments, then `EXIT`. The log
gets `OK_ADMIN event=authenticate|refused|ended` with the caller's UID, never
the command or the password.

## Limits

- It protects the system from mistakes and from other accounts, not from the
  caller's own programs. One of those can imitate the prompt, read the
  terminal, or type into the administrator's shell.
- The rule is the password, as with `su`. There are no roles, no list of allowed
  commands and no time during which the password is remembered.
- Only the desktop's image has it. Elsewhere log in as the administrator on the
  console.
- Logs shows an ordinary user that the system log is the administrator's.
  `admin cat /var/log/system.log` prints its records as they are stored.
- Programs with windows cannot be started with it: the session's display belongs
  to the ordinary user.
- A hidden prompt *inside* an administrator's shell is not recognised as one by the
  pinyin input method, because the outer terminal passes bytes only. Type
  passwords in English mode there.
- Killed with SIGKILL, `admin` cannot restore its terminal, which then stays in
  raw mode. Close that window.
- Job control stops (Ctrl+Z) are off for `admin COMMAND`; in the shell
  that `admin` alone opens they work.

## Tests

`tests/tools/test_admin_protocol.py` checks the protocol (scope=model).
`scripts/test_desktop_workflow.py` uses `admin` in the terminal of the running
desktop: a wrong and a right password, the status, a shell, and a client that is
ended while its command runs. It ends the compositor through `admin` on the second boot.
