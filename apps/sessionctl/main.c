/*
 * sessionctl: sessiond client (docs/SEAT_SESSION.md).
 *
 *   sessionctl launch TTY PROGRAM [ARGS...]   start PROGRAM as the leader of a
 *                                             new session registered with sessiond
 *   sessionctl list                           sessions
 *   sessionctl activate ID                    give seat0 to session ID (root)
 *   sessionctl terminate ID                   SIGTERM session ID (root)
 *   sessionctl state                          accounts, greeter, active session
 *   sessionctl lock ID | logout ID            lock as owner or root, logout as root
 *   sessionctl shutdown | reboot              end the sessions, then PID1's path
 *   sessionctl watch                          session events until sessiond ends
 *
 * launch forks; the child creates a kernel session (setsid), registers it,
 * prints "sessionctl: session id=N pid=P" and executes PROGRAM, which stays
 * the session leader. The parent returns at once, so the session leader is
 * reparented to PID1, which reaps it when it exits.
 */
#include "../seat/seat_text.h"
#include "../seat/seat_transport.h"
#include "../session/session.h"

#include <errno.h>
#include <sys/wait.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* LOCK is answered once the locked frame is shown, which takes a software
 * renderer on an emulated CPU a while. */
enum
{
    DEADLINE_MS = 2000,
    ACTIVATE_MS = 9000,
    LOCK_MS = 40000
};

static int exchange(const struct ss_message* request, int print_all, uint64_t* created)
{
    uint64_t now;
    if (st_clock(&now) < 0)
    {
        return 3;
    }
    const unsigned timeout = request->kind == SS_LOCK       ? LOCK_MS
                             : request->kind == SS_ACTIVATE ? ACTIVATE_MS
                             : request->kind == SS_STATE    ? SS_QUERY_MS + 1000
                                                            : DEADLINE_MS;
    const uint64_t deadline = request->kind == SS_WATCH ? UINT64_MAX : now + timeout;
    char line[SS_LINE + 1], buffer[2 * SP_LINE];
    size_t size = ss_encode(request, line, sizeof(line)), used = 0;
    int fd = st_connect_to(SS_PATH);
    if (!size || fd < 0 || st_send_all(fd, line, size, deadline) < 0)
    {
        if (fd >= 0)
        {
            close(fd);
        }
        return 3;
    }
    int result = 3;
    for (;;)
    {
        int length = st_read_line(fd, buffer, &used, line, deadline);
        if (length <= 0)
        {
            break;
        }
        if (print_all && write(STDOUT_FILENO, line, (size_t)length) != length)
        {
            break;
        }
        if (request->kind == SS_LIST)
        {
            if (length == 4 && !memcmp(line, "END\n", 4))
            {
                result = 0;
                break;
            }
            continue;
        }
        /* One line of its own form; the events follow WATCH's OK. */
        if (request->kind == SS_STATE && !strncmp(line, "OKSESS1 STATE ", 14))
        {
            result = 0;
            break;
        }
        if (request->kind == SS_WATCH && !strncmp(line, "OKSESS1 EVENT ", 14))
        {
            continue;
        }
        struct ss_message reply;
        if (ss_parse(line, (size_t)length, &reply) < 0)
        {
            break;
        }
        if (reply.kind == SS_ERROR && !print_all)
        {
            struct text_line t;
            text_reset(&t);
            text_add(&t, "sessionctl: ");
            text_add(&t, reply.text);
            text_add(&t, "\n");
            text_emit(STDERR_FILENO, &t);
        }
        if (reply.kind == SS_CREATED && created)
        {
            *created = reply.id;
        }
        if (request->kind == SS_WATCH && reply.kind == SS_OK)
        {
            result = 0;
            continue;
        }
        result = reply.kind == SS_OK || reply.kind == SS_CREATED ? 0 : reply.kind == SS_ERROR ? 1 : 3;
        break;
    }
    close(fd);
    return result;
}

static int number(const char* text, uint64_t* value)
{
    return sp_unsigned(text, strlen(text), UINT32_MAX, value) < 0 || !*value ? -1 : 0;
}

int main(int argc, char** argv, char** environment)
{
    struct ss_message request = {0};
    if (argc >= 4 && !strcmp(argv[1], "launch"))
    {
        request.kind = SS_CREATE;
        size_t n = strlen(argv[2]);
        if (n >= SS_TTY)
        {
            goto usage;
        }
        memcpy(request.text, argv[2], n);
        pid_t child = fork();
        if (child < 0)
        {
            perror("sessionctl: fork");
            return 3;
        }
        if (child > 0)
        {
            return 0;
        }
        if (setsid() < 0)
        {
            perror("sessionctl: setsid");
            exit(3);
        }
        uint64_t id = 0;
        int result = exchange(&request, 0, &id);
        if (result)
        {
            fputs(
                result == 1 ? "sessionctl: sessiond refused the session\n" : "sessionctl: sessiond unavailable\n",
                stderr
            );
            exit(result);
        }
        struct text_line t;
        text_reset(&t);
        text_add(&t, "sessionctl: session");
        text_kv(&t, "id", id);
        text_kv(&t, "pid", (uint64_t)getpid());
        text_add(&t, "\n");
        text_emit(STDOUT_FILENO, &t);
        char path[128] = "/bin/";
        const char* program = argv[3];
        if (program[0] != '/')
        {
            if (strlen(program) + 6 > sizeof(path))
            {
                exit(2);
            }
            memcpy(path + 5, program, strlen(program) + 1);
            program = path;
        }
        execve(program, argv + 3, environment);
        perror("sessionctl: exec");
        exit(3);
    }
    if (argc == 2 && !strcmp(argv[1], "list"))
    {
        request.kind = SS_LIST;
    }
    else if (argc == 3 && !strcmp(argv[1], "activate") && !number(argv[2], &request.id))
    {
        request.kind = SS_ACTIVATE;
    }
    else if (argc == 3 && !strcmp(argv[1], "terminate") && !number(argv[2], &request.id))
    {
        request.kind = SS_TERMINATE;
    }
    else if (argc == 3 && !strcmp(argv[1], "lock") && !number(argv[2], &request.id))
    {
        request.kind = SS_LOCK;
    }
    else if (argc == 3 && !strcmp(argv[1], "logout") && !number(argv[2], &request.id))
    {
        request.kind = SS_LOGOUT;
    }
    else if (argc == 2 && !strcmp(argv[1], "state"))
    {
        request.kind = SS_STATE;
    }
    else if (argc == 2 && !strcmp(argv[1], "shutdown"))
    {
        request.kind = SS_SHUTDOWN;
    }
    else if (argc == 2 && !strcmp(argv[1], "reboot"))
    {
        request.kind = SS_REBOOT;
    }
    else if (argc == 2 && !strcmp(argv[1], "watch"))
    {
        request.kind = SS_WATCH;
    }
    else
    {
        goto usage;
    }
    int result = exchange(&request, 1, 0);
    if (result == 3)
    {
        perror("sessionctl");
    }
    return result;
usage:
    fputs(
        "usage: sessionctl launch TTY PROGRAM [ARGS...] | list | activate ID | terminate ID |\n"
        "                  state | lock ID | logout ID | shutdown | reboot | watch\n",
        stderr
    );
    return 2;
}
