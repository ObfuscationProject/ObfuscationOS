/*
 * Stand-ins of the graphical session for scripts/test_desktop_services.py: a
 * scripted compositor control peer, greeter and session leader, and the
 * requests of a chosen user. They draw nothing. `stage_rootfs.py
 * --session-stand-ins` installs this one program as /bin/compositor,
 * /bin/wlgreeter, /bin/wldesktop and /bin/session-stand-in; its own name says
 * which it is.
 *
 *   compositor   seatd client (seat0 lease as the display user) and OKCOMP1 on
 *                /run/wayland/control; answers everything, like the real one
 *   wlgreeter    enrolls the administrator "ada" on an unconfigured system,
 *                tries a wrong and the right password, then watches
 *   wldesktop    watches; a child in a process group of its own ignores
 *                SIGTERM, as a program that will not end; asks for SHUTDOWN,
 *                which only the leader may, once POWER_REQUEST exists
 *   session-stand-in as UID REQUEST...   send one OKSESS1 request as UID
 *   session-stand-in seat UID            try the seat nodes and seatd as UID
 *   session-stand-in kill PID            SIGKILL
 *   session-stand-in alive PID...        whether each process exists
 *
 * Records: "OK_STAND_IN name=NAME ...".
 */
#include <ok/syscall.h>
#include <ok/uapi/input.h>
#include "../../apps/login/system_users.h"
#include "../../apps/seat/seat_text.h"
#include "../../apps/seat/seat_transport.h"
#include "../../apps/session/compositor_protocol.h"
#include "../../apps/session/session.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

static const char* self;

static void begin(struct text_line* t, const char* what)
{
    text_reset(t);
    text_add(t, "OK_STAND_IN");
    text_ks(t, "name", self);
    text_add(t, " ");
    text_add(t, what);
}

static void emit(struct text_line* t)
{
    text_add(t, "\n");
    text_emit(STDOUT_FILENO, t);
}

/* okcrt has no strstr. */
static const char* find(const char* text, const char* part)
{
    const size_t n = strlen(part);
    for (; *text; ++text)
    {
        if (!strncmp(text, part, n))
        {
            return text;
        }
    }
    return 0;
}

static int fail(const char* what)
{
    struct text_line t;
    int error = errno;
    begin(&t, "fail=");
    text_add(&t, what);
    text_kv(&t, "errno", (uint64_t)error);
    emit(&t);
    return 1;
}

static void pause_ms(unsigned milliseconds)
{
    const struct timespec t = {.tv_sec = milliseconds / 1000, .tv_nsec = milliseconds % 1000 * 1000000L};
    nanosleep(&t, 0);
}

static const char* variable(char** environment, const char* key)
{
    const size_t n = strlen(key);
    for (; *environment; ++environment)
    {
        if (!strncmp(*environment, key, n) && (*environment)[n] == '=')
        {
            return *environment + n + 1;
        }
    }
    return "-";
}

/* Which of the seat's nodes this process may open: 0 or the error. */
static void seat_nodes(void)
{
    static const char* const nodes[][2] =
        {{"seat", "/dev/seat0"}, {"display", "/dev/display0"}, {"input", "/dev/input/event0"}};
    struct text_line t;
    begin(&t, "nodes");
    text_kv(&t, "uid", geteuid());
    for (unsigned i = 0; i < 3; ++i)
    {
        int fd = open(nodes[i][1], i == 2 ? O_RDONLY : O_RDWR);
        text_kv(&t, nodes[i][0], fd < 0 ? (uint64_t)errno : 0);
        if (fd >= 0)
        {
            close(fd);
        }
    }
    emit(&t);
}

static void identity(char** environment)
{
    static const char* const keys[] =
        {"OK_GREETER_MODE", "OK_SESSION_ID", "OK_GREETER_USER", "HOME", "USER", "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR"};
    struct stat st;
    struct text_line t;
    char directory[128];
    begin(&t, "started");
    text_kv(&t, "pid", (uint64_t)getpid());
    text_kv(&t, "uid", geteuid());
    text_kv(&t, "gid", getegid());
    text_kv(&t, "leader", getsid(0) == getpid() && getpgrp() == getpid());
    emit(&t);
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i)
    {
        begin(&t, "environment ");
        text_add(&t, keys[i]);
        text_add(&t, "=");
        text_add(&t, variable(environment, keys[i]));
        emit(&t);
    }
    begin(&t, "directories");
    text_ks(&t, "cwd", getcwd(directory, sizeof(directory)) ? directory : "-");
    if (stat(variable(environment, "XDG_RUNTIME_DIR"), &st) == 0)
    {
        text_kv(&t, "runtime_uid", st.st_uid);
        text_kv(&t, "runtime_mode", st.st_mode & 0777);
    }
    emit(&t);
}

/* One request; its lines until sessiond closes, or for ever after WATCH. */
#define POWER_REQUEST "/run/stand-in-power"

/* `idle` runs twice a second while the next line is not there. */
static int ask(const char* request, int print, void (*idle)(void), char last[SS_LINE + 1])
{
    char line[SS_SECRET_LINE + 1] = "OKSESS1 ", buffer[2 * SP_LINE], reply[SP_LINE + 1];
    uint64_t now;
    size_t used = 0, size = strlen(request);
    struct text_line t;
    last[0] = 0;
    if (size + 10 > sizeof(line) || st_clock(&now) < 0)
    {
        return -1;
    }
    memcpy(line + 8, request, size);
    line[8 + size] = '\n';
    int fd = st_connect_to(SS_PATH);
    if (fd < 0 || st_send_all(fd, line, size + 9, now + 2000) < 0)
    {
        if (fd >= 0)
        {
            close(fd);
        }
        return -1;
    }
    for (;;)
    {
        int length = st_read_line(fd, buffer, &used, reply, idle && st_clock(&now) == 0 ? now + 500 : UINT64_MAX);
        if (length < 0 && idle && errno == ETIMEDOUT)
        {
            idle();
            continue;
        }
        if (length <= 0)
        {
            break;
        }
        reply[length - 1] = 0;
        memcpy(last, reply, (size_t)length);
        if (!print)
        {
            continue;
        }
        begin(&t, "reply ");
        text_add(&t, reply);
        emit(&t);
    }
    close(fd);
    return 0;
}

static int greeter(char** environment)
{
    /* "correct horse" and "wrong" */
    static const char enroll[] = "ENROLL user=ada secret=636f727265637420686f727365";
    static const char wrong[] = "AUTHENTICATE user=ada secret=77726f6e67";
    static const char right[] = "AUTHENTICATE user=ada secret=636f727265637420686f727365";
    char last[SS_LINE + 1];
    identity(environment);
    seat_nodes();
    if (ask("STATE", 1, NULL, last) < 0)
    {
        return fail("sessiond");
    }
    /* Asked again, as the greeter does: the console login may hold the store. */
    while (find(last, "code=accounts"))
    {
        nanosleep(&(struct timespec){.tv_sec = 1}, 0);
        if (ask("STATE", 1, NULL, last) < 0)
        {
            return fail("sessiond");
        }
    }
    if (find(last, "accounts=unconfigured"))
    {
        ask("USERS", 1, NULL, last);
        ask(wrong, 1, NULL, last);
        ask(enroll, 1, NULL, last);
        ask("ENROLL user=eve secret=00", 1, NULL, last);
        ask("USERS", 1, NULL, last);
        ask(wrong, 1, NULL, last);
        ask(right, 1, NULL, last);
    }
    ask("WATCH", 1, NULL, last);
    return fail("sessiond-closed");
}

/* A native program has no signal handlers: the test asks through a file. */
static void power(void)
{
    static int asked;
    struct stat st;
    char last[SS_LINE + 1];
    if (!asked && !stat(POWER_REQUEST, &st))
    {
        asked = 1;
        ask("SHUTDOWN", 1, NULL, last);
    }
}

static int desktop(char** environment)
{
    const char* startup = variable(environment, "OK_DESKTOP_START_FD");
    uint64_t fd;
    if (sp_unsigned(startup, strlen(startup), 63, &fd) < 0 || fd < 3 || write((int)fd, "R", 1) != 1)
    {
        return fail("startup-channel");
    }
    char go = 0;
    struct pollfd permitted = {.fd = (int)fd, .events = POLLIN};
    while (poll(&permitted, 1, -1) < 0 && errno == EINTR)
    {
    }
    if (read((int)fd, &go, 1) != 1 || go != 'G' || close((int)fd))
    {
        return fail("start-refused");
    }
    char last[SS_LINE + 1];
    struct text_line t;
    pid_t child = fork();
    if (!child)
    {
        signal(SIGTERM, SIG_IGN);
        setpgid(0, 0);
        for (;;)
        {
            pause_ms(1000);
        }
    }
    identity(environment);
    seat_nodes();
    begin(&t, "child");
    text_kv(&t, "pid", (uint64_t)child);
    emit(&t);
    ask("WATCH", 1, power, last);
    return fail("sessiond-closed");
}

static int whole_line(const char* buffer, size_t used)
{
    while (used && buffer[used - 1] != '\n')
    {
        --used;
    }
    return used != 0;
}

/* seatd's client: takes the lease when enabled, as the compositor does. */
static int seat_client(int seat, int fd, char* buffer, size_t* used)
{
    char line[SP_LINE + 1];
    struct sp_message event;
    struct text_line t;
    uint64_t now;
    if (st_clock(&now) < 0)
    {
        return -1;
    }
    int length = st_read_line(fd, buffer, used, line, now + 1000);
    if (length <= 0 || sp_parse(line, (size_t)length, &event) < 0)
    {
        return -1;
    }
    if (event.kind == SP_ERROR)
    {
        begin(&t, "seat refused code=");
        text_add(&t, event.code);
        emit(&t);
        return -1;
    }
    if (event.kind == SP_ENABLE)
    {
        struct ok_seat_lease lease = {sizeof(lease), OK_SEAT_UAPI_VERSION, 0, 0, 0};
        struct sp_message report = {.kind = SP_ACQUIRED, .grant = event.grant};
        if (ioctl(seat, OK_SEAT_IOC_ACQUIRE, &lease) != 0)
        {
            report.kind = SP_ACQUIRE_FAILED;
            report.error = (uint64_t)errno;
        }
        else
        {
            report.generation = lease.generation;
        }
        begin(&t, "seat lease=");
        text_add(&t, report.kind == SP_ACQUIRED ? "pass" : "fail");
        emit(&t);
        return st_send_message(fd, &report, now + 2000);
    }
    if (event.kind == SP_DISABLE)
    {
        ioctl(seat, OK_SEAT_IOC_RELEASE, 0);
        struct sp_message ack = {.kind = SP_DISABLED, .grant = event.grant};
        return st_send_message(fd, &ack, now + 2000);
    }
    return 0;
}

static int control_listener(void)
{
    struct ok_sockaddr_un address = {.family = OK_AF_UNIX};
    if (unlink(CP_PATH) < 0 && errno != ENOENT)
    {
        return -1;
    }
    int fd = st_socket();
    if (fd < 0)
    {
        return -1;
    }
    memcpy(address.path, CP_PATH, sizeof(CP_PATH));
    ok_syscall1(OK_SYS_UMASK, 0077);
    return ok_bind(fd, &address, (ok_socklen_t)(2 + sizeof(CP_PATH))) < 0 || ok_listen(fd, 1) < 0 ? -1 : fd;
}

static int say(int fd, const char* line)
{
    const size_t size = strlen(line);
    return st_send(fd, line, size) == (ssize_t)size ? 0 : -1;
}

/* START allocates the display before sessiond commits the login. A real
 * desktop cannot map its first surface until it has the startup permit. */
static unsigned pending_map;

static int report_map(int control)
{
    char state[SS_LINE + 1];
    if (ask("STATE", 0, NULL, state) < 0)
    {
        return -1;
    }
    const char* active = find(state, " active=");
    uint64_t id;
    if (!active || sp_unsigned(active + 8, strlen(active + 8), UINT32_MAX, &id) < 0 || id != pending_map)
    {
        return 0;
    }
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OKCOMP1 EVENT ready id=");
    text_u64(&t, id);
    text_add(&t, "\n");
    t.bytes[t.size] = 0;
    pending_map = 0;
    return say(control, t.bytes);
}

static int control_request(int fd, const char* line)
{
    static unsigned active, locked, sessions;
    struct text_line t;
    begin(&t, "control ");
    text_add(&t, line);
    emit(&t);
    const char* id = find(line, "id=");
    unsigned number = 0;
    for (id = id ? id + 3 : ""; *id >= '0' && *id <= '9'; ++id)
    {
        number = number * 10 + (unsigned)(*id - '0');
    }
    if (!strcmp(line, "OKCOMP1 GREETER uid=72"))
    {
        return say(fd, "OKCOMP1 OK display=/run/wayland/greeter\n");
    }
    if (!strcmp(line, "OKCOMP1 STATUS"))
    {
        text_reset(&t);
        text_add(&t, "OKCOMP1 STATUS");
        text_kv(&t, "active", active);
        text_kv(&t, "locked", locked);
        text_kv(&t, "greeter", !active || locked);
        text_kv(&t, "sessions", sessions);
        text_kv(&t, "ready", active != 0 && !pending_map);
        text_add(&t, "\n");
        t.bytes[t.size] = 0;
        return say(fd, t.bytes);
    }
    if (!strncmp(line, "OKCOMP1 START ", 14))
    {
        active = pending_map = number;
        locked = 0;
        sessions = 1;
        text_reset(&t);
        text_add(&t, "OKCOMP1 OK display=/run/wayland/session-");
        text_u64(&t, number);
        text_add(&t, "\n");
        t.bytes[t.size] = 0;
        return say(fd, t.bytes);
    }
    if (number != active)
    {
        return say(fd, "OKCOMP1 ERROR code=unknown\n");
    }
    if (!strncmp(line, "OKCOMP1 LOCK ", 13))
    {
        locked = 1;
    }
    else if (!strncmp(line, "OKCOMP1 UNLOCK ", 15))
    {
        locked = 0;
    }
    else if (!strncmp(line, "OKCOMP1 END ", 12))
    {
        active = pending_map = locked = sessions = 0;
    }
    else
    {
        return say(fd, "OKCOMP1 ERROR code=invalid\n");
    }
    return say(fd, "OKCOMP1 OK\n");
}

static int compositor(char** environment)
{
    struct text_line t;
    struct ok_ucred peer;
    char seat_buffer[2 * SP_LINE], buffer[2 * CP_LINE];
    size_t seat_used = 0, used = 0;
    int control = -1;
    uint64_t now;
    begin(&t, "started");
    text_kv(&t, "pid", (uint64_t)getpid());
    text_kv(&t, "uid", geteuid());
    text_kv(&t, "gid", getegid());
    emit(&t);
    seat_nodes();
    int listener = control_listener();
    if (listener < 0)
    {
        return fail("control");
    }
    int seat = open("/dev/seat0", O_RDWR | O_CLOEXEC), seatd = st_connect();
    struct sp_message request = {.kind = SP_OPEN};
    if (seat < 0 || seatd < 0 || st_clock(&now) < 0 || st_send_message(seatd, &request, now + 2000) < 0)
    {
        return fail("seat");
    }
    const char* ready = variable(environment, "OK_SERVICE_READY_FD");
    uint64_t descriptor;
    if (sp_unsigned(ready, strlen(ready), 31, &descriptor) < 0 || write((int)descriptor, "R", 1) != 1)
    {
        return fail("ready");
    }
    close((int)descriptor);
    for (;;)
    {
        if (pending_map && control >= 0 && report_map(control) < 0)
        {
            return fail("first-map");
        }
        struct pollfd wait[3] =
            {{.fd = seatd, .events = POLLIN}, {.fd = listener, .events = POLLIN}, {.fd = control, .events = POLLIN}};
        if (poll(wait, control < 0 ? 2 : 3, pending_map ? 100 : 1000) < 0 && errno != EINTR)
        {
            return fail("poll");
        }
        /* One read can bring several lines, and poll reports only unread bytes. */
        if (wait[0].revents)
        {
            do
            {
                if (seat_client(seat, seatd, seat_buffer, &seat_used) < 0)
                {
                    return fail("seatd-closed");
                }
            } while (whole_line(seat_buffer, seat_used));
        }
        if (wait[1].revents)
        {
            int next = ok_accept4(listener, 0, 0, OK_SOCK_NONBLOCK | OK_SOCK_CLOEXEC);
            if (next >= 0 && (st_peer(next, &peer) < 0 || peer.uid))
            {
                close(next);
                next = -1;
            }
            if (next >= 0)
            {
                if (control >= 0)
                {
                    close(control);
                }
                control = next;
                used = 0;
                begin(&t, "control-connected");
                text_kv(&t, "pid", (uint64_t)peer.pid);
                emit(&t);
                continue;
            }
        }
        if (control < 0 || !wait[2].revents)
        {
            continue;
        }
        ssize_t count = st_receive(control, buffer + used, sizeof(buffer) - used);
        if (count < 0 && errno == EAGAIN)
        {
            continue;
        }
        if (count <= 0)
        {
            close(control);
            control = -1;
            continue;
        }
        used += (size_t)count;
        for (size_t at = 0; at < used;)
        {
            if (buffer[at] != '\n')
            {
                ++at;
                continue;
            }
            buffer[at] = 0;
            if (control_request(control, buffer) < 0)
            {
                return fail("answer");
            }
            used -= at + 1;
            memmove(buffer, buffer + at + 1, used);
            at = 0;
        }
    }
}

static int become(const char* text)
{
    uint64_t uid;
    if (sp_unsigned(text, strlen(text), UINT32_MAX - 1, &uid) < 0)
    {
        return -1;
    }
    return setresgid((gid_t)uid, (gid_t)uid, (gid_t)uid) < 0 || setresuid((uid_t)uid, (uid_t)uid, (uid_t)uid) < 0 ? -1
                                                                                                                  : 0;
}

int main(int argc, char** argv, char** environment)
{
    char last[SS_LINE + 1], request[SS_SECRET_LINE] = "";
    struct text_line t;
    const char* slash = strrchr(argv[0], '/');
    self = slash ? slash + 1 : argv[0];
    if (!strcmp(self, "compositor"))
    {
        return compositor(environment);
    }
    if (!strcmp(self, "wlgreeter"))
    {
        return greeter(environment);
    }
    if (!strcmp(self, "wldesktop"))
    {
        return desktop(environment);
    }
    if (argc >= 4 && !strcmp(argv[1], "as"))
    {
        for (int i = 3; i < argc; ++i)
        {
            const size_t used = strlen(request), n = strlen(argv[i]);
            if (used + n + 2 > sizeof(request))
            {
                return 2;
            }
            if (i > 3)
            {
                request[used] = ' ';
            }
            memcpy(request + used + (i > 3), argv[i], n + 1);
        }
        if (become(argv[2]) < 0)
        {
            return fail("credentials");
        }
        return ask(request, 1, NULL, last) < 0 ? fail("sessiond") : 0;
    }
    if (argc == 3 && !strcmp(argv[1], "seat"))
    {
        if (become(argv[2]) < 0)
        {
            return fail("credentials");
        }
        seat_nodes();
        char buffer[2 * SP_LINE], line[SP_LINE + 1];
        size_t used = 0;
        uint64_t now;
        struct sp_message open_request = {.kind = SP_OPEN};
        int fd = st_connect();
        if (fd < 0 || st_clock(&now) < 0 || st_send_message(fd, &open_request, now + 2000) < 0)
        {
            return fail("seatd");
        }
        int length = st_read_line(fd, buffer, &used, line, now + 5000);
        if (length <= 0)
        {
            return fail("seatd-reply");
        }
        line[length - 1] = 0;
        begin(&t, "seatd ");
        text_add(&t, line);
        emit(&t);
        return 0;
    }
    for (int i = 2; argc >= 3 && i < argc; ++i)
    {
        uint64_t pid;
        if (sp_unsigned(argv[i], strlen(argv[i]), INT32_MAX, &pid) < 0 || !pid)
        {
            return 2;
        }
        if (!strcmp(argv[1], "kill"))
        {
            if (kill((pid_t)pid, SIGKILL) < 0)
            {
                return fail("kill");
            }
        }
        else if (!strcmp(argv[1], "alive"))
        {
            begin(&t, "process");
            text_kv(&t, "pid", pid);
            text_kv(&t, "alive", kill((pid_t)pid, 0) == 0);
            emit(&t);
        }
        else
        {
            return 2;
        }
    }
    return argc >= 3 ? 0 : 2;
}
