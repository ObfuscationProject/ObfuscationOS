/* One real admind worker. Pipes stand in for a connection, the SDK peer
 * record comes from the test, and the store uses account_store_host.c. */
#include <stdlib.h>
#define st_connect_to test_connect_to
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static int log_open(int parent, const char* name, int flags)
{
    return openat(parent, name[0] == '/' ? name + 1 : name, flags);
}

static int log_stat(int fd, struct stat* st)
{
    int result = fstat(fd, st);
    if (!result && st->st_uid == getuid() && st->st_gid == getgid())
    {
        st->st_uid = st->st_gid = 0;
    }
    return result;
}

#define openat log_open
#define fstat log_stat
#define main service_main
#include "../../apps/admind/main.c"
#undef main
#undef openat
#undef fstat

#include <assert.h>

void account_test_root(const char*);
void account_test_options(unsigned, unsigned, int, int, int, int);
static uint32_t caller;
static int locked, locks, checks, delays;
static const char* scenario;
static int target = -1;

int test_connect_to(const char* path)
{
    assert(!strcmp(path, "/run/netd.sock"));
    target = dup(STDIN_FILENO);
    assert(target >= 0);
    return target;
}

int ok_accept4(int fd, struct ok_sockaddr_un* address, ok_socklen_t* size, int flags)
{
    return STDIN_FILENO;
}

int ok_getsockopt(int fd, int level, int option, void* value, ok_socklen_t* size)
{
    assert(level == OK_SOL_SOCKET && option == OK_SO_PEERCRED && *size == sizeof(struct ok_ucred));
    *(struct ok_ucred*)value = (struct ok_ucred){.pid = 7, .uid = caller};
    return !strcmp(scenario, "no-peer") ? -1 : 0;
}

ssize_t ok_recvmsg(int fd, struct ok_msghdr* message, int flags)
{
    struct ok_iovec* v = (void*)message->vectors;
    if (fd == target)
    {
        const char* line = !strcmp(scenario, "lost") ? "" : !strcmp(scenario, "reject") ? "OKN1 ERROR\n" : "OKN1 OK\n";
        assert(v->length >= strlen(line));
        memcpy((void*)v->base, line, strlen(line));
        return (ssize_t)strlen(line);
    }
    if (v->length == 1 && strcmp(scenario, "closed"))
    {
        errno = EAGAIN;
        return -1;
    }
    return read(fd, (void*)v->base, v->length);
}

ssize_t ok_sendmsg(int fd, const struct ok_msghdr* message, int flags)
{
    struct ok_iovec* v = (void*)message->vectors;
    assert(!locked);
    if (fd == target)
    {
        assert(v->length == 10 && !memcmp((void*)v->base, "OKN1 DHCP\n", 10));
        return (ssize_t)v->length;
    }
    if (!strcmp(scenario, "deny"))
    {
        assert(checks == 1 && delays == 2);
    }
    return write(STDOUT_FILENO, (const void*)v->base, v->length);
}

pid_t __wrap_fork(void)
{
    return 0;
}

long ok_syscall6(long n, long a, long b, long c, long d, long e, long f)
{
    abort();
}

long ok_syscall1(long n, long a)
{
    abort();
}

long ok_syscall_ret(long n)
{
    abort();
}

int nc_exchange(const char* request, size_t size, struct nc_buffer* reply)
{
    assert(caller ? checks == 1 && locks == 2 : !checks);
    if (!strcmp(scenario, "protected") || !strcmp(scenario, "closed"))
    {
        return 0;
    }
    if (!strcmp(scenario, "start"))
    {
        static const char start[] = NC_PREFIX "START admind\n";
        assert(size == sizeof(start) - 1 && !memcmp(request, start, size));
        return 0;
    }
    if (!strcmp(scenario, "lost") || !strcmp(scenario, "reject"))
    {
        return !strcmp(scenario, "lost") ? -1 : 1;
    }
    assert(!strcmp(scenario, "service"));
    static const char expected[] = NC_PREFIX "STOP timed\n";
    assert(size == sizeof(expected) - 1 && !memcmp(request, expected, size));
    return 0;
}

int ok_socket(int domain, int type, int protocol)
{
    abort();
}

int ok_connect(int fd, const struct ok_sockaddr_un* address, ok_socklen_t length)
{
    abort();
}

int ad_execute(char* const* argv, const char* term)
{
    abort();
}

int ok_account_lock(struct ok_account_lock* lock, uint32_t ms)
{
    assert(!locked);
    if (++locks == 2 && !strcmp(scenario, "race"))
    {
        assert(rename("winner", "etc/users.db") == 0);
    }
    locked = 1;
    lock->directory = 11;
    return 0;
}

void ok_account_unlock(struct ok_account_lock* lock)
{
    locked = 0;
    lock->directory = -1;
}

int __real_ok_password_verify(const void*, size_t, const unsigned char*, const unsigned char*);

int __wrap_ok_password_verify(
    const void* password,
    size_t length,
    const unsigned char* salt,
    const unsigned char* expected
)
{
    assert(!locked);
    ++checks;
    return __real_ok_password_verify(password, length, salt, expected);
}

int __wrap_clock_nanosleep(clockid_t clock, int flags, const struct timespec* until, struct timespec* rest)
{
    struct timespec now;
    assert(!locked && clock == CLOCK_MONOTONIC && flags == TIMER_ABSTIME);
    assert(!clock_gettime(clock, &now));
    assert((until->tv_sec - now.tv_sec) * 1000000000LL + until->tv_nsec - now.tv_nsec > 900000000);
    return ++delays == 1 ? EINTR : 0;
}

ssize_t __wrap_getrandom(void* bytes, size_t size, unsigned flags)
{
    assert(!locked);
    if (!strcmp(scenario, "no-entropy"))
    {
        return 0;
    }
    *(unsigned char*)bytes = (unsigned char)(size + 30);
    return 1;
}

int main(int argc, char** argv)
{
    assert(argc == 3);
    account_test_root(".");
    caller = (uint32_t)strtoul(argv[1], NULL, 10);
    scenario = argv[2];
    account_test_options(0, 0, 0, 0, !strcmp(scenario, "interrupted"), 0);
    accept_client(-1, -1);
    return 0;
}
