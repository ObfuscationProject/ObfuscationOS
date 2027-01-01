/* The greeter's core (greeter.h). */
#include "greeter.h"

#include <errno.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAD 24
#define FIELD 40
#define REFRESH_SECONDS 10

static const char* const mode_names[GR_MODES] = {"starting", "enroll", "login", "lock", "opening", "power"};
static const char* const message_names[GR_MESSAGES] = {
    "none",
    "denied",
    "no-service",
    "refused",
    "bad-name",
    "empty",
    "mismatch",
    "power-failed",
    "name-taken",
    "busy",
    "account-exists",
    "too-long"
};

static int layout(gr_app* app, int preserve);

/* ---- state ---------------------------------------------------------------------- */

static void clear_secrets(gr_app* app)
{
    gui_secret_clear(&app->secret);
    gui_secret_clear(&app->again);
}

static void enter(gr_app* app, enum gr_mode mode, enum gr_message message)
{
    if (mode != app->mode)
    {
        clear_secrets(app);
    }
    app->mode = mode;
    app->message = message;
    app->busy = 0;
    app->elapsed = 0;
    app->confirm = 0;
    layout(app, 0);
}

static void ask(gr_app* app, enum sc_request request)
{
    app->wanted = (int)request;
}

static void check(gr_app* app, enum sc_request request)
{
    app->busy = 1;
    app->elapsed = 0;
    app->message = GR_NOTHING;
    ask(app, request);
    layout(app, 0);
}

static void appearance(gr_app* app, const char* look)
{
    if (ss_look_valid(look))
    {
        gui_names_configure((gui_name_style)(look[1] - '0'), (gui_locale)(look[0] - '0'));
        app->wallpaper = look[2] - '0';
    }
    else
    {
        gui_names_configure(app->system_style, app->system_locale);
        app->wallpaper = app->system_wallpaper;
    }
}

void gr_begin(gr_app* app, int lock, unsigned session, const char* user, const char* look)
{
    app->loading = app->editing = app->retry_users = 0;
    app->enrollment_error = GR_NOTHING;
    if (app->session && !(lock && session))
    {
        appearance(app, NULL);
    }
    app->session = session;
    snprintf(app->lock_user, sizeof(app->lock_user), "%s", user && sc_name_valid(user) ? user : "");
    if (lock && session)
    {
        appearance(app, look);
        enter(app, GR_LOCK, GR_NOTHING);
        return;
    }
    if (app->language)
    {
        gui_names_configure(app->system_style, app->language(0, 1, app->system_locale));
    }
    enter(app, GR_STARTING, GR_NOTHING);
    ask(app, SC_USERS);
}

int gr_take(gr_app* app, gr_call* call)
{
    if (app->layout_failed || app->wanted < 0)
    {
        return 0;
    }
    memset(call, 0, sizeof(*call));
    call->request = (enum sc_request)app->wanted;
    app->loading = call->request == SC_USERS;
    if (app->loading)
    {
        app->pending_users = app->retry_users = 0;
        app->refresh_in = REFRESH_SECONDS;
        if (app->mode == GR_STARTING && app->message)
        {
            app->message = GR_NOTHING;
            app->ui.dirty = 1; /* a new minute alone redraws only the clock */
        }
    }
    if (call->request == SC_ENROLL_LOGIN)
    {
        call->user = app->name;
    }
    else if (call->request == SC_AUTHENTICATE)
    {
        call->user = app->users[app->user];
    }
    if (call->request == SC_UNLOCK)
    {
        call->id = app->session;
    }
    if (call->user || call->id)
    {
        call->secret = &app->secret;
    }
    app->running = call->request;
    app->wanted = -1;
    return 1;
}

static void failed(gr_app* app, enum gr_message message)
{
    if (app->running == SC_SHUTDOWN || app->running == SC_REBOOT)
    {
        app->retry_users = app->mode == GR_STARTING;
        enter(app, app->mode, GR_POWER_FAILED);
        return;
    }
    if (app->running == SC_ENROLL_LOGIN && message != GR_NAME_TAKEN && message != GR_DENIED)
    {
        gr_begin(app, 0, 0, NULL, NULL); /* The account may already be durable. */
        app->enrollment_error = message;
        return;
    }
    if (app->running == SC_USERS)
    {
        app->loading = 0;
        if (app->mode != GR_STARTING)
        {
            return; /* Keep the last complete form until the next refresh. */
        }
        app->retry_users = 1;
        app->message = GR_NO_SERVICE;
        app->mode = GR_STARTING;
        layout(app, 0);
        return;
    }
    clear_secrets(app);
    enter(app, app->mode, message);
}

void gr_sent(gr_app* app, int error)
{
    if (error)
    {
        failed(app, GR_NO_SERVICE);
    }
    else if (app->running == SC_ENROLL_LOGIN || app->running == SC_AUTHENTICATE || app->running == SC_UNLOCK)
    {
        clear_secrets(app);
    }
}

static int idle_form(const gr_app* app)
{
    return !app->busy && !app->confirm && !app->editing && !gr_filled(app) && app->wanted < 0;
}

static void refresh_users(gr_app* app)
{
    if (app->mode == GR_ENROLL || app->mode == GR_LOGIN || app->mode == GR_STARTING)
    {
        app->retry_users = 1;
        if (!app->loading && idle_form(app))
        {
            ask(app, SC_USERS);
        }
    }
}

static void apply_users(gr_app* app)
{
    app->loading = 0;
    if (app->pending_users < 0)
    {
        failed(app, GR_NO_SERVICE);
        return;
    }
    const int starting = app->mode == GR_STARTING;
    if (app->confirm || (!starting && !idle_form(app)))
    {
        app->retry_users = 1;
        return;
    }
    if (!starting && app->pending_users == app->user_count
        && !memcmp(app->users, app->snapshot, (size_t)app->user_count * SC_NAME))
    {
        return;
    }
    /* The administrator is the first; the next one is for every day. What was
     * selected stays, if there was a choice. */
    int selected = app->pending_users > 1;
    for (int i = 0; i < app->pending_users; ++i)
    {
        if (app->user_count > 1 && app->user >= 0 && app->user < app->user_count
            && !strcmp(app->users[app->user], app->snapshot[i]))
        {
            selected = i;
        }
    }
    app->user = selected;
    app->user_count = app->pending_users;
    memcpy(app->uid, app->pending_uid, sizeof(app->uid));
    memcpy(app->users, app->snapshot, (size_t)app->user_count * SC_NAME);
    enum gr_message message = app->enrollment_error;
    if (app->first_start && app->user_count == 1 && !strcmp(app->users[0], "root"))
    {
        enter(app, GR_ENROLL, message);
    }
    else if (app->user_count)
    {
        /* A timed-out enrollment can commit after an empty snapshot. */
        app->enrollment_error = GR_NOTHING;
        enter(app, GR_LOGIN, message ? GR_ACCOUNT_EXISTS : GR_NOTHING);
    }
    else
    {
        enter(app, GR_ENROLL, message);
    }
}

void gr_reply(gr_app* app, const struct sc_reply* reply)
{
    if (reply->kind == SC_CLOSED || reply->kind == SC_BAD)
    {
        failed(app, GR_NO_SERVICE);
        return;
    }
    if (reply->kind == SC_ERROR)
    {
        failed(
            app,
            !strcmp(reply->text, "denied") ? GR_DENIED
            : !strcmp(reply->text, "name") ? GR_NAME_TAKEN
            : !strcmp(reply->text, "busy") ? GR_BUSY
                                           : GR_REFUSED
        );
        return;
    }
    switch (app->running)
    {
        case SC_USERS:
            if (reply->kind == SC_USER && app->pending_users >= 0 && app->pending_users < GR_MAX_USERS
                && (reply->uid == 0) == (app->pending_users == 0))
            {
                app->pending_uid[app->pending_users] = reply->uid;
                memcpy(app->snapshot[app->pending_users++], reply->text, SC_NAME);
            }
            else if (reply->kind == SC_END)
            {
                apply_users(app);
            }
            else
            {
                app->pending_users = -1;
            }
            break;
        case SC_ENROLL_LOGIN:
        case SC_AUTHENTICATE:
            if (reply->kind == SC_CREATED)
            {
                app->session = reply->id;
                memcpy(app->lock_user, app->running == SC_ENROLL_LOGIN ? app->name : app->users[app->user], SC_NAME);
                enter(app, GR_OPENING, GR_NOTHING);
            }
            else if (app->running == SC_ENROLL_LOGIN)
            {
                failed(app, GR_NO_SERVICE);
            }
            break;
        case SC_UNLOCK:
            if (reply->kind == SC_OK)
            {
                enter(app, GR_OPENING, GR_NOTHING);
            }
            break;
        case SC_SHUTDOWN:
        case SC_REBOOT:
            if (reply->kind == SC_OK)
            {
                enter(app, GR_POWER, GR_NOTHING);
            }
            break;
        default:
            break;
    }
}

int gr_event(gr_app* app, const struct sc_reply* event)
{
    if (event->kind == SC_OK)
    {
        if (app->watched)
        {
            refresh_users(app);
        }
        app->watched = 1;
        return 0;
    }
    if (event->kind != SC_EVENT)
    {
        return 0;
    }
    if (!strcmp(event->text, "shutdown"))
    {
        app->wanted = -1;
        enter(app, GR_POWER, GR_NOTHING);
    }
    else if (!strcmp(event->text, "created"))
    {
        refresh_users(app);
        return 0; /* Let a pending check or snapshot finish. */
    }
    else if (!strcmp(event->text, "locked"))
    {
        if (app->session != event->id)
        {
            app->lock_user[0] = 0; /* a session this greeter did not open */
        }
        appearance(app, event->look);
        app->session = event->id;
        app->wanted = -1;
        enter(app, GR_LOCK, GR_NOTHING);
    }
    else if (!strcmp(event->text, "unlocked") && app->mode == GR_LOCK)
    {
        enter(app, GR_OPENING, GR_NOTHING);
    }
    else if (
        !strcmp(event->text, "ended") && (app->mode == GR_OPENING || app->mode == GR_LOCK) && event->id == app->session
    )
    {
        gr_begin(app, 0, 0, NULL, NULL);
    }
    else
    {
        return 0; /* `created` may come before the CREATED reply */
    }
    return 1;
}

int gr_tick(gr_app* app, const struct tm* now, int busy_seconds)
{
    int changed = now->tm_min != app->now.tm_min || now->tm_hour != app->now.tm_hour || now->tm_mday != app->now.tm_mday
                  || now->tm_mon != app->now.tm_mon;
    app->now = *now;
    if (app->busy && busy_seconds != app->elapsed)
    {
        app->elapsed = busy_seconds;
        changed = 1;
    }
    if (app->editing)
    {
        --app->editing;
    }
    if (app->refresh_in)
    {
        --app->refresh_in;
    }
    if (app->retry_users || (!app->refresh_in && (app->mode == GR_ENROLL || app->mode == GR_LOGIN)))
    {
        refresh_users(app);
    }
    return changed;
}

/* ---- actions -------------------------------------------------------------------- */

static void complain(gr_app* app, enum gr_message message, gui_widget* where)
{
    app->message = message;
    gui_focus(&app->ui, where);
    app->ui.dirty = 1;
}

static void submit(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    gr_app* app = user;
    if (app->busy)
    {
        return;
    }
    if (app->secret.overflow || app->again.overflow)
    {
        complain(app, GR_TOO_LONG, app->secret.overflow ? app->secret_field : app->again_field);
        return;
    }
    if (app->mode == GR_ENROLL)
    {
        snprintf(app->name, sizeof(app->name), "%s", app->name_entry->text);
        if (!sc_name_valid(app->name))
        {
            complain(app, GR_BAD_NAME, app->name_entry);
        }
        else if (!app->secret.length)
        {
            complain(app, GR_EMPTY, app->secret_field);
        }
        else if (!gui_secret_equal(&app->secret, &app->again))
        {
            gui_secret_clear(&app->again);
            complain(app, GR_MISMATCH, app->again_field);
        }
        else
        {
            check(app, SC_ENROLL_LOGIN);
        }
        return;
    }
    if (!app->secret.length)
    {
        complain(app, GR_EMPTY, app->secret_field);
    }
    else
    {
        check(app, app->mode == GR_LOCK ? SC_UNLOCK : SC_AUTHENTICATE);
    }
}

/* Enter in the name or the first password goes on to the next field. */
static void next_field(gui_widget* widget, int index, void* user)
{
    (void)index;
    gr_app* app = user;
    gui_focus(&app->ui, widget == app->name_entry ? app->secret_field : app->again_field);
}

static void switch_enrollment(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    gr_app* app = user;
    enter(app, app->mode == GR_LOGIN ? GR_ENROLL : GR_LOGIN, GR_NOTHING);
}

static void select_user(gr_app* app, int index)
{
    if (app->user != index)
    {
        app->user = index;
        clear_secrets(app);
        app->message = GR_NOTHING;
    }
    if (app->language && index >= 0 && index < app->user_count)
    {
        gui_locale previous = gui_names_locale();
        gui_locale chosen = app->language(app->uid[index], 0, app->system_locale);
        if (chosen != previous)
        {
            gui_names_configure(gui_names_style(), chosen);
            if (layout(app, 1))
            {
                gui_names_configure(gui_names_style(), previous);
            }
        }
    }
}

static void choose_user(gui_widget* widget, int index, void* user)
{
    (void)widget;
    gr_app* app = user;
    select_user(app, index);
    gui_focus(&app->ui, app->secret_field);
}

static void ask_power(gr_app* app, int request)
{
    clear_secrets(app);
    app->confirm = request;
    app->message = GR_NOTHING;
    layout(app, 0);
}

static void shut_down(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    ask_power(user, SC_SHUTDOWN);
}

static void restart(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    ask_power(user, SC_REBOOT);
}

static void power_yes(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    gr_app* app = user;
    check(app, (enum sc_request)app->confirm);
}

static void power_no(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    gr_app* app = user;
    app->confirm = 0;
    layout(app, 0);
}

static void switch_language(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    gr_app* app = user;
    if (app->name_entry)
    {
        snprintf(app->name, sizeof(app->name), "%s", app->name_entry->text);
    }
    gui_locale previous = gui_names_locale();
    gui_names_configure(gui_names_style(), previous == GUI_LOCALE_ZH ? GUI_LOCALE_EN : GUI_LOCALE_ZH);
    if (layout(app, 1))
    {
        gui_names_configure(gui_names_style(), previous);
    }
}

/* ---- layout --------------------------------------------------------------------- */

static int card_width(const gr_app* app)
{
    int width = app->large ? 540 : OK_THEME_CARD_WIDTH;
    return app->width - 32 < width ? app->width - 32 : width;
}

static int card_x(const gr_app* app)
{
    return (app->width - card_width(app)) / 2;
}

static int shows_fields(const gr_app* app)
{
    return !app->confirm && !app->busy && (app->mode == GR_ENROLL || app->mode == GR_LOGIN || app->mode == GR_LOCK);
}

/* The first account's three fields need the clock's place on a small output. */
static int shows_clock(const gr_app* app)
{
    return !app->compact || app->mode != GR_ENROLL;
}

/* The heights of the card's parts; gr_draw uses the same ones. */
static int head_height(const gr_app* app)
{
    /* The seal, the heading and the line below it. */
    return (app->compact ? 12 : PAD + OK_THEME_SEAL_CARD + 12) + 34 + 26;
}

#define LABEL_HEIGHT 22
#define MESSAGE_HEIGHT 26

static int list_rows(const gr_app* app)
{
    int most = app->compact ? 2 : 4;
    return app->mode == GR_LOGIN && app->user_count > 1 ? (app->user_count < most ? app->user_count : most) : 0;
}

static gui_widget* dark_button(gr_app* app, int right, const char* text, const char* icon, gui_action action)
{
    int width = gui_text_width(app->ui_fonts, text, strlen(text)) + 32 + (icon ? 26 : 0);
    gui_widget* button =
        gui_button(&app->ui, right - width, app->height - (app->compact ? 44 : 64), width, 36, text, action, app);
    if (button)
    {
        button->dark = 1;
        button->icon = icon ? gui_icon_find(icon) + 1 : 0;
        button->disabled = app->busy;
    }
    return button;
}

static void remember_field(gr_app* app)
{
    gui_widget* focus = gui_focused(&app->ui);
    gui_widget** fields[] = {&app->name_entry, &app->secret_field, &app->again_field, &app->user_list};
    for (size_t i = 0; focus && i < sizeof(fields) / sizeof(fields[0]); ++i)
    {
        if (focus == *fields[i])
        {
            app->last_field = fields[i];
            return;
        }
    }
}

static int build_form(gr_app* app, int preserve)
{
    gui_ui* ui = &app->ui;
    const unsigned generation = ui->text_field;
    gui_action button = NULL;
    if (preserve)
    {
        remember_field(app);
        gui_widget* focus = gui_focused(ui);
        if (focus && focus->kind == GUI_BUTTON && focus->action != switch_language)
        {
            button = focus->action;
        }
    }
    else
    {
        app->last_field = NULL;
    }
    app->allow_repeat = 0;
    gui_ui_init(ui, app->ui_fonts);
    ui->text_field = generation + 1;
    ui->bold = app->bold;
    app->name_entry = app->secret_field = app->again_field = app->user_list = NULL;
    const int x = card_x(app) + PAD, width = card_width(app) - 2 * PAD;
    const int field = LABEL_HEIGHT + FIELD + (app->compact ? 4 : 10);
    int body = MESSAGE_HEIGHT + 44; /* a message or the waiting line */
    const int rows = list_rows(app);
    if (shows_fields(app))
    {
        body = (app->mode == GR_ENROLL ? 3 : 1) * field + MESSAGE_HEIGHT + FIELD + 8;
        if (rows)
        {
            body += rows * gui_row_height(ui) + 4 + 12;
        }
    }
    else if (app->confirm && !app->busy)
    {
        body = FIELD + 24;
    }
    app->card_height = head_height(app) + 12 + body + (app->compact ? 10 : 18);
    int above = !shows_clock(app) ? 20
                : app->compact    ? 100
                                  : 230,
        room = app->height - above - (app->compact ? 52 : 84);
    app->card_y = above + (room > app->card_height ? (room - app->card_height) / 4 : 0);
    int y = app->card_y + head_height(app) + 12;
    gui_widget* first = NULL;
    if (shows_fields(app))
    {
        if (rows)
        {
            int height = rows * gui_row_height(ui) + 4;
            app->user_list = gui_list(ui, x, y, width, height, choose_user, app);
            if (!app->user_list)
            {
                return -1;
            }
            for (int index = 0; index < app->user_count; ++index)
            {
                if (gui_list_add(app->user_list, app->users[index]))
                {
                    return -1;
                }
            }
            app->user_list->selected = app->user;
            y += height + 12;
        }
        if (app->mode == GR_ENROLL)
        {
            app->name_entry = gui_entry(ui, x, y + LABEL_HEIGHT, width, FIELD, app->name, next_field, app);
            y += field;
        }
        app->secret_field = gui_secret_field(
            ui,
            x,
            y + LABEL_HEIGHT,
            width,
            FIELD,
            &app->secret,
            app->mode == GR_ENROLL ? next_field : submit,
            app
        );
        y += field;
        if (app->mode == GR_ENROLL)
        {
            app->again_field = gui_secret_field(ui, x, y + LABEL_HEIGHT, width, FIELD, &app->again, submit, app);
            y += field;
        }
        y += MESSAGE_HEIGHT;
        gui_widget* go = gui_button(
            ui,
            x,
            y,
            width,
            FIELD,
            app->mode == GR_ENROLL ? gui_text("Create account", "创建账户")
            : app->mode == GR_LOCK ? gui_text("Unlock", "解锁")
                                   : gui_text("Log in", "登录"),
            submit,
            app
        );
        if (!go || !app->secret_field || (app->mode == GR_ENROLL && (!app->name_entry || !app->again_field)))
        {
            return -1;
        }
        if (app->mode != GR_LOCK && app->user_count == 1 && !strcmp(app->users[0], "root"))
        {
            go->width = (width - 12) / 2;
            const char* other =
                app->mode == GR_LOGIN ? gui_text("Create account", "创建账户") : gui_text("Back to login", "返回登录");
            if (!gui_button(ui, x + width - go->width, y, go->width, FIELD, other, switch_enrollment, app))
            {
                return -1;
            }
        }
        go->primary = 1;
        first = app->mode == GR_ENROLL && (!app->name[0] || app->message == GR_NAME_TAKEN) ? app->name_entry
                                                                                           : app->secret_field;
    }
    else if (app->confirm && !app->busy)
    {
        int half = (width - 12) / 2;
        first = gui_button(ui, x, y + 8, half, FIELD, gui_text("Cancel", "取消"), power_no, app);
        gui_widget* yes = gui_button(
            ui,
            x + half + 12,
            y + 8,
            half,
            FIELD,
            app->confirm == SC_REBOOT ? gui_text("Restart", "重启") : gui_text("Shut down", "关机"),
            power_yes,
            app
        );
        if (!first || !yes)
        {
            return -1;
        }
        yes->primary = 1;
    }
    if (app->mode != GR_POWER && app->mode != GR_OPENING && !app->confirm)
    {
        int edge = app->compact ? 16 : 32;
        if (app->mode != GR_LOCK) /* a session's own user ends it (docs/SEAT_SESSION.md) */
        {
            gui_widget* off = dark_button(app, app->width - edge, gui_text("Shut down", "关机"), "shutdown", shut_down);
            if (!off || !dark_button(app, off->x - 12, gui_text("Restart", "重启"), "restart", restart))
            {
                return -1;
            }
        }
        gui_widget* language = dark_button(app, app->width, gui_text("中文", "English"), NULL, switch_language);
        if (!language)
        {
            return -1;
        }
        language->x = edge;
    }
    if (app->last_field && *app->last_field)
    {
        first = *app->last_field;
    }
    for (int i = 0; button && i < ui->count; ++i)
    {
        if (ui->widgets[i].kind == GUI_BUTTON && ui->widgets[i].action == button)
        {
            first = &ui->widgets[i];
        }
    }
    if (first)
    {
        gui_focus(ui, first);
        remember_field(app);
    }
    ui->dirty = 1;
    return 0;
}

static int layout(gr_app* app, int preserve)
{
    if (app->layout_failed)
    {
        return -1;
    }
    /* Keep ownership of the previous widgets until the new form is complete. */
    gui_ui previous = app->ui;
    gui_widget *name = app->name_entry, *secret = app->secret_field, *again = app->again_field, *list = app->user_list;
    int y = app->card_y, height = app->card_height;
    if (!build_form(app, preserve))
    {
        gui_ui_free(&previous);
        return 0;
    }
    gui_ui_free(&app->ui);
    if (preserve)
    {
        app->ui = previous;
        app->name_entry = name;
        app->secret_field = secret;
        app->again_field = again;
        app->user_list = list;
        app->card_y = y;
        app->card_height = height;
    }
    else
    {
        /* A form for a different mode cannot accept input or send requests. */
        gui_ui_free(&previous);
        gui_ui_init(&app->ui, app->ui_fonts);
        app->name_entry = app->secret_field = app->again_field = app->user_list = NULL;
        app->layout_failed = 1;
        app->wanted = -1;
        clear_secrets(app);
    }
    errno = ENOMEM;
    return -1;
}

static void close_fonts(gui_fontset** fonts)
{
    if (*fonts)
    {
        gui_fontset_close(*fonts);
    }
    *fonts = NULL;
}

int gr_size(gr_app* app, int large)
{
    if (app->large == large)
    {
        return 0;
    }
    gui_fontset* ui = gui_font_data_open(app->data, GUI_FACE_UI, large ? 18 : 15);
    gui_fontset* bold = gui_font_data_open(app->data, GUI_FACE_BOLD, large ? 18 : 15);
    gui_fontset* small = gui_font_data_open(app->data, GUI_FACE_UI, large ? 16 : 13);
    if (!ui || !bold || !small)
    {
        close_fonts(&ui);
        close_fonts(&bold);
        close_fonts(&small);
        return -1;
    }
    if (app->name_entry)
    {
        snprintf(app->name, sizeof(app->name), "%s", app->name_entry->text);
    }
    gui_fontset *old_ui = app->ui_fonts, *old_bold = app->bold, *old_small = app->small;
    app->ui_fonts = ui;
    app->bold = bold;
    app->small = small;
    app->large = large;
    if (layout(app, 1))
    {
        app->ui_fonts = old_ui;
        app->bold = old_bold;
        app->small = old_small;
        app->large = !large;
        close_fonts(&ui);
        close_fonts(&bold);
        close_fonts(&small);
        return -1;
    }
    close_fonts(&old_ui);
    close_fonts(&old_bold);
    close_fonts(&old_small);
    return 0;
}

int gr_resize(gr_app* app, int width, int height)
{
    if (width <= 0 || height <= 0 || app->layout_failed)
    {
        errno = EINVAL;
        return -1;
    }
    const int compact = height < 760;
    gui_fontset* clock =
        gui_font_data_open(app->data, GUI_FACE_BOLD, compact ? OK_THEME_FONT_CLOCK / 2 : OK_THEME_FONT_CLOCK);
    gui_fontset* date = gui_font_data_open(app->data, GUI_FACE_UI, compact ? 14 : OK_THEME_FONT_DATE);
    int old_width = app->width, old_height = app->height, old_compact = app->compact;
    app->width = width;
    app->height = height;
    app->compact = compact;
    /* gr_begin (or gr_restore for replay) builds the initial form. Only
     * a later resize has widgets and focus to preserve. */
    if (!clock || !date || (app->clock && layout(app, 1)))
    {
        app->width = old_width;
        app->height = old_height;
        app->compact = old_compact;
        gui_fontset_close(clock);
        gui_fontset_close(date);
        return -1;
    }
    close_fonts(&app->clock);
    close_fonts(&app->date);
    app->clock = clock;
    app->date = date;
    return 0;
}

int gr_init(gr_app* app, const gui_font_data* fonts, int width, int height, int wallpaper)
{
    memset(app, 0, sizeof(*app));
    app->data = fonts;
    app->system_style = gui_names_style();
    app->system_locale = gui_names_locale();
    app->system_wallpaper = app->wallpaper = wallpaper;
    app->wanted = -1;
    app->ui_fonts = gui_font_data_open(fonts, GUI_FACE_UI, 15);
    app->bold = gui_font_data_open(fonts, GUI_FACE_BOLD, 15);
    app->small = gui_font_data_open(fonts, GUI_FACE_UI, 13);
    app->heading = gui_font_data_open(fonts, GUI_FACE_BOLD, OK_THEME_FONT_HEADING);
    app->seal = gui_font_data_open(fonts, GUI_FACE_BOLD, 25);
    if (!app->ui_fonts || !app->bold || !app->small || !app->heading || !app->seal)
    {
        return -1;
    }
    gui_ui_init(&app->ui, app->ui_fonts);
    return gr_resize(app, width, height);
}

void gr_free(gr_app* app)
{
    clear_secrets(app);
    gui_ui_free(&app->ui);
    gui_fontset** sets[] =
        {&app->ui_fonts, &app->bold, &app->small, &app->heading, &app->clock, &app->date, &app->seal};
    for (size_t index = 0; index < sizeof(sets) / sizeof(sets[0]); ++index)
    {
        close_fonts(sets[index]);
    }
    memset(app, 0, sizeof(*app));
}

/* ---- input ---------------------------------------------------------------------- */

static void track_focus(gr_app* app, int previous_focus)
{
    if (previous_focus != app->ui.focus)
    {
        app->allow_repeat = 0;
        remember_field(app);
    }
}

static void sync_fields(gr_app* app)
{
    if (app->name_entry)
    {
        snprintf(app->name, sizeof(app->name), "%s", app->name_entry->text);
    }
    if (app->user_list && app->user_list->selected != app->user)
    {
        select_user(app, app->user_list->selected);
    }
}

int gr_text_state(gr_app* app, gui_text_state* out)
{
    return !app->layout_failed && !app->busy && app->name_entry && gui_focused(&app->ui) == app->name_entry
           && gui_ui_text_state(&app->ui, out);
}

void gr_text_edit(gr_app* app, const gui_text_edit* edit)
{
    if (!app->layout_failed && !app->busy && app->name_entry && gui_focused(&app->ui) == app->name_entry
        && gui_ui_text_edit(&app->ui, edit))
    {
        sync_fields(app);
    }
}

void gr_key(gr_app* app, const gui_key* key)
{
    int caps = (key->mods & GUI_MOD_CAPS) != 0;
    if (caps != app->caps)
    {
        app->caps = caps;
        app->ui.dirty = 1;
    }
    if (app->layout_failed || !key->pressed || app->busy || (key->pressed == 2 && !app->allow_repeat))
    {
        return;
    }
    if (key->pressed == 1 && key->sym != GUI_KEY_MODIFIER)
    {
        app->allow_repeat = 1;
    }
    if (key->sym == GUI_KEY_ESCAPE)
    {
        app->editing = 0;
        if (app->confirm)
        {
            power_no(NULL, 0, app);
        }
        else
        {
            clear_secrets(app);
            if (app->mode == GR_LOCK && app->secret_field)
            {
                gui_focus(&app->ui, app->secret_field);
            }
            app->message = GR_NOTHING;
            app->ui.dirty = 1;
        }
        return;
    }
    if (app->mode == GR_ENROLL && gui_focused(&app->ui) == app->name_entry)
    {
        app->editing = 3;
    }
    size_t before = app->secret.length + app->again.length;
    int focus = app->ui.focus;
    gui_ui_key(&app->ui, key);
    /* Typing answers the complaint. */
    if (app->secret.overflow || app->again.overflow)
    {
        app->message = GR_TOO_LONG;
        app->ui.dirty = 1;
    }
    else if (app->message == GR_TOO_LONG || (app->message && app->secret.length + app->again.length > before))
    {
        app->message = GR_NOTHING;
    }
    track_focus(app, focus);
    sync_fields(app);
}

void gr_pointer_button(gr_app* app, int x, int y, uint32_t button, int pressed)
{
    if (app->layout_failed || app->busy)
    {
        return;
    }
    int focus = app->ui.focus;
    gui_ui_pointer_button(&app->ui, x, y, button, pressed);
    track_focus(app, focus);
    sync_fields(app);
}

void gr_wheel(gr_app* app, int x, int y, int steps)
{
    gui_ui_wheel(&app->ui, x, y, steps);
}

/* ---- drawing -------------------------------------------------------------------- */

static void text_at(gui_canvas* canvas, gui_fontset* fonts, int x, int y, const char* text, uint32_t rgb)
{
    gui_draw_text(canvas, fonts, x, y + gui_fontset_ascent(fonts), text, strlen(text), rgb);
}

static void text_centred(
    const gr_app* app,
    gui_canvas* canvas,
    gui_fontset* fonts,
    int y,
    const char* text,
    uint32_t rgb
)
{
    text_at(canvas, fonts, (app->width - gui_text_width(fonts, text, strlen(text))) / 2, y, text, rgb);
}

static void chinese_number(char* out, size_t capacity, int value)
{
    static const char* const digits[] = {"", "一", "二", "三", "四", "五", "六", "七", "八", "九"};
    int tens = value / 10;
    snprintf(out, capacity, "%s%s%s", tens > 1 ? digits[tens % 10] : "", tens ? "十" : "", digits[value % 10]);
}

static void date_text(const struct tm* now, char* out, size_t capacity)
{
    static const char* const days[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    static const char* const months[] = {
        "January",
        "February",
        "March",
        "April",
        "May",
        "June",
        "July",
        "August",
        "September",
        "October",
        "November",
        "December"
    };
    static const char* const week[] = {"日", "一", "二", "三", "四", "五", "六"};
    int day = now->tm_wday >= 0 && now->tm_wday < 7 ? now->tm_wday : 0;
    int month = now->tm_mon >= 0 && now->tm_mon < 12 ? now->tm_mon : 0;
    if (gui_names_locale() == GUI_LOCALE_ZH)
    {
        char m[24], d[24];
        chinese_number(m, sizeof(m), month + 1);
        chinese_number(d, sizeof(d), now->tm_mday);
        snprintf(
            out,
            capacity,
            "%s月%s日 星期%s%s",
            m,
            d,
            week[day],
            gui_names_style() == GUI_NAMES_FUN ? "  宜装忙，忌较真" : ""
        );
    }
    else
    {
        snprintf(
            out,
            capacity,
            "%s, %d %s%s",
            days[day],
            now->tm_mday,
            months[month],
            gui_names_style() == GUI_NAMES_FUN ? "  ·  Good day to look busy" : ""
        );
    }
}

static const char* heading_text(const gr_app* app, char* buffer, size_t capacity)
{
    if (app->confirm)
    {
        return app->confirm == SC_REBOOT ? gui_text("Restart?", "要重启吗？") : gui_text("Shut down?", "要关机吗？");
    }
    switch (app->mode)
    {
        case GR_ENROLL:
            return gui_text("Create your account", "创建账户");
        case GR_LOCK:
            if (app->lock_user[0])
            {
                return app->lock_user;
            }
            return gui_display_name("lockscreen", "Lock Screen");
        case GR_LOGIN:
            if (app->user_count == 1 || app->busy)
            {
                return app->users[app->user];
            }
            break;
        default:
            break;
    }
    snprintf(buffer, capacity, "%s", gui_display_name("greeter", "Welcome"));
    return buffer;
}

static const char* subtitle_text(const gr_app* app)
{
    const int fun = gui_names_style() == GUI_NAMES_FUN;
    if (app->confirm)
    {
        return gui_text("Unsaved work will be lost.", "没有保存的内容会丢失。");
    }
    switch (app->mode)
    {
        case GR_ENROLL:
            if (app->user_count)
            {
                if (app->first_start)
                {
                    return gui_text("Use the same name and password to resume.", "请使用原账户名和口令继续。");
                }
                return gui_text("Enter the current root password.", "请输入 root 当前的口令。");
            }
            if (getenv("OK_KEYBOARD") && !strcmp(getenv("OK_KEYBOARD"), "gb"))
            {
                return gui_text(
                    "UK keyboard · Passwords use 1–128 ASCII characters",
                    "英式键盘，口令为 1–128 个 ASCII 字符。"
                );
            }
            return gui_text(
                "US keyboard · Passwords use 1–128 ASCII characters",
                "美式键盘，口令为 1–128 个 ASCII 字符。"
            );
        case GR_LOCK:
            return gui_text("Locked. Enter the password to go on.", "已锁定，输入口令继续。");
        case GR_LOGIN:
            if (app->user_count > 1 && !app->busy)
            {
                return gui_text("Choose an account.", "请选择账户。");
            }
            return fun ? gui_text("Welcome back. Don't trust us just yet.", "欢迎回来。先别急着相信我们。")
                       : gui_text("Welcome back.", "欢迎回来。");
        default:
            return "";
    }
}

static const char* message_text(const gr_app* app)
{
    switch (app->message)
    {
        case GR_DENIED:
            return gui_text("Check your password and try again.", "口令不正确，请重新输入。");
        case GR_NO_SERVICE:
            return gui_text("No response. Try again in a moment.", "暂时没有响应，请稍后重试。");
        case GR_REFUSED:
            if (app->mode == GR_ENROLL)
            {
                return gui_text(
                    "Cannot create account. Check free space and retry.",
                    "无法创建账户。请检查剩余空间后重试。"
                );
            }
            return gui_text("The session service refused this.", "会话服务拒绝了这个请求。");
        case GR_BAD_NAME:
            return gui_text(
                "1–31 characters. Start with a-z or _, then a-z, 0-9, _ or -.",
                "1–31 个字符，首位为 a-z 或 _，其余为 a-z、0-9、_ 或 -。"
            );
        case GR_TOO_LONG:
            return gui_text("Password too long. Ctrl+U clears it.", "口令超过 128 个字符，按 Ctrl+U 清空。");
        case GR_EMPTY:
            return gui_text("Enter a password.", "请输入口令。");
        case GR_MISMATCH:
            return gui_text("The two passwords differ.", "两次输入的口令不一样。");
        case GR_NAME_TAKEN:
            return gui_text("Choose a different account name.", "该用户名不可用，请换一个。");
        case GR_BUSY:
            return gui_text("Still busy. Try again in a moment.", "正忙，请稍后再试。");
        case GR_ACCOUNT_EXISTS:
            return gui_text("Account exists. Try opening the desktop again.", "账户已存在，请重新登录打开桌面。");
        case GR_POWER_FAILED:
            return gui_text("Power action failed. Please try again.", "未能关机或重启，请重试。");
        default:
            return "";
    }
}

static void waiting_text(const gr_app* app, char* out, size_t capacity)
{
    const char* what;
    if (app->mode == GR_POWER || app->running == SC_SHUTDOWN || app->running == SC_REBOOT)
    {
        what = app->running == SC_REBOOT ? gui_text("Restarting", "正在重启") : gui_text("Shutting down", "正在关机");
    }
    else if (app->mode == GR_OPENING)
    {
        what = gui_text("Opening the desktop", "正在打开桌面");
    }
    else if (app->mode == GR_STARTING)
    {
        what = gui_text("Loading accounts", "正在读取账户");
    }
    else if (app->running == SC_ENROLL_LOGIN)
    {
        what = gui_text("Creating the account", "正在创建账户");
    }
    else
    {
        what = gui_text("Checking the password", "正在核对口令");
    }
    /* A slow machine needs a while: say that it still works. */
    if (app->busy && app->elapsed >= 2)
    {
        snprintf(out, capacity, gui_text("%s… %d s", "%s… %d 秒"), what, app->elapsed);
    }
    else
    {
        snprintf(out, capacity, "%s…", what);
    }
}

static void draw_labels(gr_app* app, gui_canvas* canvas)
{
    const struct
    {
        const gui_widget* field;
        const char* text;
    } labels[] = {
        {app->name_entry, gui_text("Name (1–31, start with a-z or _)", "用户名（1–31 位，首位为 a-z 或 _）")},
        {app->secret_field, gui_text("Password", "口令")},
        {app->again_field, gui_text("Password again", "再输入一次口令")},
    };

    for (size_t index = 0; index < sizeof(labels) / sizeof(labels[0]); ++index)
    {
        if (labels[index].field)
        {
            text_at(
                canvas,
                app->small,
                labels[index].field->x,
                labels[index].field->y - 2 - gui_fontset_line_height(app->small),
                labels[index].text,
                OK_THEME_MUTED
            );
        }
    }
    if (app->caps && app->secret_field)
    {
        const char* hint = gui_text("Caps Lock is on", "大写锁定已打开");
        int right = app->secret_field->x + app->secret_field->width;
        text_at(
            canvas,
            app->small,
            right - gui_text_width(app->small, hint, strlen(hint)),
            app->secret_field->y - 2 - gui_fontset_line_height(app->small),
            hint,
            OK_THEME_CINNABAR
        );
    }
}

gui_rect gr_clock_area(const gr_app* app)
{
    if (!shows_clock(app))
    {
        return (gui_rect){0};
    }
    char text[160];
    snprintf(text, sizeof(text), "%02d:%02d", app->now.tm_hour, app->now.tm_min);
    int width = gui_text_width(app->clock, text, strlen(text));
    date_text(&app->now, text, sizeof(text));
    int date = gui_text_width(app->date, text, strlen(text));
    width = (width > date ? width : date) + 16;
    int y = app->compact ? 12 : 40;
    return (gui_rect){
        (app->width - width) / 2,
        y - 4,
        width,
        gui_fontset_line_height(app->clock) + gui_fontset_line_height(app->date) + 8
    };
}

gui_rect gr_card_area(const gr_app* app)
{
    return (gui_rect){card_x(app), app->card_y, card_width(app), app->card_height};
}

gui_rect gr_busy_area(const gr_app* app)
{
    /* Only the elapsed time and the five seals change between busy ticks. */
    gui_rect area = gr_card_area(app);
    int header = head_height(app) + 12;
    area.y += header;
    area.height -= header;
    return area;
}

void gr_draw(gr_app* app, gui_canvas* canvas)
{
    if (app->layout_failed || app->width != canvas->width || app->height != canvas->height)
    {
        gui_fill(canvas, 0, 0, canvas->width, canvas->height, OK_THEME_INK);
        return;
    }
    const int light = gui_wallpaper_light(app->wallpaper);
    gui_wallpaper_draw(canvas, app->wallpaper, NULL);
    char text[160];
    snprintf(text, sizeof(text), "%02d:%02d", app->now.tm_hour, app->now.tm_min);
    int y = app->compact ? 12 : 40;
    if (shows_clock(app))
    {
        text_centred(app, canvas, app->clock, y, text, light ? OK_THEME_TEXT : OK_THEME_PAPER);
        y += gui_fontset_line_height(app->clock) - (app->compact ? 2 : 6);
        date_text(&app->now, text, sizeof(text));
        text_centred(app, canvas, app->date, y, text, light ? OK_THEME_MUTED : OK_THEME_NOTE_TEXT);
    }

    const int x = card_x(app), width = card_width(app);
    gui_box_shadow(
        canvas,
        x,
        app->card_y,
        width,
        app->card_height,
        OK_THEME_RADIUS_CARD,
        OK_THEME_SHADOW_CARD,
        OK_THEME_SHADOW
    );
    gui_box(
        canvas,
        x,
        app->card_y,
        width,
        app->card_height,
        OK_THEME_RADIUS_CARD,
        OK_THEME_PAPER,
        OK_THEME_INK,
        OK_THEME_BORDER_WINDOW
    );
    y = app->card_y + 12;
    if (!app->compact)
    {
        const int size = OK_THEME_SEAL_CARD, left = (app->width - size) / 2;
        y = app->card_y + PAD;
        gui_fill_round(canvas, left, y, size, size, OK_THEME_RADIUS_CARD, OK_THEME_CINNABAR);
        gui_box(canvas, left + 5, y + 5, size - 10, size - 10, 6, OK_THEME_CINNABAR, OK_THEME_PAPER, 1);
        gui_seal(canvas, app->seal, left, y, size, "哄蒙", OK_THEME_PAPER);
        y += size + 12;
    }
    char heading[64];
    text_centred(app, canvas, app->heading, y, heading_text(app, heading, sizeof(heading)), OK_THEME_TEXT);
    text_centred(app, canvas, app->ui_fonts, y + 36, subtitle_text(app), OK_THEME_MUTED);

    const int body = app->card_y + head_height(app) + 12;
    if (shows_fields(app))
    {
        draw_labels(app, canvas);
        const gui_widget* last = app->again_field ? app->again_field : app->secret_field;
        const char* message = message_text(app);
        if (!*message && app->mode == GR_ENROLL)
        {
            text_centred(
                app,
                canvas,
                app->small,
                last->y + FIELD + 7,
                app->user_count
                    ? gui_text("This account starts with the root password.", "新账户的初始口令与 root 相同。")
                    : gui_text(
                          "root, the administrator, starts with the same password.",
                          "管理员账户 root 的初始口令与此相同。"
                      ),
                OK_THEME_MUTED
            );
        }
        text_centred(app, canvas, app->small, last->y + FIELD + 7, message, OK_THEME_CINNABAR);
    }
    else if (!app->confirm || app->busy)
    {
        text_centred(app, canvas, app->small, body - 8, message_text(app), OK_THEME_CINNABAR);
        waiting_text(app, text, sizeof(text));
        text_centred(app, canvas, app->ui_fonts, body + 14, text, OK_THEME_TEXT);
        /* Five seals; one is inked each second. */
        for (int index = 0; index < 5; ++index)
        {
            gui_fill_round(
                canvas,
                app->width / 2 - 46 + index * 20,
                body + 44,
                12,
                12,
                3,
                app->busy && index == app->elapsed % 5 ? OK_THEME_CINNABAR : OK_THEME_AGED_LINE
            );
        }
    }
    gui_ui_draw(&app->ui, canvas);
}

/* ---- markers -------------------------------------------------------------------- */

int gr_filled(const gr_app* app)
{
    return (app->secret_field && app->secret.length) || (app->again_field && app->again.length);
}

void gr_describe(const gr_app* app, char* out, size_t capacity)
{
    int pressed = -1;
    for (int index = 0; index < app->ui.count; ++index)
    {
        if (app->ui.widgets[index].pressed)
        {
            pressed = index;
        }
    }
    snprintf(
        out,
        capacity,
        "mode=%s message=%s confirm=%d busy=%d running=%d elapsed=%d caps=%d user=%d users=%d focus=%d pressed=%d "
        "locale=%d style=%d wallpaper=%d time=%d-%d-%d-%d-%d",
        mode_names[app->mode],
        message_names[app->message],
        app->confirm,
        app->busy,
        (int)app->running,
        app->elapsed,
        app->caps,
        app->user,
        app->user_count,
        app->ui.focus,
        pressed,
        (int)gui_names_locale(),
        (int)gui_names_style(),
        app->wallpaper,
        app->now.tm_mon,
        app->now.tm_mday,
        app->now.tm_wday,
        app->now.tm_hour,
        app->now.tm_min
    );
}

int gr_restore(gr_app* app, const char* line)
{
    char mode[16], message[16];
    int running, focus, pressed, locale, style, users;
    struct tm now = {0};
    if (sscanf(
            line,
            "mode=%15s message=%15s confirm=%d busy=%d running=%d elapsed=%d caps=%d user=%d users=%d focus=%d "
            "pressed=%d locale=%d style=%d wallpaper=%d time=%d-%d-%d-%d-%d",
            mode,
            message,
            &app->confirm,
            &app->busy,
            &running,
            &app->elapsed,
            &app->caps,
            &app->user,
            &users,
            &focus,
            &pressed,
            &locale,
            &style,
            &app->wallpaper,
            &now.tm_mon,
            &now.tm_mday,
            &now.tm_wday,
            &now.tm_hour,
            &now.tm_min
        )
        != 19)
    {
        return -1;
    }
    int found = 0;
    for (int index = 0; index < GR_MODES; ++index)
    {
        if (!strcmp(mode, mode_names[index]))
        {
            app->mode = (enum gr_mode)index, found |= 1;
        }
    }
    for (int index = 0; index < GR_MESSAGES; ++index)
    {
        if (!strcmp(message, message_names[index]))
        {
            app->message = (enum gr_message)index, found |= 2;
        }
    }
    if (found != 3 || users != app->user_count || app->user < 0 || (users && app->user >= users))
    {
        return -1;
    }
    app->running = (enum sc_request)running;
    app->now = now;
    gui_names_configure(
        style == GUI_NAMES_PLAIN ? GUI_NAMES_PLAIN : GUI_NAMES_FUN,
        locale == GUI_LOCALE_ZH ? GUI_LOCALE_ZH : GUI_LOCALE_EN
    );
    if (layout(app, 0) || focus >= app->ui.count || pressed >= app->ui.count)
    {
        return -1;
    }
    app->ui.focus = focus;
    if (pressed >= 0)
    {
        app->ui.widgets[pressed].pressed = 1;
    }
    return 0;
}
