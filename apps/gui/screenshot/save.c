#include "../../../lib/image/png_encode.h"
#include "shot.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>

static int publish(struct shot_image* image, int directory)
{
    char stamp[40];
    struct tm local;
    if (!localtime_r(&image->when, &local) || !strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", &local))
    {
        return EOVERFLOW;
    }
    for (int n = 0; n < 10000; ++n)
    {
        char suffix[16] = "";
        if (n)
        {
            snprintf(suffix, sizeof(suffix), "-%d", n);
        }
        snprintf(image->name, sizeof(image->name), "%s%s.png", stamp, suffix);
        int error = gui_private_create_at(directory, image->name, image->png, image->length);
        if (error != EEXIST)
        {
            return error;
        }
    }
    return EEXIST;
}

int shot_save(struct shot_image* image, const char* home)
{
    gui_rect r = image->area;
    if (!home || home[0] != '/' || !image->pixels || image->width <= 0 || image->height <= 0 || image->width > 8192
        || image->height > 8192 || r.x < 0 || r.y < 0 || r.width <= 0 || r.height <= 0 || r.x > image->width - r.width
        || r.y > image->height - r.height)
    {
        return EINVAL;
    }
    if (!image->png)
    {
        int error = png_encode(
            image->pixels + r.y * image->width + r.x,
            r.width,
            r.height,
            image->width,
            &image->png,
            &image->length
        );
        if (error)
        {
            return error;
        }
    }
    const int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
    int parent = open(home, flags);
    if (parent < 0)
    {
        return errno;
    }
    int made = !mkdirat(parent, "Pictures", 0700);
    int error = !made && errno != EEXIST ? errno : 0;
    if (!error && made && fsync(parent))
    {
        error = errno;
    }
    if (!error)
    {
        int directory = openat(parent, "Pictures", flags);
        if (directory < 0)
        {
            error = errno;
        }
        else
        {
            struct stat status;
            error = fstat(directory, &status) ? errno : status.st_uid != geteuid() ? EPERM : publish(image, directory);
            close(directory);
        }
    }
    close(parent);
    return error;
}
