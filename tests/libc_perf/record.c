/* glibc-only recorder for short, single-process workloads. The parent
 * supplies an open descriptor. Avoid allocation and stdio in the hooks. */
#include <errno.h>
#include <unistd.h>

#include <stdint.h>
#include <stdlib.h>

extern void* __libc_malloc(size_t);
extern void* __libc_calloc(size_t, size_t);
extern void* __libc_realloc(void*, size_t);
extern void __libc_free(void*);

static void record(uintptr_t op, uintptr_t old, void* p, size_t bytes)
{
    int saved = errno;
    uintptr_t event[] = {op, old, (uintptr_t)p, bytes};
    if (write(9, event, sizeof(event)) != sizeof(event))
    {
        _exit(120);
    }
    errno = saved;
}

void* malloc(size_t n)
{
    void* p = __libc_malloc(n);
    record(1, 0, p, n);
    return p;
}

void* calloc(size_t n, size_t size)
{
    void* p = __libc_calloc(n, size);
    record(2, 0, p, n * size);
    return p;
}

void* realloc(void* old, size_t n)
{
    uintptr_t address = (uintptr_t)old;
    void* p = __libc_realloc(old, n);
    record(3, address, p, n);
    return p;
}

void free(void* p)
{
    if (p)
    {
        record(0, (uintptr_t)p, NULL, 0);
    }
    __libc_free(p);
}
