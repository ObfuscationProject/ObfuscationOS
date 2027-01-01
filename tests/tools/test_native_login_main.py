"""Hosted login control flow with injected OS/store boundaries and real PBKDF2.

The store, input, process, entropy and exec backends are deterministic stand-ins.
These tests do not establish guest execution, storage recovery or durability.
"""
from pathlib import Path
import ctypes
import hashlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

BACKEND = r'''
#include "accounts.h"
#include "input.h"
#include "store.h"
#include "users_store.h"
#include "home.h"
#include "lock.h"
#include "register.h"
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <time.h>

enum {
 RANDOM_INTERRUPTED_PARTIAL = 1, RANDOM_UNAVAILABLE = 2, RANDOM_PARTIAL_ERROR = 4,
 RANDOM_ZERO = 8, VERIFY_ERROR = 16, DERIVE_ERROR = 32,
 ACTIVE_ERROR = 128, RECOVER_ERROR = 256, STORE_CLOSE_ERROR = 512,
 HOME_OPEN_ERROR = 1024, HOME_MODE_ERROR = 2048, HOME_CHDIR_ERROR = 4096,
 HOME_CLOSE_ERROR = 8192, FINAL_FLUSH_ERROR = 16384, EXEC_ERROR = 32768,
 PID_ERROR = 65536, CREDENTIAL_ERROR = 131072, STDIO_ERROR = 262144,
 CLOCK_ERROR = 524288, SLEEP_ERROR = 1048576, SLEEP_INTERRUPTED = 2097152,
 ROTATE_ERROR = 4194304, RANDOM_OVERCOUNT = 8388608, VERIFY_NONBOOLEAN = 16777216,
 FINAL_IDENTITY_ERROR = 33554432, RECOVER_SELECTED_B = 67108864
};
static unsigned options;
static int user_mode, user_failures, users_live;
static uint32_t session_uid;
enum { USERS_OPEN_ERROR=1, USERS_STAGE_ERROR=2, USERS_HOME_ERROR=4,
 USERS_RECOVER_ERROR=8, USERS_ROTATE_ERROR=16, USERS_CLOSE_ERROR=32,
 USERS_ENTER_ERROR=64, USERS_UID_ERROR=128, USERS_AVAILABLE_ERROR=256 };
void login_main_users(int mode, int failures) { user_mode=mode; user_failures=failures; }

static int initial_state, initial_recovering, opening_error;
static unsigned char expected[32];
static unsigned char rotation_salt[16], rotation_verifier[32], rotated_salt[16], rotated_verifier[32];
static char events[1024], output[8192], names[64], shell_env[256], prompts[4096], failed_write[256];
static size_t event_count, output_count, input_index, input_count, random_used;
static size_t prompt_count;
static int random_calls, verify_calls, derives, commits, recoveries, rotations, close_calls;
static int sleep_calls, exec_calls, backend_bad, store_live, home_entered, identity_calls;
static int console_failures, terminal_sid_calls, terminal_group_calls;
static uint32_t terminal_uid, terminal_gid;
static unsigned terminal_mode;
static char read_kinds[64], dispositions[64];
static size_t read_kind_count;
static const unsigned char *lines[64];
static size_t sizes[64];
static int statuses[64];
static struct { uintptr_t address; size_t size; int cleared; } buffers[64];
static size_t buffer_count;
static uintptr_t candidate_address;
static int candidate_cleared;
static jmp_buf execution;

/* The account lock: every open and transaction holds it, no prompt does. */
static int lock_held, lock_calls, lock_failure, registrations;
int login_application_main(int, char **, char **);
static void event(char c) { if (event_count + 1 < sizeof(events)) events[event_count++] = c; else backend_bad = 1; }
static void check(int condition) { if (!condition) backend_bad = 1; }

void login_main_begin(int state, int recovering, unsigned flags, int store_error, const unsigned char *verifier)
{
 user_mode = user_failures = users_live = session_uid = 0;
 initial_state = state; initial_recovering = recovering; options = flags; opening_error = store_error;
 memcpy(expected, verifier, 32);
 memset(events, 0, sizeof(events)); memset(output, 0, sizeof(output));
 memset(names, 0, sizeof(names)); memset(shell_env, 0, sizeof(shell_env));
 memset(prompts, 0, sizeof(prompts)); memset(failed_write, 0, sizeof(failed_write));
 memset(rotated_salt, 0, sizeof(rotated_salt)); memset(rotated_verifier, 0, sizeof(rotated_verifier));
 memset(buffers, 0, sizeof(buffers)); buffer_count = 0;
 candidate_address = 0; candidate_cleared = 0;
 event_count = output_count = input_index = input_count = random_used = prompt_count = 0;
 random_calls = verify_calls = derives = commits = recoveries = rotations = close_calls = 0;
 sleep_calls = exec_calls = backend_bad = store_live = home_entered = identity_calls = 0;
 console_failures = terminal_sid_calls = terminal_group_calls = 0;
 terminal_uid = terminal_gid = 0; terminal_mode = 0620;
 memset(read_kinds, 0, sizeof(read_kinds)); memset(dispositions, 0, sizeof(dispositions));
 read_kind_count = 0;
 lock_held = lock_calls = lock_failure = registrations = 0;
}
void login_main_fail_lock(int call) { lock_failure = call; }
int login_main_locks(void) { return lock_calls; }
int login_main_locked(void) { return lock_held; }
int login_main_registrations(void) { return registrations; }
static int idle_poll;
int ok_account_lock(struct ok_account_lock *lock, uint32_t timeout)
{
 check(!lock_held && lock->directory == -1 && timeout == (idle_poll ? 0U : 30000U));
 if (++lock_calls == lock_failure) { errno = ETIMEDOUT; return -1; }
 lock_held = 1; lock->directory = 20; return 0;
}
void ok_account_unlock(struct ok_account_lock *lock)
{
 if (lock->directory < 0) return;
 check(lock_held && lock->directory == 20); lock_held = 0; lock->directory = -1;
}
/* After the credentials drop and the stores' close, before the shell. */
int ok_login_register_session(void)
{ check(!lock_held && !store_live && !users_live && home_entered && terminal_uid == session_uid); ++registrations; return 0; }
void login_main_console_failures(int failures) { console_failures = failures; }
void login_main_rotation(const unsigned char *salt, const unsigned char *verifier)
{ memcpy(rotation_salt, salt, 16); memcpy(rotation_verifier, verifier, 32); }
void login_main_fail_write(const char *text)
{ check(strlen(text) < sizeof(failed_write)); strcpy(failed_write, text); }
void login_main_line(const unsigned char *data, size_t size, int status)
{
 if (input_count == 64) { backend_bad = 1; return; }
 lines[input_count] = data; sizes[input_count] = size; statuses[input_count++] = status;
}
int login_main_run(char **environment)
{
 char *arguments[] = {"/bin/login", 0};
 if (setjmp(execution)) return 0;
 return login_application_main(1, arguments, environment);
}
const char *login_main_events(void) { return events; }
const char *login_main_output(void) { return output; }
const char *login_main_environment(void) { return shell_env; }
const char *login_main_prompts(void) { return prompts; }
const char *login_main_read_kinds(void) { return read_kinds; }
const char *login_main_dispositions(void) { return dispositions; }
const unsigned char *login_main_rotated_salt(void) { return rotated_salt; }
const unsigned char *login_main_rotated_verifier(void) { return rotated_verifier; }
int login_main_bad(void) { return backend_bad; }
int login_main_execs(void) { return exec_calls; }
int login_main_verifies(void) { return verify_calls; }
int login_main_derives(void) { return derives; }
int login_main_commits(void) { return commits; }
int login_main_recovers(void) { return recoveries; }
int login_main_rotates(void) { return rotations; }
int login_main_closes(void) { return close_calls; }
int login_main_inputs(void) { return (int)input_index; }
int login_main_random_calls(void) { return random_calls; }
int login_main_sleeps(void) { return sleep_calls; }
int login_main_uncleared(void)
{
 int count = candidate_address && !candidate_cleared;
 for (size_t i = 0; i < buffer_count; ++i) count += !buffers[i].cleared;
 return count;
}
void test_password_clear(void *buffer, size_t size)
{
 ok_password_clear(buffer, size);
 for (size_t i = 0; i < size; ++i) check(!((unsigned char *)buffer)[i]);
 uintptr_t address = (uintptr_t)buffer;
 for (size_t i = 0; i < buffer_count; ++i)
  if (address <= buffers[i].address && size >= buffers[i].size &&
      buffers[i].address - address <= size - buffers[i].size) buffers[i].cleared = 1;
 if (candidate_address == address && size == sizeof(struct ok_account)) candidate_cleared = 1;
}

pid_t test_getpid(void)
{ ++identity_calls; return (options & PID_ERROR) || ((options & FINAL_IDENTITY_ERROR) && identity_calls > 1) ? 1 : 7; }
/* getty is login's parent; nothing in login may depend on PID1 being it. */
pid_t test_getppid(void) { return 42; }
/* getty's child already leads session 7, which controls the pts on fds 0..2. */
pid_t test_getsid(pid_t pid) { check(pid == 0 || pid == 7); return console_failures & 1024 ? 8 : 7; }
pid_t test_getpgid(pid_t pid) { check(pid == 0 || pid == 7); return 7; }
pid_t test_getpgrp(void) { return 7; }
pid_t test_tcgetsid(int fd)
{
 event('j'); check(fd == 0); ++terminal_sid_calls;
 return (console_failures & 8) || ((console_failures & 32) && terminal_sid_calls > 2) ? 8 : 7;
}
pid_t test_tcgetpgrp(int fd)
{
 event('g'); check(fd == 0); ++terminal_group_calls;
 return (console_failures & 16) || ((console_failures & 64) && terminal_group_calls > 2) ? 8 : 7;
}
int test_fchown(int fd, uid_t uid, gid_t gid)
{
 event('w'); check(fd == 0 && !session_uid && !store_live && !users_live && (verify_calls || commits));
 check(uid == gid && (uid == 1000 || uid == 1001) && !terminal_uid);
 if (console_failures & 1) { errno = EPERM; return -1; }
 terminal_uid = uid; terminal_gid = gid; return 0;
}
int test_fchmod(int fd, mode_t mode)
{
 event('m'); check(fd == 0 && !session_uid && terminal_uid && mode == 0620);
 if (console_failures & 2) { errno = EPERM; return -1; }
 terminal_mode = mode; return 0;
}
int test_tcflush(int fd, int queue)
{
 event('F'); check(fd == 0 && queue == TCIFLUSH);
 if (options & FINAL_FLUSH_ERROR) { errno = EIO; return -1; }
 return 0;
}
void (*test_signal(int number, void (*handler)(int)))(int)
{
 check(read_kind_count == 0 && !store_live);
 size_t used = strlen(dispositions);
 check(used + 3 < sizeof(dispositions));
 dispositions[used] = number == SIGHUP ? 'H' : number == SIGINT ? 'I' : number == SIGQUIT ? 'Q' :
  number == SIGTSTP ? 'Z' : number == SIGTTIN ? 'R' : number == SIGTTOU ? 'W' : '?';
 dispositions[used + 1] = handler == SIG_DFL ? 'd' : handler == SIG_IGN ? 'i' : '?';
 return SIG_DFL;
}
int test_getresuid(uid_t *real, uid_t *effective, uid_t *saved)
{ *real = *effective = session_uid; *saved = options & CREDENTIAL_ERROR ? 1 : session_uid; return 0; }
int test_getresgid(gid_t *real, gid_t *effective, gid_t *saved)
{ *real = *effective = *saved = session_uid; return 0; }
int test_fcntl(int descriptor, int command, ...)
{
 check(descriptor >= 0 && descriptor < 3);
 if (command == F_GETFD) return options & STDIO_ERROR ? FD_CLOEXEC : 0;
 check(command == F_GETFL);
 return descriptor == 1 && (console_failures & 512) ? O_WRONLY : O_RDWR;
}
int test_fstat(int descriptor, struct stat *info)
{
 memset(info, 0, sizeof(*info)); info->st_nlink = 1;
 if (descriptor >= 0 && descriptor < 3) {
  info->st_mode = S_IFCHR | (console_failures & 256 ? 0666 : terminal_mode);
  info->st_uid = console_failures & 128 ? 1000 : terminal_uid; info->st_gid = terminal_gid;
  info->st_ino = descriptor == 2 && (console_failures & 4) ? 34820 : 34819;
 }
 else if (descriptor == 11) info->st_mode = S_IFDIR | 0755;
 else if (descriptor == 12) info->st_mode = S_IFDIR | (options & HOME_MODE_ERROR ? 0755 : 0700);
 else { backend_bad = 1; errno = EBADF; return -1; }
 return 0;
}
int test_open(const char *path, int flags, ...)
{
 event('o'); check(!strcmp(path, "/"));
 check(flags == (O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
 return 11;
}
int test_openat(int directory, const char *name, int flags, ...)
{
 event('h'); check(directory == 11 && !strcmp(name, "root"));
 check(flags == (O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
 if (options & HOME_OPEN_ERROR) { errno = EIO; return -1; }
 return 12;
}
int test_close(int descriptor)
{
 event('c'); check(descriptor == 11 || descriptor == 12);
 if (descriptor == 12 && (options & HOME_CLOSE_ERROR)) { errno = EIO; return -1; }
 return 0;
}
long test_syscall1(long number, long descriptor)
{
 event('H'); check(number == 81 && descriptor == 12);
 if (options & HOME_CHDIR_ERROR) return -EIO;
 home_entered = 1; return 0;
}
long test_syscall_ret(long result)
{ if (result < 0) { errno = (int)-result; return -1; } return result; }
int test_clock_gettime(clockid_t clock, struct timespec *now)
{
 check(clock == CLOCK_MONOTONIC);
 if (options & CLOCK_ERROR) { errno = EIO; return -1; }
 *now = (struct timespec){.tv_sec = 123, .tv_nsec = 456}; return 0;
}
int test_clock_nanosleep(clockid_t clock, int flags, const struct timespec *deadline, struct timespec *remaining)
{
 event('Z'); ++sleep_calls;
 check(clock == CLOCK_MONOTONIC && flags == TIMER_ABSTIME && !remaining);
 check(deadline->tv_sec == 124 && deadline->tv_nsec == 456);
 if ((options & SLEEP_INTERRUPTED) && sleep_calls == 1) return EINTR;
 return options & SLEEP_ERROR ? EIO : 0;
}
ssize_t test_getrandom(void *buffer, size_t size, unsigned flags)
{
 event('G'); ++random_calls; check(!flags && size == 16 - random_used);
 if ((options & RANDOM_INTERRUPTED_PARTIAL) && random_calls == 1) { errno = EINTR; return -1; }
 if (options & RANDOM_UNAVAILABLE) { errno = EAGAIN; return -1; }
 if ((options & RANDOM_PARTIAL_ERROR) && random_used) { errno = EIO; return -1; }
 if (options & RANDOM_ZERO) return 0;
 if (options & RANDOM_OVERCOUNT) return (ssize_t)size + 1;
 if (((options & RANDOM_INTERRUPTED_PARTIAL) || (options & RANDOM_PARTIAL_ERROR)) && !random_used) size = 5;
 for (size_t i = 0; i < size; ++i)
  ((unsigned char *)buffer)[i] = (unsigned char)(random_used + i + (initial_state ? 16 : 0));
 random_used += size; return (ssize_t)size;
}
int test_write(int descriptor, const char *text)
{
 check(descriptor == 1 || descriptor == 2);
 if (failed_write[0] && !strcmp(text, failed_write)) { errno = EIO; return -1; }
 if (!strcmp(text, "Password changed.\n")) event('S');
 if (!strcmp(text, "If saving is interrupted, the next sign-in may require the new password.\n")) event('W');
 size_t size = strlen(text);
 if (size + output_count + 1 > sizeof(output)) { backend_bad = 1; return -1; }
 memcpy(output + output_count, text, size); output_count += size; return 0;
}
static int read_line(uint32_t, const char *, unsigned char *, size_t, size_t *);
static int is_password_prompt(const char *prompt) { return prompt && strstr(prompt, "assword: ") != 0; }
int test_read_line(uint32_t epoch, const char *prompt, unsigned char *buffer, size_t capacity, size_t *length)
{
 check(!is_password_prompt(prompt));
 if (read_kind_count + 1 < sizeof(read_kinds)) read_kinds[read_kind_count++] = 'n';
 return read_line(epoch, prompt, buffer, capacity, length);
}
int test_read_secret(uint32_t epoch, const char *prompt, unsigned char *buffer, size_t capacity, size_t *length)
{
 check(is_password_prompt(prompt));
 if (read_kind_count + 1 < sizeof(read_kinds)) read_kinds[read_kind_count++] = 's';
 return read_line(epoch, prompt, buffer, capacity, length);
}
int test_read_enrollment(uint32_t epoch, const char *prompt, unsigned char *buffer, size_t capacity,
                         size_t *length, int secret, int (*enrolled)(void))
{
 if (input_index == input_count) {
  idle_poll = 1;
  int state = enrolled();
  if (!state && lock_calls == lock_failure) state = enrolled();
  idle_poll = 0;
  if (state < 0) return OK_LOGIN_INPUT_ERROR;
  if (state == 1) return OK_LOGIN_INPUT_ENROLLED;
 }
 return (secret ? test_read_secret : test_read_line)(epoch, prompt, buffer, capacity, length);
}
static int read_line(uint32_t epoch, const char *prompt, unsigned char *buffer, size_t capacity, size_t *length)
{
 event('I'); check(!lock_held && epoch == 17 && prompt && buffer && length);
 size_t prompt_size = strlen(prompt);
 check(prompt_count + prompt_size + 2 < sizeof(prompts));
 if (prompt_count + prompt_size + 2 >= sizeof(prompts)) return -1;
 memcpy(prompts + prompt_count, prompt, prompt_size); prompt_count += prompt_size;
 prompts[prompt_count++] = '\n';
 memset(buffer, 0, capacity); *length = 0;
 size_t tracked;
 for (tracked = 0; tracked < buffer_count; ++tracked)
  if (buffers[tracked].address == (uintptr_t)buffer && buffers[tracked].size == capacity) break;
 if (tracked == buffer_count) {
  check(buffer_count < 64); if (buffer_count == 64) return -1;
  buffers[buffer_count].address = (uintptr_t)buffer; buffers[buffer_count++].size = capacity;
 }
 buffers[tracked].cleared = 1;
 if (input_index == input_count) { errno = EIO; return -1; }
 size_t index = input_index++;
 if (statuses[index]) return statuses[index];
 if (sizes[index] >= capacity) return 1;
 memcpy(buffer, lines[index], sizes[index]); *length = sizes[index];
 buffers[tracked].cleared = !sizes[index];
 if (!strcmp(prompt, "Login: ") || !strcmp(prompt, "Account name: ")) {
   memset(names, 0, sizeof(names)); memcpy(names, buffer, sizes[index]);
 }
 return 0;
}
int test_password_verify(const void *password, size_t size, const unsigned char *salt, const unsigned char *verifier)
{
 event('V'); ++verify_calls;
 if (options & VERIFY_ERROR) return -1;
 if (options & VERIFY_NONBOOLEAN) return 2;
 return ok_password_verify(password, size, salt, verifier);
}
int test_password_derive(const void *password, size_t size, const unsigned char *salt, unsigned char *verifier)
{
 event('D'); ++derives;
 if (options & DERIVE_ERROR) return -1;
 return ok_password_derive(password, size, salt, verifier);
}
/* Reading the database again while the form's own store is open: the first
 * account exists from the enrolled_at-th reading on (0: never). */
static int second_live, second_reads, enrolled_at;
void login_main_enrolled_at(int reading) { second_live = second_reads = 0; enrolled_at = reading; }
int ok_account_store_open(struct ok_account_store *store)
{
 if (store_live) {
  check(lock_held && !second_live && initial_state == OK_ACCOUNT_UNCONFIGURED);
  *store = (struct ok_account_store){.directory = 21, .ready = 1}; second_live = 1; ++second_reads;
  if (enrolled_at && second_reads >= enrolled_at) store->account.state = OK_ACCOUNT_ACTIVE;
  return 0;
 }
 event('O'); check(lock_held); *store = (struct ok_account_store){.directory = -1};
 if (opening_error) { errno = opening_error; return -1; }
 store->directory = 10; store->ready = store_live = 1; store->recovering = initial_recovering;
 store->account.state = initial_state;
 if (initial_state) {
  strcpy(store->account.name, "chosen_admin");
  for (size_t i = 0; i < 16; ++i) store->account.salt[i] = (unsigned char)i;
  memcpy(store->account.verifier, expected, 32);
 }
 store->observed = store->account;
 if (options & RECOVER_SELECTED_B) {
  check(initial_state == OK_ACCOUNT_ACTIVE && initial_recovering);
  memcpy(store->account.salt, rotation_salt, 16); memcpy(store->account.verifier, rotation_verifier, 32);
 }
 return 0;
}
int ok_account_store_commit(struct ok_account_store *store, const struct ok_account *next)
{
 event('a'); ++commits; check(lock_held);
 check(store_live && store->ready && !store->recovering);
 check(!strcmp(next->name, "chosen_admin") && !memcmp(next->verifier, expected, 32));
 check(store->account.state != 2 && next->state == 2);
 if (options & ACTIVE_ERROR) {
  store->ready = 0; errno = EIO; return -2;
 }
 store->observed = store->account = *next; return 0;
}
int ok_account_store_confirm(struct ok_account_store *store)
{
 check(lock_held && store_live && store->ready && !store->recovering && verify_calls);
 return user_failures & 512 ? -1 : 0;
}
int ok_users_store_confirm(struct ok_users_store *store)
{
 check(lock_held && users_live && store->ready && verify_calls);
 return user_failures & 1024 ? -1 : 0;
}
int ok_account_store_recover(struct ok_account_store *store)
{
 event('r'); ++recoveries; check(lock_held && store_live && store->ready && store->recovering);
 check(verify_calls > 0 && !strcmp(names, "chosen_admin"));
 if (options & RECOVER_ERROR) { store->ready = 0; errno = EIO; return -2; }
 store->recovering = 0; store->observed = store->account; return 0;
}
int ok_account_store_rotate(struct ok_account_store *store, const struct ok_account *next)
{
 event('R'); ++rotations; check(lock_held);
 check(store_live && store->ready && !store->recovering && verify_calls > 0);
 check(store->observed.state == OK_ACCOUNT_ACTIVE && store->account.state == OK_ACCOUNT_ACTIVE);
 check(next->state == OK_ACCOUNT_ACTIVE && !memcmp(next->name, store->account.name, sizeof(next->name)));
 check(!memcmp(store->observed.verifier, expected, 32));
 check(!memcmp(next->salt, rotation_salt, 16) && !memcmp(next->verifier, rotation_verifier, 32));
 check(memcmp(next->salt, store->observed.salt, 16) && random_used == 16);
 for (size_t i = 0; i < buffer_count; ++i) check(buffers[i].cleared);
 candidate_address = (uintptr_t)next; candidate_cleared = 0;
 memcpy(rotated_salt, next->salt, 16); memcpy(rotated_verifier, next->verifier, 32);
 if (options & ROTATE_ERROR) { store->ready = 0; errno = EIO; return -2; }
 store->observed = store->account = *next; return 0;
}
int ok_account_store_close(struct ok_account_store *store)
{
 if (store->directory == 21) { check(lock_held && second_live); second_live = 0; store->directory = -1; return 0; }
 if (store->directory >= 0) { event('C'); ++close_calls; store_live = 0; }
 else event('q');
 memset(store, 0, sizeof(*store)); store->directory = -1;
 if (close_calls && (options & STORE_CLOSE_ERROR)) { errno = EIO; return -1; }
 return 0;
}

static void prepare_user(struct ok_user *user, const char *name, uint32_t uid)
{
 memset(user,0,sizeof(*user)); strcpy(user->name,name); user->uid=user->gid=uid;
 for(size_t i=0;i<16;++i) user->salt[i]=(unsigned char)i;
 memcpy(user->verifier,expected,32);
}
/* From the given number of openings on, the staged addition is complete. */
static int users_after, user_opens;
void login_main_users_after(int openings) { users_after=openings; user_opens=0; }
int ok_users_store_open(struct ok_users_store *store,const char *administrator)
{
 check(lock_held); *store=(struct ok_users_store){.directory=-1};
 if(user_failures&USERS_OPEN_ERROR) { errno=EIO; return -1; }
 store->directory=13; store->ready=users_live=1; strcpy(store->administrator,administrator);
 if(users_after && user_opens++>=users_after) user_mode=1;
 if(user_mode) {
  store->users.count=2;
  prepare_user(&store->users.entries[0],"alice",1000);
  prepare_user(&store->users.entries[1],"bob",1001);
 }
 store->observed=store->users;
 if(user_mode==2) { store->recovering=1;store->recovery_kind=OK_USERS_ADD;
  store->change_index=1; store->observed.count=1; }
 if(user_mode==3) { store->recovering=1;store->recovery_kind=OK_USERS_ROTATE;
  store->change_index=0; memcpy(store->users.entries[0].salt,rotation_salt,16);
  memcpy(store->users.entries[0].verifier,rotation_verifier,32); }
 return 0;
}
int ok_users_store_close(struct ok_users_store *store)
{
 int live=store->directory>=0;
 if(live && user_mode) event('Q');
 users_live=0; memset(store,0,sizeof(*store));store->directory=-1;
 if(live && (user_failures&USERS_CLOSE_ERROR)) {errno=EIO;return -1;} return 0;
}
int ok_users_store_stage_add(struct ok_users_store *store,const struct ok_user *user)
{
 event('T');check(lock_held && users_live && store->ready && !store->recovering && verify_calls && !strcmp(names,"chosen_admin"));
 check(user->uid==1002 && user->gid==1002 && !strcmp(user->name,"carol"));
 if(user_failures&USERS_STAGE_ERROR) {store->ready=0;errno=EIO;return -2;}
 store->change_index=store->users.count;store->users.entries[store->users.count++]=*user;
 store->recovering=1;store->recovery_kind=OK_USERS_ADD;return 0;
}
int ok_users_store_sync_add(struct ok_users_store *store)
{
 event('Z');check(lock_held && users_live && store->recovering && store->recovery_kind==OK_USERS_ADD && verify_calls);
 return user_failures&USERS_STAGE_ERROR ? -1 : 0;
}
int ok_users_store_cancel_add(struct ok_users_store *store)
{
 event('D');check(lock_held && users_live && store->ready && store->recovering && verify_calls);
 check(store->recovery_kind==OK_USERS_ADD && !strcmp(names,"chosen_admin"));
 if(user_failures&USERS_RECOVER_ERROR)return -1;
 store->recovering=0;store->users=store->observed;return 0;
}
int ok_users_store_recover(struct ok_users_store *store)
{
 event('Y');check(lock_held && users_live && store->ready && store->recovering && verify_calls);
 check(store->recovery_kind==OK_USERS_ADD ? !strcmp(names,"chosen_admin") : !strcmp(names,"alice"));
 if(user_failures&USERS_RECOVER_ERROR) {store->ready=0;errno=EIO;return -2;}
 store->recovering=0;store->observed=store->users;return 0;
}
int ok_users_store_rotate(struct ok_users_store *store,const struct ok_user *user)
{
 event('U');check(lock_held && users_live && store->ready && !store->recovering && verify_calls);
 check(!strcmp(names,"alice") && user->uid==1000 && user->gid==1000);
 check(!memcmp(user->salt,rotation_salt,16) && !memcmp(user->verifier,rotation_verifier,32));
 if(user_failures&USERS_ROTATE_ERROR){store->ready=0;errno=EIO;return -2;}
 store->observed.entries[0]=store->users.entries[0]=*user;return 0;
}
int ok_login_user_next_uid(const struct ok_users *users,uint32_t *uid)
{ event('N');check(users->count==2); if(user_failures&USERS_UID_ERROR){errno=EIO;return -1;}*uid=1002;return 0; }
int ok_login_home_discard(const struct ok_user *user)
{ event('H');check(lock_held && !strcmp(user->name,"carol"));return 0; }
int ok_login_home_available(const struct ok_user *user)
{event('A');check(!strcmp(user->name,"carol"));if(user_failures&USERS_AVAILABLE_ERROR){errno=EEXIST;return -1;}return 0;}
int ok_login_home_confirm_absent(const struct ok_user *user)
{event('P');check(lock_held && !strcmp(user->name,"bob"));return user_failures&USERS_AVAILABLE_ERROR ? -1 : 0;}
int ok_login_home_prepare(const struct ok_user *user)
{event('B');check(lock_held && !strcmp(user->name,user_mode==2?"bob":"carol"));if(user_failures&USERS_HOME_ERROR){errno=EIO;return -1;}return 0;}
int ok_login_home_enter(const char *name,uint32_t uid,uint32_t gid)
{
 event('E');check(terminal_uid==uid&&terminal_gid==gid&&terminal_mode==0620&&!session_uid&&!users_live&&!store_live&&((!strcmp(name,"alice")&&uid==1000&&gid==1000)||(!strcmp(name,"bob")&&uid==1001&&gid==1001)));
 if(user_failures&USERS_ENTER_ERROR){errno=EACCES;return -1;}
 session_uid=uid;home_entered=1;return 0;
}

int test_execve(const char *path, char *const arguments[], char *const environment[])
{
 event('X'); ++exec_calls;
 check(!lock_held && registrations == 1 && !store_live && !users_live && home_entered && terminal_uid == session_uid && terminal_gid == session_uid);
 check(terminal_sid_calls == (session_uid ? 3 : 2) && terminal_group_calls == terminal_sid_calls);
 check(!strcmp(dispositions, "HdIiQiWiRiZi"));
 check(!strcmp(path, "/bin/oksh") && !strcmp(arguments[0], path) && !arguments[1]);
 const char *wanted[] = {"HOME=/root", "PATH=/bin:/usr/pkg/bin", "USER=chosen_admin", "LOGNAME=chosen_admin", "TERM=vt100", "LANG=C.UTF-8", "EDITOR=vim", "VISUAL=vim", "OK_CONSOLE_EPOCH=17", 0};
 const char *ordinary[] = {"HOME=/home/alice", "PATH=/bin:/usr/pkg/bin", "USER=alice", "LOGNAME=alice", "TERM=vt100", "LANG=C.UTF-8", "EDITOR=vim", "VISUAL=vim", "OK_CONSOLE_EPOCH=17", 0};
 const char *bob[] = {"HOME=/home/bob", "PATH=/bin:/usr/pkg/bin", "USER=bob", "LOGNAME=bob", "TERM=vt100", "LANG=C.UTF-8", "EDITOR=vim", "VISUAL=vim", "OK_CONSOLE_EPOCH=17", 0};
 if (session_uid) for (size_t i=0; i<9; ++i) wanted[i]=session_uid==1001 ? bob[i] : ordinary[i];
 size_t offset = 0;
 for (size_t i = 0; wanted[i]; ++i) {
  check(environment[i] && !strcmp(environment[i], wanted[i]));
  if (environment[i] && strlen(environment[i]) + offset + 2 < sizeof(shell_env)) {
    strcpy(shell_env + offset, environment[i]); offset += strlen(environment[i]); shell_env[offset++] = '\n';
  }
 }
 check(!environment[9]);
 if (options & EXEC_ERROR) { errno = ENOENT; return -1; }
 longjmp(execution, 1);
}
'''


class NativeLoginMainTests(unittest.TestCase):
    RANDOM_INTERRUPTED_PARTIAL = 1
    RANDOM_UNAVAILABLE = 2
    RANDOM_PARTIAL_ERROR = 4
    RANDOM_ZERO = 8
    VERIFY_ERROR = 16
    DERIVE_ERROR = 32
    ACTIVE_ERROR = 128
    RECOVER_ERROR = 256
    STORE_CLOSE_ERROR = 512
    HOME_OPEN_ERROR = 1024
    HOME_MODE_ERROR = 2048
    HOME_CHDIR_ERROR = 4096
    HOME_CLOSE_ERROR = 8192
    FINAL_FLUSH_ERROR = 16384
    EXEC_ERROR = 32768
    PID_ERROR = 65536
    CREDENTIAL_ERROR = 131072
    STDIO_ERROR = 262144
    CLOCK_ERROR = 524288
    SLEEP_ERROR = 1048576
    SLEEP_INTERRUPTED = 2097152
    ROTATE_ERROR = 4194304
    RANDOM_OVERCOUNT = 8388608
    VERIFY_NONBOOLEAN = 16777216
    FINAL_IDENTITY_ERROR = 33554432
    RECOVER_SELECTED_B = 67108864

    @classmethod
    def setUpClass(cls):
        cls.directory = tempfile.TemporaryDirectory(prefix='native-login-main-host-')
        temporary = Path(cls.directory.name)
        (temporary / 'ok/uapi').mkdir(parents=True)
        shutil.copyfile(ROOT / 'lib/okcrt/include/ok/syscall.h', temporary / 'ok/syscall.h')
        (temporary / 'ok/uapi/syscall.h').write_text(
            '#define OK_SYS_FCHDIR 81ULL\n#define OK_MODE_CHARACTER_DEVICE 0020000U\n')
        (temporary / 'backend.c').write_text(BACKEND)
        common = ['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-fPIC',
                  '-U_FORTIFY_SOURCE', '-D_FORTIFY_SOURCE=0', '-D_GNU_SOURCE',
                  '-fsanitize=undefined', '-fno-sanitize-recover=all', '-I', str(temporary),
                  '-I', str(ROOT / 'apps/login'), '-include', 'termios.h']
        substitutions = {
            'main': 'login_application_main', 'getpid': 'test_getpid', 'getppid': 'test_getppid',
            'getsid': 'test_getsid', 'getpgid': 'test_getpgid',
            'getpgrp': 'test_getpgrp', 'tcgetsid': 'test_tcgetsid',
            'tcgetpgrp': 'test_tcgetpgrp', 'fchown': 'test_fchown', 'fchmod': 'test_fchmod',
            'tcflush': 'test_tcflush', 'signal': 'test_signal',
            'getresuid': 'test_getresuid', 'getresgid': 'test_getresgid', 'fcntl': 'test_fcntl',
            'fstat': 'test_fstat', 'open': 'test_open', 'openat': 'test_openat', 'close': 'test_close',
            'clock_gettime': 'test_clock_gettime', 'clock_nanosleep': 'test_clock_nanosleep',
            'getrandom': 'test_getrandom', 'execve': 'test_execve', 'ok_syscall1': 'test_syscall1',
            'ok_syscall_ret': 'test_syscall_ret',
            'ok_login_write': 'test_write', 'ok_login_read_line': 'test_read_line',
            'ok_login_read_secret': 'test_read_secret', 'ok_login_read_enrollment': 'test_read_enrollment',
            'ok_password_verify': 'test_password_verify', 'ok_password_derive': 'test_password_derive',
            'ok_password_clear': 'test_password_clear'}
        application = temporary / 'main.o'
        subprocess.run(common + [f'-D{key}={value}' for key, value in substitutions.items()] +
                       ['-c', str(ROOT / 'apps/login/main.c'), '-o', str(application)], check=True)
        output = temporary / 'login-main.so'
        subprocess.run(common + ['-shared', str(application),
            str(ROOT / 'apps/login/input.c'), str(ROOT / 'apps/login/accounts.c'),
            str(ROOT / 'apps/login/password.c'), str(ROOT / 'apps/login/users.c'),
            str(ROOT / 'apps/login/system_users.c'), str(temporary / 'backend.c'), '-o', str(output)], check=True)
        cls.lib = ctypes.CDLL(str(output), use_errno=True)
        cls.lib.login_main_begin.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_uint,
                                            ctypes.c_int, ctypes.c_void_p]
        cls.lib.login_main_line.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int]
        cls.lib.login_main_rotation.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        cls.lib.login_main_fail_write.argtypes = [ctypes.c_char_p]
        cls.lib.login_main_run.argtypes = [ctypes.POINTER(ctypes.c_char_p)]
        for name in ('events', 'output', 'environment', 'prompts', 'read_kinds', 'dispositions'):
            getattr(cls.lib, 'login_main_' + name).restype = ctypes.c_char_p
        for name in ('rotated_salt', 'rotated_verifier'):
            getattr(cls.lib, 'login_main_' + name).restype = ctypes.c_void_p
        cls.verifier = hashlib.pbkdf2_hmac('sha256', b'secret', bytes(range(16)), 600000, 32)
        cls.rotation_verifiers = {}

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def run_login(self, state=2, recovering=False, flags=0, lines=None, store_error=0,
                  environment=None, new_password=b'new-secret', fail_write=None, user_mode=0, user_failures=0,
                  console_failures=0, lock_failure=0, enrolled_at=0):
        if lines is None:
            lines = [b'chosen_admin', b'secret'] if state else [b'chosen_admin', b'secret', b'secret']
        self.lib.login_main_begin(state, int(recovering), flags, store_error, self.verifier)
        self.lib.login_main_console_failures(console_failures)
        self.lib.login_main_fail_lock(lock_failure)
        self.lib.login_main_enrolled_at(enrolled_at)
        if new_password not in self.rotation_verifiers:
            self.rotation_verifiers[new_password] = hashlib.pbkdf2_hmac(
                'sha256', new_password, bytes(range(16, 32)), 600000, 32)
        self.lib.login_main_rotation(bytes(range(16, 32)), self.rotation_verifiers[new_password])
        self.lib.login_main_users(user_mode, user_failures)
        if fail_write is not None:
            self.lib.login_main_fail_write(fail_write)
        held = []
        for item in lines:
            data, status = item if isinstance(item, tuple) else (item, 0)
            held.append(ctypes.create_string_buffer(data))
            self.lib.login_main_line(held[-1], len(data), status)
        if environment is None:
            environment = [b'PATH=/evil', b'HOME=/elsewhere', b'LD_PRELOAD=untrusted', b'OK_CONSOLE_EPOCH=17']
        env = (ctypes.c_char_p * (len(environment) + 1))(*environment, None)
        result = self.lib.login_main_run(env)
        self.assertEqual(self.lib.login_main_bad(), 0, self.lib.login_main_events())
        self.assertEqual(self.lib.login_main_uncleared(), 0, self.lib.login_main_events())
        self.assertEqual(self.lib.login_main_locked(), 0, self.lib.login_main_events())
        return result, self.lib.login_main_events()

    @staticmethod
    def rotation_lines(new_password=b'new-secret'):
        return [b':passwd', b'chosen_admin', b'secret', new_password, new_password]

    def assert_no_rotation(self, events):
        self.assertEqual(self.lib.login_main_rotates(), 0)
        self.assertNotIn(b'R', events)
        self.assertNotIn(b'Password changed.', self.lib.login_main_output())

    def test_enrollment_publishes_the_selected_name_once(self):
        result, events = self.run_login(state=0)
        self.assertEqual(result, 0)
        self.assertEqual(self.lib.login_main_commits(), 1)
        self.assertEqual(self.lib.login_main_derives(), 1)
        self.assertEqual(self.lib.login_main_verifies(), 0)
        self.assertLess(events.index(b'C'), events.index(b'H'))
        self.assertTrue(events.endswith(b'FX'))

    def test_an_account_made_on_the_display_ends_the_form(self):
        # Observe a competing enrollment before validating each answer or deriving.
        for name, reading, lines in (('idle', 1, []), ('idle-password', 2, [b'chosen_admin']),
                                     ('idle-repeat', 2, [b'chosen_admin', b'secret']), ('name', 1, [b'chosen_admin']), ('invalid', 1, [b'']),
                                     ('second-name', 2, [b'', b'chosen_admin']),
                                     ('empty', 2, [b'chosen_admin', b'']),
                                     ('password', 2, [b'chosen_admin', b'secret']),
                                     ('mismatch', 3, [b'chosen_admin', b'secret', b'other']),
                                     ('matching', 3, [b'chosen_admin', b'secret', b'secret']),
                                     ('derived', 4, [b'chosen_admin', b'secret', b'secret'])):
            with self.subTest(name=name):
                result, events = self.run_login(state=0, lines=lines, enrolled_at=reading)
                self.assertEqual(result, 0)
                self.assertEqual(events.count(b'I'), len(lines))
                self.assertEqual(self.lib.login_main_derives(), int(name == 'derived'))
                self.assertEqual(self.lib.login_main_commits(), 0)
                self.assertNotIn(b'X', events)
                self.assertIn(b'The first account exists already. Log in with it.', self.lib.login_main_output())

    def test_idle_console_rechecks_after_a_busy_graphical_commit(self):
        result, events = self.run_login(state=0, lines=[], lock_failure=2, enrolled_at=1)
        self.assertEqual(result, 0)
        self.assertEqual(self.lib.login_main_commits(), 0)
        self.assertNotIn(b'X', events)
        self.assertIn(b'The first account exists already.', self.lib.login_main_output())

    def test_login_requires_durable_publication(self):
        for name, fault in ((b'chosen_admin', 512), (b'alice', 1024)):
            result, events = self.run_login(user_mode=1, user_failures=fault, lines=[name, b'secret'])
            self.assertEqual(result, 1)
            self.assertIn(b'V', events)
            self.assertNotIn(b'X', events)
            self.assertEqual(self.lib.login_main_registrations(), 0)

    def test_store_transactions_hold_the_account_lock_and_prompts_do_not(self):
        # The stand-in stores and prompts check it; here: how often it is taken, and that no failure is ignored.
        useradd = [b':useradd', b'chosen_admin', b'secret', b'carol', b'new-secret', b'new-secret']
        user_rotation = [b':passwd', b'alice', b'secret', b'new-secret', b'new-secret']
        for name, count, forbidden, arguments in (
                ('login', 3, b'X', {}), ('enroll', 7, b'aX', dict(state=0)),
                ('activate', 3, b'aX', dict(state=1)), ('recover', 3, b'rX', dict(recovering=True)),
                ('rotate', 4, b'RX', dict(lines=self.rotation_lines())),
                ('useradd', 4, b'TBYX', dict(user_mode=1, lines=useradd)),
                ('user-rotate', 4, b'UX', dict(user_mode=1, lines=user_rotation)),
                ('staged-add', 3, b'BYX', dict(user_mode=2))):
            with self.subTest(name=name):
                result, _ = self.run_login(**arguments)
                self.assertEqual(result, 0)
                self.assertEqual(self.lib.login_main_locks(), count)
                self.assertEqual(self.lib.login_main_registrations(), 1)
            for refused in range(1, count if name == 'enroll' else count + 1):
                with self.subTest(name=name, refused=refused):
                    result, events = self.run_login(lock_failure=refused, **arguments)
                    self.assertEqual(result, 1)
                    self.assertFalse(set(forbidden) & set(events), events)
                    self.assertEqual(self.lib.login_main_registrations(), 0)

    def test_names_of_system_users_are_refused_for_new_accounts(self):
        result, events = self.run_login(state=0, lines=[b'greeter', b'display', b'chosen_admin', b'secret', b'secret'])
        self.assertEqual((result, events.count(b'I')), (0, 5))
        self.assertEqual(self.lib.login_main_output().count(b'Invalid account name.'), 2)
        result, events = self.run_login(user_mode=1, lines=[b':useradd', b'chosen_admin', b'secret', b'display',
                                                            b'carol', b'new-secret', b'new-secret'])
        self.assertEqual(result, 0)
        self.assertIn(b'Invalid or existing account name.', self.lib.login_main_output())

    def test_terminal_handover_follows_authentication_and_precedes_credential_drop(self):
        for ordinary in (False, True):
            with self.subTest(ordinary=ordinary):
                result, events = self.run_login(user_mode=int(ordinary),
                                                lines=[b'alice' if ordinary else b'chosen_admin', b'secret'])
                self.assertEqual(result, 0)
                self.assertLess(events.index(b'j'), events.index(b'O'))
                if ordinary:
                    order = [events.rindex(marker) for marker in (b'V', b'C', b'w', b'm', b'E')]
                    self.assertEqual(order, sorted(order))
                else:
                    self.assertNotIn(b'w', events)
                    self.assertNotIn(b'm', events)
                self.assertEqual(events.count(b'j'), 3 if ordinary else 2)
                self.assertEqual(events.count(b'g'), 3 if ordinary else 2)
                self.assertLess(events.rindex(b'g'), events.rindex(b'F'))

    def test_pts_session_and_terminal_identity_fail_closed(self):
        # Before authentication: another session, foreground or terminal, a
        # non-root or over-permissive terminal, or the old console fd shape.
        for failure in (4, 8, 16, 128, 256, 512, 1024):
            with self.subTest(failure=failure):
                result, events = self.run_login(user_mode=1, lines=[b'alice', b'secret'],
                                                console_failures=failure)
                self.assertEqual(result, 1)
                self.assertNotIn(b'O', events)
                self.assertNotIn(b'I', events)
                self.assertNotIn(b'X', events)
        # The handover itself, and the checks after the credentials dropped.
        for failure, dropped in ((1, False), (2, False), (32, True), (64, True)):
            with self.subTest(failure=failure):
                result, events = self.run_login(user_mode=1, lines=[b'alice', b'secret'],
                                                console_failures=failure)
                self.assertEqual(result, 1)
                self.assertNotIn(b'X', events)
                self.assertEqual(b'E' in events, dropped)
                if dropped:
                    self.assertNotIn(b'F', events[events.index(b'E'):])
                if failure == 1:
                    self.assertNotIn(b'm', events)

    def test_hangup_is_default_and_keyboard_and_job_signals_are_ignored_before_input(self):
        result, events = self.run_login()
        self.assertEqual(result, 0)
        self.assertEqual(self.lib.login_main_dispositions(), b'HdIiQiWiRiZi')

    def test_names_are_echoed_and_every_password_is_a_secret_read(self):
        cases = [(dict(state=0), b'nss'), (dict(), b'ns'),
                 (dict(lines=self.rotation_lines()), b'nnsss'),
                 (dict(user_mode=1, lines=self.add_lines()), b'nnsnss')]
        for arguments, kinds in cases:
            with self.subTest(kinds=kinds):
                result, events = self.run_login(**arguments)
                self.assertEqual(result, 0)
                self.assertEqual(self.lib.login_main_read_kinds(), kinds)

    def test_pending_activates_only_after_password_authentication(self):
        result, events = self.run_login(state=1)
        self.assertEqual(result, 0)
        self.assertLess(events.index(b'V'), events.index(b'a'))
        self.assertEqual(self.lib.login_main_commits(), 1)

    def test_staged_recovery_waits_for_authentication_then_pending_activation(self):
        for state in (1, 2):
            with self.subTest(state=state):
                result, events = self.run_login(state=state, recovering=True)
                self.assertEqual(result, 0)
                self.assertLess(events.index(b'V'), events.index(b'r'))
                self.assertEqual(self.lib.login_main_recovers(), 1)
                self.assertEqual(self.lib.login_main_commits(), state == 1)

    def test_wrong_password_and_name_pay_kdf_then_monotonic_delay(self):
        for first in ([b'chosen_admin', b'wrong'], [b'wrong_name', b'secret'],
                      [(b'', 1), b'secret'], [b'chosen_admin', b'']):
            with self.subTest(first=first):
                result, events = self.run_login(recovering=True, lines=first + [b'chosen_admin', b'secret'])
                self.assertEqual(result, 0)
                self.assertEqual(self.lib.login_main_verifies(), 2)
                self.assertEqual(self.lib.login_main_sleeps(), 1)
                self.assertTrue(events.startswith(b'jgqOIICOVZ'))
                self.assertGreater(events.index(b'r'), events.rindex(b'V'))
                self.assertIn(b'Login incorrect.', self.lib.login_main_output())

    def test_negative_verifier_result_is_fatal_and_never_recovers(self):
        result, events = self.run_login(recovering=True, flags=self.VERIFY_ERROR)
        self.assertEqual(result, 1)
        self.assertIn(b'V', events)
        self.assertNotIn(b'r', events)
        self.assertNotIn(b'X', events)
        self.assertEqual(self.lib.login_main_commits(), 0)

    def test_entropy_eintr_and_partial_reads_provide_exact_salt(self):
        result, events = self.run_login(state=0, flags=self.RANDOM_INTERRUPTED_PARTIAL)
        self.assertEqual(result, 0)
        self.assertEqual(self.lib.login_main_random_calls(), 3)
        self.assertEqual(events.count(b'G'), 3)
        self.assertLess(events.rindex(b'G'), events.index(b'D'))

    def test_entropy_failure_never_falls_back_or_publishes(self):
        for flags in (self.RANDOM_UNAVAILABLE, self.RANDOM_PARTIAL_ERROR, self.RANDOM_ZERO):
            with self.subTest(flags=flags):
                result, events = self.run_login(state=0, flags=flags)
                self.assertEqual(result, 1)
                self.assertNotIn(b'D', events)
                self.assertNotIn(b'X', events)

    def test_missing_malformed_and_unsupported_store_never_enroll(self):
        for error in (2, 5, 95):
            with self.subTest(error=error):
                result, events = self.run_login(state=0, store_error=error)
                self.assertEqual(result, 1)
                self.assertEqual(self.lib.login_main_inputs(), 0)
                self.assertNotIn(b'G', events)
                self.assertNotIn(b'X', events)

    def test_input_error_and_kdf_error_never_publish(self):
        for lines, flags in [([(b'', -1)], 0), ([b'chosen_admin', (b'', -1)], 0),
                             ([b'chosen_admin', b'secret', (b'', -1)], 0),
                             ([b'chosen_admin', b'secret', b'secret'], self.DERIVE_ERROR)]:
            with self.subTest(lines=lines, flags=flags):
                result, events = self.run_login(state=0, flags=flags, lines=lines)
                self.assertEqual(result, 1)
                self.assertEqual(self.lib.login_main_commits(), 0)
                self.assertNotIn(b'X', events)

    def test_invalid_enrollment_inputs_repeat_without_mutating_credentials(self):
        lines = [b'Bad_Name', b'chosen_admin', b'', b'secret', b'different', b'secret', b'secret']
        result, events = self.run_login(state=0, lines=lines)
        self.assertEqual(result, 0)
        self.assertEqual(events.count(b'I'), len(lines))
        self.assertEqual(self.lib.login_main_derives(), 1)
        self.assertEqual(self.lib.login_main_commits(), 1)

    def test_new_passwords_can_be_typed_at_the_desktop(self):
        """Its greeter has a US keyboard; a password it cannot type locks its owner out."""
        secret = 'schlüssel'.encode()
        add = [b':useradd', b'chosen_admin', b'secret', b'carol']
        for name, arguments in (('enroll', dict(state=0, lines=[b'chosen_admin'])),
                                ('rotate', dict(lines=self.rotation_lines()[:3])),
                                ('user-rotate', dict(user_mode=1, lines=[b':passwd', b'alice', b'secret'])),
                                ('useradd', dict(user_mode=1, lines=add))):
            with self.subTest(name=name):
                chosen = b'secret' if name == 'enroll' else b'new-secret'
                arguments['lines'] = arguments['lines'] + [secret, b'tab\tkey', chosen, chosen]
                result, events = self.run_login(**arguments)
                self.assertEqual(result, 0)
                self.assertEqual(self.lib.login_main_output().count(b'US keyboard'), 2)
                self.assertEqual(self.lib.login_main_derives(), 1)

    def test_a_store_changed_while_waiting_is_read_again(self):
        """The desktop's login can complete an interrupted addition meanwhile."""
        self.lib.login_main_users_after(1)
        try:
            result, events = self.run_login(user_mode=2, lines=[b'bob', b'secret'])
        finally:
            self.lib.login_main_users_after(0)
        self.assertEqual(result, 0)
        self.assertNotIn(b'Login incorrect.', self.lib.login_main_output())
        self.assertNotIn(b'Y', events)

    def test_any_store_mutation_error_is_fatal_without_enrollment_retry(self):
        for state, recovering, flags, count in [(0, False, self.ACTIVE_ERROR, 1), (1, False, self.ACTIVE_ERROR, 1),
                (1, True, self.RECOVER_ERROR, 0)]:
            with self.subTest(state=state, flags=flags):
                result, events = self.run_login(state=state, recovering=recovering, flags=flags)
                self.assertEqual(result, 1)
                self.assertEqual(self.lib.login_main_commits(), count)
                self.assertNotIn(b'X', events)

    def test_shell_gets_only_exact_safe_environment_and_direct_argv(self):
        result, events = self.run_login()
        self.assertEqual(result, 0)
        self.assertEqual(self.lib.login_main_execs(), 1)
        self.assertEqual(self.lib.login_main_environment(), b'HOME=/root\nPATH=/bin:/usr/pkg/bin\nUSER=chosen_admin\n'
                         b'LOGNAME=chosen_admin\nTERM=vt100\nLANG=C.UTF-8\nEDITOR=vim\nVISUAL=vim\nOK_CONSOLE_EPOCH=17\n')
        self.assertNotIn(b'secret', self.lib.login_main_output())
        self.assertLess(events.index(b'C'), events.index(b'X'))

    def test_close_home_and_flush_errors_prevent_exec(self):
        for flags in (self.STORE_CLOSE_ERROR, self.HOME_OPEN_ERROR, self.HOME_MODE_ERROR,
                      self.HOME_CHDIR_ERROR, self.HOME_CLOSE_ERROR, self.FINAL_FLUSH_ERROR):
            with self.subTest(flags=flags):
                result, events = self.run_login(flags=flags)
                self.assertEqual(result, 1)
                self.assertNotIn(b'X', events)
                self.assertIn(b'unable to establish', self.lib.login_main_output())

    def test_exec_error_fails_after_attempt_without_retrying_authentication(self):
        result, events = self.run_login(flags=self.EXEC_ERROR)
        self.assertEqual(result, 1)
        self.assertEqual(self.lib.login_main_execs(), 1)
        self.assertEqual(events.count(b'V'), 1)
        self.assertEqual(self.lib.login_main_commits(), 0)

    def test_identity_and_epoch_errors_prevent_store_and_input(self):
        for flags, environment in [(self.PID_ERROR, None), (self.CREDENTIAL_ERROR, None),
                                   (self.STDIO_ERROR, None), (0, []), (0, [b'OK_CONSOLE_EPOCH=01'])]:
            with self.subTest(flags=flags, environment=environment):
                result, events = self.run_login(flags=flags, environment=environment)
                self.assertEqual(result, 1)
                self.assertNotIn(b'O', events)
                self.assertNotIn(b'I', events)
                self.assertNotIn(b'X', events)

    def test_delay_retries_eintr_but_other_time_errors_are_fatal(self):
        lines = [b'chosen_admin', b'wrong', b'chosen_admin', b'secret']
        result, events = self.run_login(flags=self.SLEEP_INTERRUPTED, lines=lines)
        self.assertEqual(result, 0)
        self.assertEqual(self.lib.login_main_sleeps(), 2)
        for flags in (self.CLOCK_ERROR, self.SLEEP_ERROR):
            result, events = self.run_login(flags=flags, lines=lines)
            self.assertEqual(result, 1)
            self.assertEqual(events.count(b'V'), 1)
            self.assertNotIn(b'X', events)

    def test_rotation_authenticates_then_uses_fresh_salt_and_one_separate_store_operation(self):
        result, events = self.run_login(lines=self.rotation_lines())
        self.assertEqual(result, 0)
        self.assertEqual(self.lib.login_main_prompts(), b'Login: \nLogin: \nPassword: \n'
                         b'New password: \nRepeat new password: \n')
        self.assertEqual(self.lib.login_main_verifies(), 1)
        self.assertEqual(self.lib.login_main_derives(), 1)
        self.assertEqual(self.lib.login_main_rotates(), 1)
        self.assertEqual(self.lib.login_main_commits(), 0)
        self.assertEqual(self.lib.login_main_recovers(), 0)
        self.assertEqual(self.lib.login_main_closes(), 2)
        order = [events.rindex(marker) for marker in (b'V', b'W', b'G', b'D', b'R', b'C', b'H', b'F', b'S', b'X')]
        self.assertEqual(order, sorted(set(order)))
        self.assertEqual(ctypes.string_at(self.lib.login_main_rotated_salt(), 16), bytes(range(16, 32)))
        self.assertEqual(ctypes.string_at(self.lib.login_main_rotated_verifier(), 32),
                         self.rotation_verifiers[b'new-secret'])
        self.assertTrue(events.endswith(b'FSX'))

    def test_selector_is_exact_complete_login_line_and_not_a_password_escape(self):
        for selector in (b':passwdx', b' :passwd', b':passwd ', b':PASSWD',
                         (b':passwd', 1), b':passwd\0'):
            with self.subTest(selector=selector):
                lines = [selector, b'secret', b'chosen_admin', b'secret']
                result, events = self.run_login(lines=lines)
                self.assertEqual(result, 0)
                self.assert_no_rotation(events)
                self.assertEqual(self.lib.login_main_verifies(), 2)
                self.assertEqual(self.lib.login_main_sleeps(), 1)
                self.assertNotIn(b'New password:', self.lib.login_main_prompts())
        result, events = self.run_login(lines=[b'chosen_admin', b':passwd', b'chosen_admin', b'secret'])
        self.assertEqual(result, 0)
        self.assert_no_rotation(events)
        self.assertEqual(self.lib.login_main_verifies(), 2)

    def test_rotation_selector_cannot_bypass_enrollment_activation_or_recovery(self):
        result, events = self.run_login(state=0, lines=[b':passwd', b'chosen_admin', b'secret', b'secret'])
        self.assertEqual(result, 0)
        self.assert_no_rotation(events)
        self.assertEqual(self.lib.login_main_commits(), 1)
        self.assertEqual(self.lib.login_main_verifies(), 0)
        self.assertEqual(self.lib.login_main_prompts().count(b'Account name:'), 2)
        for state, recovering in ((1, False), (1, True), (2, True)):
            with self.subTest(state=state, recovering=recovering):
                result, events = self.run_login(state=state, recovering=recovering,
                    lines=[b':passwd', b'chosen_admin', b'secret'])
                self.assertEqual(result, 0)
                self.assert_no_rotation(events)
                self.assertEqual(self.lib.login_main_verifies(), 1)
                self.assertEqual(self.lib.login_main_prompts(), b'Login: \nLogin: \nPassword: \n')
                self.assertIn(b'Complete account activation or recovery', self.lib.login_main_output())
                self.assertNotIn(b'Enter :passwd', self.lib.login_main_output())

    def test_selected_staged_b_must_authenticate_before_recovery_and_cannot_rotate(self):
        for lines, success in (([b':passwd', b'chosen_admin', b'secret'], False),
                ([b':passwd', b'chosen_admin', b'secret', b'chosen_admin', b'new-secret'], True)):
            with self.subTest(success=success):
                result, events = self.run_login(recovering=True, flags=self.RECOVER_SELECTED_B, lines=lines)
                self.assertEqual(result, 0 if success else 1)
                self.assert_no_rotation(events)
                self.assertEqual(self.lib.login_main_recovers(), int(success))
                self.assertEqual(self.lib.login_main_commits(), 0)
                self.assertNotIn(b'G', events)
                if success:
                    self.assertGreater(events.index(b'r'), events.rindex(b'V'))
                else:
                    self.assertNotIn(b'X', events)

    def test_rotation_request_survives_wrong_name_and_password_with_retry_delay(self):
        lines = [b':passwd', b'other_admin', b'secret', b'chosen_admin', b'wrong-current',
                 b'chosen_admin', b'secret', b'new-secret', b'new-secret']
        result, events = self.run_login(lines=lines, flags=self.SLEEP_INTERRUPTED)
        self.assertEqual(result, 0)
        self.assertEqual(self.lib.login_main_verifies(), 3)
        self.assertEqual(self.lib.login_main_sleeps(), 3)
        self.assertEqual(events.count(b'R'), 1)
        self.assertGreater(events.index(b'R'), events.rindex(b'V'))
        self.assertEqual(self.lib.login_main_output().count(b'Login incorrect.'), 2)
        for flags in (self.CLOCK_ERROR, self.SLEEP_ERROR):
            with self.subTest(flags=flags):
                result, events = self.run_login(lines=lines, flags=flags)
                self.assertEqual(result, 1)
                self.assertEqual(self.lib.login_main_verifies(), 1)
                self.assert_no_rotation(events)
                self.assertNotIn(b'G', events)

    def test_rotation_verifier_error_or_nonboolean_success_never_authorizes_update(self):
        for flags in (self.VERIFY_ERROR, self.VERIFY_NONBOOLEAN):
            with self.subTest(flags=flags):
                result, events = self.run_login(lines=self.rotation_lines()[:3], flags=flags)
                self.assertEqual(result, 1)
                self.assert_no_rotation(events)
                self.assertNotIn(b'G', events)
                self.assertNotIn(b'X', events)

    def test_rotation_rejects_invalid_or_mismatching_new_lines_before_one_update(self):
        attempts = ([b''], [(b'invalid-prefix', 1)], [b'x' * 129], [(b'new\0secret', 1)],
                    [b'candidate-one', b'candidate-two'], [b'candidate-one', b''],
                    [b'candidate-one', (b'invalid-confirmation', 1)],
                    [b'candidate-one', b'x' * 129])
        for attempt in attempts:
            with self.subTest(attempt=attempt):
                lines = self.rotation_lines()[:3] + attempt + [b'new-secret', b'new-secret']
                result, events = self.run_login(lines=lines)
                self.assertEqual(result, 0)
                self.assertEqual(self.lib.login_main_inputs(), len(lines))
                self.assertEqual(self.lib.login_main_derives(), 1)
                self.assertEqual(self.lib.login_main_rotates(), 1)
                self.assertEqual(self.lib.login_main_commits(), 0)
                self.assertEqual(self.lib.login_main_random_calls(), 1)

    def test_rotation_accepts_128_bytes_and_same_plaintext_with_fresh_entropy(self):
        for password in (b'boundary-password-' + b'x' * 110, b'secret'):
            with self.subTest(length=len(password)):
                self.assertIn(len(password), (128, 6))
                result, events = self.run_login(lines=self.rotation_lines(password), new_password=password)
                self.assertEqual(result, 0)
                self.assertEqual(self.lib.login_main_rotates(), 1)
                self.assertEqual(self.lib.login_main_random_calls(), 1)
                self.assertNotEqual(ctypes.string_at(self.lib.login_main_rotated_salt(), 16), bytes(range(16)))
                self.assertEqual(ctypes.string_at(self.lib.login_main_rotated_verifier(), 32),
                                 self.rotation_verifiers[password])

    def test_rotation_input_failure_at_every_prompt_clears_and_never_updates(self):
        for index in range(5):
            with self.subTest(prompt=index):
                lines = self.rotation_lines()[:index] + [(b'unaccepted-secret-prefix', -1)]
                result, events = self.run_login(lines=lines)
                self.assertEqual(result, 1)
                self.assert_no_rotation(events)
                self.assertEqual(self.lib.login_main_commits(), 0)
                self.assertNotIn(b'G', events)
                self.assertNotIn(b'X', events)

    def test_rotation_entropy_partial_eintr_is_fresh_and_errors_never_stage(self):
        result, events = self.run_login(lines=self.rotation_lines(), flags=self.RANDOM_INTERRUPTED_PARTIAL)
        self.assertEqual(result, 0)
        self.assertEqual(self.lib.login_main_random_calls(), 3)
        self.assertEqual(self.lib.login_main_rotates(), 1)
        for flags in (self.RANDOM_UNAVAILABLE, self.RANDOM_PARTIAL_ERROR,
                      self.RANDOM_ZERO, self.RANDOM_OVERCOUNT):
            with self.subTest(flags=flags):
                result, events = self.run_login(lines=self.rotation_lines(), flags=flags)
                self.assertEqual(result, 1)
                self.assert_no_rotation(events)
                self.assertEqual(self.lib.login_main_derives(), 0)
                self.assertEqual(self.lib.login_main_commits(), 0)
                self.assertNotIn(b'X', events)

    def test_rotation_derive_or_uncertain_store_failure_exits_without_retry_or_success(self):
        for flags, expected_rotations in ((self.DERIVE_ERROR, 0), (self.ROTATE_ERROR, 1)):
            with self.subTest(flags=flags):
                result, events = self.run_login(lines=self.rotation_lines(), flags=flags)
                self.assertEqual(result, 1)
                self.assertEqual(self.lib.login_main_derives(), 1)
                self.assertEqual(self.lib.login_main_rotates(), expected_rotations)
                self.assertEqual(self.lib.login_main_commits(), 0)
                self.assertEqual(self.lib.login_main_inputs(), 5)
                self.assertEqual(self.lib.login_main_closes(), 2)
                self.assertNotIn(b'S', events)
                self.assertNotIn(b'X', events)

    def test_rotation_final_checks_precede_success_and_consume_store_once(self):
        for flags in (self.STORE_CLOSE_ERROR, self.HOME_OPEN_ERROR, self.HOME_MODE_ERROR,
                      self.HOME_CHDIR_ERROR, self.HOME_CLOSE_ERROR, self.FINAL_IDENTITY_ERROR,
                      self.FINAL_FLUSH_ERROR):
            with self.subTest(flags=flags):
                result, events = self.run_login(lines=self.rotation_lines(), flags=flags)
                self.assertEqual(result, 1)
                self.assertEqual(self.lib.login_main_rotates(), 1)
                self.assertEqual(self.lib.login_main_closes(), 2)
                self.assertNotIn(b'S', events)
                self.assertNotIn(b'X', events)
        result, events = self.run_login(lines=self.rotation_lines(), flags=self.EXEC_ERROR)
        self.assertEqual(result, 1)
        self.assertTrue(events.endswith(b'SXq'))
        self.assertEqual(self.lib.login_main_execs(), 1)
        self.assertEqual(self.lib.login_main_rotates(), 1)

    def test_rotation_output_errors_never_retry_mutation_or_exec(self):
        cases = [(b'Enter :passwd at Login to change an account password.\n', self.rotation_lines(), 0),
                 (b'Authenticate the current account password.\n', self.rotation_lines(), 0),
                 (b'If saving is interrupted, the next sign-in may require the new password.\n', self.rotation_lines(), 0),
                 (b'Use a nonempty password of at most 128 bytes.\n', self.rotation_lines()[:3] + [b''], 0),
                 (b'Passwords did not match.\n', self.rotation_lines()[:3] + [b'one', b'two'], 0),
                 (b'Password changed.\n', self.rotation_lines(), 1)]
        for message, lines, expected_rotations in cases:
            with self.subTest(message=message):
                result, events = self.run_login(lines=lines, fail_write=message)
                self.assertEqual(result, 1)
                self.assertEqual(self.lib.login_main_rotates(), expected_rotations)
                self.assertNotIn(b'S', events)
                self.assertNotIn(b'X', events)

    def test_rotation_never_exposes_secrets_in_output_argv_or_fixed_environment(self):
        password = b'NewCredential-Q7-WholeSecret-9p4'
        result, events = self.run_login(lines=self.rotation_lines(password), new_password=password)
        self.assertEqual(result, 0)
        output = self.lib.login_main_output()
        environment = self.lib.login_main_environment()
        self.assertNotIn(b'secret', output)
        self.assertNotIn(b'secret', environment)
        for start in range(len(password) - 7):
            self.assertNotIn(password[start:start + 8], output)
            self.assertNotIn(password[start:start + 8], environment)
        self.assertEqual(output.count(b'Password changed.'), 1)
        self.assertEqual(environment, b'HOME=/root\nPATH=/bin:/usr/pkg/bin\nUSER=chosen_admin\n'
                         b'LOGNAME=chosen_admin\nTERM=vt100\nLANG=C.UTF-8\nEDITOR=vim\nVISUAL=vim\nOK_CONSOLE_EPOCH=17\n')
        self.assertTrue(events.endswith(b'FSX'))


    def test_ordinary_authentication_drops_before_fixed_environment_exec(self):
        result, events = self.run_login(user_mode=1, lines=[b'alice', b'secret'])
        self.assertEqual(result, 0)
        self.assertLess(events.index(b'V'), events.rindex(b'Q'))
        self.assertLess(events.rindex(b'Q'), events.index(b'E'))
        self.assertLess(events.index(b'C'), events.index(b'E'))
        self.assertTrue(events.endswith(b'EjgFX'))
        self.assertEqual(self.lib.login_main_environment(),
                         b'HOME=/home/alice\nPATH=/bin:/usr/pkg/bin\nUSER=alice\nLOGNAME=alice\nTERM=vt100\nLANG=C.UTF-8\nEDITOR=vim\nVISUAL=vim\nOK_CONSOLE_EPOCH=17\n')
        self.assertEqual(self.lib.login_main_commits(), 0)
        self.assertEqual(self.lib.login_main_rotates(), 0)

    def test_ordinary_wrong_or_unknown_name_pays_kdf_delay_without_drop(self):
        for attempt in ([b'alice', b'wrong'], [b'unknown', b'secret']):
            with self.subTest(attempt=attempt):
                result, events = self.run_login(user_mode=1, lines=attempt+[b'alice', b'secret'])
                self.assertEqual(result, 0)
                self.assertEqual(self.lib.login_main_verifies(), 2)
                self.assertEqual(self.lib.login_main_sleeps(), 1)
                self.assertGreater(events.index(b'E'), events.rindex(b'V'))

    @staticmethod
    def add_lines():
        return [b':useradd', b'chosen_admin', b'secret', b'carol', b'new-secret', b'new-secret']

    def test_add_authenticates_admin_stages_then_prepares_then_publishes(self):
        result, events = self.run_login(user_mode=1, lines=self.add_lines())
        self.assertEqual(result, 0)
        for left, right in ((b'V',b'N'),(b'N',b'A'),(b'A',b'T'),(b'T',b'B'),(b'B',b'Y'),(b'Y',b'Q')):
            self.assertLess(events.rindex(left),events.rindex(right))
        self.assertNotIn(b'E',events)
        self.assertIn(b'Account created.',self.lib.login_main_output())
        self.assertNotIn(b'new-secret',self.lib.login_main_output())

    def test_ordinary_credentials_cannot_authorize_add(self):
        result, events = self.run_login(user_mode=1,
            lines=[b':useradd',b'alice',b'secret',b'chosen_admin',b'secret',b'carol',b'new-secret',b'new-secret'])
        self.assertEqual(result,0)
        self.assertEqual(self.lib.login_main_verifies(),2)
        self.assertEqual(self.lib.login_main_sleeps(),1)
        self.assertGreater(events.index(b'T'),events.rindex(b'V'))

    def test_add_failure_never_publishes_before_home_or_executes(self):
        for failure, absent in ((128,b'T'),(256,b'T'),(2,b'B'),(4,b'Y'),(8,b'X'),(32,b'X')):
            with self.subTest(failure=failure):
                result, events = self.run_login(user_mode=1,user_failures=failure,lines=self.add_lines())
                self.assertEqual(result,1)
                self.assertNotIn(absent,events)
                self.assertNotIn(b'Account created.',self.lib.login_main_output())
                self.assertNotIn(b'X',events)

    def test_failed_home_rolls_back_and_existing_users_can_still_log_in(self):
        result, events = self.run_login(user_mode=1, user_failures=4, lines=self.add_lines())
        self.assertEqual(result, 1)
        self.assertIn(b'TBHD', events)
        result, events = self.run_login(user_mode=2, lines=[b'alice', b'secret'])
        self.assertEqual(result, 0)
        self.assertIn(b'E', events)
        self.assertNotIn(b'Y', events)

    def test_staged_add_rejects_new_user_then_admin_completes_home_and_registry(self):
        result, events = self.run_login(user_mode=2,
            lines=[b'bob',b'secret',b'chosen_admin',b'secret'])
        self.assertEqual(result,0)
        self.assertEqual(self.lib.login_main_verifies(),2)
        self.assertLess(events.rindex(b'V'),events.index(b'B'))
        self.assertLess(events.index(b'B'),events.index(b'Y'))
        self.assertNotIn(b'T',events)
        self.assertNotIn(b'E',events)

    def test_admin_can_cancel_only_an_unstarted_home(self):
        lines = [b':canceladd', b'alice', b'secret', b'chosen_admin', b'secret']
        result, events = self.run_login(user_mode=2, user_failures=4, lines=lines)
        self.assertEqual(result, 0)
        self.assertEqual(self.lib.login_main_verifies(), 2)
        self.assertIn(b'ZPD', events)
        self.assertFalse(set(events) & set(b'BY'))
        self.assertIn(b'Account addition cancelled.', self.lib.login_main_output())
        for fault, forbidden in ((2, b'PDX'), (256, b'DX'), (8, b'X'), (512, b'PDX')):
            result, events = self.run_login(user_mode=2, user_failures=fault, lines=lines)
            self.assertEqual(result, 1)
            self.assertFalse(set(events) & set(forbidden), events)

    def test_staged_add_sync_failure_precedes_home(self):
        result, events = self.run_login(user_mode=2, user_failures=2)
        self.assertEqual(result, 1)
        self.assertIn(b'Z', events)
        self.assertFalse(set(events) & set(b'BYX'))

    def test_staged_add_home_failure_leaves_registry_unpublished(self):
        result,events=self.run_login(user_mode=2,user_failures=4)
        self.assertEqual(result,1)
        self.assertIn(b'B',events)
        self.assertNotIn(b'Y',events)
        self.assertNotIn(b'X',events)

    def test_ordinary_cannot_login_during_administrator_activation_or_recovery(self):
        for state,recovering in ((1,False),(2,True)):
            with self.subTest(state=state,recovering=recovering):
                result,events=self.run_login(state=state,recovering=recovering,user_mode=1,
                    lines=[b'alice',b'secret',b'chosen_admin',b'secret'])
                self.assertEqual(result,0)
                self.assertEqual(self.lib.login_main_verifies(),2)
                self.assertNotIn(b'E',events)

    def test_ordinary_rotation_updates_only_selected_user(self):
        result,events=self.run_login(user_mode=1,
            lines=[b':passwd',b'alice',b'secret',b'new-secret',b'new-secret'])
        self.assertEqual(result,0)
        self.assertLess(events.index(b'V'),events.index(b'U'))
        self.assertLess(events.index(b'U'),events.index(b'E'))
        self.assertNotIn(b'R',events)
        self.assertEqual(self.lib.login_main_rotates(),0)
        self.assertIn(b'Password changed.',self.lib.login_main_output())

    def test_staged_rotation_recovers_only_matching_new_credentials(self):
        result,events=self.run_login(user_mode=3,
            lines=[b'alice',b'secret',b'alice',b'new-secret'])
        self.assertEqual(result,0)
        self.assertEqual(self.lib.login_main_verifies(),2)
        self.assertGreater(events.index(b'Y'),events.rindex(b'V'))
        self.assertLess(events.index(b'Y'),events.index(b'E'))
        result,events=self.run_login(user_mode=3)
        self.assertEqual(result,0)
        self.assertNotIn(b'Y',events)
        self.assertNotIn(b'E',events)

    def test_registry_open_close_and_home_entry_fail_closed(self):
        for failure in (1,32,64):
            with self.subTest(failure=failure):
                result,events=self.run_login(user_mode=1,user_failures=failure,lines=[b'alice',b'secret'])
                self.assertEqual(result,1)
                self.assertNotIn(b'X',events)
        result,events=self.run_login(user_mode=1,user_failures=16,
            lines=[b':passwd',b'alice',b'secret',b'new-secret',b'new-secret'])
        self.assertEqual(result,1)
        self.assertIn(b'U',events)
        self.assertNotIn(b'E',events)
        self.assertNotIn(b'X',events)


    def test_unrelated_ordinary_login_preserves_staged_rotation(self):
        result, events = self.run_login(user_mode=3, lines=[b'bob', b'secret'])
        self.assertEqual(result, 0)
        self.assertNotIn(b'Y', events)
        self.assertNotIn(b'U', events)
        self.assertIn(b'E', events)
        self.assertEqual(self.lib.login_main_environment(),
                         b'HOME=/home/bob\nPATH=/bin:/usr/pkg/bin\nUSER=bob\nLOGNAME=bob\nTERM=vt100\nLANG=C.UTF-8\nEDITOR=vim\nVISUAL=vim\nOK_CONSOLE_EPOCH=17\n')
        result, events = self.run_login(user_mode=3,
            lines=[b':passwd', b'bob', b'secret', b'new-secret', b'new-secret'])
        self.assertEqual(result, 1)
        self.assertNotIn(b'Y', events)
        self.assertNotIn(b'U', events)
        self.assertNotIn(b'E', events)
        self.assertNotIn(b'X', events)

if __name__ == '__main__':
    unittest.main()
