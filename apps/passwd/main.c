#define _GNU_SOURCE
#include "client.h"

#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>
#include <termios.h>

static volatile sig_atomic_t stopped;

static void stop(int number)
{
    stopped = number;
}

static int settings(const struct termios* mode)
{
    int result;
    while ((result = tcsetattr(STDIN_FILENO, TCSAFLUSH, mode)) < 0 && errno == EINTR)
    {
    }
    return result;
}

/* Keep canonical editing and the terminal's hidden-line protection. */
static int ask(gui_secret* field, const char* prompt)
{
    unsigned char line[GUI_SECRET_MAX + 2];
    struct pollfd input = {.fd = STDIN_FILENO, .events = POLLIN};
    fputs(prompt, stderr);
    int ready = 0;
    while (!stopped && !(ready = poll(&input, 1, 250)))
    {
    }
    ssize_t n = ready > 0 && !stopped ? read(input.fd, line, sizeof(line)) : -1;
    fputc('\n', stderr);
    int valid = n > 1 && line[n - 1] == '\n' && (size_t)n - 1 <= sizeof(field->bytes);
    if (valid)
    {
        field->length = (size_t)n - 1;
        memcpy(field->bytes, line, field->length);
    }
    else if (n == (ssize_t)sizeof(line) || (n == 1 && line[0] == '\n'))
    {
        fprintf(stderr, "%s\n", pw_message(PW_POLICY));
    }
    gui_wipe(line, sizeof(line));
    return valid;
}

static int change(const char* name)
{
    struct termios before;
    if (tcgetattr(STDIN_FILENO, &before) < 0)
    {
        fputs(gui_text("passwd needs a terminal.\n", "passwd 需要终端。\n"), stderr);
        return 1;
    }
    struct termios quiet = before;
    quiet.c_lflag = (quiet.c_lflag | ICANON) & ~(tcflag_t)(ECHO | ECHONL | ISIG);
    quiet.c_iflag |= ICRNL;
    quiet.c_cc[VEOF] = 3;
    quiet.c_cc[VEOL] = 4;
    if (settings(&quiet) < 0)
    {
        return 1;
    }
    gui_secret fields[3] = {0};
    int complete = (name || ask(&fields[0], gui_text("Current password: ", "当前口令：")))
                   && ask(&fields[1], gui_text("New password: ", "新口令："))
                   && ask(&fields[2], gui_text("Repeat new password: ", "再次输入新口令："));
    int restored = settings(&before) == 0;
    struct pw_call call;
    enum pw_result result = complete && restored && !stopped ? pw_start(&call, name, fields) : PW_FAILED;
    gui_wipe(fields, sizeof(fields));
    if (result == PW_WAITING)
    {
        fprintf(stderr, "%s\n", pw_message(result));
        struct pollfd reply = {.fd = call.fd, .events = POLLIN};
        do
        {
            result = !stopped && poll(&reply, 1, PW_TIMEOUT_MS) > 0 ? pw_read(&call) : PW_UNCERTAIN;
        } while (result == PW_WAITING);
        close(call.fd);
    }
    if (complete || !restored)
    {
        fprintf(stderr, "%s\n", pw_message(result));
    }
    return result != PW_CHANGED;
}

int main(int argc, char** argv)
{
    if (argc > 2 || (argc == 2 && (geteuid() || !*argv[1] || *argv[1] == '-')))
    {
        fputs(gui_text("Usage: passwd or admin passwd NAME\n", "用法：passwd 或 admin passwd NAME\n"), stderr);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    const int ends[] = {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGTSTP};
    struct sigaction action = {.sa_handler = stop};
    sigemptyset(&action.sa_mask);
    for (size_t i = 0; i < sizeof(ends) / sizeof(ends[0]); ++i)
    {
        if (sigaction(ends[i], &action, NULL) < 0)
        {
            return 1;
        }
    }
    int result = change(argc == 2 ? argv[1] : NULL);
    if (stopped)
    {
        signal(stopped, SIG_DFL);
        raise(stopped);
    }
    return result;
}
