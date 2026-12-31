#define _GNU_SOURCE
#include <errno.h>
#include <sys/auxv.h>
#include <sys/random.h>
#include <time.h>

#include <gnu/libc-version.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static _Thread_local volatile int tls = 41;
static int* volatile relocated = &(int){17};

int main(int argc, char** argv)
{
    unsigned long base = getauxval(AT_BASE);
    printf("glibc=%s base=%#lx vdso=%#lx\n", gnu_get_libc_version(), base, getauxval(AT_SYSINFO_EHDR));
    if (argc != 2 || strcmp(argv[1], "probe") || strcmp(gnu_get_libc_version(), "2.44") || !!base != DYNAMIC
        || !getauxval(AT_PHDR) || !getauxval(AT_PHNUM) || !getauxval(AT_ENTRY) || getauxval(AT_PAGESZ) != 4096
        || !getauxval(AT_RANDOM) || *relocated != 17 || ++tls != 42)
    {
        return 1;
    }
    struct timespec now;
    unsigned char bytes[8];
    if (clock_gettime(CLOCK_MONOTONIC, &now) || getrandom(bytes, sizeof bytes, 0) != sizeof bytes)
    {
        perror("clock_gettime/getrandom");
        return 1;
    }
    char* buffer = malloc(128);
    FILE* input = fopen("/etc/hosts", "r");
    if (!buffer || !input)
    {
        perror("malloc/fopen");
        return 1;
    }
    int found = 0;
    while (fgets(buffer, 128, input))
    {
        if (strstr(buffer, "localhost"))
        {
            found = 1;
        }
    }
    free(buffer);
    if (ferror(input) || fclose(input) || !found)
    {
        fputs("GLIBC_FAIL stdio hosts\n", stderr);
        return 1;
    }
    puts(DYNAMIC ? "GLIBC_PASS dynamic" : "GLIBC_PASS static");
    return 0;
}
