/* Exercise sessiond with pipe peers and real worker and desktop children. */
#include "../../apps/sessiond/members.c"
#define main sessiond_main
#include "../../apps/sessiond/main.c"
#undef main
#include <assert.h>

static int run_worker(enum ss_kind kind, const char* name, const char* password)
{
    int fd, permit;
    struct ac_result result;
    pid_t pid = ac_start(kind, name, (const unsigned char*)password, strlen(password), "", &fd, &permit);
    /* Early, not at the worker's request: one that refuses at once may be gone. */
    assert(pid > 0 && (write(permit, "C", 1) == 1 || errno == EPIPE));
    close(permit);
    assert(pid > 0 && waitpid(pid, NULL, 0) == pid);
    unsigned char data[sizeof(result) + 1];
    ssize_t count = read(fd, data, sizeof(data));
    assert(count == sizeof(result) || (count == sizeof(data) && data[0] == 'C'));
    memcpy(&result, data + (count == sizeof(data)), sizeof(result));
    close(fd);
    return result.verdict;
}

static void expect_line(int fd, const char* line)
{
    char buffer[SS_LINE];
    assert(read(fd, buffer, sizeof(buffer)) == (ssize_t)strlen(line) && !memcmp(buffer, line, strlen(line)));
    close(fd);
}

static void report_look(unsigned uid, int pid, const char* line, const char* reply)
{
    int pair[2];
    assert(!pipe(pair));
    struct client c = {.fd = pair[1]};
    struct ss_message m;
    assert(!ss_parse(line, strlen(line), &m));
    request(&c, &m, &(struct ok_ucred){.uid = uid, .pid = pid});
    expect_line(pair[0], reply);
}

static void check_appearance(const char* scenario)
{
    extern int host_pipe_transport;
    host_pipe_transport = 1;
    int display[2], watcher[2], owner[2];
    assert(!pipe(display) && !pipe(watcher) && !pipe(owner));
    control.fd = display[1];
    struct ss_session* s = ss_create_graphical(&table, 7, 1000, 1000, 41, "bob");
    assert(s);
    const char* update = "OKSESS1 APPEARANCE id=7 look=111\n";
    const char* denied = "OKSESS1 ERROR code=permission\n";
    report_look(1000, 42, update, denied);
    report_look(1001, 41, update, denied);
    report_look(1000, 41, "OKSESS1 APPEARANCE id=8 look=111\n", denied);
    if (!strcmp(scenario, "invalid"))
    {
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
        struct client c = {.fd = pair[1], .deadline = UINT64_MAX};
        const char bad[] = "OKSESS1 APPEARANCE id=7 look=11x\n";
        assert(write(pair[0], bad, sizeof(bad) - 1) == sizeof(bad) - 1);
        client_readable(&c);
        expect_line(pair[0], "OKSESS1 ERROR code=invalid\n");
    }
    else if (strcmp(scenario, "missing"))
    {
        report_look(1000, 41, "OKSESS1 APPEARANCE id=7 look=000\n", "OKSESS1 OK\n");
        report_look(1000, 41, update, "OKSESS1 OK\n");
    }
    if (!strcmp(scenario, "login"))
    {
        ss_remove(&table, s);
    }
    else
    {
        clients[0] = (struct client){.fd = watcher[1], .uid = OK_SYSTEM_GREETER_UID, .state = WATCHING};
        clients[1] = (struct client){.fd = owner[1], .uid = 1000, .state = WATCHING};
        compositor_line(&(struct cp_message){.kind = CP_IDLE, .seconds = IDLE_LOCK_S});
        assert(s->phase == SS_LOCKING);
        report_look(1000, 41, "OKSESS1 APPEARANCE id=7 look=002\n", "OKSESS1 ERROR code=busy\n");
        compositor_line(&(struct cp_message){.kind = CP_OK});
        assert(s->phase == SS_LOCKED);
        expect_line(
            watcher[0],
            !strcmp(scenario, "valid") ? "OKSESS1 EVENT locked id=7 look=111\n" : "OKSESS1 EVENT locked id=7\n"
        );
        expect_line(owner[0], "OKSESS1 EVENT locked id=7\n");
    }
    start_greeter("/run/wayland/greeter");
    int status;
    assert(
        greeter.pid > 0 && waitpid(greeter.pid, &status, 0) == greeter.pid && WIFEXITED(status)
        && WEXITSTATUS(status) == 3
    );
}

static void check_launch(const char* scenario)
{
    int shutdown = !strcmp(scenario, "shutdown");
    int lost = !strcmp(scenario, "lost");
    int unmapped = !strcmp(scenario, "unmapped");
    int timeout = unmapped || !strcmp(scenario, "mapped");
    int replay = !strcmp(scenario, "replay");
    int success = !strcmp(scenario, "success") || timeout || replay;
    int client[2], compositor[2];
    extern int host_pipe_transport;
    host_pipe_transport = 1;
    assert(!st_clock(&now));
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, client));
    assert(!pipe(compositor));
    control.fd = compositor[1];
    control.pid = 450;
    login.phase = LAUNCH_REQUESTED;
    login.id = ss_reserve(&table);
    strcpy(login.name, "ada");
    clients[0] = (struct client){.fd = client[1], .state = WAIT_START};
    login.requester = clients;
    start_session("/run/wayland/session-1");
    assert(!ss_count(&table) && clients[0].state == WAIT_START);
    struct pollfd wait = {.fd = login.exec_fd, .events = POLLIN};
    assert(poll(&wait, 1, 5000) == 1);
    struct stat runtime;
    if (success)
    {
        struct ss_session* console = ss_create(&table, 0, 0, 451, 451, "console");
        assert(console);
        ended(console);
        assert(!stat("/run/user/0", &runtime));
        assert(pr_count_live(PR_DESKTOP) >= 1 && !pr_ending(PR_DESKTOP));
    }
    if (success || lost)
    {
        int replacement = dup(control.fd);
        control_close();
        launch_step();
        assert(!ss_find_graphical(&table));
        control.fd = replacement;
        resume();
        assert(!control.count && starting());
        assert(!control_send(CP_STATUS, login.id, 0));
        launch_step();
        assert(!ss_find_graphical(&table));
        compositor_line(&(struct cp_message){.kind = CP_STATUS_REPLY, .active = success ? 1 : 0});
    }
    if (!strcmp(scenario, "late"))
    {
        now = login.deadline;
    }
    if (!strcmp(scenario, "crossed"))
    {
        /* The poll timestamp predates the deadline, the acknowledgment does not. */
        login.deadline = now;
        --now;
    }
    if (shutdown)
    {
        struct client root = {.fd = -1};
        request_power(&root, NC_POWEROFF);
    }
    launch_step();
    char reply[128] = {0};
    assert(read(client[0], reply, sizeof(reply)) > 0);
    if (success)
    {
        assert(!strcmp(reply, "OKSESS1 CREATED id=1\n"));
        struct ss_session* s = ss_find_graphical(&table);
        assert(s && s->id == 1);
        if (replay)
        {
            assert(login.phase == LAUNCH_RUNNING);
            assert(!control_send(CP_STATUS, 0, 0));
            compositor_line(&(struct cp_message){.kind = CP_STATUS_REPLY, .active = s->id, .ready = 1});
            assert(login.phase == LAUNCH_SHOWING && !login.deadline);
            compositor_line(&(struct cp_message){.kind = CP_READY, .id = s->id});
        }
        else if (timeout)
        {
            uint32_t id;
            now = login.deadline;
            graphical_step();
            assert(greeter_wanted(&id) == WANT_KEEP);
            assert(control.count == 1 && control.queue[0].request == CP_STATUS);
            struct cp_message status;
            const char* line = unmapped ? "OKCOMP1 STATUS active=1 locked=0 greeter=1 sessions=1 ready=0\n"
                                        : "OKCOMP1 STATUS active=1 locked=0 greeter=1 sessions=1 ready=1\n";
            assert(!cp_parse(line, strlen(line), &status));
            compositor_line(&status);
            if (unmapped)
            {
                assert(s->phase == SS_RUNNING && !control.count && login.phase == LAUNCH_RUNNING);
                assert(login.deadline > now + 30000);
                compositor_line(&(struct cp_message){.kind = CP_READY, .id = s->id});
                assert(login.phase == LAUNCH_SHOWING);
            }
            else
            {
                assert(s->phase == SS_RUNNING && !control.count && login.phase == LAUNCH_SHOWING);
            }
        }
        else
        {
            /* The desktop maps nothing before it was allowed to start. */
            assert(login.phase == LAUNCH_RUNNING);
            compositor_line(&(struct cp_message){.kind = CP_READY, .id = s->id});
            assert(login.phase == LAUNCH_SHOWING);
        }
        assert(!kill(s->leader, SIGKILL));
        assert(waitpid(s->leader, NULL, 0) == s->leader);
    }
    else
    {
        assert(!strcmp(
            reply,
            shutdown ? "OKSESS1 ERROR code=shutdown\n"
            : lost   ? "OKSESS1 ERROR code=display\n"
                     : "OKSESS1 ERROR code=failed\n"
        ));
        uint64_t accepted = power.next;
        power_step();
        assert(power.next == accepted);
        assert(!ss_count(&table) && login.phase == LAUNCH_FAILED);
        while (login.phase == LAUNCH_FAILED)
        {
            reap_children();
            launch_step();
        }
        assert(stat("/run/user/0", &runtime) < 0 && errno == ENOENT);
        power_step();
        assert(power.next == accepted);
        assert(sessions[PR_DESKTOP].job < 0);
        assert(control.count == 1 && control.queue[0].request == CP_END && control.queue[0].id == 1);
        compositor_line(&(struct cp_message){.kind = CP_OK});
        power_step();
        assert(power.next == (shutdown ? UINT64_MAX : 0));
    }
}

int main(int argc, char** argv, char** env)
{
    if (argc == 1)
    {
        return sessiond_main(argc, argv, env);
    }
    if (argc == 2 && !strcmp(argv[1], "setup"))
    {
        const struct pr_launch like = {
            .name = "live",
            .uid = 1000,
            .gid = 1000,
            .session = 1,
            .program = "/bin/wlgreeter",
            .display = "/run/wayland/session-1",
            .home = "/home/live"
        };
        pid_t leader = pr_start(PR_DESKTOP, &like, NULL);
        assert(leader > 0 && ss_create_graphical(&table, 1, 1000, 1000, leader, like.name));
        strcpy(login_display, like.display);
        login.phase = LAUNCH_RUNNING;
        mapped(1);
        mapped(1);
        int status;
        for (int i = 0; i < 2; ++i)
        {
            assert(waitpid(-1, &status, 0) > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 3);
        }
        assert(waitpid(-1, &status, 0) == -1 && errno == ECHILD);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "users"))
    {
        extern int host_send_result, host_sends;
        host_send_result = atoi(argv[2]);
        clients[0] = (struct client){.fd = 100, .state = WAIT_QUERY};
        query.kind = SS_USERS;
        struct ac_result snapshot = {.verdict = AC_GRANTED, .count = 2, .users = {{0, "ada"}, {1000, "bob"}}};
        worker_done(&query, &snapshot);
        assert(clients[0].fd == -1 && host_sends == 1);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "appearance"))
    {
        check_appearance(argv[2]);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "launch"))
    {
        check_launch(argv[2]);
        return 0;
    }
    assert(argc == 4);
    signal(SIGPIPE, SIG_IGN); /* as in sessiond: a refusing worker may be gone before its permission arrives */
    enum ss_kind kind = !strcmp(argv[1], "enroll")  ? SS_ENROLL
                        : !strcmp(argv[1], "first") ? SS_ENROLL_LOGIN
                                                    : SS_AUTHENTICATE;
    int verdict = run_worker(kind, argv[2], argv[3]);
    return verdict == AC_GRANTED ? 0 : verdict == AC_FAILED ? 1 : 2;
}
