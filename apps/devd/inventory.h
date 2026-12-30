#ifndef OK_DEVD_INVENTORY_H
#define OK_DEVD_INVENTORY_H

/*
 * devd's device inventory model (docs/DEVICE_MANAGER.md): fixed-capacity
 * snapshots of device nodes, CPUs and driver modules, their difference, the
 * published snapshot text and the /etc/devd.conf policy. Pure functions over
 * caller memory; apps/devd/main.c does the scanning and publication.
 */

#include <stddef.h>
#include <stdint.h>

enum
{
    DD_ENTRIES = 100,
    DD_PATH = 48,
    DD_RULES = 16,
    DD_LOADS = 8,
    DD_SNAPSHOT_BYTES = 12000,
    DD_CONFIG_BYTES = 2048,
};

enum dd_kind
{
    DD_NODE = 1,
    DD_CPU = 2,
    DD_MODULE = 3,
    DD_DISK = 4
};

struct dd_entry
{
    enum dd_kind kind;
    char name[DD_PATH]; /* node: /dev path; cpu: decimal id; module: name */
    char type;          /* node: 'c' char, 'b' block, 'd' directory; cpu: '1' online, '0' offline; module: 'm' */
    uint32_t major, minor, mode, uid, gid;
    uint64_t sectors;
    uint32_t logical_bytes, partition;
    uint64_t inode; /* node identity; the native stat record has no device number */
};

struct dd_snapshot
{
    unsigned count;
    struct dd_entry entries[DD_ENTRIES];
};

struct dd_rule
{
    char path[DD_PATH];
    uint32_t uid, gid, mode;
};

struct dd_config
{
    unsigned rules, loads;
    uint32_t interval_ms;
    struct dd_rule rule[DD_RULES];
    char load[DD_LOADS][32];
};

enum dd_change
{
    DD_ADDED,
    DD_REMOVED,
    DD_CHANGED
};

void dd_reset(struct dd_snapshot* snapshot);
/* Append an entry; -1 when full or the name does not fit. */
int dd_add(struct dd_snapshot* snapshot, const struct dd_entry* entry);
/* Parse the boot inventory in /run/disks. */
int dd_disks(struct dd_snapshot* snapshot, const char* text, size_t size);
struct media_snapshot;
void dd_media(struct dd_snapshot* snapshot, const struct media_snapshot* media);
/* Sort by (kind, name) so snapshots compare and diff deterministically. */
void dd_sort(struct dd_snapshot* snapshot);
/* Report every difference between two sorted snapshots; returns their count. */
unsigned dd_diff(
    const struct dd_snapshot* before,
    const struct dd_snapshot* after,
    void (*report)(void* context, enum dd_change change, const struct dd_entry* entry),
    void* context
);
/* Record verified policy changes without absorbing a replacement node. */
void dd_policy_applied(struct dd_snapshot* snapshot, const struct dd_rule* rule, uint64_t inode);
/* The published text; returns its length or 0 when it does not fit. */
size_t dd_encode(const struct dd_snapshot* snapshot, uint64_t generation, char* out, size_t capacity);
/* Parse cpulist text ("0-3,5\n") into a bitmask of CPUs 0..63; -1 malformed. */
int dd_cpulist(const char* text, size_t size, uint64_t* mask);
/*
 * /etc/devd.conf, version 1:
 *   OK_DEVD_CONFIG 1
 *   node PATH UID GID MODE        desired owner and octal mode of a /dev node
 *   load NAME                     load /lib/modules/NAME.okmod at startup
 *   interval-ms N                 rescan interval, 100..10000 (default 500)
 * Comments start with '#'; any malformed line refuses the whole file.
 */
int dd_config_parse(const char* bytes, size_t size, struct dd_config* config);

#endif
