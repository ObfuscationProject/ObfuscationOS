/*
 * devctl: read devd's device inventory (docs/DEVICE_MANAGER.md).
 *
 *   devctl list                    print /run/devd/devices
 *   devctl wait GENERATION [MS]    wait (default 5000 ms) until the inventory
 *                                  generation exceeds GENERATION; print it
 *   devctl hold-pty MS             allocate a PTY pair, print its /dev/pts
 *                                  name and keep it for MS milliseconds (a
 *                                  hot device for tests on every profile)
 */
#include "../seat/seat_text.h"

#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SNAPSHOT "/run/devd/devices"

static int number(const char* text, uint64_t limit, uint64_t* value)
{
    uint64_t result = 0;
    if (!*text || strlen(text) > 19 || (text[0] == '0' && text[1]))
    {
        return -1;
    }
    for (; *text; ++text)
    {
        if (*text < '0' || *text > '9')
        {
            return -1;
        }
        result = result * 10 + (uint64_t)(*text - '0');
    }
    if (result > limit)
    {
        return -1;
    }
    *value = result;
    return 0;
}

static ssize_t read_snapshot(char* buffer, size_t capacity)
{
    int fd = open(SNAPSHOT, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    size_t used = 0;
    for (;;)
    {
        ssize_t count = read(fd, buffer + used, capacity - 1 - used);
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count <= 0)
        {
            close(fd);
            if (count < 0)
            {
                return -1;
            }
            break;
        }
        used += (size_t)count;
        if (used == capacity - 1)
        {
            close(fd);
            errno = EFBIG;
            return -1;
        }
    }
    buffer[used] = 0;
    return (ssize_t)used;
}

static int generation_of(const char* text, uint64_t* generation)
{
    static const char prefix[] = "OK_DEVD_SNAPSHOT 1 generation=";
    if (strncmp(text, prefix, sizeof(prefix) - 1))
    {
        return -1;
    }
    char digits[21];
    size_t n = 0;
    for (const char* p = text + sizeof(prefix) - 1; *p >= '0' && *p <= '9' && n < 20; ++p)
    {
        digits[n++] = *p;
    }
    digits[n] = 0;
    return number(digits, UINT64_MAX / 10, generation);
}

static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static void pause_ms(uint64_t ms)
{
    struct timespec t = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
    nanosleep(&t, 0);
}

int main(int argc, char** argv)
{
    static char text[12288];
    uint64_t value, limit = 5000;
    if (argc == 2 && !strcmp(argv[1], "list"))
    {
        ssize_t size = read_snapshot(text, sizeof(text));
        if (size < 0)
        {
            perror("devctl");
            return 1;
        }
        return write(STDOUT_FILENO, text, (size_t)size) == size ? 0 : 1;
    }
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "wait") && !number(argv[2], UINT64_MAX / 10, &value)
        && (argc == 3 || !number(argv[3], 600000, &limit)))
    {
        const uint64_t deadline = now_ms() + limit;
        for (;;)
        {
            uint64_t generation;
            if (read_snapshot(text, sizeof(text)) >= 0 && !generation_of(text, &generation) && generation > value)
            {
                struct text_line t;
                text_reset(&t);
                text_add(&t, "devctl: generation=");
                text_u64(&t, generation);
                text_add(&t, "\n");
                return text_emit(STDOUT_FILENO, &t) ? 1 : 0;
            }
            if (now_ms() >= deadline)
            {
                fputs("devctl: timeout\n", stderr);
                return 1;
            }
            pause_ms(50);
        }
    }
    if (argc == 3 && !strcmp(argv[1], "hold-pty") && !number(argv[2], 600000, &value))
    {
        char path[32];
        int master = posix_openpt(O_RDWR | O_NOCTTY);
        if (master < 0 || grantpt(master) < 0 || unlockpt(master) < 0 || ptsname_r(master, path, sizeof(path)))
        {
            perror("devctl: pty");
            return 1;
        }
        struct text_line t;
        text_reset(&t);
        text_add(&t, "devctl: holding ");
        text_add(&t, path);
        text_add(&t, "\n");
        text_emit(STDOUT_FILENO, &t);
        pause_ms(value);
        close(master);
        fputs("devctl: released\n", stdout);
        return 0;
    }
    fputs("usage: devctl list | wait GENERATION [MS] | hold-pty MS\n", stderr);
    return 2;
}
