#define _GNU_SOURCE
#include "packages.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>

_Static_assert(GUI_SECRET_MAX == AD_SECRET, "password capacity");

void pkg_dispose(struct pkg_job* job)
{
    if (job->fd >= 0)
    {
        close(job->fd);
    }
    if (job->slave >= 0)
    {
        close(job->slave);
    }
    if (job->master >= 0)
    {
        close(job->master);
    }
    *job = (struct pkg_job){.fd = -1, .master = -1, .slave = -1};
}

/* Only the reader runs under our uid. Leave its writes blocking so a
 * catalogue larger than the pipe cannot lose records. */
int pkg_read(struct pkg_job* job)
{
    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC))
    {
        return -1;
    }
    job->fd = pipefd[0];
    if (fcntl(job->fd, F_SETFL, O_NONBLOCK) < 0)
    {
        close(pipefd[1]);
        return -1;
    }
    job->child = fork();
    if (!job->child)
    {
        char* args[] = {"/bin/pkg", "--records", "catalog", NULL};
        close(pipefd[0]);
        if (dup2(pipefd[1], STDOUT_FILENO) < 0)
        {
            _exit(126);
        }
        close(pipefd[1]);
        signal(SIGPIPE, SIG_DFL);
        execv(args[0], args);
        _exit(127);
    }
    close(pipefd[1]);
    return job->child < 0 ? -1 : 0;
}

int pkg_auth(struct pkg_job* job, gui_secret* password)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX, .sun_path = AD_PATH};
    struct ucred peer;
    socklen_t length = sizeof(peer);
    int fd = job->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    int result = -1;
    if (fd >= 0 && password->length && !password->overflow && password->length <= AD_SECRET
        && !connect(fd, (struct sockaddr*)&address, sizeof(address))
        && !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) && length == sizeof(peer) && !peer.uid)
    {
        struct ad_message m = {.kind = AD_AUTH, .secret_size = password->length};
        memcpy(m.secret, password->bytes, password->length);
        char line[AD_LINE];
        size_t n = ad_encode(&m, line);
        gui_wipe(&m, sizeof(m));
        if (n)
        {
            /* A busy service can reply and close before our first write. */
            job->auth_failed = send(fd, line, n, MSG_NOSIGNAL) != (ssize_t)n;
            result = 0;
        }
        gui_wipe(line, sizeof(line));
    }
    gui_secret_clear(password);
    return result;
}

/* Keep the slave open through EXIT, as admin does. No terminal input
 * comes from the keyboard. Only a request to stop goes to the master. */
static int terminal(struct pkg_job* job, unsigned* number)
{
    int fd = job->master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0 || grantpt(fd) || unlockpt(fd) || ioctl(fd, TIOCGPTN, number))
    {
        return -1;
    }
    char path[32];
    snprintf(path, sizeof(path), "/dev/pts/%u", *number);
    job->slave = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
    struct termios settings;
    if (job->slave < 0 || tcgetattr(job->slave, &settings))
    {
        return -1;
    }
    cfmakeraw(&settings);
    return tcsetattr(job->slave, TCSANOW, &settings);
}

int pkg_command(struct pkg_job* job, const struct packages* p)
{
    char* bytes = job->request + AD_LINE;
    static const char prefix[] = "/\0\0/bin/pkg\0--records";
    memcpy(bytes, prefix, sizeof(prefix));
    size_t used = sizeof(prefix);
    int count = 0;
    if (p->repairing)
    {
        memcpy(bytes + used, "recover", sizeof("recover"));
        used += sizeof("recover");
        ++count;
    }
    else
    {
        memcpy(bytes + used, "apply", sizeof("apply"));
        used += sizeof("apply");
        if (!p->total || (!p->update_index && !p->batch && (p->selected < 0 || p->selected >= p->count)))
        {
            return -1;
        }
        enum pkg_kind kind = p->batch || p->update_index ? UPDATE : p->items[p->selected].kind;
        const char* verb = p->update_index     ? "update"
                           : kind == INSTALLED ? "remove"
                           : kind == INSTALL   ? "install"
                                               : "upgrade";
        strcpy(bytes + used, verb);
        used += strlen(verb) + 1;
        if (p->update_index)
        {
            memcpy(bytes + used, "index", sizeof("index"));
            used += sizeof("index");
            ++count;
        }
        for (int i = 0; !p->update_index && i < p->count; ++i)
        {
            if (!packages_chosen(p, i))
            {
                continue;
            }
            size_t length = strlen(p->items[i].token) + 1;
            if (p->items[i].kind != kind || kind > UPDATE || kind == SYSTEM || length > AD_BYTES - used)
            {
                return -1;
            }
            memcpy(bytes + used, p->items[i].token, length);
            used += length;
            ++count;
        }
    }
    unsigned number;
    if (count != p->total || terminal(job, &number))
    {
        return -1;
    }
    struct ad_message m = {.kind = AD_RUN, .value = number, .bytes = (uint32_t)used};
    char line[AD_LINE];
    size_t size = ad_encode(&m, line);
    if (!size)
    {
        return -1;
    }
    job->sent = AD_LINE - size;
    job->pending = size + used;
    memcpy(job->request + job->sent, line, size);
    return 0;
}

/* One write per turn leaves the window responsive under back pressure. */
static int transmit(struct pkg_job* job)
{
    struct pollfd wait = {.fd = job->fd, .events = POLLOUT};
    int ready = poll(&wait, 1, 0);
    if (ready <= 0)
    {
        return ready < 0 && errno != EINTR ? -1 : 0;
    }
    ssize_t n = send(job->fd, job->request + job->sent, job->pending, MSG_NOSIGNAL);
    if (n <= 0)
    {
        return n < 0 && (errno == EINTR || errno == EAGAIN) ? 0 : -1;
    }
    job->sent += (size_t)n;
    job->pending -= (size_t)n;
    return 0;
}

static int answer(struct pkg_job* job, struct ad_message* m)
{
    ssize_t n = recv(job->fd, job->reply + job->received, sizeof(job->reply) - job->received, 0);
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
    {
        return 0;
    }
    if (n <= 0)
    {
        return -1;
    }
    job->received += (size_t)n;
    if (!memchr(job->reply, '\n', job->received))
    {
        return job->received == sizeof(job->reply) ? -1 : 0;
    }
    int result = ad_parse(job->reply, job->received, m);
    job->received = 0;
    return result ? -1 : 1;
}

static int drain(struct pkg_job* job, int fd, void (*record)(void*, const char*, size_t), void* user)
{
    char buffer[4096];
    for (int pass = 0; pass < 4; ++pass)
    {
        ssize_t n = read(fd, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n < 0 && errno == EAGAIN)
        {
            return job->exited ? 1 : 0;
        }
        if (n <= 0)
        {
            return n < 0 ? -1 : 1;
        }
        for (ssize_t i = 0; i < n; ++i)
        {
            if (buffer[i] == '\n')
            {
                if (job->used >= 6 && !memcmp(job->line, "OK_PKG", 6))
                {
                    record(user, job->line, job->used);
                }
                job->used = 0;
            }
            else if (buffer[i] != '\r' && job->used < sizeof(job->line))
            {
                job->line[job->used++] = buffer[i];
            }
        }
    }
    return 0;
}

/* One bounded turn. 0 still running, 1 finished, -1 failed. */
int pkg_poll(struct pkg_job* job, struct packages* p, void (*record)(void*, const char*, size_t), void* user)
{
    if (job->child > 0)
    {
        if (!job->exited)
        {
            int status;
            pid_t child = waitpid(job->child, &status, WNOHANG);
            if (child < 0 && errno != EINTR)
            {
                return -1;
            }
            if (child > 0)
            {
                job->exited = 1;
                job->status = !WIFEXITED(status) || WEXITSTATUS(status);
            }
        }
        int done = drain(job, job->fd, record, user);
        if (!job->exited)
        {
            return 0;
        }
        return done && (job->status || job->used) ? -1 : done;
    }
    if (!job->exited)
    {
        struct ad_message m;
        int reply = answer(job, &m);
        if (reply < 0 || (!reply && job->auth_failed && !job->received))
        {
            return -1;
        }
        if (reply && m.kind == AD_ERROR)
        {
            p->error = job->master < 0 && !strcmp(m.code, "denied")
                           ? gui_text("Wrong administrator password.", "管理员口令不正确。")
                       : !strcmp(m.code, "busy")
                           ? gui_text("Administrator service is busy.", "管理员服务正忙。")
                           : gui_text("Administrator service refused the request.", "管理员服务拒绝了请求。");
            return -1;
        }
        if (job->master < 0)
        {
            if (!reply)
            {
                return ++job->ticks < 1200 ? 0 : -1;
            }
            if (job->auth_failed || m.kind != AD_OK)
            {
                return -1;
            }
            packages_page(p, CHANGING);
            if (pkg_command(job, p))
            {
                p->error = gui_text("Could not prepare the package command.", "无法准备软件包命令。");
                return -1;
            }
            reply = 0;
        }
        if (job->pending && !reply)
        {
            if (transmit(job))
            {
                p->error = gui_text("Could not send the package command.", "无法发送软件包命令。");
                return -1;
            }
            return 0;
        }
        if (reply)
        {
            if (job->pending || m.kind != AD_EXIT)
            {
                return -1;
            }
            job->exited = 1;
            job->status = m.value != 0;
        }
    }
    if (p->stop == 1 && write(job->master, "q", 1) == 1)
    {
        p->stop = 2;
    }
    int done = drain(job, job->master, record, user);
    /* Only admind can tell us whether the command succeeded. */
    if (!job->exited && done >= 0)
    {
        return 0;
    }
    return done && (job->status || job->used) ? -1 : done;
}
