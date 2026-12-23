/* Measures what one program's fsync does to another one: a child appends 4 KiB
   and calls fsync, rounds times, while this process sleeps 1 ms at a time and
   records the longest gap between two wakes. Without another CPU the gap is
   about one whole fsync, because a journal commit keeps the CPU (the kernel's
   docs/modules/ext4-storage.md). A measurement, not a pass or fail test. */
#include <fcntl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

/* One line of text and numbers without printf: its floating point formatting
   needs run-time support that a plain probe does not link on mips64 and ppc. */
static struct line
{
    char text[256];
    size_t size;
} line;

static void put(const char* text)
{
    while (*text && line.size < sizeof(line.text))
    {
        line.text[line.size++] = *text++;
    }
}

static void put_number(const char* text, long long value)
{
    char digits[24];
    size_t count = 0;
    unsigned long long rest = value < 0 ? -(unsigned long long)value : (unsigned long long)value;
    put(text);
    if (value < 0)
    {
        put("-");
    }
    do
    {
        digits[count++] = (char)('0' + rest % 10);
    } while ((rest /= 10) != 0);
    while (count && line.size < sizeof(line.text))
    {
        line.text[line.size++] = digits[--count];
    }
}

static void send_line(int fd)
{
    if (write(fd, line.text, line.size) < 0)
    {
        _Exit(3);
    }
    line.size = 0;
}

static long long now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

int main(int argc, char** argv)
{
    const int rounds = argc > 1 ? atoi(argv[1]) : 10;
    static char page[4096];
    memset(page, 'x', sizeof(page));
    const pid_t child = fork();
    if (child < 0)
    {
        return 1;
    }
    if (!child)
    {
        const int fd = open("/root/fsync-stall", O_CREAT | O_TRUNC | O_WRONLY, 0600);
        long long total = 0, longest = 0;
        if (fd < 0)
        {
            _exit(1);
        }
        for (int i = 0; i < rounds; ++i)
        {
            if (write(fd, page, sizeof(page)) != (ssize_t)sizeof(page))
            {
                _exit(2);
            }
            const long long start = now_us();
            if (fsync(fd))
            {
                _exit(3);
            }
            const long long took = now_us() - start;
            total += took;
            if (took > longest)
            {
                longest = took;
            }
            usleep(50000);
        }
        put_number("FSYNC_STALL_WRITER rounds=", rounds);
        put_number(" mean_us=", total / rounds);
        put_number(" longest_us=", longest);
        put("\n");
        send_line(1);
        _exit(0);
    }
    long long longest = 0, stalled = 0, begin = now_us(), last = begin;
    int status = 0;
    while (waitpid(child, &status, WNOHANG) == 0)
    {
        usleep(1000);
        const long long at = now_us(), gap = at - last;
        last = at;
        if (gap > longest)
        {
            longest = gap;
        }
        if (gap > 20000)
        {
            stalled += gap;
        }
    }
    put_number("FSYNC_STALL child=", status);
    put_number(" longest_gap_us=", longest);
    put_number(" stalled_us=", stalled);
    put_number(" elapsed_us=", last - begin);
    put("\n");
    send_line(1);
    return status != 0;
}
