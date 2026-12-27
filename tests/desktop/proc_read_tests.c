/* Count reads of complete records and of a field split across reads. */
#define main tasks_main
#define open open_record
#define read read_record
#include "../../apps/gui/taskmgr/main.c"
#undef open
#undef read
#undef main

#include <assert.h>

int open_record(const char* path, int flags, ...)
{
    return openat(AT_FDCWD, "/dev/null", flags);
}

static int reads;
static const char* record;
static size_t block;

ssize_t read_record(int fd, void* data, size_t capacity)
{
    ++reads;
    size_t size = strlen(record);
    if (size > block)
    {
        size = block;
    }
    assert(size <= capacity);
    memcpy(data, record, size);
    record += size;
    return (ssize_t)size;
}

static void check(const char* name, const char* text, size_t chunk, int expected)
{
    char data[256];
    block = chunk;
    record = text;
    int before = reads;
    assert(read_text("/proc", name, data, sizeof(data)) == (long)strlen(text));
    assert(!strcmp(text, data) && reads - before == expected);
}

int main(void)
{
    const char stat[] = "42 (a)\nb) S 7 42 42 0 -1 0 0 0 0 0 120 3 0 0 20 0 3 0 500 102400 25\n";
    int sizes[] = {10, 34, 100};
    for (int i = 0; i < 3; ++i)
    {
        reads = 0;
        check("stat", "cpu 10 11 12 13\n", 256, 1);
        check("uptime", "20.3 10.1\n", 256, 1);
        check("meminfo", "MemTotal: 12\nMemAvailable: 4\n", 256, 1);
        for (int pid = 1; pid <= sizes[i]; ++pid)
        {
            check("1/stat", stat, 256, 1);
        }
        assert(reads == sizes[i] + 3);
    }
    check("meminfo", "MemTotal: 12\nMemAvailable: 4\n", 20, 2);
    check("42/stat", stat, 7, (int)((strlen(stat) + 6) / 7));
    check("42/stat", stat, 1, (int)strlen(stat));
    check("uptime", "20.3 10.1", 256, 2);
    return 0;
}
