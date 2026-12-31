# Bounded ordinary-account registry

The [login code](../apps/login), [session service](SEAT_SESSION.md) and
[administrator service](ADMIN.md) share the ordinary-account registry.
The registry stores metadata separately from the administrator's
`accounts.db`. Authentication, home creation and process credentials
are separate operations.

The independent `/etc/users.db` version 1 registry contains at most sixteen
ordinary users in at most 4096 file bytes. Each record has a canonical existing
account name, equal UID/GID in `[1000, 4294967294]`, sixteen salt bytes and
thirty-two PBKDF2-HMAC-SHA256 verifier bytes. The shared work factor is exactly
600000. Records are strictly ordered by UID; names and IDs are unique. The
actual administrator name is excluded by operation admission. Home paths are
always derived as `/home/NAME`; database bytes cannot select another home.

The canonical wire format uses lowercase hexadecimal, decimal integers without
leading zeros and exact ASCII separators and line endings:

```text
OKUSERS 1
kdf pbkdf2-hmac-sha256
rounds 600000
count 1
user alice 1000 1000 SALT_HEX_32_CHARACTERS VERIFIER_HEX_64_CHARACTERS
```

The placeholders above describe the two hexadecimal fields, not accepted
literal database content. `count 0` followed by a newline is an explicitly
empty database. Only absence of both database and staging also means empty;
empty, truncated, malformed or unsupported existing files fail closed.

`ok_users_store_open(store, administrator)` retains the observed database and
selects a complete `.users.next` only if it adds exactly one user or rotates
exactly one existing principal's credentials. All unrelated records must be
identical. Deletions, identity changes, multiple additions/rotations and identical
staging fail. `recovery_kind` and `change_index` identify the pending operation.
Opening never publishes or removes staging. Before `recover`, the caller must
authenticate the administrator for an addition, or the selected staged user with
the new credentials for a rotation. Before `add`/`stage_add`/`rotate`, the caller
must authenticate the administrator for additions and the current selected
user for self-service rotation. A named reset requires a root peer in `admind`.

The console workflow uses `stage_add`, which synchronizes the complete successor
and selects it in memory without renaming `users.db`. The caller checks that the
home name is absent before staging. After staging, it prepares and synchronizes
that exact principal's home, then calls `recover` to publish. On restart, both
login and sessiond authenticate the administrator and, under the account lock,
recheck the predecessor and exact staged ADD, sync the staging file and then
sync its directory. Only then may they create or repair the matching home.
Publication follows home completion. A root-owned 0700 directory or an already exact-owned 0700 directory
can resume this step; unrelated objects fail closed. The convenience `add` API
requires the caller to have already prepared and persisted the home.

A failed home creation during an ADD rolls back the new, empty directory
and the matching staging record under the writer lock. Cleanup checks
the exact principal, directory mode and owner. It never recurses.
Previously published users can still sign in during an interrupted ADD.
An administrator login finishes a pending addition. If the disk is full
and the home is durably absent, login drops the pending addition instead.
The console command `:canceladd` remains available for an administrator
to withdraw an addition whose home has never been created.

Both files must be root:root, mode 0600, regular, single-link files beneath
checked root-owned directories. Symlinks, FIFOs and wrong metadata fail.
Inspection reads both names without forcing a sync. After authentication,
login using a published user rechecks and syncs the observed database and
its directory under lock. A visible rename alone cannot establish that the
last publication completed its barriers. Mutation and recovery
require persistent sync before changing either name and retain the file
and directory barriers. Mutation checks the retained predecessor,
creates `.users.tmp` exclusively, checks the completed draft length and metadata, syncs
and closes the file, renames it to `.users.next` and syncs the directory.
Publication rechecks staging and predecessor, renames staging, syncs the
directory and verifies the database. A possible post-creation failure returns
`OK_USERS_STORE_UNCERTAIN`; every failed transaction poisons that store so the
caller must reopen and inspect the store before retrying. Only the next writer
reclaims a protected leftover draft under the account lock. Malformed `.users.next`
still fails closed. These rules do not claim arbitrary power-loss durability.

Keep `struct ok_users_store` in static storage: its explicit registry/read
workspace is 8392 bytes on the checked x86_64 ABI. Parsing uses one temporary
record and name spans instead of nested registry copies. Close clears the
workspace and salts/verifiers. The caller owns hidden password input, trusted
entropy, plaintext clearing, home publication and final credential readback.
Three programs open these stores: the console login, `sessiond`, which
enrolls and authenticates for the graphical login, and `admind`
([ADMIN](ADMIN.md)), which checks administrator commands and changes
passwords. The writer lock of `apps/login/lock.h` serializes them. A process holds it to open the stores and
from the first staging of a transaction to its last publication, never while a
person types; a store opened before a prompt compares its observed bytes again
inside the transaction and refuses when they changed, so a first administrator
enrolled in both places at once is published once. The console login opens both
stores again after a name and password were typed, so what the desktop changed
meanwhile counts.
PID 1 takes the same lock, without waiting, before it admits HALT, REBOOT or
POWEROFF. While an account is being written the request is answered with
`busy` and the client repeats it; an admitted request keeps the lock, and no
account write starts any more. The native personality has
no file lock call: the lock is one claim file per process in
`/run/accounts.lock`, and a claim whose process is gone is removed, so a killed
holder never leaves the store locked. Other root writers stay outside this
API's contract.

Rootfs staging and login read the same fixed accounts from
`apps/login/system_users.def`. The list includes `root` and three service
accounts. The compositor runs as `display` (71), the login screen as
`greeter` (72) and the playback mixer as `audio` (73). These services have
no records in either registry. Their names are reserved and their IDs are
below the first ordinary UID of 1000.

After publishing or confirming `users.db`, the lock holder refreshes
`/etc/passwd` and `/etc/group` for libc and programs such as `ls`, `id`,
`ps` and Python's `pwd`. Only the committed registry contributes ordinary
names. Each has its own primary group, `/home/NAME` and `/bin/sh`. The
password field is always `x`. All fixed names keep their system identities
even on older disks with a conflicting name.

Each changed file is written separately, synced and renamed at mode 0644.
Readers may see different generations across the two files during an
addition. A failed refresh leaves authentication and the committed change
intact. A later ordinary login retries both files. Edits to these derived
files are overwritten and never grant login or change credentials.

## Desktop password changes

Settings and `passwd` send the current and new passwords to `admind` after
checking the repeat entry locally. The service uses the UID from
`SO_PEERCRED` to select the account. An unknown ordinary UID still costs one
verification. A failed match incurs login's one-second monotonic delay.
Only a UID 0 peer may instead select an existing account by its canonical
name and reset it. This includes the actual administrator name chosen during
console enrollment.

The worker opens both stores under the writer lock and requires an active
administrator and no staging. It releases the lock for verification and
derivation. A new password must contain 1–128 printable ASCII bytes.
The worker takes fresh salt from `getrandom` and uses login's 600000-round
derivation. Under the lock again it reopens the stores, checks the selected
name, IDs, salt and verifier, then confirms the database and calls
`ok_users_store_rotate` or `ok_account_store_rotate`. No settings file or
session record receives a password.

A failed or unanswered request can leave the new password selected. Sign
in with it to finish a staged rotation. An interrupted addition needs the
administrator's login. The worker never discards or publishes an existing
staging file. The console's `:passwd` remains available independently.

## Hosted checks

Run `python3 tools/test_native_users.py` for actual-source hosted parser and
store controls, including independent wire fixtures, sixteen-user preservation,
strict recovery successors and syscall-failure boundaries. The test namespace
and ownership/sync seams are substitutes and establish no guest execution.

With `OK_TEST_KERNEL_SDK` set, `python3 tests/tools/test_passwd.py` also checks
the desktop clients and the worker, including a concurrent change and
interruption after staging.

## Login and session entry

The first start at the graphical login makes the administrator `root` and one
ordinary user with one password; the console's own enrollment ("Create the
first administrator") makes the administrator alone, under a name of choice.
Graphical setup stages the first user and syncs the home before selecting
root. A failed setup with no selected administrator leaves the form
available. The next enrollment, graphical or console, first reclaims
any interrupted single ADD and its empty home. After root selection
an interrupted publication can be completed by signing in as root.
For a machine with root alone, the greeter offers **Create account** alongside root login. The current root
password authorizes that first addition and becomes the new user's initial
password. A published registry or a pending change prevents a new addition
through this path. Log in as root to complete an already staged ADD.
On a [freshly installed desktop](INSTALLING.md) the first-user form also
resumes the original staged ADD. This requires the first-start marker,
no prior registry, exactly one staged user with the requested name and
the same salt and verifier as root, and authentication against the current
root password. Sessiond checks the store again under the account lock.
Publishing `/etc/users.db` ends first start and disables preference writes
through the setup helper.

The login interface exposes `:useradd` for administrator-authenticated creation
and `:passwd` for the selected account's password rotation. Ordinary sessions
require active administrator credentials. A staged ROTATE can be published only by authenticating its selected new
credentials; unrelated successful logins leave it pending. The UID allocator
starts at 1000 and skips all registry and configured service UID/GID values.
The home helper keeps `/home` root-owned, upgrades a legacy 0700 parent to 0755,
and creates private 0700 children. On subsequent console and graphical logins
the named home must still be a real directory matching the opened inode and
the account's UID and GID. Modes such as 0755 are retained. If group or others
can write, login restores 0700 on the open directory and verifies it again
before dropping privileges. Session entry closes private stores and parent
directory descriptors before setting all three GIDs, then all three UIDs. It
verifies all six values, enters the retained checked home descriptor, sets umask
0077 and executes `/bin/oksh` with fixed HOME/PATH/USER/LOGNAME and console epoch.
These are implementation contracts; native campaign evidence remains a separate
gate.

Journalled packaging imports bootstrap regular files densely so zero ELF
alignment padding does not grow an external extent tree beyond the native
checked bootstrap reader's supported profile. Only the private packaging copy
receives temporary filler bytes before `mke2fs -d`; `debugfs zap_block -f`
restores exactly the original zero blocks before metadata normalization,
byte-for-byte dump admission, Linux journal activation and read-only fsck.
Before publication, every regular file must have complete initialized inline
extents, exact size and sector accounting, and bounded nonoverlapping physical
ranges. The final read-only fsck checks filesystem checksums and allocation.
The manifest records both the explicit dense-file plan and the final inline
admission facts. Packaging also exclusively creates the private activation marker
and refuses existing files, directories and symlinks at that name. This does
not add external extent-tree support or change executable bytes.

`whoami` reads the effective UID. It prints `root` for UID 0 and an explicit
`uidN` value for other identities; it does not invent a fixed name for UID 1000
or trust USER/LOGNAME as an account authority. Public name lookup is not
provided by the protected password registry.
