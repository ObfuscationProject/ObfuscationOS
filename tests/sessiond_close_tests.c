/* Model the child's descriptor table without touching the test runner's fds. */
#include <assert.h>

#define close model_close
#include "../apps/sessiond/process.c"
#undef close

static int removed[OK_SDK_MAX_PROCESS_FDS], ranges, singles, fail_at;

int model_close(int fd)
{
    assert(fd >= 3 && fd < OK_SDK_MAX_PROCESS_FDS);
    ++singles;
    ++removed[fd];
    return 0;
}

long ok_syscall6(long op, long first, long last, long flags, long d, long e, long f)
{
    assert(op == OK_SYS_CLOSE_RANGE && !flags && !d && !e && !f);
    assert(first >= 3 && first <= last && last < OK_SDK_MAX_PROCESS_FDS);
    if (++ranges == fail_at)
    {
        return -ENOSYS;
    }
    for (long i = first; i <= last; ++i)
    {
        ++removed[i];
    }
    return 0;
}

static void check(int keep, int other, int audio, int expected)
{
    for (fail_at = 0; fail_at <= expected; ++fail_at)
    {
        ranges = singles = 0;
        memset(removed, 0, sizeof(removed));
        close_except(keep, other, audio);
        assert(ranges == expected && (singles > 0) == (fail_at > 0));
        for (int i = 0; i < OK_SDK_MAX_PROCESS_FDS; ++i)
        {
            assert(removed[i] == (i >= 3 && i != keep && i != other && i != audio));
        }
    }
}

int main(void)
{
    check(-1, 0, -1, 1);
    check(8, -1, 0, 2);
    check(8, 7, -1, 2);
    check(15, 5, 10, 4);
    check(3, 3, OK_SDK_MAX_PROCESS_FDS - 1, 1);
    return 0;
}
