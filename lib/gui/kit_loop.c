#include "kit_internal.h"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <string.h>

void kit_changed(ak_app* app)
{
    app->ui.dirty = 1;
    if (app->window)
    {
        gui_window_redraw(app->window);
    }
}

static void schedule(ak_app* app)
{
    if (!app->window)
    {
        return;
    }
    uint64_t now = gui_now_ms();
    int delay = 0;
    for (int i = 0; i < KIT_TIMERS; ++i)
    {
        struct kit_timer* t = &app->timers[i];
        if (!t->tick)
        {
            continue;
        }
        int wait = t->due <= now ? 1 : (int)(t->due - now);
        if (!delay || wait < delay)
        {
            delay = wait;
        }
    }
    gui_window_set_timer(app->window, delay);
}

int ak_timer(ak_app* app, int id, int ms, int repeat, ak_tick tick, void* user)
{
    if (!app || ms <= 0 || !tick)
    {
        return EINVAL;
    }
    struct kit_timer* slot = NULL;
    for (int i = 0; i < KIT_TIMERS; ++i)
    {
        struct kit_timer* t = &app->timers[i];
        if (!t->tick)
        {
            slot = t;
        }
        else if (t->id == id)
        {
            slot = t;
            break;
        }
    }
    if (!slot)
    {
        return ENOSPC;
    }
    *slot = (struct kit_timer){gui_now_ms() + (unsigned)ms, id, repeat ? ms : 0, tick, user};
    schedule(app);
    return 0;
}

int ak_cancel_timer(ak_app* app, int id)
{
    if (!app)
    {
        return EINVAL;
    }
    for (int i = 0; i < KIT_TIMERS; ++i)
    {
        struct kit_timer* t = &app->timers[i];
        if (t->tick && t->id == id)
        {
            t->tick = NULL;
            schedule(app);
            return 0;
        }
    }
    return ENOENT;
}

static void timer(void* user)
{
    ak_app* app = user;
    uint64_t now = gui_now_ms();
    for (int i = 0; i < KIT_TIMERS; ++i)
    {
        struct kit_timer* t = &app->timers[i];
        if (!t->tick || t->due > now)
        {
            continue;
        }
        ak_tick tick = t->tick;
        if (t->interval)
        {
            t->due = now + t->interval;
        }
        else
        {
            t->tick = NULL;
        }
        tick(app, t->id, t->user);
    }
    schedule(app);
}

static void* worker(void* user)
{
    ak_app* app = user;
    app->job.result = app->job.work(app->job.user);
    /* The read end stays open until join. */
    while (write(app->job.pipe[1], "!", 1) < 0 && errno == EINTR)
    {
    }
    close(app->job.pipe[1]);
    return NULL;
}

int ak_background(ak_app* app, ak_work work, ak_complete complete, void* user)
{
    if (!app || !work || !complete)
    {
        return EINVAL;
    }
    if (app->job.work)
    {
        return EBUSY;
    }
    if (pipe(app->job.pipe))
    {
        return errno;
    }
    int fd = app->job.pipe[0];
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || fcntl(app->job.pipe[1], F_SETFD, FD_CLOEXEC) < 0)
    {
        int error = errno;
        close(fd);
        close(app->job.pipe[1]);
        return error;
    }
    app->job.work = work;
    app->job.complete = complete;
    app->job.user = user;
    int error = app->window && gui_window_watch(app->window, fd, POLLIN)
                    ? errno
                    : pthread_create(&app->job.thread, NULL, worker, app);
    if (error)
    {
        if (app->window)
        {
            gui_window_unwatch(app->window, fd);
        }
        close(fd);
        close(app->job.pipe[1]);
        app->job.work = NULL;
    }
    return error;
}

void kit_finish(ak_app* app, int deliver)
{
    if (!app->job.work)
    {
        return;
    }
    int fd = app->job.pipe[0];
    if (app->window)
    {
        gui_window_unwatch(app->window, fd);
    }
    pthread_join(app->job.thread, NULL);
    close(fd);
    app->job.work = NULL;
    if (deliver)
    {
        app->job.complete(app, app->job.result, app->job.user);
    }
}

static void ready(void* user, int fd, short events)
{
    ak_app* app = user;
    if (app->job.work && fd == app->job.pipe[0] && events)
    {
        kit_finish(app, 1);
    }
}

int ak_copy(ak_app* app, const char* text)
{
    if (!app || !text)
    {
        return EINVAL;
    }
    gui_clipboard* clip = &app->ui.clipboard;
    if (!clip->copy)
    {
        return ENOTCONN;
    }
    return clip->copy(clip->context, text, strlen(text)) ? errno : 0;
}

int ak_paste(ak_view* v)
{
    if (!v || v->kind != AK_FIELD)
    {
        return EINVAL;
    }
    gui_ui* ui = v->w->ui;
    if (!ui->clipboard.paste)
    {
        return ENOTCONN;
    }
    int error = ak_focus(v);
    if (error)
    {
        return error;
    }
    ui->paste_target = ui->focus;
    ui->clipboard.paste(ui->clipboard.context);
    return 0;
}

static void paste(void* user, const char* text, size_t length, int error)
{
    ak_app* app = user;
    if (!error && app->ui.paste_target == app->ui.focus && gui_ui_paste(&app->ui, text, length))
    {
        kit_changed(app);
    }
    app->ui.paste_target = -1;
}

static void key(void* user, const gui_key* k)
{
    kit_key(user, k);
}

static void motion(void* user, int x, int y)
{
    kit_motion(user, x, y);
}

static void cancel(void* user)
{
    kit_cancel(user);
}

static void button(void* user, int x, int y, uint32_t b, int pressed)
{
    if (b == 0x110u)
    {
        kit_pointer(user, x, y, pressed);
    }
}

static void wheel(void* user, int x, int y, int steps)
{
    ak_app* app = user;
    if (app->dialog || app->ui.menu_open >= 0)
    {
        return;
    }
    if (steps > 1000)
    {
        steps = 1000;
    }
    if (steps < -1000)
    {
        steps = -1000;
    }
    if (gui_ui_wheel(&app->ui, x, y, steps))
    {
        kit_changed(app);
    }
}

static int state(void* user, gui_text_state* out)
{
    return gui_ui_text_state(&((ak_app*)user)->ui, out);
}

static void edit(void* user, const gui_text_edit* edit)
{
    ak_app* app = user;
    if (gui_ui_text_edit(&app->ui, edit))
    {
        kit_changed(app);
    }
}

static void draw(void* user, gui_canvas* c)
{
    kit_draw(user, c);
}

static void request_close(void* user)
{
    ak_app* app = user;
    if (app->dialog)
    {
        kit_key(app, &(gui_key){.sym = GUI_KEY_ESCAPE, .pressed = 1});
    }
    else
    {
        ak_quit(app);
    }
}

void ak_quit(ak_app* app)
{
    if (app && app->window)
    {
        gui_window_quit(app->window, 0);
    }
}

int ak_run(ak_app* app, const char* title, int width, int height)
{
    if (!app || !title || width < 16 || height < 16 || width > 4096 || height > 4096)
    {
        return EINVAL;
    }
    if (app->window)
    {
        return EBUSY;
    }
    gui_window_handlers handlers = {
        .widgets = &app->ui,
        .draw = draw,
        .key = key,
        .pointer_button = button,
        .pointer_cancel = cancel,
        .pointer_motion = motion,
        .wheel = wheel,
        .paste = paste,
        .timer = timer,
        .ready = ready,
        .text_state = state,
        .text_edit = edit,
        .close = request_close
    };
    app->window = gui_window_open(title, app->id, width, height, &handlers, app);
    if (!app->window)
    {
        return errno ? errno : EIO;
    }
    app->ui.clipboard = gui_window_clipboard(app->window);
    schedule(app);
    int error = 0;
    if (app->job.work && gui_window_watch(app->window, app->job.pipe[0], POLLIN))
    {
        error = errno;
    }
    else if (gui_window_run(app->window))
    {
        error = errno ? errno : EIO;
    }
    kit_finish(app, 0);
    gui_window_close(app->window);
    app->window = NULL;
    app->ui.clipboard = (gui_clipboard){0};
    return error;
}
