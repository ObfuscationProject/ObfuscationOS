/* greet: the demonstration payload of the package gate (decision 0005).
 * Each packaged version prints its own version, so a guest can tell which
 * one the live symlinks resolve to. No stdio (see lib/okpkg/src/text.c). */
#include <unistd.h>

#include <string.h>

#ifndef GREET_VERSION
#error "GREET_VERSION is the packaged version"
#endif

static void put(const char* text)
{
    (void)!write(STDOUT_FILENO, text, strlen(text));
}

int main(int argc, char** argv)
{
    const char* name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    char count[2] = {(char)('0' + (argc - 1 > 9 ? 9 : argc - 1)), '\0'};
    put("GREET_OK version=" GREET_VERSION " command=");
    put(name);
    put(" args=");
    put(count);
    put("\n");
    return 0;
}
