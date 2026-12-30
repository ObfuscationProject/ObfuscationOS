/* wlviewer [--size WxH] [--font-dir DIR] [PICTURE] */
#define _GNU_SOURCE
#include "access.h"
#include "filejob.h"
#include "filewatch.h"
#include "recent.h"
#include "viewer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct request
{
    char path[VIEWER_PATH];
    char* bytes;
    image picture;
    gui_file_watch watch;
    int direction, advance, result;
    atomic_int* cancelled;
} request;

typedef struct app
{
    gui_chrome chrome;
    viewer view;
    gui_file_job job;
    gui_io_queue queue;
    request work, candidate;
    atomic_int cancelled;
    unsigned events, drawn, cols, rows;
    int focus, turns, zoom;
    gui_file_watch watch;
    int timed, reload, reduced;
} app;

static void decode(void* context)
{
    request* r = context;
    if (r->advance)
    {
        r->result = image_next(&r->picture);
        return;
    }
    if (r->direction && !viewer_neighbor(r->path, r->direction, r->cancelled))
    {
        r->result = 0;
        return;
    }
    gui_watch_open(&r->watch, r->path, 0, IN_MOVED_TO | IN_CREATE | IN_CLOSE_WRITE);
    image_free(&r->picture);
    free(r->bytes);
    r->bytes = NULL;
    size_t n = 0;
    r->result = gui_read_file(r->path, IMAGE_FILE_LIMIT, &r->bytes, &n) || (r->direction && atomic_load(r->cancelled))
                        || image_decode(&r->picture, r->bytes, n)
                    ? -1
                    : 1;
    if (!r->picture.animation)
    {
        free(r->bytes);
        r->bytes = NULL;
    }
}

static void start(app* a, int advance, int direction)
{
    request* r = &a->work;
    if (direction)
    {
        /* Leave the current animation and its input alive until the scan wins. */
        atomic_store(&a->cancelled, 0);
        r = &a->candidate;
        *r = (request){.cancelled = &a->cancelled, .watch.fd = -1};
        strcpy(r->path, a->view.path);
    }
    r->advance = advance;
    r->direction = direction;
    a->timed = 0;
    gui_window_set_timer(a->chrome.window, gui_exit_pipe[0] < 0 ? 100 : 0);
    if (!advance)
    {
#ifdef OK_GUI_NATIVE
        a->reduced = gui_access_read() & GUI_LESS_MOTION;
#endif
        a->view.message = gui_text("Loading…", "正在加载…");
    }
    /* Never fall back to decoding on the window thread. */
    if (a->queue.submit(a->queue.context, (gui_io_work){.run = decode, .data = r}))
    {
        a->view.message = gui_text("Cannot load picture. Try Next.", "无法加载图片。请试试下一张。");
    }
    gui_window_redraw(a->chrome.window);
}

static void update(app* a)
{
    viewer* v = &a->view;
    if (v->quit || v->navigate)
    {
        atomic_store(&a->cancelled, 1);
    }
    if (v->quit)
    {
        gui_window_quit(a->chrome.window, 0);
        return;
    }
    if (v->navigate && !a->job.work.run)
    {
        int direction = v->navigate;
        v->navigate = 0;
        start(a, 0, direction);
    }
    else if (a->reload && !a->job.work.run)
    {
        a->reload = 0;
        start(a, 0, 0);
    }
    else
    {
        gui_window_redraw(a->chrome.window);
    }
}

static void animate(app* a, unsigned delay)
{
    if (delay && !a->reduced)
    {
        a->timed = 1;
        gui_window_set_timer(a->chrome.window, delay);
    }
}

static void completed(app* a)
{
    viewer* v = &a->view;
    request* r = &a->work;
    if (a->job.work.data == &a->candidate)
    {
        request* candidate = &a->candidate;
        if (atomic_load(&a->cancelled))
        {
            if (candidate->watch.fd >= 0)
            {
                close(candidate->watch.fd);
            }
            image_free(&candidate->picture);
            free(candidate->bytes);
            return;
        }
        if (candidate->result)
        {
            image_free(&r->picture);
            free(r->bytes);
            *r = *candidate;
        }
        else
        {
            r->advance = r->result = 0;
        }
    }
    if (!r->advance)
    {
        if (r->result)
        {
            gui_watch_stop(&a->watch, a->chrome.window);
            a->watch = r->watch;
            gui_watch_attach(&a->watch, a->chrome.window);
            a->reload = 0;
        }
        v->message = NULL;
    }
    if (r->result < 0)
    {
        v->message = gui_text("Cannot read picture or file too large", "无法读取图片或文件过大");
        image_free(&v->picture);
        strcpy(v->path, r->path);
    }
    else if (!r->result)
    {
        if (!r->advance)
        {
            v->message = gui_text("No other pictures. Open one in Files.", "没有其他图片。请从文件管理器打开图片。");
            /* The picture stays, so its animation does too. */
            animate(a, r->picture.delay_ms);
        }
    }
    else
    {
        image frame = r->picture;
        if (frame.animation)
        {
            size_t size = frame.cols * frame.rows * sizeof(*frame.pixels);
            frame.animation = NULL;
            frame.pixels = malloc(size);
            if (!frame.pixels)
            {
                v->message = gui_text("Out of memory", "内存不足");
                return;
            }
            memcpy(frame.pixels, r->picture.pixels, size);
        }
        else
        {
            r->picture = (image){0};
        }
        image_free(&v->picture);
        v->picture = frame;
        strcpy(v->path, r->path);
        if (!r->advance)
        {
#ifdef OK_GUI_NATIVE
            struct gui_recent list;
            gui_recent_list("viewer", &list, r->path);
#endif
            v->turns = 0;
            viewer_command(v, FIT);
        }
        animate(a, frame.delay_ms);
    }
    gui_report("OK_VIEWER ev=%u tick\n", ++a->events);
}

static void close_request(void* user)
{
    app* a = user;
    atomic_store(&a->cancelled, 1);
    gui_window_quit(a->chrome.window, 0);
}

static void ready(void* user, int fd, short events)
{
    app* a = user;
    if (gui_file_exit_requested(fd))
    {
        close_request(a);
        return;
    }
    if (fd == a->watch.fd)
    {
        unsigned changes = gui_watch_read(&a->watch, events);
        if (changes & GUI_WATCH_LOST)
        {
            gui_watch_stop(&a->watch, a->chrome.window);
        }
        if (changes)
        {
            a->reload = 1;
            update(a);
        }
        return;
    }
    if (gui_file_finished(&a->job, fd, events))
    {
        completed(a);
        update(a);
    }
}

static void timer(void* user)
{
    app* a = user;
    if (gui_file_exit_requested(-1))
    {
        close_request(a);
        return;
    }
    if (a->timed && !a->job.work.run)
    {
        start(a, 1, 0);
    }
}

/* A navigation notice must not cover the picture once the user returns to it.
 * Keep the loading message and any error that is all we have to show. */
static void uncover(app* a)
{
    if (a->view.picture.pixels && (!a->job.work.run || (a->job.work.data == &a->work && a->work.advance)))
    {
        a->view.message = NULL;
    }
}

static void key(void* user, const gui_key* k)
{
    app* a = user;
    if (k->pressed == 1)
    {
        uncover(a);
    }
    gui_report("OK_VIEWER ev=%u key=%u mods=%u pressed=%d\n", ++a->events, k->code, k->mods, k->pressed);
    viewer_key(&a->view, k);
    update(a);
}

static void button(void* user, int x, int y, uint32_t b, int pressed)
{
    app* a = user;
    gui_report("OK_VIEWER ev=%u button=%u pressed=%d x=%d y=%d\n", ++a->events, b, pressed, x, y);
    if (b == 0x110 && pressed && gui_chrome_hit(a->view.width, x, y) == GUI_CHROME_MINIMIZE)
    {
        gui_window_minimize(a->chrome.window);
    }
    if (b == 0x110 && pressed)
    {
        uncover(a);
    }
    viewer_button(&a->view, x, y, b, pressed);
    update(a);
}

static void motion(void* user, int x, int y)
{
    app* a = user;
    if (!a->view.dragging)
    {
        return;
    }
    gui_report("OK_VIEWER ev=%u motion x=%d y=%d\n", ++a->events, x, y);
    viewer_motion(&a->view, x, y);
    update(a);
}

static void cancel(void* user)
{
    app* a = user;
    gui_report("OK_VIEWER ev=%u cancel\n", ++a->events);
    viewer_cancel(&a->view);
    update(a);
}

static void wheel(void* user, int x, int y, int steps)
{
    app* a = user;
    uncover(a);
    gui_report("OK_VIEWER ev=%u wheel=%d x=%d y=%d\n", ++a->events, steps, x, y);
    viewer_wheel(&a->view, x, y, steps);
    update(a);
}

static void focus(void* user, int focused)
{
    app* a = user;
    a->chrome.focused = focused;
#ifdef OK_GUI_NATIVE
    if (focused)
    {
        a->reduced = gui_access_read() & GUI_LESS_MOTION;
        if (a->reduced && a->timed)
        {
            gui_window_set_timer(a->chrome.window, gui_exit_pipe[0] < 0 ? 100 : 0);
            a->timed = 0;
        }
        else if (!a->timed && !a->job.work.run)
        {
            animate(a, a->view.picture.delay_ms);
        }
    }
#endif
    gui_window_redraw(a->chrome.window);
}

static void draw(void* user, gui_canvas* c)
{
    app* a = user;
    viewer_draw(&a->view, c);
    a->drawn = a->events;
    a->focus = a->chrome.focused;
    a->cols = a->view.picture.width;
    a->rows = a->view.picture.height;
    a->turns = a->view.turns;
    a->zoom = a->view.zoom;
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    app* a = user;
    gui_report(
        "OK_VIEWER frame=%u events=%u image=%ux%u turns=%d zoom=%d focus=%d digest=0x%08x\n",
        frame,
        a->drawn,
        a->cols,
        a->rows,
        a->turns,
        a->zoom,
        a->focus,
        digest
    );
}

int main(int argc, char** argv)
{
    static app a;
    gui_best_effort_messages();
    const char *dir = NULL, *path = NULL;
    int w = 560, h = 400 + GUI_CONTENT_Y;
    for (int i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "--font-dir") && i + 1 < argc)
        {
            dir = argv[++i];
        }
        else if (!strcmp(argv[i], "--size") && i + 1 < argc)
        {
            if (sscanf(argv[++i], "%dx%d", &w, &h) != 2 || w < 300 || h < 180 || w > 4096 || h > 4096)
            {
                return 2;
            }
        }
        else if (!path && argv[i][0] != '-')
        {
            path = argv[i];
        }
        else
        {
            return 2;
        }
    }
    if (path && strlen(path) >= VIEWER_PATH)
    {
        return 2;
    }
    const char* name = gui_display_name("viewer", "Picture Viewer");
    if (!gui_chrome_open_app(&a.chrome, dir, name, GUI_FACE_UI, 14) || viewer_init(&a.view, &a.chrome, w, h))
    {
        return 1;
    }
    strcpy(a.view.path, path ? path : "");
    strcpy(a.work.path, a.view.path);
    gui_window_handlers handlers = {
        .widgets = &a.view.ui,
        .draw = draw,
        .ready = ready,
        .timer = timer,
        .key = key,
        .pointer_button = button,
        .pointer_motion = motion,
        .pointer_cancel = cancel,
        .wheel = wheel,
        .presented = presented,
        .focus = focus,
        .close = close_request
    };
    gui_window* window = gui_window_open(name, "org.obfuscationos.viewer", w, h, &handlers, &a);
    if (!window)
    {
        return 1;
    }
    a.chrome.window = window;
    if (gui_file_watch_exit(window))
    {
        return 1;
    }
    a.queue = gui_file_queue(&a.job, window, NULL, NULL);
    if (gui_reporting())
    {
        char file[VIEWER_PATH * 2 + 1], title[sizeof(a.chrome.name) * 2 + 1];
        gui_hex(file, a.view.path, strlen(a.view.path));
        gui_hex(title, a.chrome.name, strlen(a.chrome.name));
        gui_report(
            "OK_VIEWER ready window=%dx%d font=14 path=%s language=%d title=%s\n",
            w,
            h,
            file,
            gui_names_locale() == GUI_LOCALE_ZH,
            title
        );
    }
    a.watch.fd = -1;
    start(&a, 0, !path);

    int status = gui_window_run(window);
    if (status && errno == ENXIO)
    {
        status = 0;
    }
    /* A disposable read can outlive the window. Its storage is static. */
    if (a.job.work.run)
    {
        atomic_store(&a.cancelled, 1);
        gui_file_stop(&a.job);
    }
    else
    {
        image_free(&a.work.picture);
        free(a.work.bytes);
    }
    gui_watch_stop(&a.watch, window);
    gui_window_close(window);
    image_free(&a.view.picture);
    gui_ui_free(&a.view.ui);
    gui_chrome_close(&a.chrome);
    gui_report("OK_VIEWER exit=%d\n", status);
    return status;
}
