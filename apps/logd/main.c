#include "../lib/server_wait.h"
#include "../lib/startup.h"
#include "../logging/logging.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

static int ready_descriptor(char** environment)
{
    const char* p = 0;
    unsigned value = 0, count = 0;
    for (; environment && *environment; ++environment)
    {
        if (!strncmp(*environment, "OK_SERVICE_READY_FD=", 20))
        {
            if (p)
            {
                return -1;
            }
            p = *environment + 20;
        }
    }
    if (!p || !*p)
    {
        return -1;
    }
    for (; *p; ++p)
    {
        if (*p < '0' || *p > '9' || ++count > 2)
        {
            return -1;
        }
        value = value * 10 + (unsigned)(*p - '0');
    }
    return value >= 3 && value < 32 ? (int)value : -1;
}

/* Optional rotation policy: root-owned, not writable by group or others.
 * Returns 1 when loaded, 0 when absent, -1 when present but refused. */
static int load_policy(size_t* limit, unsigned* keep)
{
    char bytes[LG_CONFIG_BYTES + 1];
    size_t used = 0;
    struct stat s;
    int fd = open(LG_CONFIG_PATH, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
    {
        return errno == ENOENT ? 0 : -1;
    }
    if (fstat(fd, &s) < 0 || !S_ISREG(s.st_mode) || s.st_uid || (s.st_mode & 022))
    {
        close(fd);
        errno = EACCES;
        return -1;
    }
    for (;;)
    {
        ssize_t n = read(fd, bytes + used, sizeof(bytes) - used);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n < 0)
        {
            int e = errno;
            close(fd);
            errno = e;
            return -1;
        }
        if (!n)
        {
            break;
        }
        used += (size_t)n;
        if (used == sizeof(bytes))
        {
            close(fd);
            errno = EFBIG;
            return -1;
        }
    }
    if (close(fd) < 0)
    {
        return -1;
    }
    if (lg_config_parse(bytes, used, limit, keep) < 0)
    {
        errno = EINVAL;
        return -1;
    }
    return 1;
}

static void policy_record(size_t limit, unsigned keep)
{
    char line[64] = "OK_LOGD policy limit=";
    size_t at = strlen(line);
    char digits[12];
    size_t n = 0;
    do
    {
        digits[n++] = (char)('0' + limit % 10);
        limit /= 10;
    } while (limit);
    while (n)
    {
        line[at++] = digits[--n];
    }
    memcpy(line + at, " keep=", 6);
    at += 6;
    line[at++] = (char)('0' + keep);
    line[at++] = '\n';
    (void)write(STDOUT_FILENO, line, at);
}

int main(int argc, char** argv, char** environment)
{
    STARTUP("logd", "start");
    struct lg_store store;
    struct lg_server server;
    int ready = ready_descriptor(environment), result = 1;
    (void)argv;
    lg_store_reset(&store);
    lg_server_reset(&server);
    if (argc != 1 || getppid() != 1 || geteuid() || getegid() || ready < 0)
    {
        fputs("logd: invalid service launch\n", stderr);
        return 1;
    }
    {
        size_t limit = LG_LIMIT;
        unsigned keep = 1;
        int loaded = load_policy(&limit, &keep);
        if (loaded < 0)
        {
            perror("logd: " LG_CONFIG_PATH);
            return 1;
        }
        STARTUP("logd", "config");
        lg_store_policy(limit, keep);
        if (loaded)
        {
            policy_record(limit, keep);
        }
    }
    if (lg_service_open(&server, &store, ready) < 0)
    {
        goto done;
    }
    STARTUP("logd", "ready");
    for (;;)
    {
        uint64_t now;
        if (lg_clock(&now) < 0)
        {
            break;
        }
        int step = lg_server_step(&server, &store, now);
        if (server_wait(
                step,
                server.listener,
                server.client.fd,
                server.client.reply_size != 0,
                &server.client.deadline,
                lg_clock
            )
            < 0)
        {
            break;
        }
    }
done:
    /* Native TERM is fatal. Every successful reply is already persistent;
     * this cleanup is only for ordinary errors, never a signal promise. */
    {
        /* okcrt's strerror names few errnos; keep the number. */
        int error = errno;
        char line[48] = "logd: failed errno=";
        size_t at = strlen(line);
        char digits[12];
        size_t n = 0;
        unsigned value = (unsigned)error;
        do
        {
            digits[n++] = (char)('0' + value % 10);
            value /= 10;
        } while (value);
        while (n)
        {
            line[at++] = digits[--n];
        }
        line[at++] = '\n';
        (void)write(STDERR_FILENO, line, at);
        errno = error;
    }
    if (lg_server_close(&server) < 0)
    {
        result = 1;
    }
    if (lg_store_close(&store) < 0)
    {
        result = 1;
    }
    return result;
}
