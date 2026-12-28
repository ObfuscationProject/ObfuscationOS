/*
 * The shell of repaint_driver.h: layers instead of a window, an output, the
 * task list, the clock, and a sessiond that answers anything. The greeter and
 * the desktop run on it.
 */
#include "../../apps/gui/session/client.h"
#include "repaint_driver.h"
#include "shell.h"

#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef OK_GUI_SERVER_FRAME
enum
{
    OUTPUT_WIDTH = 1024,
    OUTPUT_HEIGHT = 700,
    LAYERS = 64 /* a closed one is used again after the 63 opened next */
};

struct gui_shell
{
    gui_shell_handlers handlers;
    void* user;
    int quit;
};

struct gui_layer
{
    struct gui_window window;
    void (*dismissed)(void* user);
    int (*secret)(void* user);
    int kind, open;
};

static struct gui_shell shell;
static struct gui_layer layers[LAYERS];
static unsigned layers_opened;
#endif
static time_t seconds = 1700000000;
#ifndef OK_GUI_SERVER_FRAME
static uint64_t milliseconds = 1;
#endif

/* The clock */

time_t __wrap_time(time_t* out)
{
    if (out)
    {
        *out = seconds;
    }
    return seconds;
}

#ifndef OK_GUI_SERVER_FRAME
uint64_t gui_now_ms(void)
{
    return milliseconds;
}

#endif

/* sessiond: `used` counts the lines of the answer so far. */

int __wrap_sc_start(
    struct sc_call* call,
    const char* path,
    enum sc_request request,
    const char* user,
    unsigned id,
    const void* secret,
    size_t secret_length
)
{
    if (!repaint_below(10))
    {
        return 2; /* ENOENT: not there yet */
    }
    call->fd = eventfd(1, EFD_CLOEXEC);
    assert(call->fd >= 0);
    call->request = request;
    call->used = 0;
    return 0;
}

void __wrap_sc_stop(struct sc_call* call)
{
    if (call->fd >= 0)
    {
        close(call->fd);
    }
    call->fd = -1;
}

int __wrap_sc_read(struct sc_call* call, struct sc_reply* reply)
{
    static const char* const events[] = {"created", "locked", "unlocked", "ended", "shutdown"};
    static const char* const errors[] = {"denied", "name", "busy"};
    static const char* const users[] = {"ann", "bob", "carol", "dave", "eve", "fay", "gus"};
    if (call->fd < 0 || repaint_below(call->request == SC_WATCH && call->used ? 15 : 2))
    {
        return 0;
    }
    memset(reply, 0, sizeof(*reply));
    const int choice = repaint_below(6);
    const char* text = "";
    if (call->request == SC_WATCH)
    {
        reply->kind = call->used ? SC_EVENT : SC_OK;
        reply->id = 1;
        text = call->used ? events[repaint_below(5)] : "";
    }
    else if (choice == 0)
    {
        reply->kind = SC_CLOSED;
        __wrap_sc_stop(call);
    }
    else if (call->request == SC_STATE)
    {
        reply->kind = SC_STATE_LINE;
        reply->unconfigured = choice == 1;
        reply->active = (unsigned)repaint_below(2);
    }
    else if (call->request == SC_USERS)
    {
        const int last = call->used == sizeof(users) / sizeof(users[0]) || choice == 1;
        reply->kind = last ? SC_END : SC_USER;
        reply->uid = 1000 + (unsigned)call->used;
        text = last ? "" : users[call->used];
    }
    else
    {
        reply->kind = choice == 1 ? SC_ERROR : choice == 2 ? SC_CREATED : SC_OK;
        reply->id = 3;
        text = choice == 1 ? errors[repaint_below(3)] : "";
    }
    snprintf(reply->text, sizeof(reply->text), "%s", text);
    ++call->used;
    return 1;
}

#ifndef OK_GUI_SERVER_FRAME
/* The shell (shell.h) */

gui_shell* gui_shell_open(const gui_shell_handlers* handlers, void* user)
{
    shell = (struct gui_shell){.handlers = *handlers, .user = user};
    return &shell;
}

void gui_shell_close(gui_shell* unused)
{
}

void gui_shell_output(const gui_shell* unused, int* width, int* height)
{
    *width = OUTPUT_WIDTH;
    *height = OUTPUT_HEIGHT;
}

int gui_shell_list_toplevels(gui_shell* unused)
{
    shell.handlers.toplevel_done(shell.user);
    return 0;
}

void gui_shell_activate(gui_shell* unused, uint32_t id)
{
}

void gui_shell_minimize(gui_shell* unused, uint32_t id)
{
}

void gui_shell_close_toplevel(gui_shell* unused, uint32_t id)
{
}

int gui_shell_watch(gui_shell* unused, int fd, short events)
{
    return repaint_watch(fd, events);
}

void gui_shell_unwatch(gui_shell* unused, int fd)
{
    repaint_unwatch(fd);
}

void gui_shell_set_timer(gui_shell* unused, int interval_ms)
{
}

void gui_shell_quit(gui_shell* unused, int status)
{
    shell.quit = 1;
}

gui_layer* gui_layer_open(
    gui_shell* unused,
    const gui_layer_options* options,
    const gui_layer_handlers* handlers,
    void* user
)
{
    struct gui_layer* layer = &layers[layers_opened++ % LAYERS];
    assert(!layer->open);
    repaint_window_free(&layer->window);
    const gui_window_handlers window = {
        .draw = handlers->draw,
        .key = handlers->key,
        .pointer_button = handlers->pointer_button,
        .pointer_cancel = handlers->pointer_cancel,
        .pointer_motion = handlers->pointer_motion,
        .wheel = handlers->wheel,
        .focus = handlers->focus,
        .presented = handlers->presented,
    };
    repaint_window_init(
        &layer->window,
        options->width ? options->width : OUTPUT_WIDTH,
        options->height ? options->height : OUTPUT_HEIGHT,
        &window,
        user
    );
    layer->window.layer = 1;
    layer->dismissed = handlers->dismissed;
    layer->secret = handlers->secret;
    layer->kind = options->layer;
    layer->open = 1;
    return layer;
}

/* Its handlers may still run: the memory stays until the layer is used again. */
void gui_layer_close(gui_layer* layer)
{
    layer->open = 0;
}

void gui_layer_redraw(gui_layer* layer)
{
    gui_window_redraw(&layer->window);
}

void gui_layer_damage(gui_layer* layer, int x, int y, int width, int height)
{
    gui_damage_add(&layer->window.damage, layer->window.width, layer->window.height, (gui_rect){x, y, width, height});
}

/* Events */

static void change_task(void)
{
    static const char* const programs[] = {
        "org.obfuscationos.files",
        "org.obfuscationos.terminal",
        "org.obfuscationos.editor",
        "x",
    };
    static const char* const titles[] = {
        "Files",
        "中文 title that is long enough to be cut somewhere",
        "",
        "A\xcc\x8a\xcc\x81\xcc\x82 mark",
        "fj|Q",
    };
    const uint32_t id = 1 + (uint32_t)repaint_below(14);
    if (!repaint_below(4))
    {
        repaint_say("window %u goes", id);
        shell.handlers.toplevel_removed(shell.user, id);
        shell.handlers.toplevel_done(shell.user);
        return;
    }
    const uint32_t state = (uint32_t)repaint_below(4);
    repaint_say("window %u in state %u", id, state);
    shell.handlers.toplevel(shell.user, id, 1, state, programs[repaint_below(4)], titles[repaint_below(5)]);
    shell.handlers.toplevel_done(shell.user);
}

#endif
static void write_file(const char* path, const char* text)
{
    FILE* stream = fopen(path, "w");
    assert(stream);
    fputs(text, stream);
    fclose(stream);
}

static void change_files(void)
{
    if (!repaint_below(6))
    {
        char text[128];
        snprintf(
            text,
            sizeof(text),
            "names=%s\nlocale=%s\nwallpaper=%s\n",
            repaint_below(2) ? "fun" : "plain",
            repaint_below(2) ? "zh" : "en",
            gui_wallpaper_name(repaint_below(3))
        );
        write_file(getenv("OKGUI_SETTINGS"), text);
    }
    if (!repaint_below(6))
    {
        write_file("net", repaint_below(2) ? "state=up\n" : "interface=eth0 state=bound address=192.0.2.4\n");
    }
}

#ifdef OK_GUI_SERVER_FRAME
void repaint_tick(void)
{
    seconds += repaint_below(90);
    change_files();
}
#else
static void tick(void)
{
    seconds += repaint_below(3) ? repaint_below(3) : repaint_below(90);
    seconds += repaint_below(20) ? 0 : repaint_below(100000);
    milliseconds += 400 * (uint64_t)repaint_below(4);
    change_files();
    repaint_say("a tick at %lld", (long long)seconds);
    shell.handlers.timer(shell.user);
}

/* The layer that has the pointer, or one of the upper ones. */
static struct gui_layer* event_layer(void)
{
    struct gui_layer* found = NULL;
    for (int i = 0; i < LAYERS; ++i)
    {
        struct gui_layer* layer = &layers[i];
        if (layer->open && layer->window.down)
        {
            return layer;
        }
        if (layer->open && (!found || layer->kind > found->kind || !repaint_below(3)))
        {
            found = layer;
        }
    }
    return found;
}

static void layer_event(struct gui_layer* layer)
{
    if (!layer->window.down && layer->kind == GUI_LAYER_OVERLAY && !repaint_below(12))
    {
        repaint_say("a click outside the overlay");
        layer->dismissed(layer->window.user);
        return;
    }
    repaint_event(&layer->window);
}

static void present(void)
{
    for (int i = 0; i < LAYERS; ++i)
    {
        struct gui_layer* layer = &layers[i];
        if (layer->open)
        {
            const unsigned before = repaint_stale;
            repaint_present(&layer->window);
            if (layer->secret)
            {
                layer->secret(layer->window.user);
            }
            if (repaint_stale != before)
            {
                printf("  the surface is on layer %d\n", layer->kind);
            }
        }
    }
}

int gui_shell_run(gui_shell* unused)
{
    repaint_start();
    present();
    for (repaint_step = 0; repaint_step < repaint_steps() && !shell.quit && !repaint_stale; ++repaint_step)
    {
        const int choice = repaint_below(100);
        struct gui_layer* layer = event_layer();
        if (choice < 13)
        {
            tick();
        }
        else if (choice < 33 && shell.handlers.toplevel)
        {
            change_task();
        }
        else if (layer)
        {
            layer_event(layer);
        }
        repaint_poll(shell.handlers.ready, shell.user);
        if (repaint_tracing())
        {
            printf("step %u: %s\n", repaint_step, repaint_what);
        }
        if (repaint_below(3))
        {
            present();
        }
    }
    unsigned frames = 0;
    for (int i = 0; i < LAYERS; ++i)
    {
        frames += layers[i].window.frames;
    }
    repaint_end(frames);
}
#endif
