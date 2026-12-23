/* A dynamically linked musl program: PT_INTERP startup through musl's ld.so,
 * relocations, main-program TLS, errno, stdio and the loader's object list. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sys/auxv.h>
#include <unistd.h>

#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int initial_value = 37;
static int* volatile relocated = &initial_value;
static __thread int tls_counter = 41;
static __thread char tls_text[16] = "tls-template";

static void fail(const char* what)
{
    printf("OK_SHARED_MUSL_FAIL program=dyn-hello check=%s errno=%d\n", what, errno);
    fflush(stdout);
    _Exit(1);
}

static int count_object(struct dl_phdr_info* info, size_t size, void* data)
{
    (void)size;
    int* objects = data;
    ++objects[0];
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i)
    {
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC)
        {
            ++objects[1];
        }
    }
    return 0;
}

int main(int argc, char** argv)
{
    if (argc < 1 || !argv[0])
    {
        fail("argv");
    }
    const uintptr_t base = getauxval(AT_BASE), entry = getauxval(AT_ENTRY);
    if (!base || base % 4096 || !entry || !getauxval(AT_PHDR) || getauxval(AT_PAGESZ) != 4096)
    {
        fail("auxv");
    }
    if (*relocated != 37)
    {
        fail("relocation");
    }
    if (++tls_counter != 42 || strcmp(tls_text, "tls-template") != 0)
    {
        fail("tls");
    }
    errno = 0;
    if (open("/no-such-file", O_RDONLY) != -1 || errno != ENOENT)
    {
        fail("errno");
    }
    int objects[2] = {0, 0};
    dl_iterate_phdr(count_object, objects);
    if (objects[0] < 2 || objects[1] < 2)
    {
        fail("objects");
    }
    char* heap = malloc(1 << 16);
    if (!heap)
    {
        fail("malloc");
    }
    memset(heap, 0x5a, 1 << 16);
    free(heap);
    printf(
        "OK_SHARED_MUSL_DYNAMIC interpreter=pass auxv=pass relocation=pass tls=pass errno=pass "
        "objects=%d stdio=pass\n",
        objects[0]
    );
    return 0;
}
