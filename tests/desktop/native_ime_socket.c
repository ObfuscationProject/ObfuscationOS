/* Model MSG_NOSIGNAL where the sandbox allows only read/write on socketpair. */
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>

ssize_t __wrap_send(int fd, const void* data, size_t length, int flags)
{
    assert(flags == MSG_NOSIGNAL);
    signal(SIGPIPE, SIG_IGN);
    return write(fd, data, length);
}
