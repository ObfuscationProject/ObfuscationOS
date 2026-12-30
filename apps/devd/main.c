/*
 * devd: device inventory and /dev policy (docs/DEVICE_MANAGER.md).
 *
 * A root notify service. It enumerates the device nodes of /dev (with
 * /dev/input and /dev/pts), the CPUs of /sys/devices/system/cpu and the
 * driver modules in /lib/modules, publishes the inventory atomically in
 * /run/devd/devices with a generation that increases on every change, and
 * rescans at the configured interval: the kernel offers no device event
 * channel to user space, so a hot change (a CPU taken offline, a PTY pair
 * allocated, a seat device attached) is seen by the next scan.
 *
 * /etc/devd.conf (apps/devd/inventory.h) adds policy: `node` rules give the
 * owner and mode a /dev node should have, checked on every scan and applied
 * with chown/chmod until verified. `load` asks the kernel for a driver module
 * from /lib/modules at startup and records its answer.
 *
 * Records:
 *   OK_DEVD ready pid=P generation=G nodes=N cpus=C modules=M
 *   OK_DEVD event=added|removed|changed kind=node|cpu|module|disk name=X generation=G [online=0|1]
 *   OK_DEVD policy path=X want=MODE:UID:GID have=MODE:UID:GID result=applied|refused errno=E
 *   OK_DEVD module name=X load=pass|fail errno=E
 */
#include <ok/dirent.h>
#include <ok/syscall.h>
#include "../disks/device.h"
#include "../lib/startup.h"
#include "../seat/seat_text.h"
#include "inventory.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

#ifndef S_ISBLK
#define S_ISBLK(mode) (((mode) & 0170000) == 0060000)
#endif

#define RUN_DIRECTORY "/run/devd"
#define SNAPSHOT "/run/devd/devices"
#define SNAPSHOT_NEXT "/run/devd/devices.next"
#define CONFIG "/etc/devd.conf"

static struct dd_config config;
static uint64_t generation;

static int ready_descriptor(char** environment)
{
    const char* value = 0;
    for (; environment && *environment; ++environment)
    {
        if (!strncmp(*environment, "OK_SERVICE_READY_FD=", 20))
        {
            if (value)
            {
                return -2;
            }
            value = *environment + 20;
        }
    }
    if (!value)
    {
        return -1;
    }
    unsigned result = 0, digits = 0;
    for (const char* p = value; *p; ++p)
    {
        if (*p < '0' || *p > '9' || ++digits > 2)
        {
            return -2;
        }
        result = result * 10 + (unsigned)(*p - '0');
    }
    return digits && result >= 3 && result < 32 ? (int)result : -2;
}

static void decode_device(unsigned device, uint32_t* major, uint32_t* minor)
{
    /* Linux's 32-bit dev_t encoding, which the native stat record uses. */
    *major = (device & 0xfff00u) >> 8;
    *minor = (device & 0xffu) | ((device >> 12) & 0xfff00u);
}

/* ABI 108 devfs has eight permanent character nodes with fixed ownership
 * and permissions. Only reuse their published metadata. In particular
 * always stat seat, audio, module and PTY entries, even for the same inode. */
static const struct dd_entry* fixed_node(const struct dd_snapshot* previous, const struct dirent* entry)
{
    static const char* const fixed[] = {"null", "zero", "full", "tty", "console", "ptmx", "random", "urandom"};
    for (unsigned i = 0; i < sizeof(fixed) / sizeof(*fixed); ++i)
    {
        if (strcmp(entry->d_name, fixed[i]))
        {
            continue;
        }
        for (unsigned j = 0; j < previous->count; ++j)
        {
            const struct dd_entry* node = &previous->entries[j];
            if (node->kind == DD_NODE && node->type == 'c' && node->inode == entry->d_ino
                && !strcmp(node->name + sizeof("/dev/") - 1, fixed[i]))
            {
                return node;
            }
        }
        break;
    }
    return 0;
}

static int scan_directory(struct dd_snapshot* snapshot, const char* path, int depth, const struct dd_snapshot* previous)
{
    int fd;
    do
    {
        fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0)
    {
        return !depth && errno == ENOENT ? 0 : -1;
    }
    _Alignas(struct dirent) char buffer[1024];
    unsigned first = snapshot->count;
    for (;;)
    {
        ssize_t count = getdents64(fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count < 0)
        {
            int error = errno;
            close(fd);
            errno = error;
            return -1;
        }
        if (!count)
        {
            break;
        }
        for (ssize_t at = 0; at < count;)
        {
            struct dirent* entry = (struct dirent*)(void*)(buffer + at);
            const size_t header = offsetof(struct dirent, d_name);
            if ((size_t)(count - at) <= header || entry->d_reclen <= header || entry->d_reclen > count - at)
            {
                close(fd);
                errno = EIO;
                return -1;
            }
            size_t name = 0;
            while (name < sizeof(entry->d_name) && header + name < entry->d_reclen && entry->d_name[name])
            {
                ++name;
            }
            if (!name || name == sizeof(entry->d_name) || header + name == entry->d_reclen)
            {
                close(fd);
                errno = EIO;
                return -1;
            }
            at += entry->d_reclen;
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            {
                continue;
            }
            const struct dd_entry* fixed = previous ? fixed_node(previous, entry) : 0;
            if (fixed)
            {
                if (dd_add(snapshot, fixed) < 0)
                {
                    close(fd);
                    errno = ENOSPC;
                    return -1;
                }
                continue;
            }
            struct dd_entry e = {.kind = DD_NODE};
            struct stat s;
            int result;
            do
            {
                result = fstatat(fd, entry->d_name, &s, AT_SYMLINK_NOFOLLOW);
            } while (result < 0 && errno == EINTR);
            if (result < 0)
            {
                if (errno == ENOENT)
                {
                    continue;
                }
                int error = errno;
                close(fd);
                errno = error;
                return -1;
            }
            if (S_ISCHR(s.st_mode))
            {
                e.type = 'c';
            }
            else if (S_ISBLK(s.st_mode))
            {
                e.type = 'b';
            }
            else if (S_ISDIR(s.st_mode))
            {
                e.type = 'd';
            }
            else
            {
                continue;
            }
            size_t base = strlen(path);
            if (base + 1 + name >= sizeof(e.name))
            {
                close(fd);
                errno = ENAMETOOLONG;
                return -1;
            }
            memcpy(e.name, path, base);
            e.name[base] = '/';
            memcpy(e.name + base + 1, entry->d_name, name + 1);
            /* okcrt's stat always reports st_rdev 0: the native record
             * (ok_stat_v2) carries no device number. */
            decode_device(s.st_rdev, &e.major, &e.minor);
            if (e.type == 'd')
            {
                e.major = e.minor = 0;
            }
            e.inode = s.st_ino;
            e.mode = s.st_mode & 07777;
            e.uid = s.st_uid;
            e.gid = s.st_gid;
            if (dd_add(snapshot, &e) < 0)
            {
                close(fd);
                errno = ENOSPC;
                return -1;
            }
        }
    }
    close(fd);
    /* Children append entries beyond this directory's range. */
    unsigned end = snapshot->count;
    for (unsigned i = first; depth > 0 && i < end; ++i)
    {
        const struct dd_entry* child = &snapshot->entries[i];
        if (child->type == 'd' && scan_directory(snapshot, child->name, depth - 1, 0) < 0)
        {
            return -1;
        }
    }
    return 0;
}

static ssize_t read_small(const char* path, char* buffer, size_t capacity)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    size_t used = 0;
    for (;;)
    {
        ssize_t count = read(fd, buffer + used, capacity - used);
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count <= 0)
        {
            close(fd);
            return count < 0 ? -1 : (ssize_t)used;
        }
        used += (size_t)count;
        if (used == capacity)
        {
            close(fd);
            errno = EFBIG;
            return -1;
        }
    }
}

static int scan_cpus(struct dd_snapshot* snapshot)
{
    char text[64];
    uint64_t present, online;
    ssize_t size = read_small("/sys/devices/system/cpu/present", text, sizeof(text));
    if (size < 0)
    {
        return errno == ENOENT ? 0 : -1;
    }
    if (dd_cpulist(text, (size_t)size, &present) < 0)
    {
        errno = EINVAL;
        return -1;
    }
    size = read_small("/sys/devices/system/cpu/online", text, sizeof(text));
    if (size < 0 || dd_cpulist(text, (size_t)size, &online) < 0)
    {
        errno = EINVAL;
        return -1;
    }
    for (unsigned cpu = 0; cpu < 64; ++cpu)
    {
        if (!(present >> cpu & 1))
        {
            continue;
        }
        struct dd_entry e = {.kind = DD_CPU, .type = (online >> cpu & 1) ? '1' : '0'};
        struct text_line t;
        text_reset(&t);
        text_u64(&t, cpu);
        memcpy(e.name, t.bytes, t.size);
        if (dd_add(snapshot, &e) < 0)
        {
            errno = ENOSPC;
            return -1;
        }
    }
    return 0;
}

static int scan_modules(struct dd_snapshot* snapshot)
{
    int fd = open("/lib/modules", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
    {
        return errno == ENOENT ? 0 : -1;
    }
    char buffer[1024];
    for (;;)
    {
        ssize_t count = getdents64(fd, buffer, sizeof(buffer));
        if (count <= 0)
        {
            int error = errno;
            close(fd);
            errno = error;
            return count < 0 ? -1 : 0;
        }
        for (ssize_t at = 0; at < count;)
        {
            struct dirent* entry = (struct dirent*)(void*)(buffer + at);
            at += entry->d_reclen;
            if (!entry->d_reclen)
            {
                break;
            }
            size_t length = strlen(entry->d_name);
            if (length <= 6 || strcmp(entry->d_name + length - 6, ".okmod") || length - 6 >= DD_PATH)
            {
                continue;
            }
            struct dd_entry e = {.kind = DD_MODULE, .type = 'm'};
            memcpy(e.name, entry->d_name, length - 6);
            if (dd_add(snapshot, &e) < 0)
            {
                close(fd);
                errno = ENOSPC;
                return -1;
            }
        }
    }
}

static int scan(struct dd_snapshot* snapshot, const struct dd_snapshot* previous)
{
    dd_reset(snapshot);
    if (scan_directory(snapshot, "/dev", 1, previous) < 0 || scan_cpus(snapshot) < 0 || scan_modules(snapshot) < 0)
    {
        return -1;
    }
    char disks[2049];
    ssize_t bytes = read_small("/run/disks", disks, sizeof(disks));
    if (bytes < 0 && errno != ENOENT)
    {
        return -1;
    }
    if (bytes >= 0 && dd_disks(snapshot, disks, (size_t)bytes))
    {
        errno = EIO;
        return -1;
    }
    /* A recovery FAT mount can also contain a file called .scan. */
    struct stat marker;
    if (bytes > 0 && !lstat("/run/removable", &marker) && S_ISREG(marker.st_mode) && !marker.st_uid)
    {
        struct media_snapshot media;
        int fd = open("/media/.scan", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (fd >= 0)
        {
            ssize_t n = read(fd, &media, sizeof(media));
            close(fd);
            if (n != sizeof(media))
            {
                return -1;
            }
            dd_media(snapshot, &media);
        }
        else if (errno != ENOENT)
        {
            return -1;
        }
    }
    dd_sort(snapshot);
    return 0;
}

static int publish(const struct dd_snapshot* snapshot)
{
    static char text[DD_SNAPSHOT_BYTES];
    size_t size = dd_encode(snapshot, generation + 1, text, sizeof(text));
    if (!size)
    {
        errno = ENOSPC;
        return -1;
    }
    if (mkdir(RUN_DIRECTORY, 0755) < 0 && errno != EEXIST)
    {
        return -1;
    }
    int fd = open(SNAPSHOT_NEXT, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0)
    {
        return -1;
    }
    size_t sent = 0;
    while (sent < size)
    {
        ssize_t count = write(fd, text + sent, size - sent);
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count <= 0)
        {
            int error = errno;
            close(fd);
            errno = count ? error : EIO;
            return -1;
        }
        sent += (size_t)count;
    }
    if (fchmod(fd, 0644) < 0)
    {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    if (close(fd) < 0)
    {
        return -1;
    }
    /* Readers see the old or the new snapshot, never a partial one. */
    return rename(SNAPSHOT_NEXT, SNAPSHOT);
}

static const char* kind_name(enum dd_kind kind)
{
    return kind == DD_NODE ? "node" : kind == DD_CPU ? "cpu" : kind == DD_DISK ? "disk" : "module";
}

static void mode_text(struct text_line* t, uint32_t mode, uint32_t uid, uint32_t gid)
{
    char digits[5] = {
        (char)('0' + (mode >> 9 & 7)),
        (char)('0' + (mode >> 6 & 7)),
        (char)('0' + (mode >> 3 & 7)),
        (char)('0' + (mode & 7)),
        0
    };
    text_add(t, digits);
    text_add(t, ":");
    text_u64(t, uid);
    text_add(t, ":");
    text_u64(t, gid);
}

enum policy_result
{
    POLICY_APPLIED,
    POLICY_REFUSED,
    POLICY_UNVERIFIED
};

static enum policy_result apply_policy(struct dd_snapshot* snapshot, const struct dd_entry* e)
{
    if (e->kind != DD_NODE)
    {
        return POLICY_APPLIED;
    }
    for (unsigned i = 0; i < config.rules; ++i)
    {
        const struct dd_rule* rule = &config.rule[i];
        if (strcmp(rule->path, e->name))
        {
            continue;
        }
        if (rule->mode == e->mode && rule->uid == e->uid && rule->gid == e->gid)
        {
            return POLICY_APPLIED;
        }
        enum policy_result result = POLICY_APPLIED;
        int error = 0;
        int ownership = rule->uid != e->uid || rule->gid != e->gid;
        if (ownership && chown(e->name, rule->uid, rule->gid) < 0)
        {
            result = POLICY_REFUSED;
            error = errno;
        }
        if (!result && rule->mode != e->mode && chmod(e->name, rule->mode) < 0)
        {
            /* A successful chown already changed the observed entry. */
            result = ownership ? POLICY_UNVERIFIED : POLICY_REFUSED;
            error = errno;
        }
        struct stat after = {0};
        if (!result)
        {
            int status;
            do
            {
                status = lstat(e->name, &after);
            } while (status < 0 && errno == EINTR);
            if (status < 0)
            {
                result = POLICY_UNVERIFIED;
                error = errno;
            }
        }
        if (!result
            && (after.st_ino != e->inode || after.st_uid != rule->uid || after.st_gid != rule->gid
                || (after.st_mode & 07777) != rule->mode))
        {
            result = POLICY_UNVERIFIED;
            error = EIO;
        }
        struct text_line t;
        text_reset(&t);
        text_add(&t, "OK_DEVD policy");
        text_ks(&t, "path", e->name);
        text_add(&t, " want=");
        mode_text(&t, rule->mode, rule->uid, rule->gid);
        text_add(&t, " have=");
        mode_text(&t, e->mode, e->uid, e->gid);
        text_add(&t, result ? " result=refused" : " result=applied");
        text_kv(&t, "errno", (uint64_t)error);
        text_add(&t, "\n");
        text_emit(STDOUT_FILENO, &t);
        if (!result)
        {
            dd_policy_applied(snapshot, rule, after.st_ino);
        }
        return result;
    }
    return POLICY_APPLIED;
}

/* A refused change may leave no inventory difference to trigger a retry. */
static enum policy_result apply_rules(struct dd_snapshot* snapshot)
{
    enum policy_result status = POLICY_APPLIED;
    for (unsigned i = 0; i < snapshot->count; ++i)
    {
        const struct dd_entry* e = &snapshot->entries[i];
        enum policy_result result = apply_policy(snapshot, e);
        if (result == POLICY_UNVERIFIED)
        {
            return result;
        }
        if (result == POLICY_REFUSED
            && (!strcmp(e->name, "/dev/seat0") || !strncmp(e->name, "/dev/display", 12)
                || !strncmp(e->name, "/dev/input/event", 16)))
        {
            status = POLICY_REFUSED;
        }
    }
    return status;
}

static void report(void* context, enum dd_change change, const struct dd_entry* e)
{
    (void)context;
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OK_DEVD event=");
    text_add(&t, change == DD_ADDED ? "added" : change == DD_REMOVED ? "removed" : "changed");
    text_ks(&t, "kind", kind_name(e->kind));
    text_ks(&t, "name", e->name);
    text_kv(&t, "generation", generation + 1);
    if (e->kind == DD_CPU)
    {
        text_add(&t, e->type == '1' ? " online=1" : " online=0");
    }
    text_add(&t, "\n");
    text_emit(STDOUT_FILENO, &t);
}

static int load_config(void)
{
    static char bytes[DD_CONFIG_BYTES + 1];
    struct stat s;
    int fd = open(CONFIG, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
    {
        return errno == ENOENT ? 0 : -1;
    }
    /* Policy is root's: refuse a file others could have written. */
    if (fstat(fd, &s) < 0 || !S_ISREG(s.st_mode) || s.st_uid || (s.st_mode & 022))
    {
        close(fd);
        errno = EACCES;
        return -1;
    }
    size_t used = 0;
    for (;;)
    {
        ssize_t count = read(fd, bytes + used, sizeof(bytes) - used);
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count < 0)
        {
            int error = errno;
            close(fd);
            errno = error;
            return -1;
        }
        if (!count)
        {
            break;
        }
        used += (size_t)count;
        if (used == sizeof(bytes))
        {
            close(fd);
            errno = EFBIG;
            return -1;
        }
    }
    close(fd);
    if (dd_config_parse(bytes, used, &config) < 0)
    {
        errno = EINVAL;
        return -1;
    }
    return 1;
}

static void load_modules(void)
{
    for (unsigned i = 0; i < config.loads; ++i)
    {
        char path[64] = "/lib/modules/";
        size_t length = strlen(config.load[i]);
        memcpy(path + 13, config.load[i], length);
        memcpy(path + 13 + length, ".okmod", 7);
        long result = ok_syscall_ret(ok_syscall1(OK_SYS_LOAD_MODULE, (long)path));
        struct text_line t;
        text_reset(&t);
        text_add(&t, "OK_DEVD module");
        text_ks(&t, "name", config.load[i]);
        text_add(&t, result < 0 ? " load=fail" : " load=pass");
        text_kv(&t, "errno", result < 0 ? (uint64_t)errno : 0);
        text_add(&t, "\n");
        text_emit(STDOUT_FILENO, &t);
    }
}

static unsigned count_kind(const struct dd_snapshot* s, enum dd_kind kind)
{
    unsigned n = 0;
    for (unsigned i = 0; i < s->count; ++i)
    {
        n += s->entries[i].kind == kind;
    }
    return n;
}

int main(int argc, char** argv, char** environment)
{
    STARTUP("devd", "start");
    (void)argv;
    static struct dd_snapshot current, next;
    int ready_fd = ready_descriptor(environment), ready = 0;
    if (argc != 1 || geteuid() || getegid() || ready_fd == -2)
    {
        fputs("devd: invalid service launch\n", stderr);
        return 1;
    }
    config.interval_ms = 500;
    if (load_config() < 0)
    {
        perror("devd: " CONFIG);
        return 1;
    }
    int warned = 0;
    STARTUP("devd", "config");
    load_modules();
    dd_reset(&current);
    for (;;)
    {
        struct timespec pause = {(time_t)(config.interval_ms / 1000), (long)(config.interval_ms % 1000) * 1000000L};
        if (scan(&next, &current) < 0)
        {
            perror("devd: scan");
            nanosleep(&pause, 0);
            continue;
        }
        enum policy_result policy = apply_rules(&next);
        if (policy == POLICY_UNVERIFIED || (!ready && policy == POLICY_REFUSED))
        {
            nanosleep(&pause, 0);
            continue;
        }
        /* Dependents require verified device policy. The atomic inventory
         * can still be pending, even after a successful scan. */
        int first = !ready;
        if (first)
        {
            STARTUP("devd", "policy");
            ready = 1;
            if (ready_fd >= 0)
            {
                ssize_t count;
                do
                {
                    count = write(ready_fd, "R", 1);
                } while (count < 0 && errno == EINTR);
                close(ready_fd);
                if (count != 1)
                {
                    perror("devd: ready");
                    return 1;
                }
            }
            STARTUP("devd", "ready");
        }
        /* Keep the published generation until its replacement is visible. */
        if (!generation || dd_diff(&current, &next, 0, 0))
        {
            if (publish(&next) < 0)
            {
                if (!warned)
                {
                    perror("devd: publish");
                    warned = 1;
                }
                unlink(SNAPSHOT_NEXT);
            }
            else
            {
                if (generation)
                {
                    dd_diff(&current, &next, report, 0);
                }
                ++generation;
                current = next;
                warned = 0;
            }
        }
        if (first)
        {
            struct text_line t;
            text_reset(&t);
            text_add(&t, "OK_DEVD ready");
            text_kv(&t, "pid", (uint64_t)getpid());
            text_kv(&t, "generation", generation);
            text_kv(&t, "nodes", count_kind(&next, DD_NODE));
            text_kv(&t, "cpus", count_kind(&next, DD_CPU));
            text_kv(&t, "modules", count_kind(&next, DD_MODULE));
            text_kv(&t, "disks", count_kind(&next, DD_DISK));
            text_add(&t, "\n");
            text_emit(STDOUT_FILENO, &t);
        }

        nanosleep(&pause, 0);
    }
}
