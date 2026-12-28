#ifndef OK_LOGIN_LOCK_H
#define OK_LOGIN_LOCK_H

#include <stdint.h>

/*
 * The account store's writer lock. accounts.db and users.db have two readers
 * and writers since sessiond enrolls and authenticates for the graphical
 * login: whoever opens a store, or carries a transaction from its first
 * staging to its last publication, holds this lock. It is not held while a
 * person types: a store opened before a prompt compares its observed bytes
 * again inside every transaction and refuses when they changed.
 *
 * The native personality has no file lock call, so the lock is a set of
 * claims in a root-only directory of the RAM filesystem /run: one empty file
 * per claimant, named by its process ID. A claimant enters when, after
 * publishing its claim, it lists no other live claim; of two claimants the
 * higher process ID withdraws. Both cannot enter, because the later claim
 * lists the earlier one. The kernel never reuses a process ID within a boot,
 * so a claim whose process is gone is stale for certain and is removed, and a
 * reboot empties /run: no crash leaves the store locked.
 */
#define OK_ACCOUNT_LOCK_DIRECTORY "/run/accounts.lock"

struct ok_account_lock
{
    int directory;
};

#define OK_ACCOUNT_LOCK_FREE {.directory = -1}

/* 0, or -1 with errno: ETIMEDOUT when another live process kept it. One lock
 * per process at a time. */
int ok_account_lock(struct ok_account_lock* lock, uint32_t timeout_ms);
/* Idempotent; keeps errno. */
void ok_account_unlock(struct ok_account_lock* lock);
/* Held until this process ends: its claim is a name and its pid, so nothing
 * stays open. */
void ok_account_lock_keep(struct ok_account_lock* lock);

#endif
