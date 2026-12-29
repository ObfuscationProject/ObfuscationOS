#include "apps/setupd/install.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <assert.h>
#include <string.h>

static int fail_sync;

static int ok_sync_persistent(int fd)
{
    return fail_sync ? -1 : fsync(fd);
}

#include "apps/setupd/first.h"

enum
{
    DRIVE = 42,
    GUARD = 4096,
    BYTES = SETUP_BYTES + 2 * GUARD
};

static uint8_t data[BYTES], durable[BYTES], old[BYTES], system_image[SETUP_BYTES];
static unsigned step, interrupt, phase, corrupt, removed;
static size_t capacity;

ssize_t __real_pread(int, void*, size_t, off_t);

ssize_t __wrap_pread(int fd, void* bytes, size_t size, off_t offset)
{
    if (fd != DRIVE)
    {
        return __real_pread(fd, bytes, size, offset);
    }
    if (removed == 1)
    {
        return -1;
    }
    assert(offset >= 0 && offset + size <= capacity);
    memcpy(bytes, data + offset, size);
    if (corrupt && phase == VERIFYING && offset == GUARD + SETUP_BLOCK)
    {
        ((char*)bytes)[0] ^= 1;
    }
    return size;
}

int __wrap_fstat(int fd, struct stat* info)
{
    assert(fd == DRIVE);
    info->st_size = capacity;
    return 0;
}

ssize_t __wrap_pwrite(int fd, const void* bytes, size_t size, off_t offset)
{
    assert(fd == DRIVE && offset >= 0 && offset + size <= capacity);
    if (++step == interrupt || removed == 1)
    {
        return -1;
    }
    memcpy(data + offset, bytes, size);
    return size;
}

int __real_fsync(int fd);

int __wrap_fsync(int fd)
{
    if (fd != DRIVE)
    {
        return __real_fsync(fd);
    }
    if (++step == interrupt || removed == 1)
    {
        return -1;
    }
    memcpy(durable, data, sizeof(data));
    return 0;
}

static void progress(unsigned stage, unsigned percent)
{
    assert(stage >= phase && stage <= VERIFYING && percent <= 100);
    phase = stage;
    if (stage == WRITING && percent >= 50 && removed == 2)
    {
        removed = 1;
    }
}

static int write_disk(int image, struct setup_disk* disk, unsigned part, struct setup_reply* row)
{
    phase = step = 0;
    return setup_write(image, DRIVE, disk, part, row, progress);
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
            else if (out.kind == SETUP_PREFS)
            {
                assert(
                    out.step <= 4 && out.language <= 1 && out.keyboard <= 1 && out.zone <= 3 && out.look <= 2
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
    assert(!strcmp(text, "# setup 411321\nlocale = zh\nkeyboard = gb\nwallpaper = plain\n"));
    fail_sync = 0;
    assert(setup_save(dir, &prefs, ok_sync_persistent) == SAVED);
    assert(faccessat(dir, "offline", F_OK, 0) < 0 && errno == ENOENT);
    close(dir);
}

int main(int argc, char** argv)
{
    assert(argc == 4);
    settings(argv[3]);
    requests();
    int image = open(argv[1], O_RDWR), expected = open(argv[2], O_RDONLY);
    assert(image >= 0 && expected >= 0);
    assert(setup_read(expected, system_image, sizeof(system_image), 0));
    memcpy(system_image, SETUP_SYSTEM, sizeof(SETUP_SYSTEM));
    struct setup_reply row;
    capacity = BYTES;
    struct setup_disk disk = {
        .name = "vdb",
        .model = "Example SSD",
        .writable = 1,
        .sectors = BYTES / 512,
        .count = 1,
        .parts = {{GUARD / 512, SETUP_BYTES / 512, 1, 1}}
    };
    disk.mounted = 1;
    assert(setup_inspect(DRIVE, &disk, 0, &row) && row.state == BUSY);
    assert(write_disk(image, &disk, 0, &row) == CHANGED && !step);
    disk.mounted = 0;
    disk.writable = 0;
    assert(setup_inspect(DRIVE, &disk, 0, &row) && row.state == UNAVAILABLE);
    disk.writable = 1;
    disk.sectors = (capacity = SETUP_BYTES - 512) / 512;
    assert(setup_inspect(DRIVE, &disk, 0, &row) && row.state == SMALL);
    disk.sectors = (capacity = BYTES) / 512;
    memcpy(data, SETUP_LIVE, sizeof(SETUP_LIVE));
    assert(setup_inspect(DRIVE, &disk, 0, &row) && row.state == BUSY);
    memset(data, 0, sizeof(data));
    data[510] = 0x55;
    data[511] = 0xaa;
    memcpy(disk.boot, data, 512);
    assert(setup_inspect(DRIVE, &disk, 0, &row) && row.content == CONTENT_TABLE);
    disk.parts[0].usable = 0;
    assert(setup_inspect(DRIVE, &disk, 1, &row) && row.state == OCCUPIED);
    disk.parts[0].usable = 1;
    memcpy(data + GUARD + 3, "NTFS    ", 8);
    assert(setup_inspect(DRIVE, &disk, 1, &row) && row.state == OCCUPIED && row.content == CONTENT_NTFS);
    memcpy(data + GUARD, system_image, SETUP_BYTES);
    assert(setup_inspect(DRIVE, &disk, 1, &row) && row.state == OCCUPIED && row.content == CONTENT_SYSTEM);
    memset(data + GUARD, 0, 512);
    assert(setup_inspect(DRIVE, &disk, 1, &row) && row.content == CONTENT_EXT4 && row.state == OCCUPIED);
    memset(data + GUARD, 0, SETUP_BYTES);
    memset(data + GUARD + SETUP_BYTES, 0x5a, GUARD);
    assert(setup_inspect(DRIVE, &disk, 1, &row) && row.content == CONTENT_EMPTY && row.state == AVAILABLE);
    assert(!strcmp(row.target, "vdb-1"));
    data[446]++;
    assert(write_disk(image, &disk, 1, &row) == CHANGED && !step);
    data[446]--;
    data[GUARD + SETUP_BYTES - 1] = 1;
    assert(write_disk(image, &disk, 1, &row) == CHANGED && !step);
    data[GUARD + SETUP_BYTES - 1] = 0;
    uint8_t byte;
    assert(setup_read(image, &byte, 1, 0));
    byte ^= 1;
    assert(write(image, &byte, 1) == 1);
    assert(write_disk(image, &disk, 1, &row) == BAD_IMAGE && !step);
    byte ^= 1;
    assert(lseek(image, 0, SEEK_SET) == 0 && write(image, &byte, 1) == 1);
    memcpy(old, data, BYTES);
    for (interrupt = 1; interrupt <= SETUP_BLOCKS + 5; interrupt++)
    {
        memcpy(data, old, BYTES);
        memcpy(durable, old, BYTES);
        assert(write_disk(image, &disk, 1, &row) == WRITE_FAILED);
        assert(
            !memcmp(durable, old, GUARD) && !memcmp(durable + GUARD + SETUP_BYTES, old + GUARD + SETUP_BYTES, GUARD)
        );
        memcpy(data, durable, BYTES);
        struct setup_reply retry;
        assert(setup_inspect(DRIVE, &disk, 1, &retry) && retry.state == AVAILABLE);
        assert(!memcmp(data, old, BYTES) || retry.content == CONTENT_PENDING);
    }
    interrupt = 0;
    memcpy(data, old, BYTES);
    removed = 2;
    assert(write_disk(image, &disk, 1, &row) == WRITE_FAILED && removed == 1);
    removed = 0;
    assert(setup_inspect(DRIVE, &disk, 1, &row) && row.content == CONTENT_PENDING);
    corrupt = 1;
    assert(write_disk(image, &disk, 1, &row) == VERIFY_FAILED);
    assert(!memcmp(durable + GUARD, SETUP_PENDING, sizeof(SETUP_PENDING)));
    corrupt = 0;
    assert(write_disk(image, &disk, 1, &row) == COMPLETE);
    assert(!memcmp(durable + GUARD, system_image, SETUP_BYTES) && !memcmp(old, durable, GUARD));
    assert(!memcmp(old + GUARD + SETUP_BYTES, durable + GUARD + SETUP_BYTES, GUARD));
    assert(setup_inspect(DRIVE, &disk, 0, &row) && write_disk(image, &disk, 0, &row) == COMPLETE);
    assert(!memcmp(durable, system_image, SETUP_BYTES) && !durable[BYTES - 1]);
    assert(!setup_inspect(DRIVE, &disk, 1, &row));
    return 0;
}
