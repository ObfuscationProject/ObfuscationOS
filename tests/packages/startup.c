/* PID1 model. The real fork and wait run, with a stand-in pkg and supervisor. */
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

pid_t __wrap_getpid(void)
{
    return 1;
}

int __wrap_open(const char* path, int flags, ...)
{
    if (!(flags & O_CLOEXEC))
    {
        abort();
    }
    if (strcmp(path, "/bin/pkg"))
    {
        if (!(flags & O_DIRECTORY) || (strcmp(path, "/etc/pkg") && strcmp(path, "/var/pkg")))
        {
            abort();
        }
        if (getenv("PRESENT") && !strcmp(path, getenv("PRESENT")))
        {
            return dup(0);
        }
        errno = getenv("DAMAGED") ? EIO : ENOENT;
        return -1;
    }
    if (getenv("ABSENT"))
    {
        errno = ENOENT;
        return -1;
    }
    return dup(0);
}

int __wrap_execve(const char* path, char* const argv[], char* const env[])
{
    if (strcmp(path, "/bin/pkg") || strcmp(argv[0], "pkg") || strcmp(argv[1], "recover") || argv[2]
        || strcmp(env[0], "PATH=/bin"))
    {
        abort();
    }
    if (write(1, "recover\n", 8) != 8)
    {
        abort();
    }
    _Exit(getenv("FAILED") ? 1 : 0);
}

int native_supervisor_run(int console_only)
{
    puts(console_only ? "console" : "normal");
    return 0;
}
