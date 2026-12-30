/*
 * wlsettings: the desktop's Settings window (WT3.3), a client on
 * okgui. It edits the same settings file as desktop-settings: the display
 * names (整活名 fun / 正常名 plain, the default), the UI language and the
 * wallpaper, each saved at once with a durable replacement that keeps the
 * lines it does not know; applications read them when they start, the desktop
 * follows at once. Its own title follows the choice at once ("Settings" or
 * "Upsettings" in en).
 *
 *   wlsettings [--size WxH] [--font-size PX] [--font-dir DIR]
 *
 * Keys: Tab moves the focus, Left/Right choose a segment, Enter on Done or
 * Ctrl+Q closes. Network and password pages suppress keys and digests.
 *
 * Markers (scripts/test_desktop_apps.py; tests/desktop/reference.c replays):
 *   OK_PREFS ready window=WxH font=PX style=N title=HEX titles=FUNHEX,PLAINHEX
 *     (N: plain names + 2 * locale mode + 6 * wallpaper + 18 * a Chinese window)
 *   OK_PREFS io=save path=HEX to=- result=E
 *   OK_PREFS retitle=HEX                    the style changed the window title
 *   OK_PREFS ev=N key=... | button=... | wheel=...
 *   OK_PREFS frame=F events=N names=fun|plain locale=M wallpaper=W focus=F digest=0x...
 *   OK_PREFS password-frame=F digest=- | password=changed|failed | control=changed|failed|uncertain
 *   OK_PREFS exit=0 | fail=STEP errno=E
 */
#define _GNU_SOURCE
#include "../admin_client.h"
#include "display_client.h"
#include "gui.h"
#include "prefs.h"
#include "system.h"

#include <errno.h>
#include <poll.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct network_job
{
    int fd, master, slave, auth_failed;
    unsigned ticks;
    char reply[AD_LINE], request[AD_LINE + 512];
    size_t used, start, end;
};

struct app
{
    struct network_job network;
    int on_network_page, on_time_page;
    prefs_app prefs;
    gui_chrome chrome;
    gui_window* window;
    struct gui_display_client controls;
    struct pw_call password;
    int drawn_password;
    unsigned events, drawn_events;
    int drawn_plain, drawn_locale, drawn_wallpaper, drawn_focus;
    int on_display_page, on_sound_page;
    unsigned char secret_keys[32]; /* pressed on the password page and still down */
};

static int fail(const char* step)
{
    gui_message("OK_PREFS fail=%s errno=%d\n", step, errno);
    return 1;
}

static void report_hex(char* out, size_t capacity, const char* text)
{
    size_t length = strlen(text);
    if (2 * length + 1 > capacity)
    {
        length = (capacity - 1) / 2;
    }
    gui_hex(out, text, length);
}

static int real_edit(void* context, const char* key, const char* value, const gui_settings_edit* edit)
{
    (void)context;
    int replaced;
    int error = gui_settings_apply(&key, &value, 1, &replaced, edit);
#ifdef OK_GUI_NATIVE
    if (replaced && (!strcmp(key, "access") || !strcmp(key, "shortcuts")))
    {
        gui_window_preferences(((struct app*)context)->window);
    }
#endif
    char path_hex[2 * 255 + 1];
    report_hex(path_hex, sizeof(path_hex), gui_settings_path());
    gui_operation_error("OK_PREFS", "save", error);
    if (replaced)
    {
        error = -error;
    }
    gui_report("OK_PREFS io=save path=%s to=- result=%d\n", path_hex, error);
    return error;
}

static int real_save(void* context, const char* key, const char* value)
{
    return real_edit(context, key, value, NULL);
}

static void connect_display(struct app* app)
{
    app->controls.fd = getenv("OK_DESKTOP") ? gui_display_connect() : -1;
    if (app->controls.fd >= 0 && gui_window_watch(app->window, app->controls.fd, POLLIN))
    {
        close(app->controls.fd);
        app->controls.fd = -1;
    }
}

static void password_done(struct app* app, enum pw_result result)
{
    gui_window_set_timer(app->window, app->on_time_page ? 1000 : 0);
    gui_window_unwatch(app->window, app->password.fd);
    close(app->password.fd);
    app->password.fd = -1;
    if (app->prefs.page)
    {
        settings_clock.valid = 0;
        prefs_system_result(&app->prefs, result);
    }
    else
    {
        prefs_password_result(&app->prefs, result);
    }
    gui_report(
        "OK_PREFS %s=%s\n",
        app->prefs.page ? "control" : "password",
        result == PW_CHANGED                        ? "changed"
        : app->prefs.page && result == PW_UNCERTAIN ? "uncertain"
                                                    : "failed"
    );
    gui_window_redraw(app->window);
}

static void network_status6(gui_widget* status, const char* key, const char* value)
{
    if (!strcmp(key, "manual6"))
    {
        const char* message = !strcmp(value, "unsupported")
                                  ? gui_text("Manual IPv6 unavailable", "不支持手动 IPv6 地址")
                              : !strcmp(value, "pending")   ? gui_text("Checking IPv6 address", "正在检查 IPv6 地址")
                              : !strcmp(value, "duplicate") ? gui_text("Duplicate IPv6 address", "IPv6 地址冲突")
                              : !strcmp(value, "applied")   ? gui_text("Manual IPv6 applied", "已应用手动 IPv6 设置")
                                                            : gui_text("Manual IPv6 failed", "手动 IPv6 设置失败");
        gui_list_add(status, message);
    }
    else if (!strcmp(key, "controls6"))
    {
        gui_list_add(status, gui_text("Live IPv6 controls unavailable", "不支持即时更改 IPv6 设置"));
    }
    else if (!strcmp(key, "error6"))
    {
        gui_list_add(
            status,
            gui_text("IPv6 failed. Check the address and router.", "IPv6 设置失败。请检查地址和路由器。")
        );
    }
    else if (!strcmp(key, "ipv6"))
    {
        gui_list_add(
            status,
            !strcmp(value, "off")    ? gui_text("IPv6 off", "IPv6 已关闭")
            : !strcmp(value, "auto") ? gui_text("IPv6 automatic", "IPv6 自动")
                                     : gui_text("IPv6 on", "IPv6 已开启")
        );
    }
    else if (!strcmp(key, "temporary"))
    {
        gui_list_add(
            status,
            !strcmp(value, "yes") ? gui_text("Privacy addresses on", "临时地址已开启")
                                  : gui_text("Privacy addresses off", "临时地址已关闭")
        );
    }
}

static void network_read(void* context, prefs_network* policy, gui_widget* status)
{
    (void)context;
    char* data;
    size_t size;
    const char* keys[] = {"address", "gateway", "dns4", "address6", "gateway6", "dns6"};
    if (policy && !gui_read_file("/etc/net.user", 512, &data, &size))
    {
        char* rest = data;
        char* line;
        while ((line = strsep(&rest, "\n")))
        {
            if (!strcmp(line, "ipv6 on"))
            {
                policy->mode = 1;
            }
            if (!strcmp(line, "ipv6 off"))
            {
                policy->mode = 2;
            }
            if (!strcmp(line, "temporary yes"))
            {
                policy->temporary = 1;
            }
            char* value = strchr(line, ' ');
            if (!value)
            {
                continue;
            }
            *value++ = 0;
            for (unsigned i = 0; i < 6; i++)
            {
                if (!strcmp(line, keys[i]) && strlen(value) < 64)
                {
                    strcpy(policy->values[i], value);
                }
            }
        }
        free(data);
    }
    int top = status->top, selected = status->selected;
    gui_list_clear(status);
    if (!gui_read_file("/run/netd/state", 8192, &data, &size))
    {
        char* rest = data;
        char* line;
        while ((line = strsep(&rest, "\n")))
        {
            char* value = strchr(line, ' ');
            if (!value)
            {
                continue;
            }
            *value++ = 0;
            const char* label = !strcmp(line, "address")      ? "IPv4"
                                : !strcmp(line, "gateway")    ? gui_text("Router 4", "IPv4 路由器")
                                : !strcmp(line, "address6")   ? "IPv6"
                                : !strcmp(line, "gateway6")   ? gui_text("Router 6", "IPv6 路由器")
                                : !strcmp(line, "nameserver") ? "DNS"
                                                              : NULL;
            if (label)
            {
                char row[128];
                snprintf(row, sizeof(row), "%s   %.80s", label, value);
                gui_list_add(status, row);
            }
            network_status6(status, line, value);
            if (!strcmp(line, "temporary6"))
            {
                gui_list_add(status, gui_text("  Temporary address", "  临时地址"));
            }
            if (!strcmp(line, "deprecated6"))
            {
                gui_list_add(status, gui_text("  Deprecated address", "  已弃用地址"));
            }
            if (!strcmp(line, "link") && !strcmp(value, "down"))
            {
                gui_list_add(status, gui_text("Link down", "链路已断开"));
            }
            if (!strcmp(line, "link") && !strcmp(value, "unplugged"))
            {
                gui_list_add(status, gui_text("Cable unplugged", "网线未插好"));
            }
        }
        free(data);
    }
    if (!status->item_count)
    {
        gui_list_add(status, gui_text("No address yet. Check the connection.", "尚无地址。请检查网络连接。"));
    }
    if (!policy)
    {
        gui_list_restore(status, selected, top);
    }
}

static void network_close(struct network_job* job)
{
    if (job->fd >= 0)
    {
        close(job->fd);
    }
    if (job->master >= 0)
    {
        close(job->master);
    }
    if (job->slave >= 0)
    {
        close(job->slave);
    }
    *job = (struct network_job){.fd = -1, .master = -1, .slave = -1};
}

static int network_save(void* context, const prefs_network* policy, gui_secret* password)
{
    struct app* app = context;
    struct network_job* job = &app->network;
    static const char prefix[] = "/\0\0/bin/netd\0--configure";
    static const char* const modes[] = {"auto", "on", "off"};
    if ((unsigned)policy->mode >= 3 || gui_admin_auth(&job->fd, &job->auth_failed, password))
    {
        network_close(job);
        return -1;
    }
    job->start = AD_LINE;
    memcpy(job->request + AD_LINE, prefix, sizeof(prefix));
    job->end = AD_LINE + sizeof(prefix);
    for (int i = 0; i < 8; i++)
    {
        const char* value = !i       ? modes[policy->mode]
                            : i == 1 ? (policy->temporary ? "yes" : "no")
                                     : policy->values[i - 2];
        size_t length = strlen(value) + 1;
        memcpy(job->request + job->end, value, length);
        job->end += length;
    }
    gui_window_set_timer(app->window, 50);
    return 0;
}

static int network_step(struct network_job* job)
{
    if (++job->ticks > 1200)
    {
        return 1;
    }
    if (job->master >= 0 && job->start < job->end)
    {
        ssize_t n = send(job->fd, job->request + job->start, job->end - job->start, MSG_NOSIGNAL);
        if (n > 0)
        {
            job->start += (size_t)n;
        }
        else if (n == 0 || (errno != EINTR && errno != EAGAIN))
        {
            return 1;
        }
        return -1;
    }
    ssize_t n = recv(job->fd, job->reply + job->used, sizeof(job->reply) - job->used, 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
    {
        return -1;
    }
    if (n <= 0)
    {
        return 1;
    }
    job->used += (size_t)n;
    if (!memchr(job->reply, '\n', job->used))
    {
        return job->used < AD_LINE ? -1 : 1;
    }
    struct ad_message reply;
    if (ad_parse(job->reply, job->used, &reply))
    {
        return 1;
    }
    job->used = 0;
    if (job->master >= 0)
    {
        return reply.kind != AD_EXIT ? 1 : reply.value == 2 ? 2 : reply.value != 0;
    }
    if (reply.kind == AD_ERROR && !strcmp(reply.code, "denied"))
    {
        return 3;
    }
    unsigned number;
    if (job->auth_failed || reply.kind != AD_OK || gui_admin_terminal(&job->master, &job->slave, &number))
    {
        return 1;
    }
    struct ad_message run = {.kind = AD_RUN, .value = number, .bytes = (uint32_t)(job->end - AD_LINE)};
    char line[AD_LINE];
    size_t length = ad_encode(&run, line);
    if (!length)
    {
        return 1;
    }
    job->start -= length;
    memcpy(job->request + job->start, line, length);
    return -1;
}

static void timeout(void* user)
{
    struct app* app = user;
    if (app->prefs.network_page)
    {
        if (app->prefs.saving_network)
        {
            int result = network_step(&app->network);
            if (result >= 0)
            {
                network_close(&app->network);
                prefs_network_result(&app->prefs, result);
            }
        }
        else if (app->prefs.net_status->visible)
        {
            network_read(app, NULL, app->prefs.net_status);
        }
        if (app->prefs.ui.dirty)
        {
            gui_window_redraw(app->window);
        }
        gui_window_set_timer(app->window, app->prefs.saving_network ? 50 : 1000);
    }
    else if (app->prefs.sound_page)
    {
        prefs_refresh_sound(&app->prefs);
        if (app->prefs.ui.dirty)
        {
            gui_window_redraw(app->window);
        }
        gui_window_set_timer(app->window, 500);
    }
    else if (app->prefs.waiting)
    {
        password_done(user, PW_UNCERTAIN);
    }
    else if (app->on_time_page)
    {
        if (prefs_refresh_time(&app->prefs))
        {
            gui_window_redraw(app->window);
        }
        gui_window_set_timer(app->window, 1000);
    }
}

static enum pw_result watch_password(struct app* app, enum pw_result result)
{
    if (result == PW_WAITING)
    {
        if (gui_window_watch(app->window, app->password.fd, POLLIN))
        {
            close(app->password.fd);
            app->password.fd = -1;
            return PW_UNCERTAIN;
        }
        gui_window_set_timer(app->window, PW_TIMEOUT_MS);
    }
    return result;
}

static enum pw_result change_password(void* context, const gui_secret fields[3])
{
    struct app* app = context;
    return watch_password(app, pw_start(&app->password, NULL, fields));
}

static enum pw_result system_control(void* context, const char* command, const gui_secret* secret)
{
    struct app* app = context;
    if (!strncmp(command, "OKSEAT1 ", 8))
    {
        char request[100], reply[64];
        snprintf(request, sizeof(request), "%s\n", command);
        int n = gui_control("/run/seatd.sock", 0, request, reply, sizeof(reply));
        if (n == 11 && !memcmp(reply, "OKSEAT1 OK\n", 11))
        {
            return PW_CHANGED;
        }
        return n < 0 || (n > 20 && reply[n - 1] == '\n' && !memcmp(reply, "OKSEAT1 ERROR code=", 19)) ? PW_FAILED
                                                                                                      : PW_UNCERTAIN;
    }
    return watch_password(app, pw_control(&app->password, command, secret));
}

static int sensitive(const prefs_app* app)
{
    return app->password_page || app->network_page || (app->admin && app->admin->visible);
}

static void after_event(struct app* app)
{
    /* The compositor may have been replaced since: opening the page asks again. */
    if (app->prefs.display_page && !app->on_display_page && app->controls.fd < 0)
    {
        connect_display(app);
    }
    app->on_display_page = app->prefs.display_page;
    if (app->on_sound_page != app->prefs.sound_page)
    {
        app->on_sound_page = app->prefs.sound_page;
        gui_window_set_timer(app->window, app->on_sound_page ? 500 : 0);
    }
    if (app->prefs.network_page != app->on_network_page)
    {
        app->on_network_page = app->prefs.network_page;
        gui_window_set_timer(app->window, app->on_network_page ? 1000 : 0);
    }
    if (app->on_time_page != (app->prefs.page == PREFS_TIME))
    {
        settings_clock.valid = 0;
        app->on_time_page = app->prefs.page == PREFS_TIME;
        gui_window_set_timer(app->window, app->on_time_page ? 1000 : 0);
    }
    prefs_filter_cities(&app->prefs);
    if (app->prefs.retitled)
    {
        app->prefs.retitled = 0;
        gui_window_set_title(app->window, app->chrome.name);
        char hex[2 * 127 + 1];
        report_hex(hex, sizeof(hex), app->chrome.name);
        gui_report("OK_PREFS retitle=%s\n", hex);
    }
    if (app->prefs.quit)
    {
        gui_window_quit(app->window, 0);
    }
    else if (app->prefs.ui.dirty)
    {
        gui_window_redraw(app->window);
    }
    else if (!sensitive(&app->prefs))
    {
        gui_report("OK_PREFS unchanged=%u drawn=%u\n", app->events, app->drawn_events);
    }
}

#ifdef OK_GUI_NATIVE
static int text_state(void* user, gui_text_state* out)
{
    return gui_ui_text_state(&((struct app*)user)->prefs.ui, out);
}

static void text_edit(void* user, const gui_text_edit* edit)
{
    struct app* app = user;
    gui_ui_text_edit(&app->prefs.ui, edit);
    after_event(app);
}
#endif

static void key(void* user, const gui_key* key_event)
{
    struct app* app = user;
    unsigned code = key_event->code % (8 * sizeof(app->secret_keys));
    unsigned char *held = &app->secret_keys[code / 8], bit = (unsigned char)(1u << code % 8);
    if (sensitive(&app->prefs) && key_event->pressed)
    {
        *held |= bit;
    }
    int secret = sensitive(&app->prefs) || (*held & bit);
    if (!key_event->pressed)
    {
        *held &= (unsigned char)~bit;
    }
    if (!secret)
    {
        gui_report(
            "OK_PREFS ev=%u key=%u mods=%u pressed=%d\n",
            ++app->events,
            key_event->code,
            key_event->mods,
            key_event->pressed
        );
    }
    prefs_key(&app->prefs, key_event);
    after_event(app);
}

static void pointer_cancel(void* user)
{
    struct app* app = user;
    gui_report("OK_PREFS ev=%u cancel\n", ++app->events);
    gui_ui_pointer_cancel(&app->prefs.ui);
    after_event(app);
}

static void pointer_button(void* user, int x, int y, uint32_t button, int pressed)
{
    struct app* app = user;
    gui_report("OK_PREFS ev=%u button=%u pressed=%d x=%d y=%d\n", ++app->events, button, pressed, x, y);
    if (button == 0x110u && pressed && gui_chrome_hit(app->prefs.width, x, y) == GUI_CHROME_MINIMIZE)
    {
        gui_window_minimize(app->window);
    }
    prefs_pointer_button(&app->prefs, x, y, button, pressed);
    after_event(app);
}

static void display(void* user, const gui_display* output)
{
    struct app* app = user;
    prefs_display(&app->prefs, output);
    if (app->window && app->prefs.display_page)
    {
        gui_window_redraw(app->window);
    }
}

static void ready(void* user, int fd, short events)
{
    struct app* app = user;
    if (fd == app->password.fd)
    {
        enum pw_result result = pw_read(&app->password);
        if (result != PW_WAITING)
        {
            password_done(app, result);
        }
        return;
    }
    gui_display output = {.suggested = -1};
    int result = events & POLLIN ? gui_display_receive(&app->controls, &output) : -1;
    if (result < 0)
    {
        gui_window_unwatch(app->window, fd);
        close(fd);
        app->controls.fd = -1;
    }
    if (result)
    {
        display(app, &output);
    }
}

static void wheel(void* user, int x, int y, int steps)
{
    struct app* app = user;
    prefs_wheel(&app->prefs, x, y, steps);
    gui_report("OK_PREFS ev=%u wheel=%d x=%d y=%d\n", ++app->events, steps, x, y);
    after_event(app);
}

#ifdef OK_GUI_NATIVE
static void cancel_capture(void* user)
{
    struct app* app = user;
    if (app->prefs.capture)
    {
        app->prefs.capture = 0;
        app->prefs.keys.super_down = 0;
        gui_set_text(app->prefs.status, gui_text("Shortcut unchanged.", "快捷键未更改。"));
        gui_window_redraw(app->window);
    }
}
#endif

static void focus(void* user, int focused)
{
    struct app* app = user;
    if (focused == app->chrome.focused)
    {
        return;
    }
#ifdef OK_GUI_NATIVE
    if (focused && app->prefs.options->visible)
    {
        prefs_refresh_desktop(&app->prefs);
    }
    else if (!focused)
    {
        cancel_capture(app);
    }
#endif
    if (!focused && sensitive(&app->prefs))
    {
        prefs_clear_password(&app->prefs);
    }
    app->chrome.focused = focused;
    gui_window_redraw(app->window);
}

static void draw(void* user, gui_canvas* canvas)
{
    struct app* app = user;
    prefs_draw(&app->prefs, canvas);
    app->drawn_password = sensitive(&app->prefs);
    app->drawn_events = app->events;
    app->drawn_plain = app->prefs.plain;
    app->drawn_locale = app->prefs.locale_mode;
    app->drawn_wallpaper = app->prefs.wallpaper_choice;
    app->drawn_focus = app->chrome.focused;
}

static void presented(void* user, unsigned frame, uint32_t digest)
{
    struct app* app = user;
    if (app->drawn_password)
    {
        gui_report("OK_PREFS password-frame=%u digest=-\n", frame);
        return;
    }
    if (prefs_presented(&app->prefs))
    {
        gui_window_redraw(app->window);
    }
    gui_report(
        "OK_PREFS frame=%u events=%u names=%s locale=%d wallpaper=%d focus=%d digest=0x%08x\n",
        frame,
        app->drawn_events,
        app->drawn_plain ? "plain" : "fun",
        app->drawn_locale,
        app->drawn_wallpaper,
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
    int width = 440, height = 420, size = 15;
    const char* font_dir = NULL;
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
        else
        {
            fprintf(stderr, "usage: wlsettings [--size WxH] [--font-size PX] [--font-dir DIR]\n");
            return 2;
        }
    }
    const char* name = gui_display_name("settings", "Settings");
    gui_fontset* fonts = gui_chrome_open_app(&app.chrome, font_dir, name, GUI_FACE_UI, size);
    if (!fonts)
    {
        return fail("fonts");
    }
    app.password.fd = -1;
    app.network = (struct network_job){.fd = -1, .master = -1, .slave = -1};
    prefs_io io = {
        .network_read = network_read,
        .network_save = network_save,
        .save = real_save,
        .change = change_password,
        .sound = audio_control,
        .context = &app,
        .inspect = inspect_system,
        .control = system_control,
        .administrator = !geteuid()
    };
#ifdef OK_GUI_NATIVE
    io.edit = real_edit;
#endif
    if (prefs_init(&app.prefs, fonts, &app.chrome, &io, width, height))
    {
        errno = ENOMEM;
        return fail("init");
    }
    gui_name_style style;
    gui_locale locale;
    int locale_set;
    gui_settings_read(&style, &locale, &locale_set);
    int locale_mode = !gui_settings_own("locale") ? PREFS_LOCALE_AUTO
                      : locale == GUI_LOCALE_ZH   ? PREFS_LOCALE_ZH
                                                  : PREFS_LOCALE_EN;
    char wallpaper_name[32] = "";
    gui_settings_get("wallpaper", wallpaper_name, sizeof(wallpaper_name));
    prefs_set(&app.prefs, style == GUI_NAMES_PLAIN, locale_mode, gui_wallpaper_find(wallpaper_name));
    const char* fun_title = gui_display_name_as("settings", GUI_NAMES_FUN, "Settings");
    const char* plain_title = gui_display_name_as("settings", GUI_NAMES_PLAIN, "Settings");
    prefs_titles(&app.prefs, fun_title, plain_title);
    app.prefs.retitled = 0; /* the window opens with the title of the stored style */
    gui_window_handlers handlers = {
        .display = display,
        .ready = ready,
        .timer = timeout,
        .widgets = &app.prefs.ui,
        .draw = draw,
        .key = key,
#ifdef OK_GUI_NATIVE
        .capture_shortcut = &app.prefs.capture,
        .key_cancel = cancel_capture,
        .text_state = text_state,
        .text_edit = text_edit,
#endif
        .pointer_button = pointer_button,
        .pointer_cancel = pointer_cancel,
        .wheel = wheel,
        .presented = presented,
        .close = close_request,
        .focus = focus
    };
    app.window = gui_window_open(app.chrome.name, "org.obfuscationos.settings", width, height, &handlers, &app);
    if (!app.window)
    {
        return fail("window");
    }
    connect_display(&app);
    char title_hex[2 * 127 + 1], fun_hex[2 * 127 + 1], plain_hex[2 * 127 + 1];
    report_hex(title_hex, sizeof(title_hex), app.chrome.name);
    report_hex(fun_hex, sizeof(fun_hex), app.prefs.titles[0]);
    report_hex(plain_hex, sizeof(plain_hex), app.prefs.titles[1]);
    gui_report(
        "OK_PREFS ready window=%dx%d font=%d style=%d title=%s titles=%s,%s\n",
        width,
        height,
        size,
        (style == GUI_NAMES_PLAIN) + 2 * locale_mode + 6 * app.prefs.wallpaper_choice + 18 * app.prefs.chinese,
        title_hex,
        fun_hex,
        plain_hex
    );
    gui_window_redraw(app.window);
    int status = gui_window_run(app.window);
    const int ended = status && errno == ENXIO; /* the desktop, not this program */
    if (status && !ended)
    {
        fail("dispatch");
    }
    if (app.controls.fd >= 0)
    {
        close(app.controls.fd);
    }
    if (app.password.fd >= 0)
    {
        close(app.password.fd);
    }
    network_close(&app.network);
    gui_window_close(app.window);
    prefs_free(&app.prefs);
    gui_chrome_close(&app.chrome);
    gui_report("OK_PREFS exit=%d\n", status);
    return status;
}
