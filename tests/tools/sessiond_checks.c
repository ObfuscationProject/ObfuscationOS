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
    pid_t pid = ac_start(kind, name, (const unsigned char*)password, strlen(password), &fd, &permit);
    assert(pid > 0 && write(permit, "C", 1) == 1);
    close(permit);
    assert(pid > 0 && waitpid(pid, NULL, 0) == pid);
    unsigned char data[sizeof(result) + 1];
    ssize_t count = read(fd, data, sizeof(data));
    assert(count == sizeof(result) || (count == sizeof(data) && data[0] == 'C'));
    memcpy(&result, data + (count == sizeof(data)), sizeof(result));
    close(fd);
    return result.verdict;
}

static void check_launch(const char* scenario)
{
    int shutdown = !strcmp(scenario, "shutdown");
    int lost = !strcmp(scenario, "lost");
    int unmapped = !strcmp(scenario, "unmapped");
    int timeout = unmapped || !strcmp(scenario, "mapped");
    int replay = !strcmp(scenario, "replay");
    int success = !strcmp(scenario, "success") || timeout || replay;
    int client[2], compositor[2], records[2];
    extern int host_pipe_transport;
    host_pipe_transport = 1;
    assert(!st_clock(&now));
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, client));
    assert(!pipe(compositor));
    /* Reserve the scanner as at service startup. Capture registrations here. */
    pid_t child;
    int writer = pr_guard_start(&child);
    assert(writer >= 0 && !close(writer) && waitpid(child, NULL, 0) == child);
    assert(!pipe(records));
    guard.fd = records[1];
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
        int live = -1;
        for (int pass = 0; pass < 64 && live < 0; ++pass)
        {
            live = pr_count_live(PR_DESKTOP, now);
        }
        assert(live >= 1 && !pr_ending(PR_DESKTOP));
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
                assert(s->phase == SS_ENDING && control.count == 1 && control.queue[0].request == CP_END);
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
        int32_t changes[4];
        assert(read(records[0], changes, sizeof(changes)) == sizeof(changes));
        assert(changes[0] == changes[2] && changes[1] == 1 && changes[3] == 0);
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
    if (argc == 3 && !strcmp(argv[1], "launch"))
    {
        check_launch(argv[2]);
        return 0;
    }
    assert(argc == 4);
    int verdict = run_worker(!strcmp(argv[1], "enroll") ? SS_ENROLL : SS_AUTHENTICATE, argv[2], argv[3]);
    return verdict == AC_GRANTED ? 0 : verdict == AC_FAILED ? 1 : 2;
}
