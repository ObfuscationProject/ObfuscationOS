/* okgui files: whole-file reads and the durable replacement (gui.h). */
#define _GNU_SOURCE
#include "gui.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int gui_read_file(const char* path, size_t limit, char** data, size_t* length)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return errno;
    }
    char* buffer = NULL;
    size_t used = 0, capacity = 0;
    int error = 0;
    for (;;)
    {
        if (used == capacity)
        {
            if (capacity >= limit)
            {
                error = EFBIG;
                break;
            }
            size_t grown = capacity ? capacity * 2 : 4096;
            if (grown > limit)
            {
                grown = limit;
            }
            char* next = realloc(buffer, grown + 1);
            if (!next)
            {
                error = ENOMEM;
                break;
            }
            buffer = next;
            capacity = grown;
        }
        ssize_t got = read(fd, buffer + used, capacity - used);
        if (got < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            error = errno;
            break;
        }
        if (got == 0)
        {
            break;
        }
        used += (size_t)got;
    }
    close(fd);
    if (error)
    {
        free(buffer);
        return error;
    }
    if (!buffer && !(buffer = malloc(1)))
    {
        return ENOMEM;
    }
    buffer[used] = 0;
    *data = buffer;
    *length = used;
    return 0;
}

static int write_all(int fd, const char* data, size_t length)
{
    while (length)
    {
        ssize_t wrote = write(fd, data, length);
        if (wrote < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return errno;
        }
        data += wrote;
        length -= (size_t)wrote;
    }
    return 0;
}

int gui_sync_parent(const char* path)
{
    char directory[512];
    snprintf(directory, sizeof(directory), "%s", path);
    char* slash = strrchr(directory, '/');
    if (!slash)
    {
        snprintf(directory, sizeof(directory), ".");
    }
    else if (slash == directory)
    {
        directory[1] = 0;
    }
    else
    {
        *slash = 0;
    }
    int fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
    {
        return errno;
    }
    int error = fsync(fd) ? errno : 0;
    close(fd);
    return error;
}

int gui_durable_write(const char* path, const void* data, size_t length)
{
    int replaced;
    return gui_durable_write_result(path, data, length, &replaced);
}

int gui_durable_write_result(const char* path, const void* data, size_t length, int* replaced)
{
    *replaced = 0;
    char temporary[600];
    int fd = -1;
    for (unsigned attempt = 0; attempt < 128; ++attempt)
    {
        int size = snprintf(temporary, sizeof(temporary), "%s.okgui-tmp.%ld.%u", path, (long)getpid(), attempt);
        if (size < 0 || (size_t)size >= sizeof(temporary))
        {
            return ENAMETOOLONG;
        }
        fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0 || errno != EEXIST)
        {
            break;
        }
    }
    if (fd < 0)
    {
        return errno;
    }
    int error = write_all(fd, data, length);
    if (!error && fsync(fd))
    {
        error = errno;
    }
    if (close(fd) && !error)
    {
        error = errno;
    }
    if (!error && rename(temporary, path))
    {
        error = errno;
    }
    if (error)
    {
        unlink(temporary);
        return error;
    }
    *replaced = 1;
    return gui_sync_parent(path);
}
