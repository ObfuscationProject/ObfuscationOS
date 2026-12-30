#pragma once
#include "zone.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>

/* Each root writer has a separate staging name in the protected directory.
 * A directory sync failure after rename leaves the new record visible. */
static inline int ts_zone_publish(
    int directory,
    const char* staging,
    struct ts_zone choice,
    int (*persist)(int),
    int replace
)
{
    unsigned char data[TS_ZONE_SIZE];
    size_t n = ts_zone_encode(choice, data);
    if (!n)
    {
        return -1;
    }
    (void)unlinkat(directory, staging, 0);
    int fd = openat(directory, staging, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0)
    {
        return -1;
    }
    int failed = write(fd, data, n) != (ssize_t)n || fchmod(fd, 0644) || persist(fd);
    if (close(fd) || failed)
    {
        (void)unlinkat(directory, staging, 0);
        return -1;
    }
    if (!replace)
    {
        /* A concurrent setupd choice wins, even during a timed restart. */
        int error = linkat(directory, staging, directory, "localtime", 0) ? errno : 0;
        if (unlinkat(directory, staging, 0) || (error && error != EEXIST))
        {
            return -1;
        }
    }
    else if (renameat(directory, staging, directory, "localtime"))
    {
        (void)unlinkat(directory, staging, 0);
        return -1;
    }
    return persist(directory);
}

static inline int ts_zone_save(int directory, const char* staging, struct ts_zone choice, int (*persist)(int))
{
    return ts_zone_publish(directory, staging, choice, persist, 1);
}

/* Older desktop images linked to the volatile runtime record. Only
 * replace that exact link. Preserve any administrator-supplied target. */
static inline int ts_zone_link(int etc, int (*persist)(int))
{
    static const char old[] = "../run/timed.zone", target[] = "okgui/localtime";
    char path[sizeof(old)];
    ssize_t n = readlinkat(etc, "localtime", path, sizeof(path));
    if (n < 0)
    {
        if (errno != ENOENT)
        {
            return errno == EINVAL ? 0 : -1;
        }
        if (symlinkat(target, etc, "localtime"))
        {
            return -1;
        }
    }
    else if (n == sizeof(old) - 1 && !memcmp(path, old, sizeof(old) - 1))
    {
        const char* staging = ".timed-link";
        (void)unlinkat(etc, staging, 0);
        if (symlinkat(target, etc, staging) || renameat(etc, staging, etc, "localtime"))
        {
            (void)unlinkat(etc, staging, 0);
            return -1;
        }
    }
    else
    {
        return 0;
    }
    return persist(etc);
}

/* Timed startup only. Existing records, including damaged ones, always
 * take precedence over the old setup checkpoint. */
static inline int ts_zone_migrate(int directory, int (*persist)(int))
{
    int etc = openat(directory, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (etc < 0)
    {
        return -1;
    }
    int failed = ts_zone_link(etc, persist);
    if (close(etc) || failed)
    {
        return -1;
    }
    struct stat st;
    if (!fstatat(directory, "localtime", &st, AT_SYMLINK_NOFOLLOW))
    {
        return 0;
    }
    if (errno != ENOENT)
    {
        return -1;
    }
    int fd = openat(directory, "settings.conf", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
    {
        return errno == ENOENT ? 0 : -1;
    }
    char line[15];
    size_t n = 0;
    while (n < sizeof(line))
    {
        ssize_t got = read(fd, line + n, sizeof(line) - n);
        if (got < 0 && errno == EINTR)
        {
            continue;
        }
        if (got <= 0)
        {
            close(fd);
            return got < 0 ? -1 : 0;
        }
        n += got;
    }
    close(fd);
    int city = ts_checkpoint_zone(line, n);
    if (city < 0)
    {
        return 0;
    }
    return ts_zone_publish(directory, ".timed-zone", (struct ts_zone){.city = city}, persist, 0);
}
