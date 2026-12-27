#ifndef MUSL_HEAP_PRESSURE_H
#define MUSL_HEAP_PRESSURE_H

#include <sys/resource.h>
#include <sys/wait.h>

static int limited_heap(void)
{
    /* Charge new mappings, independent of the executable and available RAM. */
    char line[96], *end;
    int fd = open("/proc/self/statm", O_RDONLY);
    REQUIRE(fd >= 0, 82);
    ssize_t size = read(fd, line, sizeof(line) - 1);
    REQUIRE(!close(fd) && size > 0, 82);
    line[size] = 0;
    unsigned long pages = strtoul(line, &end, 10);
    struct rlimit limit;
    REQUIRE(pages && *end == ' ' && !getrlimit(RLIMIT_AS, &limit), 82);
    limit.rlim_cur = ((rlim_t)pages + 32) * 4096;
    REQUIRE(!setrlimit(RLIMIT_AS, &limit), 82);

    void* allocations[64];
    unsigned count = 0;
    for (; count < 64; ++count)
    {
        errno = 0;
        allocations[count] = malloc(8192);
        if (!allocations[count])
        {
            break;
        }
        memset(allocations[count], (unsigned char)count, 8192);
    }
    if (!(count > 0 && count < 64 && errno == ENOMEM))
    {
        return failure(82, (int)count);
    }
    for (unsigned i = 0; i < count; ++i)
    {
        unsigned char* ptr = allocations[i];
        for (unsigned j = 0; j < 8192; ++j)
        {
            REQUIRE(ptr[j] == (unsigned char)i, 83);
        }
        free(ptr);
    }
    void* again = malloc(8192);
    REQUIRE(again != 0, 84);
    free(again);
    return 0;
}

static int heap_pressure(void)
{
    pid_t child = fork();
    REQUIRE(child >= 0, 82);
    if (!child)
    {
        _exit(limited_heap());
    }
    int status;
    pid_t done;
    do
    {
        done = waitpid(child, &status, 0);
    } while (done < 0 && (errno == EINTR || errno == ENOMEM));
    REQUIRE(done == child && WIFEXITED(status), 82);
    return WEXITSTATUS(status);
}

#endif
