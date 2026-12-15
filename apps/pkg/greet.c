/* greet: the demonstration payload of the package gate (decision 0005).
 * Each packaged version prints its own version, so a guest can tell which
 * one the live symlinks resolve to. */
#include <stdio.h>
#include <string.h>

#ifndef GREET_VERSION
#error "GREET_VERSION is the packaged version"
#endif

int main(int argc, char **argv)
{
    const char *name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    printf("GREET_OK version=%s command=%s args=%d\n", GREET_VERSION, name, argc - 1);
    return 0;
}
