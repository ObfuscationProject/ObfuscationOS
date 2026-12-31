#ifndef OK_LOGIN_STAGING_H
#define OK_LOGIN_STAGING_H

#include <ok/storage.h>

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>

static int protected_file(const struct stat* info)
{
    if (!S_ISREG(info->st_mode) || (info->st_mode & 07777) != 0600 || info->st_uid || info->st_gid
        || info->st_nlink != 1)
    {
        errno = EACCES;
        return -1;
    }
    return 0;
}

/* Only the account lock holder can leave or reclaim a draft. Even a
 * complete draft was never selected for recovery. */
static int discard_draft(int directory, const char* draft)
{
    struct stat info;
    if (fstatat(directory, draft, &info, AT_SYMLINK_NOFOLLOW) < 0)
    {
        return errno == ENOENT ? 0 : -1;
    }
    if (protected_file(&info) < 0 || unlinkat(directory, draft, 0) < 0)
    {
        return -1;
    }
    return ok_sync_persistent(directory);
}

static int stage_record(
    int directory,
    const char* draft,
    const char* staging,
    const unsigned char* bytes,
    size_t size,
    int uncertain
)
{
    struct stat info;
    /* A writer may have staged a change while the caller was prompting. */
    if (!fstatat(directory, staging, &info, AT_SYMLINK_NOFOLLOW))
    {
        errno = EEXIST;
        return -1;
    }
    if (errno != ENOENT || discard_draft(directory, draft) < 0)
    {
        return -1;
    }
    int descriptor = openat(directory, draft, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    if (descriptor < 0)
    {
        return -1;
    }
    size_t used = 0;
    if (fstat(descriptor, &info) < 0 || protected_file(&info) < 0)
    {
        goto done;
    }
    while (used < size)
    {
        ssize_t count = write(descriptor, bytes + used, size - used);
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count < 0)
        {
            goto done;
        }
        if (!count)
        {
            errno = EIO;
            goto done;
        }
        used += (size_t)count;
    }
    /* Only a complete protected draft may acquire the recovery name. */
    if (fstat(descriptor, &info) < 0 || protected_file(&info) < 0)
    {
        goto done;
    }
    if ((size_t)info.st_size != size)
    {
        errno = EIO;
        goto done;
    }
    if (ok_sync_persistent(descriptor) < 0)
    {
        goto done;
    }
    if (close(descriptor) < 0 || renameat(directory, draft, directory, staging) < 0)
    {
        descriptor = -1;
        goto done;
    }
    return ok_sync_persistent(directory) < 0 ? uncertain : 0;
done:
{
    int saved = errno;
    if (descriptor >= 0)
    {
        close(descriptor);
    }
    if (saved == ENOSPC)
    {
        (void)discard_draft(directory, draft);
    }
    errno = saved;
    return uncertain;
}
}

#endif
