/* Let another writer complete between the first writer's write and rename. */
#include "gui.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int overlap, stalled;
ssize_t __real_write(int fd, const void* data, size_t size);

ssize_t __wrap_write(int fd, const void* data, size_t size)
{
    return stalled ? 0 : __real_write(fd, data, size);
}

static void expect(const char* path, const char* contents)
{
    char* data;
    size_t size;
    assert(!gui_read_file(path, 32, &data, &size));
    assert(size == strlen(contents) && !strcmp(data, contents));
    free(data);
}

int __real_fsync(int fd);

int __wrap_fsync(int fd)
{
    if (overlap)
    {
        overlap = 0;
        pid_t child = fork();
        assert(child >= 0);
        if (!child)
        {
            _exit(gui_durable_write("note", "second", 6) != 0);
        }
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
        expect("note", "second");
    }
    return __real_fsync(fd);
}

int main(void)
{
    char occupied[80];
    snprintf(occupied, sizeof(occupied), ".g%06x00", (unsigned)getpid() & 0xffffff);
    int fd = open(occupied, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0 && write(fd, "busy", 4) == 4);
    close(fd);
    overlap = 1;
    assert(!gui_durable_write("note", "first", 5));
    expect("note", "first");
    expect(occupied, "busy");
    stalled = 1;
    alarm(2);
    assert(gui_durable_write("note", "stalled", 7) == EIO);
    alarm(0);
    stalled = 0;
    expect("note", "first");
    expect(occupied, "busy");
    char full[256];
    memset(full, 'n', sizeof(full) - 1);
    full[sizeof(full) - 1] = 0;
    assert(!gui_durable_write(full, "last", 4));
    expect(full, "last");
    unlink(full);
    unlink(occupied);
    unlink("note");
    return 0;
}
