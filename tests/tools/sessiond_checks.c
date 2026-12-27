/* Exercise sessiond with pipe peers and real worker and desktop children. */
#define main sessiond_main
#include "../../apps/sessiond/main.c"
#undef main
#include <assert.h>

static int run_worker(enum ss_kind kind, const char* name, const char* password)
{
    int fd;
    struct ac_result result;
    pid_t pid = ac_start(kind, name, (const unsigned char*)password, strlen(password), &fd);
    assert(pid > 0 && waitpid(pid, NULL, 0) == pid);
    assert(read(fd, &result, sizeof(result)) == sizeof(result));
    close(fd);
    return result.verdict;
}

static void check_launch(int success)
{
    int client[2], compositor[2], records[2];
    extern int host_pipe_transport;
    host_pipe_transport = 1;
    assert(!pipe(client));
    assert(!pipe(compositor));
    assert(!pipe(records));
    guard.fd = records[1];
    control.fd = compositor[1];
    login.id = ss_reserve(&table);
    strcpy(login.name, "ada");
    clients[0] = (struct client){.fd = client[1], .state = WAIT_START};
    login.enrolling = clients;
    start_session("/run/wayland/session-1");
    assert(!ss_count(&table) && clients[0].state == WAIT_START);
    struct pollfd wait = {.fd = login.exec_fd, .events = POLLIN};
    assert(poll(&wait, 1, 5000) == 1);
    if (success)
    {
        compositor_line(&(struct cp_message){.kind = CP_READY, .id = 1});
    }
    launch_step();
    char reply[128] = {0};
    assert(read(client[0], reply, sizeof(reply)) > 0);
    if (success)
    {
        assert(!strcmp(reply, "OKSESS1 CREATED id=1\n"));
        struct ss_session* s = ss_find_graphical(&table);
        assert(s && table.active == s->id && graphical.mapped);
        assert(!kill(s->leader, SIGKILL));
        assert(waitpid(s->leader, NULL, 0) == s->leader);
    }
    else
    {
        assert(!strcmp(reply, "OKSESS1 ERROR code=failed\n"));
        assert(!ss_count(&table) && !table.active);
        assert(waitpid(-1, NULL, 0) > 0);
        int32_t changes[4];
        assert(read(records[0], changes, sizeof(changes)) == sizeof(changes));
        assert(changes[0] == changes[2] && changes[1] == 1 && changes[3] == 0);
        assert(control.count == 1 && control.queue[0].request == CP_END && control.queue[0].id == 1);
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
        extern int host_send_result;
        host_send_result = atoi(argv[2]);
        struct client c = {.fd = -1};
        struct ss_message list = {.kind = SS_USERS};
        request(&c, &list, &(struct ok_ucred){.uid = OK_SYSTEM_GREETER_UID});
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "launch"))
    {
        check_launch(atoi(argv[2]));
        return 0;
    }
    assert(argc == 4);
    int verdict = run_worker(!strcmp(argv[1], "enroll") ? SS_ENROLL : SS_AUTHENTICATE, argv[2], argv[3]);
    return verdict == AC_GRANTED ? 0 : verdict == AC_FAILED ? 1 : 2;
}
