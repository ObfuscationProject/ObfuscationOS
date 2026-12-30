/* Only document programs record paths. Keep them out of the shared settings file. */
#ifndef OK_GUI_RECENT_H
#define OK_GUI_RECENT_H
#include "gui.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GUI_RECENT_COUNT 3
#define GUI_RECENT_PATH 224

struct gui_recent
{
    char path[GUI_RECENT_COUNT][GUI_RECENT_PATH];
};

static inline int gui_recent_list(const char* id, struct gui_recent* list, const char* add)
{
    *list = (struct gui_recent){0};
    const char* runtime = getenv("XDG_RUNTIME_DIR");
    if (!runtime || *runtime != '/' || (strcmp(id, "files") && strcmp(id, "editor") && strcmp(id, "viewer")))
    {
        return 0;
    }
    char name[256];
    if (snprintf(name, sizeof(name), "%s/recent-%s", runtime, id) >= (int)sizeof(name))
    {
        return 0;
    }
    char path[GUI_RECENT_PATH];
    if (add && *add != '/')
    {
        char cwd[GUI_RECENT_PATH];
        if (!getcwd(cwd, sizeof(cwd)) || snprintf(path, sizeof(path), "%s/%s", cwd, add) >= (int)sizeof(path))
        {
            return 0;
        }
        add = path;
    }
    int count = 0;
    if (add)
    {
        if (strlen(add) >= GUI_RECENT_PATH || strpbrk(add, "\n\r\t"))
        {
            return 0;
        }
        strcpy(list->path[count++], add);
    }
    int fd = open(name, O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | (add ? O_RDWR | O_CREAT : O_RDONLY), 0600);
    if (fd < 0)
    {
        return 0;
    }
    struct gui_recent old;
    struct stat st;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() && st.st_nlink == 1
        && !flock(fd, (add ? LOCK_EX : LOCK_SH) | LOCK_NB))
    {
        if (read(fd, &old, sizeof(old)) == sizeof(old))
        {
            for (int i = 0; i < GUI_RECENT_COUNT && count < GUI_RECENT_COUNT; ++i)
            {
                char* entry = old.path[i];
                if (*entry == '/' && memchr(entry, 0, GUI_RECENT_PATH) && !strpbrk(entry, "\n\r\t")
                    && (!add || strcmp(entry, add)))
                {
                    strcpy(list->path[count++], entry);
                }
            }
        }
        if (add && lseek(fd, 0, SEEK_SET) == 0)
        {
            (void)!write(fd, list, sizeof(*list));
        }
    }
    close(fd);
    return count;
}
#endif
