/*
 * Reference renderer of the greeter and the desktop shell (hosted, no
 * Wayland): it redraws the frames that wlgreeter and wldesktop reported and
 * compares digests. A frame depends on its marker's STATE, the output size
 * and what the harness knows besides (the user list, the typed name, the
 * number of password dots, the entries directory), so no history is replayed.
 *
 *   shell_reference FONT_DIR NAMES_TSV ENTRIES_DIR < SCRIPT
 *
 * Script lines:
 *   users NAME[,NAME...]|-        the greeter's user list
 *   lock NAME|-                   the locked session's user
 *   name TEXT|-                   the first-account form's typed name
 *   dots N M                      characters in the password fields
 *   greeter WxH DIGEST|- STATE    a frame of wlgreeter
 *   SURFACE WxH DIGEST|- locale=L style=S STATE
 *                                 a frame of wldesktop: background, panel,
 *                                 menu, power, confirm or notice
 *   places                        the last panel's hit ranges, "place KIND TASK X0 X1"
 *   ppm PATH                      write the last frame
 * Output: "frame I digest=0x... match|MISMATCH|unchecked", then
 * "frames=N mismatched=M".
 */
#include "desktop.h"
#include "greeter.h"

#include <errno.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t* pixels;
static int width, height;
static const gui_font_data* data;
static dk_fonts fonts;
static dk_entry entries[DK_MAX_ENTRIES];
static int entry_count;
static char users[GR_MAX_USERS][SC_NAME], lock_user[SC_NAME], typed[64];
static int user_count, dots[2];

static int unhex(const char* hex, char* out, size_t capacity)
{
    size_t length = strlen(hex);
    memset(out, 0, capacity);
    if (!strcmp(hex, "-"))
    {
        return 0;
    }
    if (length % 2 || length / 2 >= capacity)
    {
        return -1;
    }
    for (size_t index = 0; index < length; index += 2)
    {
        unsigned value;
        if (sscanf(hex + index, "%2x", &value) != 1)
        {
            return -1;
        }
        out[index / 2] = (char)value;
    }
    return 0;
}

static dk_panel panel;

static int draw_greeter(gui_canvas* canvas, const char* state)
{
    static gr_app app;
    if (app.data && (app.width != width || app.height != height))
    {
        gr_free(&app);
    }
    if (!app.data && gr_init(&app, data, width, height, 0))
    {
        return -1;
    }
    memcpy(app.users, users, sizeof(users));
    memcpy(app.lock_user, lock_user, sizeof(lock_user));
    memcpy(app.name, typed, sizeof(typed));
    app.user_count = user_count;
    app.secret.length = (size_t)dots[0];
    app.again.length = (size_t)dots[1];
    if (gr_restore(&app, state))
    {
        return -1;
    }
    gr_draw(&app, canvas);
    return 0;
}

static int draw_surface(const char* surface, gui_canvas* canvas, const char* state)
{
    int locale, style, at = 0;
    if (sscanf(state, "locale=%d style=%d %n", &locale, &style, &at) != 2 || !at)
    {
        return -1;
    }
    state += at;
    gui_names_configure(
        style == GUI_NAMES_PLAIN ? GUI_NAMES_PLAIN : GUI_NAMES_FUN,
        locale == GUI_LOCALE_ZH ? GUI_LOCALE_ZH : GUI_LOCALE_EN
    );
    if (!strcmp(surface, "background"))
    {
        int wallpaper;
        if (sscanf(state, "wallpaper=%d", &wallpaper) != 1)
        {
            return -1;
        }
        gui_wallpaper_draw(canvas, wallpaper, data);
    }
    else if (!strcmp(surface, "panel"))
    {
        panel.width = width;
        if (dk_panel_restore(&panel, state))
        {
            return -1;
        }
        dk_panel_draw(&panel, &fonts, entries, entry_count, canvas);
    }
    else if (!strcmp(surface, "inbox"))
    {
        dk_inbox box = {0};
        int used = 0;
        if (sscanf(state, "quiet=%d selected=%d count=%d%n", &box.quiet, &box.selected, &box.count, &used) != 3
            || box.count < 0 || box.count > DK_NOTICES || box.selected < 0
            || box.selected >= (box.count ? box.count : 1))
        {
            return -1;
        }
        state += used;
        for (int i = 0; i < box.count; i++)
        {
            char title[192], body[320];
            int reopen;
            dk_item* row = &box.items[i];
            if (sscanf(state, " %d %191s %319s%n", &reopen, title, body, &used) != 3
                || unhex(title, row->notice.title, sizeof(row->notice.title))
                || unhex(body, row->notice.body, sizeof(row->notice.body)))
            {
                return -1;
            }
            row->reopen[0] = reopen ? 'x' : 0;
            state += used;
        }
        dk_inbox_draw(&box, &fonts, canvas);
    }
    else if (!strcmp(surface, "sheet"))
    {
        static dk_sheet sheet;
        if (dk_sheet_restore(&sheet, state))
        {
            return -1;
        }
        dk_sheet_draw(&sheet, &fonts, canvas);
    }
    else if (!strcmp(surface, "menu"))
    {
        dk_menu menu = {.entries = entries, .count = entry_count};
        if (sscanf(state, "selected=%d", &menu.selected) != 1)
        {
            return -1;
        }
        dk_menu_draw(&menu, &fonts, canvas);
    }
    else if (!strcmp(surface, "power"))
    {
        dk_powermenu power;
        if (sscanf(state, "selected=%d", &power.selected) != 1)
        {
            return -1;
        }
        dk_power_draw(&power, &fonts, canvas);
    }
    else if (!strcmp(surface, "volume"))
    {
        int level, muted;
        if (sscanf(state, "volume=%d muted=%d", &level, &muted) != 2 || level < 0 || level > 100)
        {
            return -1;
        }
        dk_volume_draw(level, muted, &fonts, canvas);
        int focus;
        if (sscanf(state, "volume=%*d muted=%*d focus=%d", &focus) == 1)
        {
            dk_volume_focus(canvas, focus);
        }
    }
    else if (!strcmp(surface, "confirm"))
    {
        static dk_confirm confirm;
        int what, windows, focus, pressed;
        if (sscanf(state, "what=%d windows=%d focus=%d pressed=%d", &what, &windows, &focus, &pressed) != 4 || what < 0
            || what >= DK_POWERS || pressed > 1 || dk_confirm_open(&confirm, &fonts, (enum dk_power)what, windows))
        {
            return -1;
        }
        confirm.ui.focus = focus;
        if (pressed >= 0)
        {
            confirm.ui.widgets[pressed].pressed = 1;
        }
        dk_confirm_draw(&confirm, &fonts, canvas);
        dk_confirm_close(&confirm);
    }
    else if (!strcmp(surface, "notice"))
    {
        dk_notice notice = {0};
        char title[256], body[400];
        if (sscanf(state, "title=%255s body=%399s", title, body) != 2
            || unhex(title, notice.title, sizeof(notice.title)) || unhex(body, notice.body, sizeof(notice.body)))
        {
            return -1;
        }
        const char* fault = strstr(state, " fault=");
        if (fault && sscanf(fault, " fault=%d pressed=%d", &notice.fault, &notice.pressed) != 2)
        {
            return -1;
        }
        notice.review = strstr(state, " media=1") != NULL;
        dk_notice_draw(&notice, &fonts, canvas);
    }
    else
    {
        return -1;
    }
    /* What shell.c makes of the key colour. */
    if (strcmp(surface, "background") && strcmp(surface, "panel"))
    {
        for (int index = 0; index < width * height; ++index)
        {
            if (pixels[index] == GUI_TRANSPARENT)
            {
                pixels[index] = 0;
            }
        }
    }
    return 0;
}

static int write_ppm(const char* path)
{
    FILE* file = fopen(path, "wb");
    if (!file)
    {
        return -1;
    }
    fprintf(file, "P6\n%d %d\n255\n", width, height);
    for (int index = 0; index < width * height; ++index)
    {
        uint32_t p = pixels[index];
        unsigned char rgb[3] = {(unsigned char)(p >> 16), (unsigned char)(p >> 8), (unsigned char)p};
        fwrite(rgb, 1, 3, file);
    }
    return fclose(file);
}

int main(int argc, char** argv)
{
    static char line[DK_LINE + 256];
    int frames = 0, mismatched = 0, skipped;
    if (argc != 4)
    {
        fprintf(stderr, "usage: shell_reference FONT_DIR NAMES_TSV ENTRIES_DIR < SCRIPT\n");
        return 2;
    }
    data = gui_font_data_load(argv[1]);
    if (!data || dk_fonts_open(&fonts, data) || gui_names_load(argv[2], "/dev/null"))
    {
        fprintf(stderr, "shell_reference: fonts or names: %s\n", strerror(errno));
        return 2;
    }
    entry_count = dk_entries_load(argv[3], entries, DK_MAX_ENTRIES, &skipped, NULL);
    while (fgets(line, sizeof(line), stdin))
    {
        char word[32], expected[16];
        int at = 0, bad = 0;
        line[strcspn(line, "\n")] = 0;
        if (sscanf(line, "%31s%n", word, &at) != 1)
        {
            continue;
        }
        at += line[at] == ' ';
        const char* rest = line + at;
        if (!strcmp(word, "users"))
        {
            user_count = 0;
            memset(users, 0, sizeof(users));
            for (const char* name = strcmp(rest, "-") ? rest : ""; *name && user_count < GR_MAX_USERS;)
            {
                size_t length = strcspn(name, ",");
                snprintf(users[user_count++], SC_NAME, "%.*s", (int)length, name);
                name += length + (name[length] == ',');
            }
        }
        else if (!strcmp(word, "lock"))
        {
            snprintf(lock_user, sizeof(lock_user), "%s", strcmp(rest, "-") ? rest : "");
        }
        else if (!strcmp(word, "name"))
        {
            snprintf(typed, sizeof(typed), "%s", strcmp(rest, "-") ? rest : "");
        }
        else if (!strcmp(word, "dots"))
        {
            bad = sscanf(rest, "%d %d", &dots[0], &dots[1]) != 2 || dots[0] < 0 || dots[1] < 0
                  || dots[0] > (int)GUI_SECRET_MAX || dots[1] > (int)GUI_SECRET_MAX;
        }
        else if (!strcmp(word, "places"))
        {
            static const char* const kinds[] =
                {"none", "menu", "task", "close", "more", "im", "net", "clock", "power", "sound", "workspace", "pin"};
            int start = 0, task, next_task;
            enum dk_hit hit = dk_panel_hit(&panel, &fonts, 0, 10, &task);
            for (int x = 1; x <= panel.width; ++x)
            {
                enum dk_hit next = dk_panel_hit(&panel, &fonts, x, 10, &next_task);
                if (next == hit && next_task == task)
                {
                    continue;
                }
                if (hit != DK_HIT_NONE)
                {
                    printf("place %s %d %d %d\n", kinds[hit], task, start, x);
                }
                start = x;
                hit = next;
                task = next_task;
            }
        }
        else if (!strcmp(word, "ppm"))
        {
            bad = !pixels || write_ppm(rest);
        }
        else
        {
            at = 0;
            if (sscanf(rest, "%dx%d %15s %n", &width, &height, expected, &at) != 3 || !at || width < 1 || height < 1
                || width > 4096 || height > 4096)
            {
                bad = 1;
            }
            else
            {
                free(pixels);
                pixels = calloc((size_t)width * (size_t)height, 4);
                gui_canvas canvas;
                gui_canvas_init(&canvas, pixels, width, height, width);
                bad = !pixels
                      || (!strcmp(word, "greeter") ? draw_greeter(&canvas, rest + at)
                                                   : draw_surface(word, &canvas, rest + at));
                if (!bad)
                {
                    char digest[16];
                    snprintf(digest, sizeof(digest), "0x%08x", gui_canvas_digest(&canvas));
                    const char* verdict = !strcmp(expected, "-")      ? "unchecked"
                                          : !strcmp(expected, digest) ? "match"
                                                                      : "MISMATCH";
                    mismatched += !strcmp(verdict, "MISMATCH");
                    printf("frame %d digest=%s %s %s\n", ++frames, digest, verdict, word);
                }
            }
        }
        if (bad)
        {
            fprintf(stderr, "shell_reference: bad line: %.200s\n", line);
            return 2;
        }
    }
    printf("frames=%d mismatched=%d\n", frames, mismatched);
    return mismatched != 0;
}
