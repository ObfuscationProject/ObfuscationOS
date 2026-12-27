/* Hosted filesystem failures, linked only into the model. */
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

int __real_fsync(int fd);

int __wrap_fsync(int fd)
{
    const char* fail = getenv("PKG_SYNC");
    if (fail)
    {
        struct stat st;
        if (fstat(fd, &st))
        {
            return -1;
        }
        if (S_ISDIR(st.st_mode))
        {
            errno = !strcmp(fail, "io") ? EIO : EINVAL;
            return -1;
        }
        if (!strcmp(fail, "marker") && !st.st_size)
        {
            errno = EIO;
            return -1;
        }
    }
    return __real_fsync(fd);
}

#include <dirent.h>
struct dirent* __real_readdir(DIR* dir);

struct dirent* __wrap_readdir(DIR* dir)
{
    static DIR* current;
    static unsigned position;
    if (getenv("PKG_READ_ERROR"))
    {
        errno = EIO;
        return NULL;
    }
    if (getenv("PKG_LIVE_CURSOR"))
    {
        if (current != dir)
        {
            current = dir;
            position = 0;
        }
        /* The next batch skips the previous count of live names. */
        if (position && !(position % 32))
        {
            rewinddir(dir);
            for (unsigned i = 0; i < position; ++i)
            {
                if (!__real_readdir(dir))
                {
                    break;
                }
            }
        }
        ++position;
    }
    struct dirent* item = __real_readdir(dir);
    if (!item)
    {
        current = NULL;
    }
    return item;
}
