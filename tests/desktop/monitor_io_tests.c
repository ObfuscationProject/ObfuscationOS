/* Real local sockets and a small, private home directory. */
#define _GNU_SOURCE
#include "../../apps/gui/clock/schedule.h"
#include "desktop.h"
#include "notify.h"
#include "programs.h"
#include "shell.h"
#include "system.h"

#include <errno.h>

#include <assert.h>

enum
{
    SURFACE_INBOX,
    SURFACE_CONFIRM
};

struct desktop
{
    gui_shell* shell;
    clock_request request;
    int note_listener, note_fd, note_pid, note_action, lookup;
    char note_line[176], note_body[160];
    size_t note_used;
    uint64_t note_deadline;
    struct sockaddr_un notify_address;

    struct
    {
        gui_layer* layer;
    } surfaces[2];

    pg_table programs;
    dk_inbox inbox;
};

static int posted, panel, watches;
static uint64_t now;

uint64_t gui_now_ms(void)
{
    return now;
}

int gui_shell_watch(gui_shell* shell, int fd, short events)
{
    assert(fd >= 0 && events == POLLIN);
    watches++;
    return 0;
}

void gui_shell_unwatch(gui_shell* shell, int fd)
{
    assert(watches > 0);
    watches--;
}

static int ending(struct desktop* d)
{
    return 0;
}

static void schedule(struct desktop* d)
{
    assert(d->note_fd >= 0);
}

static void open_popup(struct desktop* d, int kind)
{
    assert(kind == SURFACE_INBOX);
    panel++;
}

static void post_program(struct desktop* d, int entry)
{
    assert(entry == 3 && d->note_action && !strcmp(d->note_body, "Ready"));
    posted++;
}

static int model_peer(int fd, int level, int option, void* result, socklen_t* size)
{
    assert(level == SOL_SOCKET && option == SO_PEERCRED && *size == sizeof(struct ucred));
    int status = getsockopt(fd, level, option, result, size);
    if (status < 0 && errno == EPERM)
    {
        puts("peer query restricted, using model credentials");
        *(struct ucred*)result = (struct ucred){.uid = geteuid(), .pid = getpid(), .gid = getegid()};
        return 0;
    }
    assert(!status);
    return status;
}

static void clock_reply(struct desktop* d, int entry)
{
    assert(0);
}

#define getsockopt model_peer
#include "notification_service.h"
#undef getsockopt

static void messages(void)
{
    static struct desktop d;
    char cwd[256];
    assert(getcwd(cwd, sizeof(cwd)) && !setenv("XDG_RUNTIME_DIR", cwd, 1));
    errno = 0;
    note_listen(&d);
    int bound = d.note_listener >= 0;
    if (!bound)
    {
        assert(errno == EPERM);
        puts("socket bind restricted, using connected pairs");
    }
    assert(watches == bound);
    assert(gui_notify("Ready\nsender=admin", 1) < 0);
    for (int i = 0; i < 3; i++)
    {
        if (i == 1)
        {
            d.programs.count = 1;
            d.programs.children[0] = (pg_child){.pid = getpid(), .entry = 3};
        }
        if (bound)
        {
            if (i == 2)
            {
                assert(gui_notify_key(&(gui_key){.code = 49, .pressed = 1, .mods = GUI_MOD_CTRL | GUI_MOD_ALT}));
            }
            else
            {
                assert(!gui_notify("Ready", 1));
            }
            note_accept(&d);
        }
        else
        {
            int pair[2];
            assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
            const char* line = i == 2 ? "OKNOTE1 PANEL\n" : "OKNOTE1 O Ready\n";
            assert(write(pair[0], line, strlen(line)) == (ssize_t)strlen(line));
            close(pair[0]);
            note_peer(&d, pair[1]);
        }
        assert(posted == (i > 0) && panel == (i == 2) && d.note_fd < 0 && d.note_pid == getpid() && watches == bound);
    }
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    assert(write(pair[0], "OKNOTE1 ", 8) == 8);
    note_peer(&d, pair[1]);
    assert(d.note_fd >= 0 && d.note_deadline == 500 && watches == bound + 1);
    now = 500;
    assert(write(pair[0], "O Ready\n", 8) == 8);
    note_read(&d);
    assert(posted == 1 && d.note_fd < 0 && watches == bound);
    close(pair[0]);
    if (bound)
    {
        close(d.note_listener);
        assert(!unlink(d.notify_address.sun_path));
    }
}

static void storage(void)
{
    assert(!mkdir("home", 0700) && !mkdir("home/sub", 0700));
    const char* paths[] = {"home/a.txt", "home/sub/b.png", "home/c"};
    for (int i = 0; i < 3; i++)
    {
        int fd = open(paths[i], O_WRONLY | O_CREAT | O_EXCL, 0600);
        assert(fd >= 0 && write(fd, "123", i + 1) == i + 1);
        close(fd);
    }
    assert(!symlink("../", "home/sub/link"));
    struct usage full = {.left = 100}, small = {.left = 1};
    home_usage(open("home", O_RDONLY | O_DIRECTORY), 5, &full);
    home_usage(open("home", O_RDONLY | O_DIRECTORY), 5, &small);
    assert(!full.partial && small.partial && full.bytes[0] == 2 && full.bytes[1] == 1 && full.bytes[2] == 3);
    assert(gui_use_logs("/home/file.log", 0, 1) && !gui_use_logs("/home/file.log", 1, 0));
    assert(gui_use_logs("a.txt", 1, 0) && !gui_use_logs("a.log/text", 0, 1));
}

int main(void)
{
    messages();
    storage();
    puts("desktop notification socket and file controls passed");
}
