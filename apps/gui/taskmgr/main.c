/*
 * wltasks: the desktop task manager, an okgui client.
 *
 *   wltasks [--size WxH] [--font-size PX] [--font-dir DIR] [--interval MS] [--proc DIR]
 *
 * Lists the processes with their user, state, CPU share and memory, sampled
 * from /proc at most every --interval ms (2000; --proc reads another directory, for
 * tests), with the system's totals in the status bar. Ctrl+F searches name,
 * user and PID; Ctrl+1 to Ctrl+6 or a click on a title sorts. Delete or the
 * button asks and then ends the selected task (SIGTERM); one that has not
 * ended after three seconds is offered a forced end (SIGKILL), which
 * Shift+Delete asks for at once. Tasks this user may not signal, and PID 1,
 * are refused. Ctrl+G cycles CPUs, Ctrl+T toggles the tree, Ctrl+P stops
 * or continues a process and Ctrl+S opens Services. Ctrl+Q quits.
 *
 * Markers (scripts/test_desktop_apps.py; tests/desktop/reference.c replays
 * them):
 *   OK_TASKS ready window=WxH font=PX interval=MS language=0|1 title=HEX (1: Chinese)
 *   OK_TASKS io=kill pid=P signal=S result=E
 *   OK_TASKS ev=N key=... | button=... | wheel=... | motion ... | paste=... | sample=HEX | sample-parts=COUNT
 *   OK_TASKS frame=F events=N tasks=T shown=S selected=PID step=S focus=F digest=0x...
 *   OK_TASKS exit=0 | fail=STEP errno=E
 */
#define _GNU_SOURCE
#include "../control.h"
#include "gui.h"
#include "tasks.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <dirent.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct app
{
    gui_chrome chrome;
    tasks_app tasks;
    gui_window* window;
    const char* proc;
    unsigned events, drawn_events, requested_events;
    char drawn[96];
    int drawn_focus;

    struct
    {
        unsigned uid;
        char name[TASKS_USER];
    } users[16];

    int user_count;
    int interval, delay, private_frame;
    unsigned long long cpu_ticks;
    int have_ticks;
    unsigned char held[32];
    struct pw_call auth;
    uint64_t deadline;
};

static int fail(const char* step)
{
    gui_message("OK_TASKS fail=%s errno=%d\n", step, errno);
    return 1;
}

/* Read through the fields in use, including a split last line. */
static long read_text(const char* directory, const char* name, char* out, size_t capacity)
{
    char path[320];
    if (snprintf(path, sizeof(path), "%s/%s", directory, name) >= (int)sizeof(path))
    {
        return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    size_t used = 0;
    while (used + 1 < capacity)
    {
        ssize_t got = read(fd, out + used, capacity - 1 - used);
        if (got < 0 && errno == EINTR)
        {
            continue;
        }
        if (got < 0)
        {
            close(fd);
            return -1;
        }
        if (got == 0)
        {
            break;
        }
        used += (size_t)got;
        out[used] = 0;
        if (tasks_complete(name, out))
        {
            break;
        }
    }
    close(fd);
    out[used] = 0;
    return (long)used;
}

static const char* user_name(struct app* app, unsigned uid)
{
    for (int index = 0; index < app->user_count; ++index)
    {
        if (app->users[index].uid == uid)
        {
            return app->users[index].name;
        }
    }
    const int at = app->user_count < 16 ? app->user_count++ : 15;
    const struct passwd* entry = getpwuid(uid);
    app->users[at].uid = uid;
    snprintf(app->users[at].name, sizeof(app->users[at].name), "%u", uid);
    /* One word: the sample separates its fields with blanks. */
    if (entry && *entry->pw_name && !strpbrk(entry->pw_name, " \t\n"))
    {
        snprintf(app->users[at].name, sizeof(app->users[at].name), "%s", entry->pw_name);
    }
    return app->users[at].name;
}

/* Keep each write bounded even with all 256 names at their full length. */
static void report_sample(unsigned event, const tasks_snapshot* sample)
{
    enum
    {
        ROWS = 16,
        LINE = 256
    };

    static char hex[2 * ((ROWS + 1) * (LINE + 96) + TASKS_CPUS * 56) + 1];
    char line[LINE];
    int size = snprintf(
        line,
        sizeof(line),
        "T %llu %llu %llu %lu %lu\n",
        sample->uptime,
        sample->busy,
        sample->all,
        sample->total_kb,
        sample->free_kb
    );
    int index = 0, part = 0;
    do
    {
        size_t used = 0;
        if (!index)
        {
            if (size < 0 || (size_t)size >= sizeof(line))
            {
                goto failed;
            }
            gui_hex(hex, line, (size_t)size);
            used = (size_t)size;
            const tasks_totals* t = &sample->totals;
            size =
                snprintf(line, sizeof(line), "I %d %llu %d %llu\n", t->have_network, t->network, t->have_disk, t->disk);
            if (size < 0 || size >= 96)
            {
                goto failed;
            }
            gui_hex(hex + 2 * used, line, (size_t)size);
            used += (size_t)size;
            for (int cpu = 0; cpu < TASKS_CPUS; cpu++)
            {
                if (!t->all[cpu])
                {
                    continue;
                }
                size = snprintf(line, sizeof(line), "C %d %llu %llu\n", cpu, t->busy[cpu], t->all[cpu]);
                if (size < 0 || size >= 56)
                {
                    goto failed;
                }
                gui_hex(hex + 2 * used, line, (size_t)size);
                used += (size_t)size;
            }
        }
        for (int n = 0; n < ROWS && index < sample->count; ++n)
        {
            const tasks_row* row = &sample->rows[index++];
            size = snprintf(
                line,
                sizeof(line),
                "P %ld %ld %u %c %d %llu %llu %lu %s %s\n",
                row->pid,
                row->parent,
                row->uid,
                row->state,
                row->may,
                row->start,
                row->ticks,
                row->resident_kb,
                row->user,
                row->name
            );
            if (size < 0 || (size_t)size >= sizeof(line))
            {
                goto failed;
            }
            gui_hex(hex + 2 * used, line, (size_t)size);
            used += (size_t)size;
            size = snprintf(
                line,
                sizeof(line),
                "D %u %d %d %llu %llu\n",
                row->threads,
                row->files,
                row->have_io,
                row->read_bytes,
                row->write_bytes
            );
            if (size < 0 || size >= 96)
            {
                goto failed;
            }
            gui_hex(hex + 2 * used, line, (size_t)size);
            used += (size_t)size;
        }
        if (sample->count <= ROWS)
        {
            gui_report("OK_TASKS ev=%u sample=%s\n", event, hex);
            return;
        }
        ++part;
        gui_report("OK_TASKS part=%u index=%d bytes=%lu data=%s\n", event, part, (unsigned long)used, hex);
    } while (index < sample->count);
    gui_report("OK_TASKS ev=%u sample-parts=%d\n", event, part);
    return;
failed:
    gui_message("OK_TASKS fail=sample event=%u\n", event);
}

static int services(void* context, struct nc_status rows[NC_SERVICES])
{
    (void)context;
    char reply[NC_REPLY_BYTES + 1];
    int n = gui_control(NC_PATH, 1, NC_PREFIX "STATUS\n", reply, sizeof(reply));
    if (n < 0 || nc_response(reply, (size_t)n))
    {
        return -1;
    }
    struct nc_cursor in = {reply, (size_t)n, 0};
    if (nc_take(&in, NC_PREFIX "STATUS\n"))
    {
        return -1;
    }
    int count = 0;
    while (count < NC_SERVICES && !nc_take(&in, "SERVICE "))
    {
        if (nc_status_line(&in, &rows[count++], 1))
        {
            return -1;
        }
    }
    return count;
}

static enum pw_result change_service(void* context, const char* command, const gui_secret* secret)
{
    struct app* app = context;
    enum pw_result result = pw_control(&app->auth, command, secret);
    if (result == PW_WAITING)
    {
        if (gui_window_watch(app->window, app->auth.fd, POLLIN))
        {
            close(app->auth.fd);
            app->auth.fd = -1;
            return PW_UNCERTAIN;
        }
        app->deadline = gui_now_ms() + PW_TIMEOUT_MS;
    }
    return result;
}

static void ready(void* user, int fd, short events)
{
    (void)events;
    struct app* app = user;
    if (fd != app->auth.fd || fd < 0)
    {
        return;
    }
    enum pw_result result = gui_now_ms() >= app->deadline ? PW_UNCERTAIN : pw_read(&app->auth);
    if (result != PW_WAITING)
    {
        gui_window_unwatch(app->window, fd);
        close(fd);
        app->auth.fd = -1;
        tasks_control_result(&app->tasks, result);
        gui_window_redraw(app->window);
    }
}

static void details(struct app* app, tasks_row* row)
{
    char path[320], data[1024];
    snprintf(path, sizeof(path), "%ld/io", row->pid);
    if (read_text(app->proc, path, data, sizeof(data)) > 0)
    {
        const char *r = strstr(data, "read_bytes:"), *w = strstr(data, "write_bytes:");
        row->have_io = r && w && sscanf(r, "read_bytes: %llu", &row->read_bytes) == 1
                       && sscanf(w, "write_bytes: %llu", &row->write_bytes) == 1;
    }
    snprintf(path, sizeof(path), "%.250s/%ld/fd", app->proc, row->pid);
    DIR* files = opendir(path);
    if (files)
    {
        int count = 0;
        for (struct dirent* e; (e = readdir(files));)
        {
            if (e->d_name[0] >= '0' && e->d_name[0] <= '9')
            {
                count++;
            }
        }
        closedir(files);
        row->files = count;
    }
}

static int traffic_bytes(const char* path, unsigned long long* total)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
    {
        return 0;
    }
    ssize_t n = read(fd, total, sizeof(*total));
    close(fd);
    return n == (ssize_t)sizeof(*total);
}

static void sample(struct app* app)
{
    static char data[16384];
    static tasks_snapshot next;
    uint64_t before = gui_now_ms();
    unsigned long long process_us = 0;
    next.count = 0;
    next.totals = (tasks_totals){0};
    unsigned long long busy = 0, all = 0;
    unsigned long total = 0, available = 0;
    double uptime = 0;
    if (read_text(app->proc, "stat", data, sizeof(data)) > 0)
    {
        tasks_parse_cpu(data, &busy, &all);
        tasks_parse_processors(data, &next.totals);
    }
    if (read_text(app->proc, "net/dev", data, sizeof(data)) > 0)
    {
        tasks_parse_traffic(data, 0, &next.totals);
    }
    if (read_text(app->proc, "diskstats", data, sizeof(data)) > 0)
    {
        tasks_parse_traffic(data, 1, &next.totals);
    }
    if (!strcmp(app->proc, "/proc"))
    {
        if (!next.totals.have_network)
        {
            next.totals.have_network = traffic_bytes("/dev/net-traffic", &next.totals.network);
        }
        if (!next.totals.have_disk)
        {
            next.totals.have_disk = traffic_bytes("/dev/blk-traffic", &next.totals.disk);
        }
    }
    if (read_text(app->proc, "meminfo", data, sizeof(data)) > 0)
    {
        tasks_parse_memory(data, &total, &available);
    }
    if (read_text(app->proc, "uptime", data, sizeof(data)) > 0)
    {
        uptime = strtod(data, NULL);
    }
    next.uptime = (unsigned long long)(uptime * 100 + 0.5);
    next.busy = busy;
    next.all = all;
    next.total_kb = total;
    next.free_kb = available;
    const unsigned long page_kb = (unsigned long)sysconf(_SC_PAGESIZE) / 1024;
    pid_t self = getpid();
    DIR* directory = opendir(app->proc);
    for (struct dirent* entry; next.count < TASKS_MAX && directory && (entry = readdir(directory));)
    {
        if (entry->d_name[0] < '1' || entry->d_name[0] > '9')
        {
            continue;
        }
        char path[300];
        struct stat status;
        tasks_row row;
        snprintf(path, sizeof(path), "%.32s/stat", entry->d_name);
        /* A process that ends meanwhile is left out. */
        const long length = read_text(app->proc, path, data, sizeof(data));
        snprintf(path, sizeof(path), "%.200s/%.32s", app->proc, entry->d_name);
        if (length <= 0 || stat(path, &status) || tasks_parse_stat(data, (size_t)length, page_kb, &row))
        {
            continue;
        }
        const int may = row.pid > 1 && kill((pid_t)row.pid, 0) == 0;
        row.may = may && row.pid != self;
        if (row.pid == self && !strcmp(app->proc, "/proc"))
        {
            /* Includes the previous paint and any dispatch between samples. */
            if (app->have_ticks && row.ticks >= app->cpu_ticks)
            {
                process_us = (row.ticks - app->cpu_ticks) * 10000;
            }
            app->cpu_ticks = row.ticks;
            app->have_ticks = 1;
        }
        if (row.pid == app->tasks.selected)
        {
            details(app, &row);
        }
        row.uid = status.st_uid;
        const char* user = user_name(app, row.uid);
        memcpy(row.user, user, strlen(user) + 1);
        /* The replay parser consumes whitespace before the name. */
        size_t spaces = strspn(row.name, " ");
        if (spaces)
        {
            memmove(row.name, row.name + spaces, strlen(row.name + spaces) + 1);
        }
        next.rows[next.count++] = row;
    }
    if (directory)
    {
        closedir(directory);
    }
    gui_damage changed = {0};
    tasks_apply(&app->tasks, &next, &changed);
    if (gui_reporting())
    {
        report_sample(++app->events, &next);
    }
    uint64_t elapsed = (gui_now_ms() - before + 1) * 1000;
    app->delay = tasks_interval(app->interval, process_us > elapsed ? process_us : elapsed, 1);
    app->tasks.ui.dirty = 0;
    if (changed.count)
    {
        app->requested_events = app->events;
        gui_window_damage(app->window, &changed);
    }
    else
    {
        gui_report("OK_TASKS unchanged=%u drawn=%u\n", app->events, app->requested_events);
    }
}

static int real_kill(void* context, long pid, unsigned long long start, int signal)
{
    struct app* app = context;
    char name[48], data[1024];
    tasks_row row;
    snprintf(name, sizeof(name), "%ld/stat", pid);
    /* The PID may name another process since the sample. */
    const long length = read_text(app->proc, name, data, sizeof(data));
    int error = 0;
    if (length <= 0 || tasks_parse_stat(data, (size_t)length, 1, &row) || row.start != start)
    {
        error = ESRCH;
    }
    else if (pid <= 1)
    {
        error = EPERM;
    }
    else if (kill((pid_t)pid, signal))
    {
        error = errno;
    }
    gui_operation_error("OK_TASKS", "kill", error);
    gui_report("OK_TASKS io=kill pid=%ld signal=%d result=%d\n", pid, signal, error);
    return error;
}

static void after_event(struct app* app)
{
    if (app->tasks.quit)
    {
        gui_window_quit(app->window, 0);
    }
    else if (app->tasks.resample)
    {
        sample(app);
    }
    else if (app->tasks.ui.dirty)
    {
        app->requested_events = app->events;
        gui_window_redraw(app->window);
    }
    else
    {
        gui_report("OK_TASKS unchanged=%u drawn=%u\n", app->events, app->requested_events);
    }
}

static void key(void* user, const gui_key* key_event)
{
    struct app* app = user;
    unsigned code = key_event->code % 256, bit = 1u << (code % 8);
    if (app->tasks.authorizing && key_event->pressed)
    {
        app->held[code / 8] |= (unsigned char)bit;
    }
    int private = app->tasks.authorizing || (app->held[code / 8] & bit);
    if (!key_event->pressed)
    {
        app->held[code / 8] &= (unsigned char)~bit;
    }
    if (!private)
    {
        gui_report(
            "OK_TASKS ev=%u key=%u mods=%u pressed=%d\n",
            ++app->events,
            key_event->code,
            key_event->mods,
            key_event->pressed
        );
    }
    tasks_key(&app->tasks, key_event);
    after_event(app);
}

static void focus(void* user, int focused)
{
    struct app* app = user;
    if (focused == app->chrome.focused)
    {
        return;
    }
    if (!focused)
    {
        gui_secret_clear(&app->tasks.secret);
    }
    app->chrome.focused = focused;
    gui_window_set_timer(app->window, tasks_interval(app->delay, 0, focused));
    gui_window_redraw(app->window);
}

static void pointer_cancel(void* user)
{
    struct app* app = user;
    gui_report("OK_TASKS ev=%u cancel\n", ++app->events);
    gui_ui_pointer_cancel(&app->tasks.ui);
    after_event(app);
}

static void pointer_button(void* user, int x, int y, uint32_t button, int pressed)
{
    struct app* app = user;
    gui_report("OK_TASKS ev=%u button=%u pressed=%d x=%d y=%d\n", ++app->events, button, pressed, x, y);
    if (button == 0x110u && pressed && gui_chrome_hit(app->tasks.width, x, y) == GUI_CHROME_MINIMIZE)
    {
        gui_window_minimize(app->window);
    }
    tasks_pointer_button(&app->tasks, x, y, button, pressed);
    after_event(app);
}

static void pointer_motion(void* user, int x, int y)
{
    struct app* app = user;
    if (app->tasks.ui.drag < 0)
    {
        return;
    }
    gui_report("OK_TASKS ev=%u motion x=%d y=%d\n", ++app->events, x, y);
    tasks_pointer_motion(&app->tasks, x, y);
    after_event(app);
}

static void wheel(void* user, int x, int y, int steps)
{
    struct app* app = user;
    gui_report("OK_TASKS ev=%u wheel=%d x=%d y=%d\n", ++app->events, steps, x, y);
    tasks_wheel(&app->tasks, x, y, steps);
    after_event(app);
}

static int copy_text(void* context, const char* text, size_t length)
{
    int result = gui_window_copy(context, text, length);
    gui_report("OK_TASKS copy result=%d\n", result ? errno : 0);
    return result;
}

/* An entry takes at most GUI_ENTRY_LIMIT bytes, so a longer paste is cut
 * before it is reported and replayed. */
static void paste(void* user, const char* text, size_t length, int error)
{
    struct app* app = user;
    if (error || app->tasks.services)
    {
        return; /* nothing to paste: the field stays */
    }
    if (length > GUI_ENTRY_LIMIT)
    {
        length = gui_cluster_floor(text, length, GUI_ENTRY_LIMIT);
    }
    if (gui_reporting())
    {
        static char hex[2 * GUI_ENTRY_LIMIT + 1];
        gui_hex(hex, text, length);
        gui_report(
            "OK_TASKS ev=%u paste=%s bytes=%lu fnv=0x%08x\n",
            ++app->events,
            length ? hex : "-",
            (unsigned long)length,
            gui_fnv1a(text, length)
        );
    }
    tasks_paste(&app->tasks, text, length);
    after_event(app);
}

static void timer(void* user)
{
    struct app* app = user;
    if (app->tasks.services)
    {
        if (app->tasks.waiting)
        {
            ready(app, app->auth.fd, 0);
        }
        else if (!app->tasks.authorizing)
        {
            tasks_refresh_services(&app->tasks);
            gui_window_redraw(app->window);
        }
        return;
    }
    sample(app);
    gui_window_set_timer(app->window, tasks_interval(app->delay, 0, app->chrome.focused));
}

static void draw(void* user, gui_canvas* canvas)
{
    struct app* app = user;
    tasks_draw(&app->tasks, canvas);
    app->private_frame = app->tasks.authorizing;
    if (!gui_reporting())
    {
        return;
    }
    app->drawn_events = app->events;
    app->drawn_focus = app->chrome.focused;
    snprintf(
        app->drawn,
        sizeof(app->drawn),
        "tasks=%d shown=%d selected=%ld step=%d",
        app->tasks.count,
        app->tasks.shown_count,
        app->tasks.selected,
        (int)app->tasks.step
    );
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    struct app* app = user;
    if (app->private_frame)
    {
        return;
    }
    gui_report(
        "OK_TASKS frame=%u events=%u %s focus=%d digest=0x%08x\n",
        frame,
        app->drawn_events,
        app->drawn,
        app->drawn_focus,
        digest
    );
}

static void close_request(void* user)
{
    struct app* app = user;
    gui_window_quit(app->window, 0);
}

int main(int argc, char** argv)
{
    static struct app app;
    int width = 600, height = 420 + GUI_CONTENT_Y, size = 14, interval = 2000;
    const char* font_dir = NULL;
    app.proc = "/proc";
    for (int index = 1; index < argc; ++index)
    {
        if (!strcmp(argv[index], "--size") && index + 1 < argc)
        {
            if (sscanf(argv[++index], "%dx%d", &width, &height) != 2)
            {
                return 2;
            }
        }
        else if (!strcmp(argv[index], "--font-size") && index + 1 < argc)
        {
            size = atoi(argv[++index]);
        }
        else if (!strcmp(argv[index], "--font-dir") && index + 1 < argc)
        {
            font_dir = argv[++index];
        }
        else if (!strcmp(argv[index], "--interval") && index + 1 < argc)
        {
            interval = atoi(argv[++index]);
        }
        else if (!strcmp(argv[index], "--proc") && index + 1 < argc)
        {
            app.proc = argv[++index];
        }
        else
        {
            fprintf(
                stderr,
                "usage: wltasks [--size WxH] [--font-size PX] [--font-dir DIR] [--interval MS] "
                "[--proc DIR]\n"
            );
            return 2;
        }
    }
    if (interval < 100)
    {
        interval = 100;
    }
    const char* name = gui_display_name("tasks", "Task Manager");
    gui_fontset* fonts = gui_chrome_open_app(&app.chrome, font_dir, name, GUI_FACE_UI, size);
    if (!fonts)
    {
        return fail("fonts");
    }
    app.auth.fd = -1;
    app.interval = app.delay = interval;
    tasks_io io = {
        .kill = real_kill,
        .context = &app,
        .services = services,
        .control = change_service,
        .administrator = !geteuid()
    };
    if (tasks_init(&app.tasks, fonts, &app.chrome, &io, width, height))
    {
        errno = ENOMEM;
        return fail("init");
    }
    gui_window_handlers handlers = {
        .widgets = &app.tasks.ui,
        .ready = ready,
        .draw = draw,
        .key = key,
        .pointer_button = pointer_button,
        .pointer_cancel = pointer_cancel,
        .wheel = wheel,
        .pointer_motion = pointer_motion,
        .presented = presented,
        .close = close_request,
        .timer = timer,
        .focus = focus,
        .paste = paste
    };
    app.window = gui_window_open(name, "org.obfuscationos.tasks", width, height, &handlers, &app);
    if (!app.window)
    {
        return fail("window");
    }
    app.tasks.ui.clipboard = gui_window_clipboard(app.window);
    app.tasks.ui.clipboard.copy = copy_text;
    char title[260];
    const size_t title_length = strlen(name) < 128 ? strlen(name) : 128;
    gui_hex(title, name, title_length);
    gui_report(
        "OK_TASKS ready window=%dx%d font=%d interval=%d language=%d title=%s\n",
        width,
        height,
        size,
        interval,
        gui_names_locale() == GUI_LOCALE_ZH,
        title
    );
    sample(&app);
    gui_window_set_timer(app.window, app.delay);
    int status = gui_window_run(app.window);
    const int ended = status && errno == ENXIO; /* the desktop, not this program */
    if (status && !ended)
    {
        fail("dispatch");
    }
    if (app.auth.fd >= 0)
    {
        close(app.auth.fd);
    }
    gui_window_close(app.window);
    tasks_free(&app.tasks);
    gui_chrome_close(&app.chrome);
    gui_report("OK_TASKS exit=%d\n", status);
    return status;
}
