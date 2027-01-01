/* Stream qemu-x86_64 -d op,exec,nochain output. The first execution
 * following translation associates the instruction starts with the
 * host block address. A retranslation can reuse that address. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    slots = 1 << 20
};

static struct block
{
    uintptr_t address;
    unsigned instructions;
} blocks[slots];

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        return 2;
    }
    uintptr_t begin = strtoull(argv[1], NULL, 16), end = strtoull(argv[2], NULL, 16);
    char line[4096];
    unsigned starts = 0, regions = 0;
    uint64_t total = 0;
    int active = 0;
    while (fgets(line, sizeof(line), stdin))
    {
        if (!strncmp(line, " ---- ", 6))
        {
            ++starts;
        }
        if (strncmp(line, "Trace 0: ", 9))
        {
            continue;
        }
        uintptr_t address = strtoull(line + 9, NULL, 16);
        const char* slash = strchr(line, '/');
        if (!address || !slash)
        {
            return 1;
        }
        unsigned slot = (address >> 5) % slots;
        unsigned first = slot;
        while (blocks[slot].address && blocks[slot].address != address)
        {
            slot = (slot + 1) % slots;
            if (slot == first)
            {
                fputs("Too many translated blocks\n", stderr);
                return 1;
            }
        }
        if (starts)
        {
            blocks[slot] = (struct block){address, starts};
            starts = 0;
        }
        if (!blocks[slot].address)
        {
            fprintf(stderr, "Missing translation for %s", line);
            return 1;
        }
        uintptr_t pc = strtoull(slash + 1, NULL, 16);
        if (pc == begin)
        {
            if (active)
            {
                return 1;
            }
            active = 1;
            total = 0;
        }
        if (pc == end && active)
        {
            printf("%" PRIu64 "\n", total);
            active = 0;
            ++regions;
        }
        if (active)
        {
            total += blocks[slot].instructions;
        }
    }
    return ferror(stdin) || active || !regions;
}
