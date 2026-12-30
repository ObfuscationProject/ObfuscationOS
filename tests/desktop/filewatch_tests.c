/* A real queue and the failures that would otherwise need host-wide limits. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static int failure, overflow, instance;

static int init(int flags)
{
    if (failure && failure != ENOSPC)
    {
        errno = failure;
        return -1;
    }
    return instance = inotify_init1(flags);
}

static int add(int fd, const char* path, unsigned mask)
{
    if (failure)
    {
        errno = failure;
        return -1;
    }
    return inotify_add_watch(fd, path, mask);
}

static ssize_t receive(int fd, void* data, size_t size)
{
    if (overflow)
    {
        assert(size >= sizeof(struct inotify_event));
        *(struct inotify_event*)data = (struct inotify_event){.wd = -1, .mask = IN_Q_OVERFLOW};
        overflow = 0;
        return sizeof(struct inotify_event);
    }
    return read(fd, data, size);
}

#define inotify_init1 init
#define inotify_add_watch add
#define read receive
#include "filewatch.h"
#undef read

static unsigned drain(gui_file_watch* watch)
{
    struct pollfd p = {.fd = watch->fd, .events = POLLIN};
    assert(poll(&p, 1, 1000) == 1);
    unsigned result = gui_watch_read(watch, p.revents);
    assert(!poll(&p, 1, 0));
    return result;
}

int main(void)
{
    gui_file_watch watch;
    int errors[] = {ENOSYS, EMFILE, ENOSPC};
    for (int i = 0; i < 3; ++i)
    {
        failure = errors[i];
        assert(!gui_watch_open(&watch, ".", 1, GUI_WATCH_ENTRIES) && watch.fd == -1);
    }
    assert(fcntl(instance, F_GETFD) < 0 && errno == EBADF);
    failure = 0;
    char path[] = "watch-XXXXXX";
    assert(mkdtemp(path) && !chdir(path));
    assert(gui_watch_open(&watch, "file", 0, GUI_WATCH_ENTRIES));
    assert(fcntl(watch.fd, F_GETFD) & FD_CLOEXEC);
    assert(fcntl(watch.fd, F_GETFL) & O_NONBLOCK);
    int fd = creat("file.tmp", 0600);
    assert(fd >= 0 && write(fd, "xyz", 3) == 3 && !close(fd));
    assert(!drain(&watch));
    assert(!rename("file.tmp", "file") && (drain(&watch) & IN_MOVED_TO));
    overflow = 1;
    assert(gui_watch_read(&watch, POLLIN) == IN_Q_OVERFLOW && !gui_watch_read(&watch, POLLIN));
    assert(!truncate("file", 1) && (drain(&watch) & IN_MODIFY));
    assert(!unlink("file") && (drain(&watch) & IN_DELETE));
    assert(!chdir("..") && !rename(path, "moved") && (drain(&watch) & IN_MOVE_SELF));
    assert(!rmdir("moved") && (drain(&watch) & IN_IGNORED));
    close(watch.fd);
    return 0;
}
