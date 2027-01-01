/* Count the same loop and call sites in both static binaries. */
#include <pthread.h>

#include <assert.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

__attribute__((noipa)) void bench_begin(void)
{
    __asm__ volatile("" ::: "memory");
}

__attribute__((noipa)) void bench_end(void)
{
    __asm__ volatile("" ::: "memory");
}

static int compare(const void* a, const void* b)
{
    return *(const int*)a - *(const int*)b;
}

static void* worker(void* arg)
{
    return arg;
}

static void replay(const char* path)
{
    struct event
    {
        unsigned op, slot, bytes;
    };
    static struct event events[65536];
    static void* live[65536];
    FILE* f = fopen(path, "rb");
    assert(f);
    size_t n = fread(events, sizeof(*events), 65536, f);
    assert(n && feof(f) && !ferror(f));
    fclose(f);
    bench_begin();
    for (size_t i = 0; i < n; ++i)
    {
        struct event e = events[i];
        assert(e.slot < 65536);
        void** p = &live[e.slot];
        switch (e.op)
        {
            case 0:
                free(*p);
                *p = NULL;
                continue;
            case 1:
                *p = malloc(e.bytes);
                break;
            case 2:
                *p = calloc(1, e.bytes);
                break;
            case 3:
                *p = realloc(*p, e.bytes);
                break;
            default:
                abort();
        }
        assert(*p);
    }
    bench_end();
}

#define RUN(name, body)                                                                                                \
    if (!strcmp(argv[1], #name))                                                                                       \
    {                                                                                                                  \
        bench_begin();                                                                                                 \
        for (int i = 0; i < rounds; i++)                                                                               \
        {                                                                                                              \
            __asm__ volatile("" ::: "memory");                                                                         \
            body;                                                                                                      \
        }                                                                                                              \
        bench_end();                                                                                                   \
        return 0;                                                                                                      \
    }

int main(int argc, char** argv)
{
    assert(argc == 4);
    if (!strcmp(argv[1], "replay"))
    {
        replay(argv[2]);
        return 0;
    }
    size_t n = strtoul(argv[2], NULL, 10);
    int rounds = atoi(argv[3]);
    assert(n <= 4096 && rounds > 0);
    static _Alignas(64) char a[4097], b[4097];
    memset(a, 'a', n);
    memset(b, 'a', n);
    RUN(control, (void)0)
    RUN(memcpy, memcpy(b, a, n))
    RUN(memset, memset(b, 'b', n))
    RUN(strlen, assert(strlen(a) == n))
    RUN(strchr, assert(!strchr(a, 'x')))
    RUN(memcmp, assert(!memcmp(a, b, n)))
    if (n)
    {
        b[0] = 'b';
        RUN(early, assert(memcmp(a, b, n) < 0))
    }
    RUN(pair, void* p = malloc(n); assert(p); free(p))
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    RUN(mutex, assert(!pthread_mutex_lock(&mutex)); assert(!pthread_mutex_unlock(&mutex)))
    RUN(thread, pthread_t t; void* result; assert(!pthread_create(&t, NULL, worker, a));
        assert(!pthread_join(t, &result) && result == a))
    int keys[4096];
    for (size_t j = 0; j < n; j++)
    {
        keys[j] = (int)((j * 251 + 17) % n);
    }
    if (!strcmp(argv[1], "qsort"))
    {
        assert(rounds == 1);
        bench_begin();
        qsort(keys, n, sizeof(*keys), compare);
        bench_end();
        for (size_t j = 0; j < n; j++)
        {
            assert(keys[j] == (int)j);
        }
        return 0;
    }
    assert(setlocale(LC_ALL, "C.UTF-8"));
    wchar_t wc;
    RUN(locale, assert(setlocale(LC_CTYPE, "C.UTF-8")))
    RUN(utf8, assert(mbrtowc(&wc, "界", 3, NULL) == 3 && wc == 0x754c); assert(wcrtomb(b, wc, NULL) == 3))
    RUN(collate, assert(strcoll("abc界", "abc文") > 0))
    RUN(snprintf, assert(snprintf(b, sizeof(b), "%s:%08d", "line", i) == 13))
    RUN(floatfmt, assert(snprintf(b, sizeof(b), "%.3f", 1.25) == 5))
    FILE* f = fopen("/dev/zero", "rb");
    assert(f);
    static char input[4096], output[4096];
    assert(!setvbuf(f, input, _IOFBF, sizeof(input)));
    assert(!setvbuf(stdout, output, _IOFBF, sizeof(output)));
    RUN(fread, assert(fread(b, 1, n, f) == n))
    RUN(fwrite, assert(fwrite(a, 1, n, stdout) == n))
    RUN(printf, assert(printf("%s:%08d\n", "line", i) == 14))
    return 1;
}
