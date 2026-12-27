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
