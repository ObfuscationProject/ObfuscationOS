#ifndef OK_LOGIN_PASSWORD_POLICY_H
#define OK_LOGIN_PASSWORD_POLICY_H

#include "password.h"

#include <errno.h>
#include <sys/random.h>
#include <time.h>

static inline int login_delay(void)
{
    struct timespec deadline;
    int result;
    if (clock_gettime(CLOCK_MONOTONIC, &deadline) < 0)
    {
        return -1;
    }
    if (deadline.tv_sec < 0 || deadline.tv_sec == INT64_MAX || deadline.tv_nsec < 0 || deadline.tv_nsec >= 1000000000)
    {
        errno = EIO;
        return -1;
    }
    ++deadline.tv_sec;
    do
    {
        result = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, 0);
    } while (result == EINTR);
    if (result)
    {
        errno = result;
        return -1;
    }
    return 0;
}

static inline int login_salt(unsigned char salt[OK_PASSWORD_SALT_BYTES])
{
    size_t used = 0;
    while (used < OK_PASSWORD_SALT_BYTES)
    {
        ssize_t count = getrandom(salt + used, OK_PASSWORD_SALT_BYTES - used, 0);
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count < 0)
        {
            return -1;
        }
        if (!count || (size_t)count > OK_PASSWORD_SALT_BYTES - used)
        {
            errno = EIO;
            return -1;
        }
        used += (size_t)count;
    }
    return 0;
}

#endif
