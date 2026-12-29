/* Root-owned device records and failing writes in a private test directory. */
#include "../../apps/disks/device.h"
#include "../../apps/disks/service.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <assert.h>
#include <string.h>

static struct media_info info =
    {.name = "card", .model = "Reader", .logical = 512, .flags = DISK_REMOVABLE, .sectors = 16384, .generation = 7};
static int fault, writes, untrusted, writing, syncing, refused, swap;
static struct disk_row rows[4];
static unsigned count;

int __real_open(const char*, int, ...);
int __real_fstat(int, struct stat*);
ssize_t __real_pwrite(int, const void*, size_t, off_t);
ssize_t __real_write(int, const void*, size_t);

static void record(const char* path, const void* data, size_t length);

int __wrap_open(const char* path, int flags, ...)
{
    assert((flags & O_NOFOLLOW) && (flags & O_CLOEXEC));
    if (!strcmp(path, "/run/disks"))
    {
        return __real_open("list", flags);
    }
    if (!strcmp(path, "/run/removable01"))
    {
        return __real_open("marker", flags);
    }
    if (!strcmp(path, "/media/.info01"))
    {
        return __real_open("info", flags);
    }
    if (!strcmp(path, "/media/.raw01"))
    {
        // A new card can come between the check and the open.
        if (swap && (flags & O_ACCMODE) == O_RDWR)
        {
            info.generation++;
            record("info", &info, sizeof(info));
        }
        return __real_open("card", flags);
    }
    assert(!strncmp(path, "/run/disk-info", 14) || !strcmp(path, "/run/removable00"));
    errno = ENOENT;
    return -1;
}

int __wrap_fstat(int fd, struct stat* st)
{
    int rc = __real_fstat(fd, st);
    if (!rc)
    {
        st->st_uid = untrusted ? 1000 : 0;
    }
    return rc;
}

int __wrap_statvfs(const char* path, struct statvfs* st)
{
    assert(!strcmp(path, "/") || !strcmp(path, "/media/card") || !strcmp(path, "/media/usb3"));
    *st = (struct statvfs){.f_frsize = 4096, .f_bavail = 0};
    return 0;
}

ssize_t __wrap_pwrite(int fd, const void* p, size_t n, off_t offset)
{
    assert(writing && !syncing);
    if (++writes == 2 && fault)
    {
        errno = fault;
        return -1;
    }
    return __real_pwrite(fd, p, n, offset);
}

ssize_t __wrap_write(int fd, const void* p, size_t n)
{
    if (refused)
    {
        errno = refused;
        return -1;
    }
    return __real_write(fd, p, n);
}

static void record(const char* path, const void* data, size_t length)
{
    int fd = __real_open(path, O_CREAT | O_TRUNC | O_WRONLY, 0600);
    assert(fd >= 0 && write(fd, data, length) == (ssize_t)length && !close(fd));
}

static int active(void* context, unsigned uid)
{
    return uid == 1000;
}

static int answer(void* context, unsigned event, const struct disk_row* row)
{
    if (event == DISK_ROW)
    {
        assert(count < 4);
        rows[count++] = *row;
    }
    if (event == DISK_WRITING)
    {
        writing++;
    }
    if (event == DISK_SYNCING)
    {
        syncing++;
    }
    return 1;
}

int main(void)
{
    static const char list[] = "vda 512 65536 1 1\ncard 512 16384 0 0\n";
    struct disk_service s = {.active = active, .send = answer};
    struct disk_request query = {.magic = DISK_MAGIC},
                        change = {.magic = DISK_MAGIC, .action = DISK_TABLE, .name = "card", .review = 7};
    assert(!disk_devices(&s) && !disk_serve(&s, 1000, &query) && !count);
    record("list", list, sizeof(list) - 1);
    untrusted = 1;
    assert(disk_devices(&s) == DISK_IO);
    untrusted = 0;
    assert(!disk_devices(&s) && !disk_serve(&s, 1000, &query) && count == 3);
    assert(!strcmp(rows[1].mount, "/") && rows[1].part == 1 && rows[1].free_bytes == 0);
    assert(disk_serve(&s, 1000, &change) == DISK_PROTECTED);
    record("marker", "", 0);
    record("info", &info, sizeof(info) - 1);
    assert(disk_serve(&s, 1000, &change) == DISK_CHANGED);
    info.owner = 1001;
    info.count = 1;
    info.length[0] = info.sectors;
    info.fs[0] = FS_FAT32;
    info.flags |= DISK_IN_USE;
    record("info", &info, sizeof(info));
    count = 0;
    assert(!disk_serve(&s, 1000, &query) && count == 3 && !strcmp(rows[2].mount, "/media/card"));
    assert(disk_serve(&s, 1000, &change) == DISK_BUSY);
    change.action = DISK_UNMOUNT;
    assert(disk_serve(&s, 1000, &change) == DISK_DENIED);
    info.owner = 1000;
    record("info", &info, sizeof(info));
    assert(!disk_serve(&s, 1000, &change));
    struct media_command cmd;
    int fd = __real_open("info", O_RDONLY);
    assert(fd >= 0 && read(fd, &cmd, sizeof(cmd)) == sizeof(cmd) && !close(fd));
    assert(cmd.uid == 1000 && cmd.generation == 7 && cmd.action == DISK_UNMOUNT && cmd.length == info.sectors * 512);
    // Only the unmount of a lost disk tells of lost data. The kernel says ENXIO.
    record("info", &info, sizeof(info));
    refused = ENXIO;
    assert(disk_serve(&s, 1000, &change) == DISK_LOST);
    refused = EIO;
    assert(disk_serve(&s, 1000, &change) == DISK_IO);
    refused = 0;
    info.owner = 0;
    info.flags = DISK_REMOVABLE;
    record("info", &info, sizeof(info));
    fd = __real_open("card", O_CREAT | O_RDWR, 0600);
    assert(fd >= 0 && !ftruncate(fd, info.sectors * 512));
    change.action = DISK_TABLE;
    int failures[] = {ENODEV, ENOSPC, EROFS, EIO}, expected[] = {DISK_CHANGED, DISK_FULL, DISK_RO, DISK_IO};
    for (unsigned i = 0; i < 4; i++)
    {
        writes = writing = syncing = 0;
        fault = failures[i];
        assert(disk_serve(&s, 1000, &change) == expected[i]);
        assert(writes == 2 && writing == 1 && syncing == 1);
        unsigned char first[512];
        assert(pread(fd, first, 512, 0) == 512 && !first[510] && !first[511]);
    }
    assert(!close(fd));
    fault = writes = writing = syncing = 0;
    swap = 1;
    assert(disk_serve(&s, 1000, &change) == DISK_CHANGED && !writes);
    swap = 0;

    // The reader holds a smaller card now, then none.
    info.sectors = 8192;
    change.review = ++info.generation;
    record("info", &info, sizeof(info));
    assert(!truncate("card", info.sectors * 512));
    count = 0;
    assert(!disk_serve(&s, 1000, &query) && count == 3);
    assert(rows[2].bytes == info.sectors * 512 && rows[2].length == rows[2].bytes);
    assert(!disk_serve(&s, 1000, &change) && writes);
    info.sectors = 0;
    record("info", &info, sizeof(info));
    count = 0;
    assert(!disk_serve(&s, 1000, &query) && count == 2);
    assert(disk_serve(&s, 1000, &change) == DISK_CHANGED);
    info.sectors = 16384;
    info.generation = change.review = 7;
    assert(!truncate("card", info.sectors * 512));

    // A reader that was empty at boot does not spoil the inventory.
    static const char empty[] = "vda 512 65536 1 1\ncard 512 0 0 0\n";
    record("list", empty, sizeof(empty) - 1);
    record("info", &info, sizeof(info));
    count = 0;
    assert(!disk_devices(&s) && !disk_serve(&s, 1000, &query) && count == 3 && rows[2].bytes == 16384 * 512);
    assert(!unlink("marker"));
    count = 0;
    assert(!disk_serve(&s, 1000, &query) && count == 2);
    record("marker", "", 0);

    // A boot USB name still needs its matching live marker and an idle device.
    static const char usb[] = "usb0 512 65536 1 1\nusb3 512 16384 0 0\n";
    record("list", usb, sizeof(usb) - 1);
    strcpy(info.name, "usb3");
    strcpy(info.model, "Acme Stick SN41");
    info.flags |= DISK_IN_USE;
    info.owner = 1001;
    record("info", &info, sizeof(info));
    assert(!disk_devices(&s));
    strcpy(change.name, "usb0");
    assert(disk_serve(&s, 1000, &change) == DISK_PROTECTED);
    strcpy(change.name, "usb3");
    assert(disk_serve(&s, 1000, &change) == DISK_BUSY);
    info.flags = DISK_REMOVABLE;
    info.owner = 0;
    record("info", &info, sizeof(info));
    count = 0;
    assert(!disk_serve(&s, 1000, &query) && count == 3);
    assert(!strcmp(rows[2].model, "Acme Stick SN41"));
    assert(!strcmp(rows[2].name, "usb3") && disk_allowed(rows + 2, DISK_TABLE) == DISK_OK);
    writes = writing = syncing = fault = 0;
    assert(!disk_serve(&s, 1000, &change) && writes && writing == 1 && syncing == 1);
}
