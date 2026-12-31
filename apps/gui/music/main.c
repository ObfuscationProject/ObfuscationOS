/*
 * wlmusic: the music player, a client on okgui.
 *
 *   wlmusic [--size WxH] [--font-dir DIR] [FILE | FOLDER]
 *
 * The file worker reads folders and tags, the player's two threads decode
 * and play (player.c), so the window answers at any time and playback does
 * not depend on it. Without an argument the last queue comes back, paused.
 */
#define _GNU_SOURCE
#include "filejob.h"
#include "music.h"

#include <time.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct app
{
    gui_chrome chrome;
    music view;
    player* player;
    int progress, remember;
    char state[MUSIC_PATH];
    gui_file_job job;
    gui_io_queue io;
    music_import_job work;
} app;

static void load(app* a, const char* path, int restore)
{
    music* v = &a->view;
    if (a->job.work.run)
    {
        return;
    }
    if (!*path || strlen(path) >= MUSIC_PATH)
    {
        v->message = gui_text("Enter a file or folder path", "请输入文件或文件夹路径");
        gui_focus(&v->ui, v->ui.widgets);
        return;
    }
    a->work.restore = restore;
    strcpy(a->work.path, path);
    v->message = gui_text("Reading tracks…", "正在读取曲目…");
    if (a->io.submit(a->io.context, (gui_io_work){.run = music_import, .data = &a->work}))
    {
        v->message = gui_text("Cannot start reader", "无法开始读取");
    }
}

static void loaded(app* a)
{
    music* v = &a->view;
    queue* q = &v->list;
    queue* incoming = &a->work.items;
    v->message = NULL;
    if (!incoming->count)
    {
        if (!a->work.restore)
        {
            v->message = gui_text("No supported tracks found", "未找到支持的曲目");
        }
        return;
    }
    int empty = !q->count;
    if (a->work.restore)
    {
        q->volume = incoming->volume;
        q->repeat = incoming->repeat;
    }
    int i = 0;
    while (i < incoming->count && q->count < MUSIC_LIMIT)
    {
        q->tracks[q->count++] = incoming->tracks[i];
        incoming->tracks[i++].cover = NULL;
    }
    if (empty)
    {
        music_select(v, a->work.restore ? incoming->current : 0, !a->work.restore);
        if (a->work.restore)
        {
            q->position = incoming->position;
        }
    }
    if (a->work.full || i != incoming->count)
    {
        v->message = gui_text("Queue or folder limit reached", "已达到队列或文件夹上限");
    }
    music_clear(incoming);
    gui_set_text(v->ui.widgets, "");
    gui_focus(&v->ui, v->ui.widgets + PLAY);
    v->changed = 1;
    v->change = v->change < EDIT ? EDIT : v->change;
}

static void close_request(void* user)
{
    app* a = user;
    gui_window_quit(a->chrome.window, 0);
}

static void progress(app* a)
{
    music* v = &a->view;
    int old = v->list.current;
    /* The handle on the time line stays under the pointer. */
    int error = player_progress(a->player, v->seek ? NULL : &v->list, &v->playing);
    if (error == ENODEV)
    {
        v->message = gui_text("Audio output unavailable", "音频输出不可用");
    }
    if (error == EINVAL)
    {
        v->message = gui_text("Cannot play track", "无法播放曲目");
    }
    if (old != v->list.current && v->selected == old)
    {
        v->selected = v->list.current;
        if (v->selected < v->scroll || v->selected >= v->scroll + v->rows)
        {
            v->scroll = v->selected;
        }
    }
}

static void update(app* a)
{
    music* v = &a->view;
    if (v->quit)
    {
        close_request(a);
        return;
    }
    if (v->load)
    {
        load(a, v->ui.widgets[PATH_FIELD].text, 0);
        v->load = 0;
    }
    if (v->changed)
    {
        a->remember = 1;
        player_update(a->player, &v->list, v->playing, v->change);
        if (!v->playing)
        {
            progress(a);
        }
        v->changed = 0;
        v->change = KEEP;
    }
    gui_window_redraw(a->chrome.window);
}

static void ready(void* user, int fd, short events)
{
    app* a = user;
    if (gui_file_exit_requested(fd))
    {
        close_request(a);
        return;
    }
    if (fd == a->progress)
    {
        progress(a);
    }
    else if (gui_file_finished(&a->job, fd, events))
    {
        loaded(a);
    }
    update(a);
}

static void timer(void* user)
{
    if (gui_file_exit_requested(-1))
    {
        close_request(user);
    }
}

static void key(void* user, const gui_key* k)
{
    app* a = user;
    if (k->pressed)
    {
        progress(a);
        music_key(&a->view, k);
        update(a);
    }
}

static void button(void* user, int x, int y, uint32_t b, int pressed)
{
    app* a = user;
    if (b == 0x110 && pressed && gui_chrome_hit(a->view.width, x, y) == GUI_CHROME_MINIMIZE)
    {
        gui_window_minimize(a->chrome.window);
    }
    progress(a);
    music_button(&a->view, x, y, b, pressed);
    update(a);
}

static void motion(void* user, int x, int y)
{
    app* a = user;
    if (a->view.drag >= 0 || a->view.seek || a->view.ui.drag >= 0)
    {
        music_motion(&a->view, x, y);
        update(a);
    }
}

static void cancel(void* user)
{
    app* a = user;
    music_cancel(&a->view);
    progress(a);
    update(a);
}

static void wheel(void* user, int x, int y, int steps)
{
    app* a = user;
    music_wheel(&a->view, steps);
    update(a);
}

static void focus(void* user, int focused)
{
    app* a = user;
    a->chrome.focused = focused;
    gui_window_redraw(a->chrome.window);
}

static void draw(void* user, gui_canvas* c)
{
    music_draw(&((app*)user)->view, c);
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    app* a = user;
    gui_report(
        "OK_MUSIC frame=%u tracks=%d current=%d playing=%d digest=0x%08x\n",
        frame,
        a->view.list.count,
        a->view.list.current,
        a->view.playing,
        digest
    );
}

static void paste(void* user, const char* text, size_t length, int error)
{
    app* a = user;
    if (!error)
    {
        gui_ui_paste(&a->view.ui, text, length);
        update(a);
    }
}

static int text_state(void* user, gui_text_state* out)
{
    return gui_ui_text_state(&((app*)user)->view.ui, out);
}

static void text_edit(void* user, const gui_text_edit* edit)
{
    app* a = user;
    gui_ui_text_edit(&a->view.ui, edit);
    update(a);
}

int main(int argc, char** argv)
{
    static app a;
    gui_best_effort_messages();
    const char *dir = NULL, *path = NULL;
    int w = 608, h = 400 + GUI_CONTENT_Y;
    for (int i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "--font-dir") && i + 1 < argc)
        {
            dir = argv[++i];
        }
        else if (!strcmp(argv[i], "--size") && i + 1 < argc)
        {
            if (sscanf(argv[++i], "%dx%d", &w, &h) != 2 || w < 520 || h < 310 + GUI_CONTENT_Y || w > 4096 || h > 4096)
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
    /* A window opened for one file leaves the remembered queue alone. */
    const char* home = path ? NULL : getenv("HOME");
    if (home && *home == '/' && strlen(home) < sizeof a.state - 64)
    {
        snprintf(a.state, sizeof a.state, "%s/.config/okgui/music-queue", home);
    }
    const char* name = gui_display_name("music", "Music");
    if (!gui_chrome_open_app(&a.chrome, dir, name, GUI_FACE_UI, 14) || music_init(&a.view, &a.chrome, w, h))
    {
        return 1;
    }
    a.view.seed = (unsigned)time(NULL);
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
        .close = close_request,
        .paste = paste,
        .text_state = text_state,
        .text_edit = text_edit
    };
    gui_window* window = gui_window_open(name, "org.obfuscationos.music", w, h, &handlers, &a);
    if (!window)
    {
        return 1;
    }
    a.chrome.window = window;
    a.view.ui.clipboard = gui_window_clipboard(window);
    if (gui_file_watch_exit(window))
    {
        return 1;
    }
    a.player = player_start(&a.progress);
    if (!a.player || gui_window_watch(window, a.progress, POLLIN))
    {
        return 1;
    }
    a.io = gui_file_queue(&a.job, window, NULL, NULL);
    if (path || *a.state)
    {
        load(&a, path ? path : a.state, !path);
    }
    gui_report("OK_MUSIC ready window=%dx%d language=%d\n", w, h, gui_names_locale() == GUI_LOCALE_ZH);
    int status = gui_window_run(window);
    if (status && errno == ENXIO)
    {
        status = 0;
    }
    if (a.job.work.run)
    {
        gui_file_stop(&a.job);
    }
    else
    {
        music_clear(&a.work.items);
    }
    gui_window_unwatch(window, a.progress);
    gui_window_close(window);
    progress(&a);
    player_stop(a.player);
    if (a.remember && music_save(&a.view.list, a.state))
    {
        gui_message("Music could not save the queue\n");
        status = 1;
    }
    music_clear(&a.view.list);
    gui_ui_free(&a.view.ui);
    gui_chrome_close(&a.chrome);
    gui_report("OK_MUSIC exit=%d\n", status);
    return status;
}
