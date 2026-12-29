#pragma once
#include "../seat/seat_text.h"
#include "protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>

static inline unsigned setup_save(int directory, const struct setup_request* r, int (*persist)(int))
{
    static const char temp[] = ".setup";
    static const char* const wallpapers[] = {"mountains", "paper", "plain"};
    struct text_line t = {0};
    text_add(&t, "# setup ");
    text_u64(&t, r->step);
    text_u64(&t, r->language);
    text_u64(&t, r->keyboard);
    text_u64(&t, r->zone);
    text_u64(&t, r->look);
    text_u64(&t, r->large);
    text_add(&t, r->language ? "\nlocale = zh\n" : "\nlocale = en\n");
    text_add(&t, r->keyboard ? "keyboard = gb\n" : "keyboard = us\n");
    text_add(&t, "wallpaper = ");
    text_add(&t, wallpapers[r->look]);
    text_add(&t, "\n");
    (void)unlinkat(directory, temp, 0);
    int fd = openat(directory, temp, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0)
    {
        return SAVE_FAILED;
    }
    int failed = text_emit(fd, &t) || fchmod(fd, 0644) || persist(fd);
    if (close(fd) || failed || renameat(directory, temp, directory, "settings.conf"))
    {
        return SAVE_FAILED;
    }
    if (r->step == 4)
    {
        if (r->network)
        {
            if (unlinkat(directory, "offline", 0) && errno != ENOENT)
            {
                return SAVE_FAILED;
            }
        }
        else
        {
            fd = openat(directory, "offline", O_CREAT | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0644);
            if (fd < 0 || close(fd))
            {
                return SAVE_FAILED;
            }
        }
    }
    return persist(directory) ? SAVE_FAILED : SAVED;
}
