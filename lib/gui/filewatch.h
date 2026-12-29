/* Watch the parent so a replacement keeps the same subscription. */
#ifndef OK_GUI_FILEWATCH_H
#define OK_GUI_FILEWATCH_H

#include "gui.h"

#include <errno.h>
#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

typedef struct gui_file_watch
{
    int fd, wd;
    char name[256];
} gui_file_watch;

#define GUI_WATCH_LOST (IN_MOVE_SELF | IN_DELETE_SELF | IN_IGNORED | IN_UNMOUNT)
#define GUI_WATCH_ENTRIES (IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_MODIFY | IN_ATTRIB | IN_CLOSE_WRITE)

static inline int gui_watch_open(gui_file_watch* watch, const char* path, int directory, unsigned mask)
{
    watch->fd = -1;
    watch->name[0] = 0;
    char* parent = NULL;
    if (!directory)
    {
        const char* slash = strrchr(path, '/');
        const char* name = slash ? slash + 1 : path;
        if (!*name || strlen(name) >= sizeof(watch->name))
        {
            return 0;
        }
        strcpy(watch->name, name);
        parent = slash ? strndup(path, slash + 1 - path) : strdup(".");
        if (!parent)
        {
            return 0;
        }
        path = parent;
    }
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd >= 0)
    {
        watch->wd = inotify_add_watch(fd, path, mask | IN_ONLYDIR | IN_MOVE_SELF | IN_DELETE_SELF);
        if (watch->wd < 0)
        {
            close(fd);
        }
        else
        {
            watch->fd = fd;
        }
    }
    free(parent);
    return watch->fd >= 0;
}

/* Return one set of invalidations per wakeup. Bound work under continuous writes. */
static inline unsigned gui_watch_read(const gui_file_watch* watch, short events)
{
    unsigned changes = events & (POLLERR | POLLHUP | POLLNVAL) ? IN_IGNORED : 0;
    for (int batch = 0; batch < 16; ++batch)
    {
        _Alignas(struct inotify_event) char buf[4096];
        ssize_t n = read(watch->fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0)
        {
            return n < 0 && errno == EAGAIN ? changes : changes | IN_IGNORED;
        }
        for (size_t pos = 0; pos < (size_t)n;)
        {
            const struct inotify_event* e = (const void*)(buf + pos);
            if ((size_t)n - pos < sizeof(*e) || e->len > (size_t)n - pos - sizeof(*e))
            {
                return changes | IN_IGNORED;
            }
            if ((e->mask & IN_Q_OVERFLOW)
                || (e->wd == watch->wd
                    && ((e->mask & GUI_WATCH_LOST) || !watch->name[0]
                        || (e->len && !strncmp(watch->name, e->name, e->len)))))
            {
                changes |= e->mask;
            }
            pos += sizeof(*e) + e->len;
        }
    }
    return changes;
}

static inline void gui_watch_stop(gui_file_watch* watch, gui_window* window)
{
    if (watch->fd >= 0)
    {
        gui_window_unwatch(window, watch->fd);
        close(watch->fd);
        watch->fd = -1;
    }
}

static inline void gui_watch_attach(gui_file_watch* watch, gui_window* window)
{
    if (watch->fd >= 0 && gui_window_watch(window, watch->fd, POLLIN))
    {
        close(watch->fd);
        watch->fd = -1;
    }
}

static inline void gui_watch_start(
    gui_file_watch* watch,
    gui_window* window,
    const char* path,
    int directory,
    unsigned mask
)
{
    gui_watch_stop(watch, window);
    gui_watch_open(watch, path, directory, mask);
    gui_watch_attach(watch, window);
}
#endif
