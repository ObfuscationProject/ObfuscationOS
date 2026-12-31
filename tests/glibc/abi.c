// x86-64 Linux syscall controls. These also run if neither libc can start.
#include <asm/unistd.h>

typedef unsigned long word;

static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long r10 asm("r10") = d, r8 asm("r8") = e, r9 asm("r9") = f;
    long result;
    asm volatile("syscall"
                 : "=a"(result)
                 : "a"(nr), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                 : "memory", "rcx", "r11");
    return result;
}

#define SYS(name, a, b, c, d, e, f) call(__NR_##name, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f))

static void report(const char* name, long value)
{
    char line[128], digits[24];
    int n = 0, used = 0;
    while (*name)
    {
        line[n++] = *name++;
    }
    line[n++] = '=';
    if (value < 0)
    {
        line[n++] = '-';
    }
    word magnitude = value < 0 ? -(word)value : (word)value;
    do
    {
        digits[used++] = '0' + magnitude % 10;
        magnitude /= 10;
    } while (magnitude);
    while (used)
    {
        line[n++] = digits[--used];
    }
    line[n++] = '\n';
    SYS(write, 1, line, n, 0, 0, 0);
}

static void proc(const char* path)
{
    long fd = SYS(openat, -100, path, 0x80000, 0, 0, 0);
    report(path, fd);
    if (fd >= 0)
    {
        SYS(close, fd, 0, 0, 0, 0, 0);
    }
}

asm(".global _start\n_start: mov %rsp,%rdi; call survey; ud2");

void survey(word* stack)
{
    char** argv = (char**)(stack + 1);
    char** env = argv + *stack + 1;
    if (*stack > 1)
    {
        report("execve", SYS(execve, argv[1], argv + 1, env, 0, 0, 0));
        SYS(exit_group, 127, 0, 0, 0, 0, 0);
    }
    while (*env++)
        ;
    for (word* aux = (word*)env; *aux; aux += 2)
    {
        report("auxv_key", *aux);
    }

    static unsigned rseq[8] __attribute__((aligned(32))) = {0, ~0u};
    static word head[3], limits[2], alt[3], st[32];
    static unsigned futex;
    static char buf[256];
    head[0] = (word)head;
    report("rseq", SYS(rseq, rseq, 32, 0, 0x53053053, 0, 0));
    report("set_robust_list", SYS(set_robust_list, head, 24, 0, 0, 0, 0));
    report("futex_WAIT_PRIVATE", SYS(futex, &futex, 128, 1, 0, 0, 0));
    report("futex_WAKE_PRIVATE", SYS(futex, &futex, 129, 1, 0, 0, 0));
    // Mismatched values must return immediately even with a null timeout.
    report("futex_WAIT_BITSET", SYS(futex, &futex, 9, 2, 0, 0, ~0u));
    report("futex_WAIT_BITSET_PRIVATE", SYS(futex, &futex, 137, 2, 0, 0, ~0u));
    report("futex_WAIT_BITSET_REALTIME", SYS(futex, &futex, 265, 2, 0, 0, ~0u));
    report("futex_WAIT_BITSET_PRIVATE_REALTIME", SYS(futex, &futex, 393, 2, 0, 0, ~0u));
    report("futex_WAKE_BITSET", SYS(futex, &futex, 10, 1, 0, 0, ~0u));
    report("futex_WAKE_BITSET_PRIVATE", SYS(futex, &futex, 138, 1, 0, 0, ~0u));
    static word expired[2];
    report("futex_WAIT_BITSET_expired", SYS(futex, &futex, 265, 0, expired, 0, ~0u));
    long mapping = SYS(mmap, 0, 0x801000, 3, 0x20022, -1, 0);
    if (mapping >= 0)
    {
        report("madvise_GUARD_INSTALL", SYS(madvise, mapping, 4096, 102, 0, 0, 0));
        SYS(munmap, mapping, 0x801000, 0, 0, 0, 0);
    }
    else
    {
        report("mmap_STACK", mapping);
    }
    report("prlimit64_STACK", SYS(prlimit64, 0, 3, 0, limits, 0, 0));
    report("stack_soft", limits[0]);
    report("statx", SYS(statx, -100, "/", 0, 0x7ff, st, 0));
    report("getrandom", SYS(getrandom, buf, 8, 1, 0, 0, 0));
    report("sigaltstack", SYS(sigaltstack, 0, alt, 0, 0, 0, 0));
    report("readlink_exe", SYS(readlink, "/proc/self/exe", buf, sizeof buf, 0, 0, 0));
    proc("/proc/self/auxv");
    proc("/proc/self/maps");
    proc("/proc/self/status");
    proc("/proc/self/fd");
    proc("/proc/self/task");
    proc("/proc/cpuinfo");
    proc("/sys/devices/system/cpu/online");
    static word args[11] = {[4] = 17}; // SIGCHLD, fork semantics
    long child = SYS(clone3, args, sizeof args, 0, 0, 0, 0);
    if (!child)
    {
        SYS(exit_group, 0, 0, 0, 0, 0, 0);
    }
    report("clone3", child);
    if (child > 0)
    {
        report("wait4", SYS(wait4, child, 0, 0, 0, 0, 0));
    }
    report("GLIBC_ABI_DONE", 1);
    SYS(exit_group, 0, 0, 0, 0, 0, 0);
}
