// Linux syscall controls run independently of either libc.
#include <sys/rseq.h>

#include <asm/unistd.h>

typedef unsigned long word;

static long call(long nr, long a, long b, long c, long d, long e, long f)
{
#if defined(__x86_64__)
    register long r10 asm("r10") = d, r8 asm("r8") = e, r9 asm("r9") = f;
    long result;
    asm volatile("syscall"
                 : "=a"(result)
                 : "a"(nr), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                 : "memory", "rcx", "r11");
    return result;
#elif defined(__i386__)
    register long ebp asm("ebp") = f;
    long result;
    asm volatile("int $0x80" : "=a"(result) : "a"(nr), "b"(a), "c"(b), "d"(c), "S"(d), "D"(e), "r"(ebp) : "memory");
    return result;
#elif defined(__aarch64__)
    register long x0 asm("x0") = a, x1 asm("x1") = b, x2 asm("x2") = c;
    register long x3 asm("x3") = d, x4 asm("x4") = e, x5 asm("x5") = f, x8 asm("x8") = nr;
    asm volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8) : "memory", "cc");
    return x0;
#elif defined(__riscv)
    register long a0 asm("a0") = a, a1 asm("a1") = b, a2 asm("a2") = c;
    register long a3 asm("a3") = d, a4 asm("a4") = e, a5 asm("a5") = f, a7 asm("a7") = nr;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a7) : "memory");
    return a0;
#endif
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

#if defined(__x86_64__)
asm(".global _start\n_start: mov %rsp,%rdi; call survey; ud2");
#elif defined(__i386__)
asm(".global _start\n_start: mov %esp,%eax; sub $12,%esp; push %eax; call survey; ud2");
#elif defined(__aarch64__)
asm(".global _start\n_start: mov x0,sp; bl survey; brk #0");
#elif defined(__riscv)
asm(".global _start\n_start: .option push\n.option norelax\nla gp,__global_pointer$\n.option pop\n"
    "mv a0,sp; call survey; unimp");
#endif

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
    static word head[3], alt[3];
    // These Linux structures retain their 64-bit fields on ILP32.
    static unsigned long long limits[2], st[32];
    static unsigned futex;
    static char buf[256];
    head[0] = (word)head;
    report("rseq", SYS(rseq, rseq, 32, 0, RSEQ_SIG, 0, 0));
    report("set_robust_list", SYS(set_robust_list, head, sizeof head, 0, 0, 0, 0));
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
#ifdef __NR_mmap2
    long mapping = SYS(mmap2, 0, 0x801000, 3, 0x20022, -1, 0);
#else
    long mapping = SYS(mmap, 0, 0x801000, 3, 0x20022, -1, 0);
#endif
    if ((word)mapping < (word)-4095)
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
#ifdef __NR_readlink
    report("readlink_exe", SYS(readlink, "/proc/self/exe", buf, sizeof buf, 0, 0, 0));
#else
    report("readlink_exe", SYS(readlinkat, -100, "/proc/self/exe", buf, sizeof buf, 0, 0));
#endif
    proc("/proc/self/auxv");
    proc("/proc/self/maps");
    proc("/proc/self/status");
    proc("/proc/self/fd");
    proc("/proc/self/task");
    proc("/proc/cpuinfo");
    proc("/sys/devices/system/cpu/online");
    static unsigned long long args[11] = {[4] = 17}; // SIGCHLD, fork semantics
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
