/* Test peer for disposable store images. */
#include <arpa/inet.h>
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int finished(pid_t child, int passed)
{
    int status;
    if (!passed)
    {
        kill(child, SIGKILL);
    }
    if (waitpid(child, &status, 0) != child || !passed || !WIFEXITED(status) || WEXITSTATUS(status))
    {
        return 1;
    }
    puts("store peer passed");
    return 0;
}

static int terminal(char** args)
{
    const char* marker = args[0];
    int master;
    struct winsize size = {.ws_row = 24, .ws_col = 100};
    pid_t child = forkpty(&master, NULL, NULL, &size);
    if (child < 0)
    {
        return 1;
    }
    if (!child)
    {
        if (!isatty(0) || !isatty(1) || setenv("TERM", "xterm", 1))
        {
            _exit(1);
        }
        execvp(args[1], args + 1);
        _exit(127);
    }
    // Wait for a rendered frame before sending a key. A marker may span reads.
    static char output[65536];
    size_t used = 0;
    int matched = 0;
    while (used < sizeof(output) - 1)
    {
        ssize_t n = read(master, output + used, sizeof(output) - 1 - used);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0)
        {
            break;
        }
        used += (size_t)n;
        if (!matched && strstr(output, marker))
        {
            if (strcmp(args[1], "make") && write(master, "q", 1) != 1)
            {
                break;
            }
            matched = 1;
        }
    }
    if (!matched)
    {
        fwrite(output, 1, used, stderr);
    }
    close(master);
    return finished(child, matched && used < sizeof(output) - 1);
}

static int serve(int socket_fd)
{
    char request[4096] = {0};
    size_t used = 0;
    while (!strstr(request, "\r\n\r\n"))
    {
        ssize_t n = read(socket_fd, request + used, sizeof(request) - 1 - used);
        if (n <= 0)
        {
            return 0;
        }
        used += (size_t)n;
    }
    if (strncmp(request, "GET /store HTTP/1.1\r\n", sizeof("GET /store HTTP/1.1\r\n") - 1))
    {
        return 0;
    }
    const char reply[] = "HTTP/1.1 200 OK\r\nContent-Length: 9\r\nConnection: close\r\n\r\ncurl-ok!\n";
    for (size_t sent = 0; sent < sizeof(reply) - 1;)
    {
        ssize_t n = write(socket_fd, reply + sent, sizeof(reply) - 1 - sent);
        if (n <= 0)
        {
            return 0;
        }
        sent += (size_t)n;
    }
    return 1;
}

static int http(void)
{
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t size = sizeof(addr);
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0 || bind(listener, (struct sockaddr*)&addr, size) || listen(listener, 1)
        || getsockname(listener, (struct sockaddr*)&addr, &size))
    {
        return 1;
    }
    pid_t child = fork();
    if (child < 0)
    {
        return 1;
    }
    if (!child)
    {
        close(listener);
        char url[64];
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/store", (unsigned)ntohs(addr.sin_port));
        execlp("curl", "curl", "-q", "--noproxy", "*", "-fsS", "--max-time", "20", url, (char*)NULL);
        _exit(127);
    }
    int connection = accept(listener, NULL, NULL);
    close(listener);
    int passed = connection >= 0 && serve(connection);
    close(connection);
    return finished(child, passed);
}

int main(int argc, char** argv)
{
    alarm(60);
    if (argc == 2 && !strcmp(argv[1], "curl"))
    {
        return http();
    }
    if (argc >= 3)
    {
        return terminal(argv + 1);
    }
    return 2;
}
