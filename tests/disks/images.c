/* scope=model: only this test can substitute a regular file for a removable device. */
#include "../../apps/disks/client.h"
#include "../../apps/disks/service.h"
#include "../../apps/setupd/layout.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum
{
    MB = 1048576
};

static int image, active = 1, passes, swap_after, claims, controls, cancel, events[32], fail, change_on_claim;
static unsigned flags = DISK_REMOVABLE | DISK_HAS_EXFAT, sector = 512, mounted;
static uint64_t capacity = 136 * MB;
static struct disk current;
static struct disk_request request = {.magic = DISK_MAGIC, .review = 42, .name = "card"};

static int scan(void* context, unsigned slot, struct disk* d)
{
    d->count = 0;
    if (slot)
    {
        return DISK_OK;
    }
    d->rows[0] = (struct disk_row){
        .review = 42,
        .bytes = capacity,
        .logical = sector,
        .flags = flags,
        .name = "card",
        .model = "Reader"
    };
    if (swap_after && ++passes == 2)
    {
        if (swap_after == 1)
        {
            d->rows[0].review++;
        }
        if (swap_after == 2)
        {
            d->rows[0].flags |= DISK_SYSTEM;
        }
        if (swap_after == 3)
        {
            d->rows[0].flags |= DISK_IN_USE;
        }
        if (swap_after == 4)
        {
            return DISK_CHANGED;
        }
    }
    int result = disk_probe(image, d);
    if (mounted && !result)
    {
        for (unsigned i = 0; i < d->count; i++)
        {
            if (mounted != 2)
            {
                d->rows[i].flags |= DISK_IN_USE;
            }
            if (d->rows[i].part == mounted)
            {
                strcpy(d->rows[i].mount, "/media/card");
            }
        }
    }
    if (mounted == 2 && d->count == 2)
    {
        d->rows[2] = d->rows[1];
        d->rows[2].part = 2;
        strcpy(d->rows[2].mount, "/media/card");
        d->count++;
    }
    return result;
}

static int claim(void* context, const struct disk_row* r, int* fd)
{
    ++claims;
    if (fail)
    {
        return fail;
    }
    if (change_on_claim)
    {
        assert(!ftruncate(image, capacity - 512));
    }
    *fd = dup(image);
    assert(*fd >= 0);
    return DISK_OK;
}

static int control(void* context, const struct disk_row* row, unsigned action, unsigned uid)
{
    assert(uid == 1000);
    if (action == DISK_MOUNT)
    {
        mounted = row->part;
    }
    else if (action == DISK_UNMOUNT)
    {
        mounted = 0;
    }
    else
    {
        assert(action == DISK_EJECT);
    }
    ++controls;
    return DISK_OK;
}

static int session(void* context, unsigned uid)
{
    return uid == 1000 && active;
}

static int send_event(void* context, unsigned event, const struct disk_row* r)
{
    ++events[event];
    if (event == DISK_CONFIRM && cancel == 2)
    {
        active = 0;
    }
    if (cancel == 3 && event == DISK_CONFIRM)
    {
        return 0;
    }
    if (cancel == 4 && event == DISK_WRITING)
    {
        return 0;
    }
    return cancel != 1;
}

static struct disk_service service = {NULL, scan, claim, control, session, send_event};

static int run(unsigned action, unsigned part)
{
    request.action = action;
    request.part = part;
    passes = 0;
    return disk_serve(&service, 1000, &request);
}

/* Model MSG_NOSIGNAL on hosts whose sandbox filters sendto. */
ssize_t __wrap_send(int fd, const void* p, size_t n, int flags)
{
    assert(flags == MSG_NOSIGNAL);
    return write(fd, p, n);
}

static void frames(void)
{
    assert(signal(SIGPIPE, SIG_IGN) != SIG_ERR);
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    struct disk_client c = {.fd = pair[0], .request = {.magic = DISK_MAGIC}, .deadline = disk_now() + 1000};
    struct disk_reply r = {.magic = DISK_MAGIC, .result = DISK_READY};
    assert(disk_next(&c) == -1 && write(pair[1], &r, 3) == 3 && disk_next(&c) == -1);
    assert(write(pair[1], (char*)&r + 3, sizeof(r) - 3) == sizeof(r) - 3 && disk_next(&c) == DISK_READY);
    struct disk_request q;
    assert(read(pair[1], &q, sizeof(q)) == sizeof(q) && !memcmp(&q, &c.request, sizeof(q)));
    r.result = DISK_CONFIRM;
    char reply;
    assert(write(pair[1], &r, sizeof(r)) == sizeof(r) && disk_next(&c) == DISK_CONFIRM);
    assert(read(pair[1], &reply, 1) < 0 && errno == EAGAIN);
    assert(disk_commit(&c) && read(pair[1], &reply, 1) == 1 && reply == 'Y');
    r.magic[3] = '2';
    assert(write(pair[1], &r, sizeof(r)) == sizeof(r) && disk_next(&c) == DISK_OFFLINE);
    assert(!close(pair[1]) && disk_next(&c) == DISK_OFFLINE && !disk_commit(&c));
    disk_close(&c);
}

static void protocol(void)
{
    struct disk_row boot[DISK_MAX];
    unsigned n;
    assert(!disk_boot("vda 512 1024 1 3\nsata8p0 4096 64 0 0\n", boot, &n));
    assert(n == 2 && boot[1].bytes == 32768 && boot[0].part == 3 && (boot[0].flags & DISK_SYSTEM));
    assert(disk_boot("x 512 1 1 0\nx 512 2 0 0\n", boot, &n));
    assert(disk_boot("x 512 1 0 0\n", boot, &n));
    assert(disk_boot("x 512 1 1 0\ny 512 1 1 0\n", boot, &n));
    assert(disk_boot("x 4096 1 1 0\n", boot, &n));
    assert(disk_boot("x 512 1 1 0", boot, &n));
    assert(disk_boot("x 512 18446744073709551615 1 0\n", boot, &n));
    const char* session =
        "OKSESS1 LIST sessions=1 active=7\nSESSION id=7 uid=1000 leader=40 sid=40 tty=desktop seat=1\nEND\n";
    assert(disk_session(session, 1000) && !disk_session(session, 0) && !disk_session(session, 1001));
    assert(!disk_session(
        "OKSESS1 LIST sessions=1 active=0\nSESSION id=7 uid=1000 leader=40 sid=40 tty=x seat=1\nEND\n",
        1000
    ));
    assert(!disk_session(
        "OKSESS1 LIST sessions=1 active=7\nSESSION id=7 uid=1000 leader=40 sid=40 tty=x seat=0\nEND\n",
        1000
    ));
    assert(!disk_session("OKSESS1 LIST sessions=0 active=7\nEND\n", 1000));
    struct disk_request list = {.magic = DISK_MAGIC};
    assert(!disk_serve(&service, 1000, &list) && events[DISK_ROW] == 1);
    assert(disk_serve(&service, 0, &list) == DISK_DENIED);
    assert(disk_serve(&service, 999, &list) == DISK_DENIED);
    list.name[2] = 'a';
    assert(!disk_valid(&list));
    list = request;
    list.action = DISK_TABLE;
    assert(disk_valid(&list));
    list.magic[3] = '2';
    assert(!disk_valid(&list));
    list = request;
    list.action = DISK_EXT4 + 1;
    assert(!disk_valid(&list));
    list.action = DISK_TABLE;
    memcpy(list.name, "../x", 4);
    assert(!disk_valid(&list));
    assert(run(DISK_EXT4, 0) == DISK_INVALID && run(DISK_TABLE, 1) == DISK_INVALID);
    assert(run(DISK_EJECT, 128) == DISK_INVALID && run(DISK_MOUNT, 129) == DISK_INVALID);
    assert(run(DISK_MOUNT, 0) == DISK_UNSUPPORTED && run(DISK_UNMOUNT, 0) == DISK_CHANGED);
    assert(disk_error(EROFS) == DISK_RO && disk_error(ENOSPC) == DISK_FULL && disk_error(ENODEV) == DISK_CHANGED);
}

static int table(uint8_t* boot, uint64_t capacity, uint32_t scale)
{
    struct setup_extent parts[SETUP_PARTS];
    struct table_reader t = {.parts = parts, .capacity = capacity, .scale = scale};
    int result = table_read(&t, boot);
    assert(!result || !t.partitioned == !t.count);
    return result ? 1 + (int)t.count : 0;
}

/* The boot code of Windows runs over the four partition entries. */
static void whole_disk(void)
{
    const uint64_t total = 1 << 24;
    uint8_t boot[512] = {0xeb, 0x58, 0x90}, bad[512];
    memcpy(boot + 3, "MSDOS5.0", 8);
    store32(boot + 11, 512 | 8 << 16 | 32u << 24);
    boot[16] = 2;
    boot[21] = 0xf8;
    store32(boot + 32, total);
    store32(boot + 36, 16384);
    memcpy(boot + 82, "FAT32   ", 8);
    static const char code[] = "\r\nRemove disks or other media.\xff\r\nDisk error\xff\r\nPress any key to restart\r\n";
    memcpy(boot + 428, code, sizeof(code) - 1);
    boot[510] = 0x55;
    boot[511] = 0xaa;
    assert(table(boot, total, 1) == 1 && table(boot, total / 8, 8) == 1);
    assert(!table(boot, total - 1, 1));
    const unsigned fields[] = {0, 13, 16, 21, 82};
    for (unsigned i = 0; i < 5; ++i)
    {
        memcpy(bad, boot, 512);
        bad[fields[i]] = 3;
        assert(!table(bad, total, 1));
    }
    /* A table that is sound wins over a boot sector left in front of it. */
    memset(boot + 446, 0, 64);
    boot[450] = 0x0c;
    store32(boot + 454, 2048);
    store32(boot + 458, 4096);
    assert(table(boot, total, 1) == 2);

    memset(boot, 0, 446);
    memset(boot + 440, 0xf4, 70);
    memcpy(
        boot,
        "\xeb\x76\x90"
        "EXFAT   ",
        11
    );
    store32(boot + 72, total);
    boot[108] = 9;
    assert(table(boot, total, 1) == 1 && !table(boot, total - 1, 1));
    boot[108] = 12;
    store32(boot + 72, total / 8);
    assert(table(boot, total / 8, 8) == 1);
    boot[40] = 1;
    assert(!table(boot, total / 8, 8));
}

static void refusal(void)
{
    unsigned saved = flags;
    int before = claims, calls = controls;
    for (unsigned a = DISK_MOUNT; a <= DISK_EXT4; ++a)
    {
        unsigned part = a == DISK_TABLE || a == DISK_EJECT ? 0 : 1;
        flags = DISK_SYSTEM | DISK_REMOVABLE;
        assert(run(a, part) == DISK_PROTECTED);
        flags = 0;
        assert(run(a, part) == DISK_PROTECTED);
        flags = DISK_REMOVABLE | DISK_SNAPSHOT;
        assert(run(a, part) == DISK_PROTECTED);
        flags = saved;
        active = 0;
        assert(run(a, part) == DISK_DENIED);
        active = 1;
        mounted = 1;
        if (a != DISK_UNMOUNT)
        {
            assert(run(a, part) == DISK_BUSY);
        }
        mounted = 0;
    }
    flags = DISK_REMOVABLE;
    assert(run(DISK_EXFAT, 1) == DISK_UNSUPPORTED);
    flags = saved | DISK_READONLY;
    assert(
        run(DISK_TABLE, 0) == DISK_RO && run(DISK_EXT4, 1) == DISK_RO && run(DISK_FAT32, 1) == DISK_RO
        && run(DISK_EXFAT, 1) == DISK_RO
    );
    flags = saved;
    request.review = 43;
    assert(run(DISK_TABLE, 0) == DISK_CHANGED);
    request.review = 42;
    assert(run(DISK_EXT4, 99) == DISK_CHANGED);
    for (swap_after = 1; swap_after <= 4; swap_after++)
    {
        assert(run(DISK_EXT4, 1) == (swap_after == 2 ? DISK_PROTECTED : swap_after == 3 ? DISK_BUSY : DISK_CHANGED));
    }
    swap_after = 0;
    mounted = 2;
    assert(run(DISK_TABLE, 0) == DISK_BUSY && run(DISK_EXT4, 1) == DISK_BUSY);
    mounted = 0;
    cancel = 3;
    assert(run(DISK_EXT4, 1) == DISK_CANCELLED);
    cancel = 1;
    assert(run(DISK_TABLE, 0) == DISK_CANCELLED);
    cancel = 2;
    assert(run(DISK_EXT4, 1) == DISK_DENIED);
    active = 1;
    cancel = 0;
    assert(claims == before && controls == calls);
    cancel = 4;
    assert(run(DISK_EXT4, 1) == DISK_CANCELLED);
    cancel = 0;
    fail = DISK_BUSY;
    assert(run(DISK_TABLE, 0) == DISK_BUSY);
    fail = 0;
    change_on_claim = 1;
    assert(run(DISK_FAT32, 1) == DISK_CHANGED);
    change_on_claim = 0;
    assert(!ftruncate(image, capacity));
}

static void read_at(uint64_t at, uint8_t* buffer, unsigned n)
{
    assert(pread(image, buffer, n, at) == n);
}

static void exfat(uint64_t base)
{
    uint8_t b[4096];
    for (unsigned copy = 0; copy < 2; copy++)
    {
        uint32_t sum = 0;
        for (unsigned i = 0; i < 11; i++)
        {
            read_at(base + (12 * copy + i) * sector, b, sector);
            for (unsigned j = 0; j < sector; j++)
            {
                if (i || (j != 106 && j != 107 && j != 112))
                {
                    sum = (sum >> 1) + (sum << 31) + b[j];
                }
            }
        }
        read_at(base + (12 * copy + 11) * sector, b, sector);
        for (unsigned i = 0; i < sector; i += 4)
        {
            assert(disk_le32(b + i) == sum);
        }
    }
    read_at(base, b, sector);
    uint64_t data = base + disk_le32(b + 88) * sector;
    unsigned count = disk_le32(b + 92);
    assert(!scan(NULL, 0, &current) && current.rows[1].free_bytes == (uint64_t)(count - 4) * 4096);
    read_at(data, b, sector);
    assert(b[0] == 0x81 && b[32] == 0x82);
    read_at(data + 4096, b, sector);
    assert((b[0] & 15) == 15);
    b[0] |= 16;
    assert(pwrite(image, b, sector, data + 4096) == sector);
    assert(!scan(NULL, 0, &current) && current.rows[1].free_bytes == (uint64_t)(count - 5) * 4096);
}

static off_t bad_sector = -1;
ssize_t __real_pread(int fd, void* bytes, size_t size, off_t offset);

ssize_t __wrap_pread(int fd, void* bytes, size_t size, off_t offset)
{
    if (offset == bad_sector)
    {
        errno = EIO;
        return -1;
    }
    return __real_pread(fd, bytes, size, offset);
}

int main(int argc, char** argv)
{
    assert(argc == 3);
    image = open(argv[1], O_RDWR | O_CREAT | O_EXCL, 0600);
    assert(image >= 0 && !ftruncate(image, capacity));
    frames();
    whole_disk();
    protocol();
    assert(!run(DISK_TABLE, 0));
    assert(!scan(NULL, 0, &current) && current.count == 2);
    assert(current.rows[1].start == MB && current.rows[1].length == 134 * MB);
    refusal();
    assert(!run(DISK_TABLE, 0));
    uint8_t b[4096], other[4096];
    read_at(512, b, 512);
    read_at(capacity - 512, other, 512);
    assert(!memcmp(b, "EFI PART", 8) && !memcmp(other, "EFI PART", 8) && disk_le64(other + 32) == 1);
    /* A valid, read-only GPT entry, then an unreadable pair of tables. */
    uint8_t entries[128 * 128];
    read_at(1024, entries, sizeof(entries));
    entries[55] |= 16;
    store32(b + 88, ~gpt_crc(~0u, entries, sizeof(entries)));
    store32(b + 16, 0);
    store32(b + 16, ~gpt_crc(~0u, b, 92));
    assert(pwrite(image, entries, sizeof(entries), 1024) == sizeof(entries));
    assert(pwrite(image, b, 512, 512) == 512);
    assert(run(DISK_EXT4, 1) == DISK_RO);
    assert(pwrite(image, "?", 1, 512) == 1);
    assert(pwrite(image, "?", 1, capacity - 512) == 1);
    assert(!scan(NULL, 0, &current) && current.count == 1 && current.rows[0].flags & DISK_BAD_TABLE);
    assert(run(DISK_MOUNT, 0) == DISK_INVALID && run(DISK_EXT4, 1) == DISK_CHANGED);
    assert(!run(DISK_TABLE, 0));
    assert(pwrite(image, "guard", 5, MB - 512) == 5 && pwrite(image, "guard", 5, 135 * MB) == 5);
    assert(!run(DISK_FAT32, 1));
    assert(!scan(NULL, 0, &current) && current.rows[1].fs == FS_FAT32 && current.rows[1].free_bytes < 134 * MB);
    read_at(MB, b, 512);
    read_at(MB + 6 * 512, other, 512);
    assert(!memcmp(b, other, 512) && disk_le32(b + 32) == 134 * 2048 && b[16] == 2);
    read_at(MB + 32 * 512, other, 512);
    assert(disk_le32(other + 8) == 0xfffffff);
    assert(!run(DISK_MOUNT, 1) && mounted == 1);
    assert(run(DISK_EJECT, 0) == DISK_BUSY && run(DISK_FAT32, 1) == DISK_BUSY);
    assert(!run(DISK_UNMOUNT, 1) && !mounted && !run(DISK_EJECT, 0));
    assert(!run(DISK_EXFAT, 1));
    exfat(MB);
    assert(!scan(NULL, 0, &current) && current.rows[1].fs == FS_EXFAT);
    assert(!run(DISK_EXT4, 1));
    assert(!scan(NULL, 0, &current) && current.rows[1].fs == FS_EXT4 && current.rows[1].free_bytes < 134 * MB);
    for (unsigned sectors = 0; sectors < 3; sectors += 2)
    {
        bad_sector = MB + sectors * 512;
        assert(!scan(NULL, 0, &current) && current.count == 2 && current.rows[1].fs == FS_UNKNOWN);
    }
    bad_sector = -1;
    int ext = open(argv[2], O_RDWR | O_CREAT | O_EXCL, 0600);
    assert(ext >= 0 && !ftruncate(ext, 134 * MB));
    for (unsigned group = 0; group < 2; group++)
    {
        for (unsigned i = 0; i < 70; i++)
        {
            unsigned offset = group * 67 * MB + i * 4096;
            read_at(MB + offset, b, 4096);
            assert(pwrite(ext, b, 4096, offset) == 4096);
        }
    }
    assert(!close(ext));
    read_at(MB - 512, b, 5);
    read_at(135 * MB, other, 5);
    assert(!memcmp(b, "guard", 5) && !memcmp(b, other, 5));
    sector = 4096;
    assert(!run(DISK_TABLE, 0));
    assert(!scan(NULL, 0, &current) && current.count == 2 && current.rows[1].length == 134 * MB);
    assert(run(DISK_FAT32, 1) == DISK_RANGE);
    flags |= DISK_LEGACY;
    assert(!run(DISK_FAT32, 1));
    read_at(MB, b, 512);
    assert(disk_le16(b + 11) == 512 && !scan(NULL, 0, &current) && current.rows[1].fs == FS_FAT32);
    flags &= ~DISK_LEGACY;
    assert(!run(DISK_EXFAT, 1));
    exfat(MB);
    assert(!run(DISK_EXT4, 1));
    assert(events[DISK_SYNCING] && events[DISK_WRITING]);
    assert(!close(image));
}
