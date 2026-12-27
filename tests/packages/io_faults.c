/* Hosted filesystem failures, linked only into the model. */
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

int deny_space(char resource);
void checkpoint(char event);
int __real_lstat(const char* path, struct stat* st);

int __wrap_lstat(const char* path, struct stat* st)
{
    const char* unsupported = getenv("PKG_NO_BLOCKS");
    if (unsupported && strstr(path, unsupported))
    {
        errno = EOPNOTSUPP;
        return -1;
    }
    return __real_lstat(path, st);
}

int __real_fsync(int fd);

int __wrap_fsync(int fd)
{
    static int flush;
    checkpoint('F');
    if (getenv("PKG_FAIL_AT") && ++flush == atoi(getenv("PKG_FAIL_AT")))
    {
        errno = EIO;
        return -1;
    }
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
    return getenv("PKG_MODEL_FAST") ? 0 : __real_fsync(fd);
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

#include <sys/statvfs.h>
int __real_statvfs(const char* path, struct statvfs* info);

int __wrap_statvfs(const char* path, struct statvfs* info)
{
    int result = __real_statvfs(path, info);
    const char* obsolete = getenv("PKG_OBSOLETE");
    const char* selected = getenv("PKG_SELECTED");
    if (!result
        && (getenv("PKG_BLOCKS") || (obsolete && selected && !access(obsolete, F_OK) && !access(selected, F_OK))))
    {
        info->f_bavail = 0;
    }
    if (!result && getenv("PKG_INODES"))
    {
        info->f_favail = info->f_ffree = 0;
    }
    return result;
}

ssize_t __real_write(int fd, const void* data, size_t size);

ssize_t __wrap_write(int fd, const void* data, size_t size)
{
    static int partial;
    if (getenv("PKG_FULL") && fd > 2 && (partial || (size > 2 && !memcmp(data, "#!", 2))))
    {
        if (!partial++)
        {
            return __real_write(fd, data, 1);
        }
        errno = ENOSPC;
        return -1;
    }
    const char* pipe = getenv("PKG_EVENTS");
    if (fd > 2 && (!pipe || fd != atoi(pipe)) && (pipe || getenv("PKG_DENY")))
    {
        struct stat st;
        off_t at = lseek(fd, 0, SEEK_CUR);
        int grows = at < 0 || fstat(fd, &st) || at > st.st_size || size > (size_t)(st.st_size - at);
        if (grows && deny_space('B'))
        {
            return -1;
        }
        ssize_t result = __real_write(fd, data, size > 1 ? size / 2 : size);
        if (result > 0)
        {
            checkpoint(grows ? 'B' : 'W');
        }
        return result;
    }
    return __real_write(fd, data, size);
}

/* Never run disk tools on the host. Pause the chosen child after exec. */
int __wrap_execve(const char* path, char* const argv[], char* const env[])
{
    (void)argv;
    (void)env;
    const char* pause = getenv("PKG_FORMAT_CHILD");
    if (!pause || (strcmp(path, "/bin/mke2fs") && strcmp(path, "/bin/e2fsck")))
    {
        _exit(127);
    }
    if (strcmp(path, pause))
    {
        _exit(0);
    }
    return execl("/bin/sh", "sh", "-c", "echo ready; read answer", (char*)NULL);
}
