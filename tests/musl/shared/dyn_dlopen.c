/* dlopen of a shared object from the root file system: file-backed
 * PROT_EXEC mappings, relocation, constructor, symbol lookup, dynamic TLS
 * (also from a second thread), dladdr and a missing-object refusal. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

#define PROBE "/usr/lib/shared-musl-tests/libdlprobe.so"

static void fail(const char* what, const char* detail)
{
    printf("OK_SHARED_MUSL_FAIL program=dyn-dlopen check=%s detail=%s\n", what, detail ? detail : "-");
    fflush(stdout);
    _Exit(1);
}

static int (*value)(int);
static int* (*tls_address)(void);

static void* other_thread(void* unused)
{
    (void)unused;
    /* A fresh thread sees the TLS initialization image, not main's value. */
    return (void*)(long)(value(1) == 3 + 8 && *tls_address() == 8);
}

int main(void)
{
    alarm(30);
    void* missing = dlopen("/usr/lib/shared-musl-tests/missing.so", RTLD_NOW);
    if (missing || !dlerror())
    {
        fail("missing", "dlopen of an absent object succeeded");
    }
    void* handle = dlopen(PROBE, RTLD_NOW | RTLD_LOCAL);
    if (!handle)
    {
        fail("open", dlerror());
    }
    value = (int (*)(int))dlsym(handle, "dlprobe_value");
    tls_address = (int* (*)(void))dlsym(handle, "dlprobe_tls_address");
    int* tls = dlsym(handle, "dlprobe_tls");
    if (!value || !tls_address || !tls)
    {
        fail("symbol", dlerror());
    }
    if (value(5) != 15 + 8)
    {
        fail("constructor", "first call");
    }
    if (value(5) != 15 + 9 || *tls != 9 || tls != tls_address())
    {
        fail("tls", "main thread");
    }
    pthread_t thread;
    void* result = 0;
    if (pthread_create(&thread, 0, other_thread, 0) || pthread_join(thread, &result) || !result)
    {
        fail("tls", "second thread");
    }
    if (*tls != 9)
    {
        fail("tls", "main value changed");
    }
    Dl_info info;
    if (!dladdr((void*)value, &info) || !info.dli_fname || !strstr(info.dli_fname, "libdlprobe.so"))
    {
        fail("dladdr", 0);
    }
    if (dlclose(handle))
    {
        fail("close", dlerror());
    }
    printf(
        "OK_SHARED_MUSL_DLOPEN open=pass symbol=pass constructor=pass tls=pass thread_tls=pass "
        "dladdr=pass missing=pass\n"
    );
    return 0;
}
