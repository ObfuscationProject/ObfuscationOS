/* What a UNIX stream socket does when it has to wait: connect() while the
 * listener's queue is full and accept() while it is empty block, as on Linux,
 * and end when the other side acts, a signal arrives or the listener closes.
 *
 * Prints `UNIX_WAIT_PASS checks=<n>` or `UNIX_WAIT_FAIL check=<name>
 * line=<n> errno=<n>`. Every blocked call runs in a child, and each check has
 * a deadline, so a wait that never ends is a failure and not a hang. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum
{
    QUEUE_CAP = 16,
    SETTLE_MS = 300,
    DEADLINE_MS = 20000
};

/* One line of text and numbers without printf: its floating point formatting
   needs run-time support that a plain probe does not link on mips64 and ppc. */
static struct line
{
    char text[256];
    size_t size;
} line;

static void put(const char* text)
{
    while (*text && line.size < sizeof(line.text))
    {
        line.text[line.size++] = *text++;
    }
}

static void put_number(const char* text, long long value)
{
    char digits[24];
    size_t count = 0;
    unsigned long long rest = value < 0 ? -(unsigned long long)value : (unsigned long long)value;
    put(text);
    if (value < 0)
    {
        put("-");
    }
    do
    {
        digits[count++] = (char)('0' + rest % 10);
    } while ((rest /= 10) != 0);
    while (count && line.size < sizeof(line.text))
    {
        line.text[line.size++] = digits[--count];
    }
}

static void send_line(int fd)
{
    if (write(fd, line.text, line.size) < 0)
    {
        _Exit(3);
    }
    line.size = 0;
}

static const char* check;
static unsigned checks;
#define REQUIRE(condition)                                                                                             \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(condition))                                                                                              \
            fail(__LINE__);                                                                                            \
    } while (0)

static _Noreturn void fail(int at)
{
    const int reason = errno;
    put("UNIX_WAIT_FAIL check=");
    put(check);
    put_number(" line=", at);
    put_number(" errno=", reason);
    put("\n");
    send_line(1);
    _Exit(1);
}

static struct sockaddr_un address(void)
{
    struct sockaddr_un name = {.sun_family = AF_UNIX};
    strcpy(name.sun_path, "/run/unix-wait");
    return name;
}

static int stream(int flags)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | flags, 0);
    REQUIRE(fd >= 0);
    return fd;
}

static int try_connect(int fd)
{
    struct sockaddr_un name = address();
    return connect(fd, (struct sockaddr*)&name, sizeof name);
}

static int listening(int backlog, int flags)
{
    struct sockaddr_un name = address();
    int fd = stream(flags);
    unlink(name.sun_path);
    REQUIRE(!bind(fd, (struct sockaddr*)&name, sizeof name) && !listen(fd, backlog));
    return fd;
}

/* Connects without blocking until the queue is full; returns how many did. */
static int fill(int* held, int limit)
{
    int count = 0;
    for (;;)
    {
        int fd = stream(SOCK_NONBLOCK);
        if (try_connect(fd))
        {
            REQUIRE(errno == EAGAIN);
            close(fd);
            return count;
        }
        REQUIRE(count < limit);
        held[count++] = fd;
    }
}

static void drop(int* held, int count)
{
    while (count)
    {
        close(held[--count]);
    }
}

static void settle(void)
{
    struct timespec pause = {.tv_nsec = SETTLE_MS * 1000000L};
    nanosleep(&pause, NULL);
}

/* The status of a child that ends before the deadline. */
static int ended(pid_t child)
{
    int status;
    for (int waited = 0; waited < DEADLINE_MS; waited += 20)
    {
        pid_t got = waitpid(child, &status, WNOHANG);
        REQUIRE(got >= 0);
        if (got == child)
        {
            return status;
        }
        poll(NULL, 0, 20);
    }
    kill(child, SIGKILL);
    errno = ETIMEDOUT;
    fail(__LINE__);
}

static void still_waiting(pid_t child)
{
    int status;
    settle();
    REQUIRE(waitpid(child, &status, WNOHANG) == 0);
}

static volatile sig_atomic_t caught;

static void on_signal(int number)
{
    (void)number;
    ++caught;
}

static void handle(int flags)
{
    struct sigaction action = {.sa_handler = on_signal, .sa_flags = flags};
    REQUIRE(!sigaction(SIGUSR1, &action, NULL));
}

/* What the child's blocked call did, as its exit status. */
enum
{
    DONE = 40,
    INTERRUPTED,
    REFUSED,
    OTHER
};

static _Noreturn void verdict(int result)
{
    if (result >= 0 && caught)
    {
        _Exit(DONE + 10); /* Restarted after the handler. */
    }
    _Exit(result >= 0 ? DONE : errno == EINTR ? INTERRUPTED : errno == ECONNREFUSED ? REFUSED : OTHER);
}

static pid_t connecting(int listener, int flags)
{
    pid_t child = fork();
    REQUIRE(child >= 0);
    if (child)
    {
        return child;
    }
    close(listener);
    handle(flags);
    verdict(try_connect(stream(0)));
}

static pid_t accepting(int listener, int flags)
{
    pid_t child = fork();
    REQUIRE(child >= 0);
    if (child)
    {
        return child;
    }
    handle(flags);
    verdict(accept4(listener, NULL, NULL, SOCK_CLOEXEC));
}

/* Whether it exited with this code; a failed check reports the wait status. */
static int exited(int status, int code)
{
    errno = status;
    return WIFEXITED(status) && WEXITSTATUS(status) == code;
}

static void begin(const char* name)
{
    check = name;
    ++checks;
}

static void storm(void)
{
    enum
    {
        CLIENTS = 8,
        SERVERS = 3,
        EACH = 40
    };

    int listener = listening(2, 0);
    pid_t client[CLIENTS], server[SERVERS];
    for (int i = 0; i < SERVERS; ++i)
    {
        REQUIRE((server[i] = fork()) >= 0);
        if (!server[i])
        {
            for (;;)
            { /* Blocking accept, one byte in, one byte back. */
                char byte;
                int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
                if (fd < 0 || read(fd, &byte, 1) != 1 || ++byte == 0 || write(fd, &byte, 1) != 1)
                {
                    _Exit(1);
                }
                close(fd);
            }
        }
    }
    for (int i = 0; i < CLIENTS; ++i)
    {
        REQUIRE((client[i] = fork()) >= 0);
        if (!client[i])
        {
            close(listener);
            for (int n = 0; n < EACH; ++n)
            {
                char byte = (char)(i + n);
                int fd = stream(0);
                if (try_connect(fd) || write(fd, &byte, 1) != 1 || read(fd, &byte, 1) != 1 || byte != (char)(i + n + 1))
                {
                    _Exit(errno ? errno : 99);
                }
                close(fd);
            }
            _Exit(0);
        }
    }
    for (int i = 0; i < CLIENTS; ++i)
    {
        int status = ended(client[i]);
        if (WIFEXITED(status))
        {
            errno = WEXITSTATUS(status);
        }
        REQUIRE(exited(status, 0));
    }
    for (int i = 0; i < SERVERS; ++i)
    {
        still_waiting(server[i]);
        REQUIRE(!kill(server[i], SIGKILL));
        int status = ended(server[i]);
        REQUIRE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    }
    close(listener);
}

int main(void)
{
    int held[QUEUE_CAP + 1], listener, status, count;
    pid_t child;

    begin("backlog-honoured");
    for (int asked = 1; asked <= 64; asked *= 4)
    {
        listener = listening(asked, 0);
        count = fill(held, QUEUE_CAP);
        REQUIRE(count == (asked < QUEUE_CAP ? asked : QUEUE_CAP));
        close(listener), drop(held, count);
    }

    begin("connect-waits-for-room");
    listener = listening(1, 0);
    count = fill(held, 1);
    child = connecting(listener, 0);
    still_waiting(child);
    int first = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
    REQUIRE(first >= 0);
    REQUIRE(exited(ended(child), DONE));
    int second = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
    REQUIRE(second >= 0);
    close(first), close(second), drop(held, count);

    begin("accept-waits-for-connect");
    child = accepting(listener, 0);
    still_waiting(child);
    held[0] = stream(0);
    REQUIRE(!try_connect(held[0]));
    REQUIRE(exited(ended(child), DONE));
    drop(held, 1);

    begin("accept-nonblocking");
    REQUIRE(!fcntl(listener, F_SETFL, O_NONBLOCK));
    REQUIRE(accept4(listener, NULL, NULL, SOCK_CLOEXEC) < 0 && errno == EAGAIN);
    REQUIRE(!fcntl(listener, F_SETFL, 0));

    begin("accept-interrupted");
    child = accepting(listener, 0);
    still_waiting(child);
    REQUIRE(!kill(child, SIGUSR1));
    REQUIRE(exited(ended(child), INTERRUPTED));

    begin("accept-restarted");
    child = accepting(listener, SA_RESTART);
    still_waiting(child);
    REQUIRE(!kill(child, SIGUSR1));
    still_waiting(child);
    held[0] = stream(0);
    REQUIRE(!try_connect(held[0]));
    REQUIRE(exited(ended(child), DONE + 10));
    drop(held, 1);

    begin("accept-terminated");
    child = accepting(listener, 0);
    still_waiting(child);
    REQUIRE(!kill(child, SIGTERM));
    status = ended(child);
    REQUIRE(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM);

    begin("connect-interrupted");
    count = fill(held, 1);
    child = connecting(listener, 0);
    still_waiting(child);
    REQUIRE(!kill(child, SIGUSR1));
    REQUIRE(exited(ended(child), INTERRUPTED));

    begin("connect-restarted");
    child = connecting(listener, SA_RESTART);
    still_waiting(child);
    REQUIRE(!kill(child, SIGUSR1));
    still_waiting(child);
    first = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
    REQUIRE(first >= 0);
    REQUIRE(exited(ended(child), DONE + 10));
    close(first), drop(held, count);
    second = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
    REQUIRE(second >= 0);
    close(second);

    begin("connect-refused-when-listener-closes");
    count = fill(held, 1);
    child = connecting(listener, 0);
    still_waiting(child);
    close(listener);
    REQUIRE(exited(ended(child), REFUSED));
    drop(held, count);

    begin("storm");
    storm();

    unlink("/run/unix-wait");
    put_number("UNIX_WAIT_PASS checks=", checks);
    put("\n");
    send_line(1);
    return 0;
}
