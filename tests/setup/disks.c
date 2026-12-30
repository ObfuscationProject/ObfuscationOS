#include "apps/setupd/layout.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int fail_sync;

static int ok_sync_persistent(int fd)
{
    return fail_sync ? -1 : fsync(fd);
}

#include "apps/setupd/first.h"

enum
{
    MIB = 1024 * 1024
};

static int drive = -1;
static unsigned phase, fault, calls, reads, writes, gone, damaged, unplug, short_write, fail_flush, seen_table;
static off_t real_size, base, advertised;
static struct setup_disk disk;
static unsigned char written[1024 * 1024 / 8];
static unsigned shadow, late_damage, map_reads;

ssize_t __real_pread(int, void*, size_t, off_t);
ssize_t __real_pwrite(int, const void*, size_t, off_t);
int __real_fstat(int, struct stat*);
int __real_fsync(int);

ssize_t __wrap_pread(int fd, void* data, size_t bytes, off_t offset)
{
    if (fd != drive)
    {
        if (phase == CHECKING && offset == 3 * SETUP_BLOCK && ++map_reads > 1)
        {
            return -1;
        }
        return __real_pread(fd, data, bytes, offset);
    }
    if (gone)
    {
        errno = ENODEV;
        return -1;
    }
    ssize_t n = __real_pread(fd, data, bytes, offset);
    if (phase == VERIFYING && reads < writes && n == SETUP_BLOCK && offset >= base && offset < real_size - MIB)
    {
        unsigned block = (offset - base) / SETUP_BLOCK;
        assert(written[block / 8] & (1u << (block % 8)));
        written[block / 8] &= ~(1u << (block % 8));
        ++reads;
        if (damaged && reads == 3)
        {
            ((uint8_t*)data)[0] ^= 1;
        }
    }
    return n;
}

int __wrap_fstat(int fd, struct stat* info)
{
    if (fd != drive)
    {
        return __real_fstat(fd, info);
    }
    info->st_size = advertised;
    return 0;
}

static int raw_read(void* context, uint64_t number, uint8_t* data)
{
    (void)context;
    return __real_pread(drive, data, 512, number * 512) == 512;
}

static void cut(void)
{
    // Examine the prefix ending at this write before the writer can continue.
    uint8_t boot[512], tag[512];
    assert(raw_read(NULL, 0, boot) && raw_read(NULL, base / 512, tag));
    if (phase == VERIFYING)
    {
        assert(reads == writes && writes && !memcmp(tag, SETUP_SYSTEM, sizeof(SETUP_SYSTEM)));
        return;
    }
    if (!memcmp(boot, SETUP_PENDING, sizeof(SETUP_PENDING)))
    {
        return;
    }
    assert(!memcmp(tag, SETUP_PENDING, sizeof(SETUP_PENDING)));
    if (phase == WRITING)
    {
        assert(seen_table);
        return;
    }
    struct setup_extent parts[SETUP_PARTS];
    struct table_reader t =
        {.read = raw_read, .scale = disk.logical / 512, .capacity = real_size / disk.logical, .parts = parts};
    assert(table_read(&t, boot) == 1 && t.partitioned);
    if (shadow)
    {
        assert(t.count == 1 || t.count == 2);
        assert(parts[0].first == 2048 && parts[0].sectors == 8 && parts[0].number == 1);
    }
    if (t.count == shadow + 1)
    {
        assert(parts[shadow].first == (uint64_t)base / 512 && parts[shadow].usable);
        seen_table = 1;
    }
}

ssize_t __wrap_pwrite(int fd, const void* data, size_t bytes, off_t offset)
{
    if (fd != drive)
    {
        return __real_pwrite(fd, data, bytes, offset);
    }
    assert(offset >= 0 && offset + (off_t)bytes <= real_size && !(offset % disk.logical) && !(bytes % disk.logical));
    if (shadow)
    {
        assert(offset < MIB || offset >= base);
    }
    if (++calls == fault || gone)
    {
        return -1;
    }
    if (short_write && phase == WRITING)
    {
        return bytes / 2;
    }
    if (phase == WRITING)
    {
        assert(offset >= base && offset + SETUP_BLOCK <= real_size - MIB && bytes == SETUP_BLOCK);
        unsigned block = (offset - base) / SETUP_BLOCK;
        assert(block < sizeof(written) * 8 && !(written[block / 8] & (1u << (block % 8))));
        written[block / 8] |= 1u << (block % 8);
        ++writes;
    }
    assert(__real_pwrite(fd, data, bytes, offset) == (ssize_t)bytes);
    cut();
    return bytes;
}

int __wrap_fsync(int fd)
{
    if (fd != drive)
    {
        return __real_fsync(fd);
    }
    if (gone || fail_flush)
    {
        return -1;
    }
    cut();
    return 0;
}

static void progress(unsigned stage, unsigned percent)
{
    assert(stage >= phase && stage <= VERIFYING && percent <= 100);
    if (stage == VERIFYING && phase != stage && late_damage)
    {
        assert(__real_pwrite(drive, "!", 1, real_size - disk.logical) == 1);
    }
    phase = stage;
    if (unplug == stage && percent >= 50)
    {
        gone = 1;
    }
}

static int write_disk(int image, unsigned index, struct setup_reply* row)
{
    map_reads = phase = calls = writes = reads = 0;
    memset(written, 0, sizeof(written));
    return setup_write(image, drive, &disk, index, row, progress);
}

static void requests(void)
{
    struct setup_request valid =
                             {.magic = "OKS1", .kind = SETUP_INSTALL, .row = 1, .confirmation = "vdb-1", .ticket = {7}},
                         out;
    struct setup_reply rows[2] = {{0}, {.target = "vdb-1", .ticket = {7}}};
    assert(setup_allowed(1000, 1, SETUP_INSTALL) && !setup_allowed(1000, 0, SETUP_INSTALL));
    assert(setup_allowed(72, 0, SETUP_PREFS) && !setup_allowed(72, 1, SETUP_PREFS));
    assert(!setup_allowed(72, 1, SETUP_INSTALL) && !setup_allowed(0, 1, SETUP_REBOOT));
    for (unsigned n = 0; n <= sizeof(valid) + 1; ++n)
    {
        assert(setup_parse(&valid, n, &out) == (n == sizeof(valid)));
    }
    assert(setup_confirm(&valid, rows, 2) && !setup_confirm(&valid, rows, 1));
    rows[1].state = BUSY;
    assert(!setup_confirm(&valid, rows, 2));
    rows[1].state = AVAILABLE;
    rows[1].ticket[1]++;
    assert(!setup_confirm(&valid, rows, 2));
    rows[1].ticket[1]--;
    rows[1].target[4] = '2';
    assert(!setup_confirm(&valid, rows, 2));
    struct setup_request bad = valid;
    memset(bad.ticket, 0, sizeof(bad.ticket));
    assert(!setup_parse(&bad, sizeof(bad), &out));
    bad = valid;
    bad.row = SETUP_MAX_ROWS;
    assert(!setup_parse(&bad, sizeof(bad), &out));
    bad = valid;
    strcpy(bad.confirmation, "/disk/vda");
    assert(!setup_parse(&bad, sizeof(bad), &out));
    memset(bad.confirmation, 'a', sizeof(bad.confirmation));
    assert(!setup_parse(&bad, sizeof(bad), &out));
    struct setup_request frames[] = {
        valid,
        {.magic = "OKS1", .kind = SETUP_LIST},
        {.magic = "OKS1", .kind = SETUP_REBOOT},
        {.magic = "OKS1",
         .kind = SETUP_PREFS,
         .step = 4,
         .network = 1,
         .zone = 3,
         .language = 1,
         .keyboard = 1,
         .look = 2,
         .large = 1}
    };
    uint32_t seed = 91;
    for (unsigned i = 0; i < 20000; ++i)
    {
        bad = frames[i % 4];
        seed = 1664525 * seed + 1013904223;
        size_t byte = (seed >> 8) % sizeof(bad);
        ((uint8_t*)&bad)[byte] ^= (seed >> 24) | 1;
        if (setup_parse(&bad, sizeof(bad), &out))
        {
            assert(!memcmp(&bad, &out, sizeof(bad)) && !memcmp(out.magic, "OKS1", 4));
            if (out.kind == SETUP_INSTALL)
            {
                assert(out.row < SETUP_MAX_ROWS && out.confirmation[31] == 0 && !out.step && !out.network);
            }
            else if (out.kind == SETUP_LIVE_ZONE)
            {
                assert(out.zone < TS_CITY_COUNT && !out.step && !out.network && !out.row);
            }
            else if (out.kind == SETUP_PREFS)
            {
                assert(
                    out.step <= 4 && out.language <= 1 && out.keyboard <= 1 && out.zone < TS_CITY_COUNT && out.look <= 2
                    && out.large <= 1 && out.network <= 1 && (!out.network || out.step == 4) && !out.row
                );
            }
            else
            {
                assert((out.kind == SETUP_LIST || out.kind == SETUP_REBOOT) && byte == 4);
            }
        }
    }
}

static void settings(const char* path)
{
    int dir = open(path, O_RDONLY | O_DIRECTORY);
    assert(dir >= 0);
    struct setup_request prefs =
        {.kind = SETUP_PREFS, .step = 4, .keyboard = 1, .language = 1, .zone = 3, .look = 2, .large = 1};
    assert(setup_save(dir, &prefs, ok_sync_persistent) == SAVED);
    assert(!faccessat(dir, "offline", F_OK, 0));
    fail_sync = 1;
    prefs.network = 1;
    prefs.zone = 0;
    assert(setup_save(dir, &prefs, ok_sync_persistent) == SAVE_FAILED);
    int fd = openat(dir, "settings.conf", O_RDONLY);
    char text[100] = {0};
    assert(fd >= 0 && read(fd, text, sizeof(text) - 1) > 0 && !close(fd));
    assert(!strcmp(text, "# setup 411321\nlocale = zh\nwallpaper = plain\n"));
    fail_sync = 0;
    assert(setup_save(dir, &prefs, ok_sync_persistent) == SAVED);
    assert(faccessat(dir, "offline", F_OK, 0) < 0 && errno == ENOENT);
    close(dir);
}

static struct setup_reply inspect(unsigned index)
{
    struct setup_reply row;
    assert(setup_scan(drive, &disk) && setup_inspect(drive, &disk, index, &row));
    return row;
}

static void open_disk(const char* path, unsigned logical, int fresh)
{
    drive = open(path, O_RDWR | (fresh ? O_CREAT | O_EXCL : 0), 0600);
    assert(drive >= 0);
    if (fresh)
    {
        assert(!ftruncate(drive, 515 * MIB));
    }
    advertised = real_size = lseek(drive, 0, SEEK_END);
    disk = (struct setup_disk){
        .name = "vdb",
        .model = "Example SSD",
        .writable = 1,
        .logical = logical,
        .sectors = real_size / 512
    };
    base = fresh ? MIB : 2 * MIB;
    shadow = !fresh;
    seen_table = phase = 0;
}

static void verified(void)
{
    assert(reads == writes && writes > 1024 && writes < 3500);
    phase = 0;
    struct setup_extent parts[SETUP_PARTS];
    struct table_reader t =
        {.read = raw_read, .scale = disk.logical / 512, .capacity = real_size / disk.logical, .parts = parts};
    uint8_t original[SETUP_PARTS * 128], copy[SETUP_PARTS * 128];
    t.entries = original;
    assert(table_gpt(&t, 0) == 1 && t.count == shadow + 1);
    t.count = 0;
    t.entries = copy;
    assert(table_gpt(&t, 1) == 1 && t.count == shadow + 1 && !memcmp(copy, original, sizeof(copy)));
    assert(inspect(shadow + 1).content == CONTENT_SYSTEM);
    assert(!disk.gap.sectors);
    if (shadow)
    {
        uint8_t guard[4096];
        assert(setup_read(drive, guard, sizeof(guard), MIB));
        for (unsigned i = 0; i < sizeof(guard); ++i)
        {
            assert(guard[i] == 0x5a);
        }
    }
    assert(!close(drive));
    drive = -1;
}

static void failures(int image)
{
    struct setup_reply row;
    disk.mounted = 1;
    assert(setup_inspect(drive, &disk, 0, &row) && row.state == BUSY);
    assert(write_disk(image, 0, &row) == CHANGED && !calls);
    disk.mounted = 0;
    disk.writable = 0;
    assert(setup_inspect(drive, &disk, 0, &row) && row.state == UNAVAILABLE);
    disk.writable = 1;
    for (int delta = -1; delta <= 1; delta += 2)
    {
        advertised = real_size + delta * 4096;
        assert(!setup_scan(drive, &disk));
        disk.sectors = advertised / 512;
        assert(!setup_scan(drive, &disk));
        disk.sectors = real_size / 512;
    }
    advertised = real_size = 129 * MIB;
    disk.sectors = advertised / 512;
    assert(!ftruncate(drive, real_size) && inspect(0).state == SMALL);
    advertised = real_size = 515 * MIB;
    disk.sectors = advertised / 512;
    assert(!ftruncate(drive, real_size));
    assert(__real_pwrite(drive, SETUP_LIVE, sizeof(SETUP_LIVE), 0) == sizeof(SETUP_LIVE));
    assert(inspect(0).state == BUSY);
    assert(!ftruncate(drive, 0) && !ftruncate(drive, real_size));
    row = inspect(0);
    uint8_t byte;
    assert(setup_read(image, &byte, 1, 0));
    byte ^= 1;
    assert(pwrite(image, &byte, 1, 0) == 1 && write_disk(image, 0, &row) == BAD_IMAGE && !calls);
    byte ^= 1;
    assert(pwrite(image, &byte, 1, 0) == 1);
    fail_flush = 1;
    assert(write_disk(image, 0, &row) == WRITE_FAILED);
    fail_flush = 0;
    row = inspect(0);
    assert(row.content == CONTENT_PENDING);
    fault = 4;
    assert(write_disk(image, 0, &row) == WRITE_FAILED && calls == fault);
    fault = 0;
    row = inspect(0);
    short_write = 1;
    assert(write_disk(image, 0, &row) == WRITE_FAILED);
    short_write = 0;
    row = inspect(1);
    assert(row.content == CONTENT_PENDING && row.state == AVAILABLE);
    for (unsigned stage = WRITING; stage <= VERIFYING; ++stage)
    {
        unplug = stage;
        assert(write_disk(image, 1, &row) == CHANGED && gone);
        struct setup_reply absent;
        assert(setup_inspect(drive, &disk, 1, &absent) && absent.state == UNAVAILABLE);
        unplug = gone = 0;
    }
    damaged = 1;
    assert(write_disk(image, 1, &row) == VERIFY_FAILED);
    damaged = 0;
    phase = 0;
    row = inspect(1);
    assert(row.content == CONTENT_PENDING);
    assert(write_disk(image, 1, &row) == COMPLETE);
}

static void existing(int image, unsigned logical)
{
    struct setup_reply row = inspect(2);
    assert(row.content == CONTENT_GAP && row.state == AVAILABLE && row.sectors == 513 * 2048);
    assert(!strcmp(row.target, "vdb-2"));
    uint8_t entry;
    assert(setup_read(drive, &entry, 1, 2 * logical));
    entry ^= 1;
    assert(__real_pwrite(drive, &entry, 1, 2 * logical) == 1);
    assert(write_disk(image, 2, &row) == CHANGED && !calls);
    entry ^= 1;
    assert(__real_pwrite(drive, &entry, 1, 2 * logical) == 1);
    if (logical == 4096)
    {
        // Stop just after the primary array has changed but before its header.
        fault = 1 + 2 * (16384 / logical + 1);
        assert(write_disk(image, 2, &row) == WRITE_FAILED && calls == fault);
        fault = 0;
        row = inspect(2);
        assert(row.content == CONTENT_PENDING && disk_le64(disk.gpt + 24) == disk.sectors / 8 - 1);
    }
    assert(write_disk(image, 2, &row) == COMPLETE);
}

static void occupied(void)
{
    uint8_t mbr[512] = {0};
    mbr[510] = 0x55;
    mbr[511] = 0xaa;
    mbr[450] = 0x83;
    store32(mbr + 454, 2048);
    store32(mbr + 458, SETUP_MIN_SECTORS);
    assert(__real_pwrite(drive, mbr, 512, 0) == 512);
    struct setup_reply row = inspect(1);
    assert(row.content == CONTENT_EMPTY && row.state == AVAILABLE);
    assert(__real_pwrite(drive, "X", 1, 129 * MIB - 1) == 1);
    assert(inspect(1).state == OCCUPIED);
    assert(__real_pwrite(drive, "NTFS    ", 8, MIB + 3) == 8);
    assert(inspect(1).content == CONTENT_NTFS);
    assert(__real_pwrite(drive, "\x53\xef", 2, MIB + 1080) == 2);
    assert(inspect(1).content == CONTENT_EXT4);
    assert(__real_pwrite(drive, SETUP_SYSTEM, sizeof(SETUP_SYSTEM), MIB) == sizeof(SETUP_SYSTEM));
    assert(inspect(1).content == CONTENT_SYSTEM);
    mbr[450] = 7;
    assert(__real_pwrite(drive, mbr, 512, 0) == 512);
    assert(inspect(1).state == OCCUPIED);
    assert(!ftruncate(drive, 0) && !ftruncate(drive, real_size));
}

int main(int argc, char** argv)
{
    if (argc == 3)
    {
        int image = open(argv[1], O_RDONLY);
        assert(image >= 0);
        open_disk(argv[2], 4096, 1);
        advertised = real_size = 131 * MIB;
        disk.sectors = real_size / 512;
        assert(!ftruncate(drive, real_size));
        struct setup_reply row = inspect(0);
        late_damage = 1;
        assert(write_disk(image, 0, &row) == VERIFY_FAILED && map_reads == 1);
        phase = late_damage = 0;
        assert(inspect(1).content == CONTENT_PENDING);
        row = inspect(0);
        assert(write_disk(image, 0, &row) == COMPLETE && map_reads == 1);
        verified();
        assert(!close(image));
        return 0;
    }
    assert(argc == 7);
    settings(argv[2]);
    requests();
    int image = open(argv[1], O_RDWR);
    assert(image >= 0);
    for (int i = 0; i < 2; ++i)
    {
        unsigned logical = i ? 4096 : 512;
        open_disk(argv[3 + i], logical, 1);
        if (!i)
        {
            occupied();
            failures(image);
        }
        else
        {
            struct setup_reply row = inspect(0);
            assert(row.state == AVAILABLE && write_disk(image, 0, &row) == COMPLETE);
        }
        verified();
        open_disk(argv[5 + i], logical, 0);
        existing(image, logical);
        verified();
    }
    assert(!close(image));
}
