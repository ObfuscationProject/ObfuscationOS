#include "command.h"

#include <errno.h>
#include <unistd.h>

#include <string.h>

enum
{
    PATH_MAX_BYTES = 256
};

static void complain(const char* name, int error)
{
    const char* parts[] = {"admin: ", name, ": ", error == ENOENT ? "not found" : strerror(error), "\n"};
    for (unsigned i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i)
    {
        (void)!write(STDERR_FILENO, parts[i], strlen(parts[i]));
    }
}

int ad_execute(char* const* arguments, const char* term)
{
    static const char* const directories[] = {"/bin/", "/usr/pkg/bin/"};
    static char terminal[40] = "TERM=", path[PATH_MAX_BYTES];
    static char* shell[] = {"/bin/sh", 0};
    /* Nothing of the caller's environment decides what root runs. */
    char* environment[] = {
        "HOME=/root",
        "USER=root",
        "LOGNAME=root",
        "PATH=/bin:/usr/pkg/bin",
        "SHELL=/bin/sh",
        "LANG=C.UTF-8",
        term && *term && strlen(term) < sizeof(terminal) - 5 ? terminal : 0,
        0
    };
    if (environment[6])
    {
        memcpy(terminal + 5, term, strlen(term) + 1);
    }
    if (!arguments || !arguments[0])
    {
        arguments = shell;
    }
    const char* name = arguments[0];
    int error = ENOENT;
    if (strchr(name, '/'))
    {
        execve(name, arguments, environment);
        error = errno;
    }
    else
    {
        for (unsigned i = 0; i < sizeof(directories) / sizeof(directories[0]) && error == ENOENT; ++i)
        {
            const size_t prefix = strlen(directories[i]), length = strlen(name);
            if (prefix + length >= sizeof(path))
            {
                error = ENAMETOOLONG;
                break;
            }
            memcpy(path, directories[i], prefix);
            memcpy(path + prefix, name, length + 1);
            execve(path, arguments, environment);
            error = errno;
        }
    }
    complain(name, error);
    return error == ENOENT ? 127 : 126;
}
