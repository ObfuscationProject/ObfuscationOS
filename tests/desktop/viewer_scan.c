/* Count filesystem operations independently of host disk speed and directory order. */
#define _DEFAULT_SOURCE
#include "../../apps/gui/viewer/viewer.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <assert.h>
#include <dirent.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static int entries, probes, closed, reverse, stop, item;
static atomic_int cancelled;
static struct dirent row;

DIR* __wrap_opendir(const char* path)
{
    assert(!strcmp(path, "photos/"));
    entries = probes = closed = 0;
    return (DIR*)&row;
}

int __wrap_dirfd(DIR* d)
{
    return 10;
}

int __wrap_closedir(DIR* d)
{
    closed++;
    return 0;
}

struct dirent* __wrap_readdir(DIR* d)
{
    if (entries == 10000)
    {
        return NULL;
    }
    item = reverse ? 9999 - entries : entries;
    entries++;
    snprintf(row.d_name, sizeof(row.d_name), "%04d.data", item);
    return &row;
}

int __wrap_fstatat(int fd, const char* path, struct stat* st, int flags)
{
    assert(fd == 10 && flags == AT_SYMLINK_NOFOLLOW);
    st->st_mode = S_IFREG;
    return 0;
}

int __wrap_open(const char* path, int flags, ...)
{
    assert(flags & O_NOFOLLOW);
    return 11;
}

ssize_t __wrap_read(int fd, void* bytes, size_t n)
{
    assert(fd == 11 && n >= 6);
    if (++probes == stop)
    {
        atomic_store(&cancelled, 1);
    }
    memcpy(bytes, item % 5 == 0 ? "GIF89a" : "binary", 6);
    return 6;
}

int __wrap_close(int fd)
{
    assert(fd == 11);
    return 0;
}

int main(void)
{
    for (reverse = 0; reverse <= 1; reverse++)
    {
        char path[VIEWER_PATH] = "photos/5000.data";
        assert(viewer_neighbor(path, 1, &cancelled) && !strcmp(path, "photos/5005.data") && closed == 1);
        fprintf(stderr, "viewer: %d entries, %d probes\n", entries, probes);
        assert(entries == 10000 && probes == (reverse ? 4999 : 6));
        assert(viewer_neighbor(path, -1, &cancelled) && !strcmp(path, "photos/5000.data"));
        strcpy(path, "photos/0000.data");
        assert(viewer_neighbor(path, -1, &cancelled) && !strcmp(path, "photos/9995.data"));
        assert(viewer_neighbor(path, 1, &cancelled) && !strcmp(path, "photos/0000.data"));
        stop = 4;
        assert(
            !viewer_neighbor(path, 1, &cancelled) && probes == stop && closed == 1 && !strcmp(path, "photos/0000.data")
        );
        atomic_store(&cancelled, 0);
        stop = 0;
    }
}
