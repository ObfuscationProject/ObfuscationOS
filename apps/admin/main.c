/*
 * admin [COMMAND [ARGUMENT...]]: run a command, or a shell, as the
 * administrator (docs/ADMIN.md).
 *
 * This program has no rights of its own. It asks for the administrator's
 * password, gives it to admind and lends the command a terminal: a pair of
 * its own, whose master it copies to and from the terminal it runs in.
 */
#undef _POSIX_C_SOURCE
#define _GNU_SOURCE
#include "../admind/command.h"
#include "../admind/protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>

enum
{
    FAILED = 125,
    TRIES = 3,
    NOTICE_MS = 1000
};

static struct termios outer; /* the terminal as it was */
static int wake[2] = {-1, -1};
static volatile sig_atomic_t stopped, resized;

/* A byte in the pipe ends every poll, also one that is about to begin. */
static void on_signal(int number)
{
    const int saved = errno;
    if (number == SIGWINCH)
    {
        resized = 1;
    }
    else
    {
        stopped = number;
    }
    (void)!write(wake[1], "", 1);
    errno = saved;
}

/* Whatever ends this program, the terminal is as it was before it goes. */
static int signals(void)
{
    static const int ends[] = {SIGTERM, SIGHUP, SIGINT, SIGQUIT};
    struct sigaction action = {.sa_handler = on_signal}, before;
    sigemptyset(&action.sa_mask);
    if (pipe2(wake, O_CLOEXEC | O_NONBLOCK) < 0 || sigaction(SIGWINCH, &action, NULL) < 0)
    {
        return -1;
    }
    for (size_t i = 0; i < sizeof(ends) / sizeof(ends[0]); ++i)
    {
        if (sigaction(ends[i], NULL, &before) < 0
            || (before.sa_handler != SIG_IGN && sigaction(ends[i], &action, NULL) < 0))
        {
            return -1;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    return 0;
}

static int terminal_set(const struct termios* settings, int when)
{
    int result;
    while ((result = tcsetattr(STDIN_FILENO, when, settings)) < 0 && errno == EINTR)
    {
    }
    return result;
}

static void terminal_restore(void)
{
    if (terminal_set(&outer, TCSADRAIN) < 0)
    {
        terminal_set(&outer, TCSANOW);
    }
}

/* poll with the signals: 1 something is ready, 0 the time is over or a signal
 * came, -1 with the reason in errno (EINTR: this program has to end). */
static int await(struct pollfd* wait, nfds_t count, int milliseconds)
{
    struct pollfd all[4] = {{.fd = wake[0], .events = POLLIN}};
    memcpy(all + 1, wait, count * sizeof(*wait));
    const int ready = poll(all, count + 1, milliseconds);
    memcpy(wait, all + 1, count * sizeof(*wait));
    if (ready > 0 && all[0].revents)
    {
        char bytes[16];
        while (read(wake[0], bytes, sizeof(bytes)) > 0)
        {
        }
    }
    if (stopped)
    {
        errno = EINTR;
        return -1;
    }
    if (ready < 0 && errno != EINTR)
    {
        return -1;
    }
    return ready > (all[0].revents != 0);
}

static int put(int fd, const void* bytes, size_t size)
{
    const char* at = bytes;
    while (size)
    {
        const ssize_t count = write(fd, at, size);
        if (count < 0 && errno == EINTR && !stopped)
        {
            continue;
        }
        if (count < 0 && errno == EAGAIN)
        {
            struct pollfd wait = {.fd = fd, .events = POLLOUT};
            if (await(&wait, 1, -1) >= 0)
            {
                continue;
            }
        }
        if (count <= 0)
        {
            return -1;
        }
        at += count;
        size -= (size_t)count;
    }
    return 0;
}

static void say(const char* text)
{
    (void)put(STDERR_FILENO, text, strlen(text));
}

static int fail(const char* what)
{
    if (!stopped)
    {
        say("admin: ");
        say(what);
        say("\n");
    }
    return FAILED;
}

/* The length, 0 when the user gave up, -1. The line is read as a line without
 * echo, which is also how the desktop's input method knows that it is hidden.
 * Ctrl+C ends it like Ctrl+D. */
static int ask(unsigned char* secret, size_t capacity)
{
    struct termios quiet = outer;
    unsigned char bytes[AD_SECRET + 2];
    int length = -1;
    quiet.c_lflag = (quiet.c_lflag | ICANON) & ~(tcflag_t)(ECHO | ECHONL | ISIG);
    quiet.c_iflag |= ICRNL;
    quiet.c_cc[VEOF] = 3;
    quiet.c_cc[VEOL] = 4;
    if (terminal_set(&quiet, TCSAFLUSH) == 0)
    {
        struct pollfd wait = {.fd = STDIN_FILENO, .events = POLLIN};
        int ready;
        say("Administrator's password: ");
        while (!(ready = await(&wait, 1, -1)))
        {
        }
        const ssize_t count = ready > 0 ? read(STDIN_FILENO, bytes, sizeof(bytes)) : -1;
        if (count >= 0)
        {
            length = count && bytes[count - 1] == '\n' ? (int)count - 1 : 0;
        }
        say("\n");
    }
    /* Also drops the rest of a line that was too long. */
    if (terminal_set(&outer, TCSAFLUSH) < 0)
    {
        length = -1;
    }
    if (length > 0)
    {
        if ((size_t)length > capacity)
        {
            say("No password is that long.\n");
            length = 0;
        }
        memcpy(secret, bytes, (size_t)length);
    }
    explicit_bzero(bytes, sizeof(bytes));
    return length;
}

static int transmit(int fd, const char* bytes, size_t size)
{
    while (size)
    {
        const ssize_t count = send(fd, bytes, size, MSG_NOSIGNAL);
        if (count < 0 && (errno == EAGAIN || errno == EINTR))
        {
            struct pollfd wait = {.fd = fd, .events = POLLOUT};
            if (await(&wait, 1, -1) < 0)
            {
                return -1;
            }
            continue;
        }
        if (count <= 0)
        {
            return -1;
        }
        bytes += count;
        size -= (size_t)count;
    }
    return 0;
}

static int connected(void)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX, .sun_path = AD_PATH};
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        return -1;
    }
    if (connect(fd, (struct sockaddr*)&address, sizeof(address)) < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0)
    {
        close(fd);
        return -1;
    }
    return fd;
}

/* What admind has sent so far: 1 a message, 0 not yet, -1 no more. */
static int received(int fd, struct ad_message* m)
{
    static char line[AD_LINE];
    static size_t used;
    const ssize_t count = recv(fd, line + used, sizeof(line) - used, 0);
    if (count < 0 && (errno == EAGAIN || errno == EINTR))
    {
        return 0;
    }
    if (count <= 0)
    {
        used = 0;
        return -1;
    }
    used += (size_t)count;
    if (line[used - 1] != '\n')
    {
        return used < sizeof(line) ? 0 : -1;
    }
    const int bad = ad_parse(line, used, m);
    used = 0;
    return bad ? -1 : 1;
}

static int refused(const struct ad_message* m)
{
    return fail(
        !strcmp(m->code, "busy")         ? "too many commands run as the administrator already"
        : !strcmp(m->code, "permission") ? "this account may not become the administrator"
        : !strcmp(m->code, "accounts")   ? "the accounts cannot be read; log in as the administrator once"
                                         : "the administrator service refused the command"
    );
}

/* The connection after the password was accepted, or -1 and *status. */
static int authenticate(int* status)
{
    *status = FAILED;
    for (int attempt = 0; attempt < TRIES; ++attempt)
    {
        struct ad_message m = {.kind = AD_AUTH};
        char line[AD_LINE];
        const int length = ask(m.secret, sizeof(m.secret));
        if (length <= 0)
        {
            *status = length < 0 ? fail("the terminal cannot be used") : 1;
            return -1;
        }
        m.secret_size = (size_t)length;
        const size_t size = ad_encode(&m, line);
        const int fd = connected();
        const int sent = fd >= 0 && transmit(fd, line, size) == 0;
        explicit_bzero(line, sizeof(line));
        explicit_bzero(&m, sizeof(m));
        if (!sent)
        {
            *status = fail("the administrator service does not run");
            return -1;
        }
        int state = 0, told = 0;
        while (!state)
        {
            struct pollfd wait = {.fd = fd, .events = POLLIN};
            const int ready = await(&wait, 1, told ? -1 : NOTICE_MS);
            if (!ready && !told)
            {
                say("Checking the password.\n");
                told = 1;
            }
            state = ready > 0 ? received(fd, &m) : ready;
        }
        if (state > 0 && m.kind == AD_OK)
        {
            return fd;
        }
        close(fd);
        if (state < 0 || m.kind != AD_ERROR)
        {
            *status = fail("the administrator service does not answer");
            return -1;
        }
        if (strcmp(m.code, "denied"))
        {
            *status = refused(&m);
            return -1;
        }
        say("Wrong password.\n");
    }
    *status = 1;
    return -1;
}

static void size_copy(int master)
{
    struct winsize size;
    if (ioctl(STDIN_FILENO, TIOCGWINSZ, &size) == 0)
    {
        ioctl(master, TIOCSWINSZ, &size);
    }
}

/* A pair for the command. The slave stays open here, so its settings last
 * until the command has it. Returns its number. */
static int terminal_make(int* master, int alone)
{
    struct termios inner = outer;
    unsigned number;
    char path[32];
    *master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (*master < 0 || fcntl(*master, F_SETFL, O_NONBLOCK) < 0 || grantpt(*master) < 0 || unlockpt(*master) < 0
        || ioctl(*master, TIOCGPTN, &number) < 0)
    {
        return -1;
    }
    snprintf(path, sizeof(path), "/dev/pts/%u", number);
    const int slave = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (!isatty(STDOUT_FILENO))
    {
        inner.c_oflag &= ~(tcflag_t)ONLCR; /* for a file or a pipe */
    }
    if (alone)
    {
        inner.c_cc[VSUSP] = 0; /* no shell is there to continue it */
    }
    if (slave < 0 || tcsetattr(slave, TCSANOW, &inner) < 0)
    {
        return -1;
    }
    size_copy(*master);
    return (int)number;
}

static int start(int fd, int number, char** arguments)
{
    static char bytes[AD_BYTES];
    const char* term = getenv("TERM");
    if (!getcwd(bytes, 4096))
    {
        return fail("the working directory is gone");
    }
    size_t used = strlen(bytes) + 1;
    int strings = 1;
    for (const char* next = term ? term : ""; next; next = *arguments ? *arguments++ : NULL)
    {
        const size_t length = strlen(next) + 1;
        if (length > sizeof(bytes) - used || strings++ == AD_STRINGS)
        {
            return fail("the command is too long");
        }
        memcpy(bytes + used, next, length);
        used += length;
    }
    const struct ad_message m = {.kind = AD_RUN, .value = (uint32_t)number, .bytes = (uint32_t)used};
    char line[AD_LINE];
    const size_t size = ad_encode(&m, line);
    if (transmit(fd, line, size) < 0 || transmit(fd, bytes, used) < 0)
    {
        return fail("the administrator service does not answer");
    }
    return 0;
}

/* The command's output so far: 1 some was passed on, 0 none is there, -1. */
static int show(int master)
{
    char bytes[4096];
    ssize_t count;
    while ((count = read(master, bytes, sizeof(bytes))) < 0 && errno == EINTR && !stopped)
    {
    }
    return count <= 0 ? 0 : put(STDOUT_FILENO, bytes, (size_t)count) < 0 ? -1 : 1;
}

static int finish(int master, const struct ad_message* m)
{
    /* Nothing of the command is left, so all of its output is there. */
    int state;
    while ((state = show(master)) > 0)
    {
    }
    return state < 0 ? fail("the output cannot be written") : m->kind == AD_EXIT ? (int)m->value : refused(m);
}

static int relay(int fd, int master, int lines)
{
    char input[512];
    size_t used = 0, sent = 0;
    for (;;)
    {
        struct pollfd wait[3] = {
            {.fd = fd, .events = POLLIN},
            {.fd = master, .events = (short)(POLLIN | (used ? POLLOUT : 0))},
            {.fd = STDIN_FILENO, .events = POLLIN}
        };
        if (resized)
        {
            resized = 0;
            size_copy(master);
        }
        /* Input waits while earlier input still fills the master. */
        const int ready = await(wait, used ? 2 : 3, -1);
        if (ready < 0)
        {
            return fail("the terminal cannot be used");
        }
        if (!ready)
        {
            continue;
        }
        if ((wait[1].revents & POLLIN) && show(master) < 0)
        {
            return fail("the output cannot be written");
        }
        if (used && (wait[1].revents & POLLOUT))
        {
            const ssize_t count = write(master, input + sent, used - sent);
            if (count > 0)
            {
                explicit_bzero(input + sent, (size_t)count);
                sent += (size_t)count;
            }
            used = sent == used ? 0 : used;
        }
        if (wait[0].revents)
        {
            struct ad_message m;
            const int state = received(fd, &m);
            if (state)
            {
                return state < 0 ? fail("the administrator service ended") : finish(master, &m);
            }
        }
        if (!used && wait[2].revents)
        {
            ssize_t count = read(STDIN_FILENO, input, sizeof(input) - 1);
            /* The outer terminal took the Ctrl+D that ended this input: the command needs its own. */
            if (lines
                && ((!count && !(wait[2].revents & (POLLHUP | POLLERR)))
                    || (count > 0 && count < (ssize_t)sizeof(input) - 1 && !strchr("\n\3", input[count - 1]))))
            {
                input[count++] = 4;
            }
            if (count <= 0 && !(count < 0 && (errno == EINTR || errno == EAGAIN)))
            {
                return fail("the terminal is gone");
            }
            used = count > 0 ? (size_t)count : 0;
            sent = 0;
        }
    }
}

static int run(char** arguments)
{
    int status, master = -1;
    const int fd = authenticate(&status);
    if (fd < 0)
    {
        return status;
    }
    const int number = terminal_make(&master, *arguments != NULL);
    struct termios raw = outer;
    cfmakeraw(&raw);
    const int lines = *arguments && (!strcmp(*arguments, "passwd") || !strcmp(*arguments, "/bin/passwd"));
    if (lines)
    {
        /* The input method sees only this outer terminal. Keep its lines hidden. */
        raw.c_lflag |= ICANON;
        raw.c_iflag |= ICRNL;
        raw.c_cc[VEOL] = 3; /* pass Ctrl+C through to passwd */
        raw.c_cc[VEOF] = 4;
    }
    if (number < 0)
    {
        return fail("no terminal for the command");
    }
    /* First, so that nothing has run when this fails. */
    if (terminal_set(&raw, TCSADRAIN) < 0)
    {
        return fail("the terminal cannot be used");
    }
    status = start(fd, number, arguments);
    return status ? status : relay(fd, master, lines);
}

int main(int argc, char** argv)
{
    if (argc > 1 && argv[1][0] == '-')
    {
        fputs(
            "usage: admin [COMMAND [ARGUMENT...]]\n"
            "Runs the command, or a shell, as the administrator.\n",
            stderr
        );
        return strcmp(argv[1], "--help") && strcmp(argv[1], "-h") ? 2 : 0;
    }
    if (!geteuid())
    {
        return ad_execute(argv + 1, getenv("TERM"));
    }
    if (tcgetattr(STDIN_FILENO, &outer) < 0)
    {
        fputs("admin: this needs a terminal to ask for the password\n", stderr);
        return FAILED;
    }
    if (signals() < 0)
    {
        perror("admin");
        return FAILED;
    }
    const int status = run(argv + 1);
    terminal_restore();
    if (stopped)
    {
        signal(stopped, SIG_DFL);
        raise(stopped);
    }
    return status;
}
