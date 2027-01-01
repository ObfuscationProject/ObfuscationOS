#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <iconv.h>
#include <langinfo.h>
#include <locale.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <wchar.h>

#define CHECK(expr)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(expr))                                                                                                   \
        {                                                                                                              \
            fprintf(stderr, "GLIBC_FAIL %s errno=%d\n", #expr, errno);                                                 \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)

static int load(void)
{
    void* lib = dlopen("plugin.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib)
    {
        fprintf(stderr, "GLIBC_FAIL dlopen: %s\n", dlerror());
        return 1;
    }
    int (*inc)(void) = dlsym(lib, "increment");
    CHECK(inc && inc() == 42 && inc() == 43);
    CHECK(dlclose(lib) == 0);
    return 0;
}

static _Thread_local volatile int local = 7;
static atomic_int start;
static atomic_int ready;
static atomic_int failures;

static void* worker(void* argument)
{
    while (!atomic_load(&start))
    {
        sched_yield();
    }
    int fresh = local == 7;
    local = *(int*)argument;
    errno = local;
    sched_yield();
    int valid = fresh && local == *(int*)argument && errno == local;
    if (!valid)
    {
        atomic_fetch_add(&failures, 1);
    }
    atomic_fetch_add(&ready, 1);
    return valid ? argument : NULL;
}

static int tls(void)
{
    pthread_t ids[2];
    static int values[] = {17, 23};
    local = 12;
    for (int i = 0; i < 2; ++i)
    {
        int error = pthread_create(&ids[i], NULL, worker, &values[i]);
        if (error)
        {
            fprintf(stderr, "GLIBC_FAIL pthread_create=%d\n", error);
            return 1;
        }
    }
    // Successful pthread_create can change errno while probing stack guards.
    errno = 47;
    atomic_store(&start, 1);
    // Isolate TLS from the separate blocking pthread_join check.
    while (atomic_load(&ready) != 2)
    {
        sched_yield();
    }
    CHECK(!atomic_load(&failures) && local == 12 && errno == 47);
    return 0;
}

static void* delayed(void* arg)
{
    struct timespec delay = {.tv_nsec = 100000000};
    if (nanosleep(&delay, NULL))
    {
        return NULL;
    }
    return worker(arg);
}

static int threads(void)
{
    int value = 23;
    pthread_t thread;
    void* result;
    atomic_store(&start, 1);
    CHECK(!pthread_create(&thread, NULL, delayed, &value));
    CHECK(!pthread_join(thread, &result) && result == &value && local == 7);
    return 0;
}

static int clocks(void)
{
    struct timespec ts;
    int failed = 0;
    const clockid_t ids[] = {CLOCK_MONOTONIC, CLOCK_REALTIME, CLOCK_PROCESS_CPUTIME_ID, CLOCK_THREAD_CPUTIME_ID};
    void* image = dlopen("linux-vdso.so.1", RTLD_NOW | RTLD_NOLOAD);
#if defined(__aarch64__)
    const char *symbol = "__kernel_clock_gettime", *version = "LINUX_2.6.39";
#elif defined(__riscv)
    const char *symbol = "__vdso_clock_gettime", *version = "LINUX_4.15";
#else
    const char *symbol = "__vdso_clock_gettime", *version = "LINUX_2.6";
#endif
    int (*vdso)(clockid_t, struct timespec*) = image ? dlvsym(image, symbol, version) : NULL;
    for (size_t i = 0; i < sizeof ids / sizeof *ids; ++i)
    {
        int wrapped = clock_gettime(ids[i], &ts) ? -errno : 0;
        int raw = syscall(SYS_clock_gettime, ids[i], &ts) ? -errno : 0;
        printf("clock_gettime id=%d glibc=%d syscall=%d", ids[i], wrapped, raw);
        if (vdso)
        {
            printf(" vdso=%d", vdso(ids[i], &ts));
        }
        puts("");
        failed |= wrapped != 0 || raw != 0;
    }
    if (image)
    {
        dlclose(image);
    }
    return failed;
}

static int terminal(void)
{
    struct termios state;
    unsigned int buffer[11];
    int legacy = ioctl(1, TCGETS, buffer) ? -errno : 0;
    // TCGETS2 encodes the 44-byte kernel record size.
    int extended = ioctl(1, 0x802c542aUL, buffer) ? -errno : 0;
    int attr = tcgetattr(1, &state) ? -errno : 0;
    int tty = isatty(1);
    printf("TCGETS=%d TCGETS2=%d tcgetattr=%d isatty=%d\n", legacy, extended, attr, tty);
    return legacy || extended || attr || !tty;
}

static int locale(void)
{
    CHECK(setlocale(LC_ALL, "C"));
    CHECK(!strcmp(localeconv()->decimal_point, "."));
    CHECK(setlocale(LC_ALL, "C.UTF-8"));
    CHECK(!strcmp(nl_langinfo(CODESET), "UTF-8"));
    wchar_t wc;
    CHECK(mbrtowc(&wc, "\xc3\xa9", 2, NULL) == 2 && wc == 0xe9);
    return 0;
}

static int convert(void)
{
    iconv_t codec = iconv_open("WCHAR_T", "UTF-8");
    CHECK(codec != (iconv_t)-1);
    char text[] = "\xe2\x82\xac";
    wchar_t wide = 0;
    char *in = text, *out = (char*)&wide;
    size_t from = 3, to = sizeof wide;
    CHECK(iconv(codec, &in, &from, &out, &to) == 0 && !from && !to && wide == 0x20ac);
    CHECK(!iconv_close(codec));
    return 0;
}

static unsigned char alternate[65536];
static volatile sig_atomic_t delivered;

static void handle(int number)
{
    uintptr_t here = (uintptr_t)&number;
    if (here >= (uintptr_t)alternate && here < (uintptr_t)(alternate + sizeof alternate))
    {
        delivered = number;
    }
}

static int signals(void)
{
    stack_t stack = {.ss_sp = alternate, .ss_size = sizeof alternate};
    struct sigaction action = {.sa_flags = SA_ONSTACK, .sa_handler = handle};
    sigemptyset(&action.sa_mask);
    CHECK(!sigaltstack(&stack, NULL));
    CHECK(!sigaction(SIGUSR1, &action, NULL));
    CHECK(!raise(SIGUSR1) && delivered == SIGUSR1);
    stack.ss_flags = SS_DISABLE;
    CHECK(!sigaltstack(&stack, NULL));
    return 0;
}

int main(int argc, char** argv)
{
    static const struct
    {
        const char* name;
        int (*test)(void);
    } cases[] = {
        {"dlopen", load},
        {"tls", tls},
        {"threads", threads},
        {"clocks", clocks},
        {"locale", locale},
        {"iconv", convert},
        {"signals", signals},
        {"terminal", terminal}
    };

    for (size_t i = 0; argc == 2 && i < sizeof cases / sizeof *cases; ++i)
    {
        if (!strcmp(argv[1], cases[i].name))
        {
            if (cases[i].test())
            {
                return 1;
            }
            printf("GLIBC_PASS %s\n", cases[i].name);
            return 0;
        }
    }
    return 2;
}
