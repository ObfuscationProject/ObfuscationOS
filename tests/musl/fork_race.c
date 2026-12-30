/* fork() racing the other threads of its process (kernel copy-on-write slice).
 * `fork-race [forks]` runs one writer and two mapper threads while the main
 * thread forks:
 *
 * - The writer stores a pass number into one word on each of CELLS pages, in
 *   order, and checks first that each word still holds the pass before. A
 *   child that wrote into the parent's page, or a store lost while fork
 *   copied the page, breaks that check.
 * - Each child must find one moment of that sequence: no word is newer than
 *   the word before it, and the first is at most one pass ahead of the last.
 *   It reads the words again after giving the writer time; a processor that
 *   kept writing through a stale translation would change them. Then it
 *   overwrites them and checks that a new mapping is zero.
 * - The mappers map pages, require zero, fill, check and unmap them, so
 *   faults and changes of the address space race the copy.
 * - Every child counts in one shared page; the parent checks the sum. Every
 *   eighth child executes this program again.
 *
 * Prints exactly one line:
 *
 *   FORK_RACE_PASS arch=<arch> forks=N passes=<n> maps=<n> moved=<n>
 *   FORK_RACE_FAIL arch=<arch> reason=<token> expected=<n> actual=<n>
 *
 * `moved` counts forks during which the writer stored something.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__i386__)
#define PROBE_ARCH "i386"
#elif defined(__x86_64__)
#define PROBE_ARCH "x86_64"
#elif defined(__arm__)
#define PROBE_ARCH "arm32"
#elif defined(__aarch64__)
#define PROBE_ARCH "aarch64"
#elif defined(__riscv) && __riscv_xlen == 32
#define PROBE_ARCH "rv32"
#elif defined(__riscv) && __riscv_xlen == 64
#define PROBE_ARCH "rv64"
#elif defined(__mips64)
#define PROBE_ARCH "mips64"
#elif defined(__mips__)
#define PROBE_ARCH "mips"
#elif defined(__loongarch64)
#define PROBE_ARCH "loongarch64"
#elif defined(__powerpc__)
#define PROBE_ARCH "ppc"
#else
#error "unknown probe architecture"
#endif

/* No profile has larger pages, so every cell is alone on its page. */
#define STRIDE 16384U
#define CELLS 12U
#define MAPPED 8U
#define MAPPERS 2U
#define BATCH 4U
#define EXEC_EVERY 8U
#define CHILD_MARK 0xdead0000U

static struct
{
    uint32_t value;
    char pad[STRIDE - sizeof(uint32_t)];
} cells[CELLS] __attribute__((aligned(16384)));

static uint32_t stores, passes, maps[MAPPERS];
static unsigned stop, failed;

static void fail(const char* reason, unsigned long expected, unsigned long actual)
{
    if (!__atomic_exchange_n(&failed, 1, __ATOMIC_SEQ_CST))
    {
        printf("FORK_RACE_FAIL arch=" PROBE_ARCH " reason=%s expected=%lu actual=%lu\n", reason, expected, actual);
        fflush(stdout);
    }
    _exit(1);
}

static void* writer(void* unused)
{
    (void)unused;
    for (uint32_t pass = 1; !__atomic_load_n(&stop, __ATOMIC_ACQUIRE); ++pass)
    {
        for (unsigned index = 0; index < CELLS; ++index)
        {
            uint32_t seen = __atomic_load_n(&cells[index].value, __ATOMIC_SEQ_CST);
            if (seen != pass - 1)
            {
                fail("parent-word", pass - 1, seen);
            }
            __atomic_store_n(&cells[index].value, pass, __ATOMIC_SEQ_CST);
            __atomic_fetch_add(&stores, 1, __ATOMIC_RELAXED);
        }
        __atomic_store_n(&passes, pass, __ATOMIC_RELAXED);
    }
    return NULL;
}

static void* mapper(void* argument)
{
    unsigned self = (unsigned)(uintptr_t)argument;
    for (uint32_t turn = 1; !__atomic_load_n(&stop, __ATOMIC_ACQUIRE); ++turn)
    {
        char* base = mmap(NULL, MAPPED * STRIDE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (base == MAP_FAILED)
        {
            fail("map", 0, (unsigned long)errno);
        }
        for (unsigned index = 0; index < MAPPED; ++index)
        {
            volatile uint32_t* word = (volatile uint32_t*)(base + index * STRIDE);
            if (*word != 0)
            {
                fail("new-page", 0, *word);
            }
            *word = (turn << 4) + index;
        }
        for (unsigned index = 0; index < MAPPED; ++index)
        {
            volatile uint32_t* word = (volatile uint32_t*)(base + index * STRIDE);
            if (*word != (turn << 4) + index)
            {
                fail("mapped-word", (turn << 4) + index, *word);
            }
        }
        if (munmap(base, MAPPED * STRIDE) != 0)
        {
            fail("unmap", 0, (unsigned long)errno);
        }
        __atomic_fetch_add(&maps[self], 1, __ATOMIC_RELAXED);
    }
    return NULL;
}

/* Only direct calls here: the child is a copy of a process with threads. */
static int child(uint32_t* shared, unsigned number, char* program)
{
    uint32_t first[CELLS];
    for (unsigned index = 0; index < CELLS; ++index)
    {
        first[index] = __atomic_load_n(&cells[index].value, __ATOMIC_SEQ_CST);
        if (index != 0 && first[index] > first[index - 1])
        {
            return 10;
        }
    }
    if (first[0] - first[CELLS - 1] > 1)
    {
        return 11;
    }
    for (unsigned turn = 0; turn < 4; ++turn)
    {
        sched_yield();
    }
    for (unsigned index = 0; index < CELLS; ++index)
    {
        if (__atomic_load_n(&cells[index].value, __ATOMIC_SEQ_CST) != first[index])
        {
            return 12;
        }
        __atomic_store_n(&cells[index].value, CHILD_MARK + number, __ATOMIC_SEQ_CST);
    }
    volatile uint32_t* page = mmap(NULL, STRIDE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED)
    {
        return 13;
    }
    if (*page != 0)
    {
        return 14;
    }
    *page = number;
    for (unsigned index = 0; index < CELLS; ++index)
    {
        if (__atomic_load_n(&cells[index].value, __ATOMIC_SEQ_CST) != CHILD_MARK + number)
        {
            return 15;
        }
    }
    __atomic_fetch_add(shared, 1, __ATOMIC_SEQ_CST);
    if (number % EXEC_EVERY == 0)
    {
        char* arguments[] = {program, (char*)"--executed", NULL};
        char* environment[] = {NULL};
        execve(program, arguments, environment);
        return 16;
    }
    return 0;
}

static void reap(void)
{
    int status;
    while (waitpid(-1, &status, 0) < 0)
    {
        if (errno != EINTR)
        {
            fail("wait", 0, (unsigned long)errno);
        }
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
    {
        fail(
            WIFEXITED(status) ? "child-check" : "child-signal",
            0,
            (unsigned long)(WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status))
        );
    }
}

int main(int count, char** arguments)
{
    if (count == 2 && strcmp(arguments[1], "--executed") == 0)
    {
        return cells[0].value == 0 && cells[CELLS - 1].value == 0 ? 0 : 17;
    }
    unsigned forks = count > 1 ? (unsigned)strtoul(arguments[1], NULL, 10) : 200;
    uint32_t* shared = mmap(NULL, STRIDE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (forks == 0 || shared == MAP_FAILED)
    {
        fail("setup", 1, forks);
    }
    pthread_t threads[1 + MAPPERS];
    int error = pthread_create(&threads[0], NULL, writer, NULL);
    for (unsigned index = 0; error == 0 && index < MAPPERS; ++index)
    {
        error = pthread_create(&threads[1 + index], NULL, mapper, (void*)(uintptr_t)index);
    }
    if (error != 0)
    {
        fail("thread", 0, (unsigned long)error);
    }
    while (__atomic_load_n(&passes, __ATOMIC_RELAXED) == 0)
    {
        sched_yield();
    }
    unsigned moved = 0, running = 0;
    for (unsigned number = 1; number <= forks; ++number)
    {
        uint32_t before = __atomic_load_n(&stores, __ATOMIC_RELAXED);
        pid_t pid = fork();
        if (pid == 0)
        {
            _exit(child(shared, number, arguments[0]));
        }
        if (pid < 0)
        {
            fail("fork", 0, (unsigned long)errno);
        }
        moved += __atomic_load_n(&stores, __ATOMIC_RELAXED) != before;
        if (++running == BATCH)
        {
            reap();
            --running;
        }
    }
    for (; running != 0; --running)
    {
        reap();
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    for (unsigned index = 0; index < 1 + MAPPERS; ++index)
    {
        pthread_join(threads[index], NULL);
    }
    if (__atomic_load_n(shared, __ATOMIC_SEQ_CST) != forks)
    {
        fail("shared-sum", forks, *shared);
    }
    printf(
        "FORK_RACE_PASS arch=" PROBE_ARCH " forks=%u passes=%u maps=%u moved=%u\n",
        forks,
        passes,
        maps[0] + maps[1],
        moved
    );
    return 0;
}
