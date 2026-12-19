/*
 * sessiond: login sessions and their seat (docs/SEAT_SESSION.md).
 *
 * A root notify service on /run/sessiond.sock. A session leader registers
 * itself with CREATE (sessionctl launch does this for the program it
 * starts; login will once WT2.2's account flow calls it): sessiond binds the
 * record to the peer's kernel identity (SO_PEERCRED pid and uid, getsid of
 * that pid) and creates the user's runtime directory /run/user/UID (0700,
 * owned by the user). It drops a session when its leader is gone and
 * removes the runtime directory with the user's last session.
 *
 * ACTIVATE gives seat0 to a session: sessiond asks seatd for its clients and
 * SWITCHes to the one whose process belongs to that kernel session, so seat
 * handover follows session identity, never a name. TERMINATE sends SIGTERM
 * to the session's process group.
 *
 * Records:
 *   OK_SESSIOND ready pid=P
 *   OK_SESSIOND event=created id=N uid=U leader=P sid=S tty=NAME runtime=/run/user/U
 *   OK_SESSIOND event=ended id=N leader=P runtime=removed|kept
 *   OK_SESSIOND event=activate id=N seat_client=C result=ok|CODE
 *   OK_SESSIOND event=terminate id=N result=ok|errno=E
 */
#include "../seat/seat_text.h"
#include "../seat/seat_transport.h"
#include "../session/session.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { REQUEST_MS = 1000, TICK_MS = 250 };

static struct ss_table table;

static int ready_descriptor(char **environment)
{
    const char *value = 0;
    for (; environment && *environment; ++environment)
        if (!strncmp(*environment, "OK_SERVICE_READY_FD=", 20)) {
            if (value) return -2;
            value = *environment + 20;
        }
    if (!value) return -1;
    uint64_t descriptor;
    if (sp_unsigned(value, strlen(value), 31, &descriptor) < 0 || descriptor < 3) return -2;
    return (int)descriptor;
}

static void runtime_path(char *out, uint32_t uid)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, "/run/user/");
    text_u64(&t, uid);
    memcpy(out, t.bytes, t.size);
    out[t.size] = 0;
}

static int make_runtime(const struct ss_session *s, char *path, const char **step)
{
    struct stat st;
    runtime_path(path, s->uid);
    *step = "mkdir-run-user";
    if (mkdir("/run/user", 0755) < 0 && errno != EEXIST) return -1;
    *step = "mkdir";
    if (mkdir(path, 0700) < 0 && errno != EEXIST) return -1;
    *step = "lstat";
    if (lstat(path, &st) < 0) return -1;
    if (!S_ISDIR(st.st_mode)) { errno = ENOTDIR; return -1; }
    /* Only change what differs: the runtime filesystem may refuse a no-op. */
    *step = "chown";
    if ((st.st_uid != s->uid || st.st_gid != s->gid) && chown(path, s->uid, s->gid) < 0) return -1;
    *step = "chmod";
    if ((st.st_mode & 07777) != 0700 && chmod(path, 0700) < 0) return -1;
    return 0;
}

static void emit(struct text_line *t)
{
    text_add(t, "\n");
    text_emit(STDOUT_FILENO, t);
}

static int send_reply(int fd, enum ss_kind kind, uint64_t id, const char *code, uint64_t deadline)
{
    struct ss_message m = {.kind = kind, .id = id};
    if (code) memcpy(m.text, code, strlen(code) + 1);
    char line[SS_LINE + 1];
    size_t size = ss_encode(&m, line, sizeof(line));
    return size ? st_send_all(fd, line, size, deadline) : -1;
}

/* Find seatd's client for a kernel session and switch to it. */
static int activate(const struct ss_session *s, uint64_t *client, const char **code)
{
    uint64_t now;
    if (st_clock(&now) < 0) return -1;
    const uint64_t deadline = now + REQUEST_MS;
    int fd = st_connect();
    struct sp_message request = {.kind = SP_STATUS};
    if (fd < 0 || st_send_message(fd, &request, deadline) < 0) { *code = "seatd-unavailable"; if (fd >= 0) close(fd); return -1; }
    char buffer[2 * SP_LINE], line[SP_LINE + 1];
    size_t used = 0;
    *client = 0;
    for (;;) {
        int length = st_read_line(fd, buffer, &used, line, deadline);
        if (length <= 0) break;
        if (length == 4 && !memcmp(line, "END\n", 4)) break;
        if (strncmp(line, "CLIENT id=", 10)) continue;
        /* CLIENT id=N pid=P ... */
        const char *p = line + 10;
        uint64_t id = 0, pid = 0;
        while (*p >= '0' && *p <= '9') id = id * 10 + (uint64_t)(*p++ - '0');
        if (strncmp(p, " pid=", 5)) continue;
        p += 5;
        while (*p >= '0' && *p <= '9') pid = pid * 10 + (uint64_t)(*p++ - '0');
        if (pid && getsid((pid_t)pid) == s->sid) { *client = id; break; }
    }
    close(fd);
    if (!*client) { *code = "no-seat-client"; return -1; }
    fd = st_connect();
    request = (struct sp_message){.kind = SP_SWITCH, .id = *client};
    if (fd < 0 || st_send_message(fd, &request, deadline) < 0) { *code = "seatd-unavailable"; if (fd >= 0) close(fd); return -1; }
    used = 0;
    int length = st_read_line(fd, buffer, &used, line, deadline);
    close(fd);
    struct sp_message reply;
    if (length <= 0 || sp_parse(line, (size_t)length, &reply) < 0) { *code = "seatd-unavailable"; return -1; }
    if (reply.kind == SP_OK) return 0;
    *code = reply.kind == SP_ERROR && !strcmp(reply.code, "already-active") ? 0 : "seat-switch-refused";
    return *code ? -1 : 0;
}

static void list(int fd, uint64_t deadline)
{
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OKSESS1 LIST");
    text_kv(&t, "sessions", ss_count(&table));
    text_kv(&t, "active", table.active);
    text_add(&t, "\n");
    st_send_all(fd, t.bytes, t.size, deadline);
    for (unsigned i = 0; i < SS_SESSIONS; ++i) {
        const struct ss_session *s = &table.sessions[i];
        if (!s->id) continue;
        text_reset(&t);
        text_add(&t, "SESSION");
        text_kv(&t, "id", s->id);
        text_kv(&t, "uid", s->uid);
        text_kv(&t, "leader", (uint64_t)s->leader);
        text_kv(&t, "sid", (uint64_t)s->sid);
        text_ks(&t, "tty", s->tty);
        text_kv(&t, "seat", table.active == s->id);
        text_add(&t, "\n");
        st_send_all(fd, t.bytes, t.size, deadline);
    }
    st_send_all(fd, "END\n", 4, deadline);
}

static void serve(int fd)
{
    uint64_t now;
    struct ok_ucred peer;
    if (st_clock(&now) < 0 || st_peer(fd, &peer) < 0) return;
    const uint64_t deadline = now + REQUEST_MS;
    char buffer[2 * SP_LINE], line[SP_LINE + 1];
    size_t used = 0;
    int length = st_read_line(fd, buffer, &used, line, deadline);
    struct ss_message m;
    if (length <= 0 || used || ss_parse(line, (size_t)length, &m) < 0) return;
    struct text_line t;
    text_reset(&t);
    if (m.kind == SS_CREATE) {
        pid_t sid = getsid((pid_t)peer.pid);
        int sid_error = sid < 0 ? errno : 0;
        const char *refusal = 0;
        struct ss_session *s = 0;
        /* Only a session leader registers its own session. */
        if (sid != (pid_t)peer.pid) refusal = "not-session-leader";
        else if (!(s = ss_create(&table, peer.uid, peer.gid, (int32_t)peer.pid, (int32_t)sid, m.text)))
            refusal = errno == EEXIST ? "exists" : errno == EBUSY ? "busy" : "invalid";
        if (refusal) {
            text_add(&t, "OK_SESSIOND event=refused");
            text_kv(&t, "pid", (uint64_t)peer.pid);
            text_add(&t, " sid=");
            text_i64(&t, sid);
            text_kv(&t, "errno", (uint64_t)sid_error);
            text_ks(&t, "code", refusal);
            emit(&t);
            send_reply(fd, SS_ERROR, 0, refusal, deadline);
            return;
        }
        char path[32];
        const char *step = 0;
        if (make_runtime(s, path, &step) < 0) {
            int error = errno;
            ss_remove(&table, s);
            text_add(&t, "OK_SESSIOND event=refused");
            text_kv(&t, "pid", (uint64_t)peer.pid);
            text_ks(&t, "code", "runtime-directory");
            text_ks(&t, "step", step);
            text_kv(&t, "errno", (uint64_t)error);
            emit(&t);
            send_reply(fd, SS_ERROR, 0, "runtime-directory", deadline);
            return;
        }
        text_add(&t, "OK_SESSIOND event=created");
        text_kv(&t, "id", s->id);
        text_kv(&t, "uid", s->uid);
        text_kv(&t, "leader", (uint64_t)s->leader);
        text_kv(&t, "sid", (uint64_t)s->sid);
        text_ks(&t, "tty", s->tty);
        text_ks(&t, "runtime", path);
        emit(&t);
        send_reply(fd, SS_CREATED, s->id, 0, deadline);
    } else if (m.kind == SS_LIST) {
        list(fd, deadline);
    } else if (m.kind == SS_ACTIVATE || m.kind == SS_TERMINATE) {
        struct ss_session *s = ss_find(&table, (uint32_t)m.id);
        if (peer.uid) { send_reply(fd, SS_ERROR, 0, "permission", deadline); return; }
        if (!s) { send_reply(fd, SS_ERROR, 0, "no-session", deadline); return; }
        if (m.kind == SS_ACTIVATE) {
            uint64_t client = 0;
            const char *code = 0;
            int result = activate(s, &client, &code);
            if (!result) table.active = s->id;
            text_add(&t, "OK_SESSIOND event=activate");
            text_kv(&t, "id", s->id);
            text_kv(&t, "seat_client", client);
            text_ks(&t, "result", result ? code : "ok");
            emit(&t);
            send_reply(fd, result ? SS_ERROR : SS_OK, 0, result ? code : 0, deadline);
        } else {
            int result = kill(-(pid_t)s->sid, SIGTERM);
            text_add(&t, "OK_SESSIOND event=terminate");
            text_kv(&t, "id", s->id);
            if (result < 0) text_kv(&t, "errno", (uint64_t)errno);
            else text_add(&t, " result=ok");
            emit(&t);
            send_reply(fd, result ? SS_ERROR : SS_OK, 0, result ? "signal-failed" : 0, deadline);
        }
    }
}

static void reap(void)
{
    for (unsigned i = 0; i < SS_SESSIONS; ++i) {
        struct ss_session *s = &table.sessions[i];
        if (!s->id || kill(s->leader, 0) == 0 || errno != ESRCH) continue;
        char path[32];
        runtime_path(path, s->uid);
        uint32_t id = s->id;
        int32_t leader = s->leader;
        int last = ss_remove(&table, s);
        int removed = last && rmdir(path) == 0;
        struct text_line t;
        text_reset(&t);
        text_add(&t, "OK_SESSIOND event=ended");
        text_kv(&t, "id", id);
        text_kv(&t, "leader", (uint64_t)leader);
        text_add(&t, removed ? " runtime=removed" : " runtime=kept");
        emit(&t);
    }
}

int main(int argc, char **argv, char **environment)
{
    (void)argv;
    int ready = ready_descriptor(environment);
    if (argc != 1 || geteuid() || getegid() || ready == -2) {
        fputs("sessiond: invalid service launch\n", stderr);
        return 1;
    }
    ss_init(&table);
    int listener = st_listen_at(SS_PATH);
    if (listener < 0) { perror("sessiond: listen"); return 1; }
    if (ready >= 0) {
        ssize_t count;
        do count = write(ready, "R", 1); while (count < 0 && errno == EINTR);
        close(ready);
        if (count != 1) { perror("sessiond: ready"); return 1; }
    }
    struct text_line t;
    text_reset(&t);
    text_add(&t, "OK_SESSIOND ready");
    text_kv(&t, "pid", (uint64_t)getpid());
    emit(&t);
    for (;;) {
        struct pollfd wait = {.fd = listener, .events = POLLIN};
        if (poll(&wait, 1, TICK_MS) < 0 && errno != EINTR) { perror("sessiond: poll"); return 1; }
        if (wait.revents & POLLIN) {
            int fd = ok_accept4(listener, 0, 0, OK_SOCK_NONBLOCK | OK_SOCK_CLOEXEC);
            if (fd >= 0) {
                serve(fd);
                close(fd);
            }
        }
        reap();
    }
}
