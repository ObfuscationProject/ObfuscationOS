/* Measures what one program's fsync does to another one: a child appends 4 KiB
   and calls fsync, rounds times, while this process sleeps 1 ms at a time and
   records the longest gap between two wakes. Without another CPU the gap is
   about one whole fsync, because a journal commit keeps the CPU (the kernel's
   docs/modules/ext4-storage.md). A measurement, not a pass or fail test. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static long long now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

int main(int argc, char **argv)
{
    const int rounds = argc > 1 ? atoi(argv[1]) : 10;
    static char page[4096];
    memset(page, 'x', sizeof(page));
    const pid_t child = fork();
    if (child < 0) return 1;
    if (!child)
    {
        const int fd = open("/root/fsync-stall", O_CREAT | O_TRUNC | O_WRONLY, 0600);
        long long total = 0, longest = 0;
        if (fd < 0) _exit(1);
        for (int i = 0; i < rounds; ++i)
        {
            if (write(fd, page, sizeof(page)) != (ssize_t)sizeof(page)) _exit(2);
            const long long start = now_us();
            if (fsync(fd)) _exit(3);
            const long long took = now_us() - start;
            total += took;
            if (took > longest) longest = took;
            usleep(50000);
        }
        printf("FSYNC_STALL_WRITER rounds=%d mean_us=%lld longest_us=%lld\n", rounds, total / rounds, longest);
        fflush(stdout);
        _exit(0);
    }
    long long longest = 0, stalled = 0, begin = now_us(), last = begin;
    int status = 0;
    while (waitpid(child, &status, WNOHANG) == 0)
    {
        usleep(1000);
        const long long at = now_us(), gap = at - last;
        last = at;
        if (gap > longest) longest = gap;
        if (gap > 20000) stalled += gap;
    }
    printf("FSYNC_STALL child=%d longest_gap_us=%lld stalled_us=%lld elapsed_us=%lld\n", status, longest, stalled,
           last - begin);
    return status != 0;
}
