/* The Settings window's core (prefs.h). */
#include "prefs.h"

#include "controls.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECTION_NAMES (GUI_CONTENT_Y + 16)
#define SECTION_LANGUAGE (SECTION_NAMES + 100)
#define SECTION_WALLPAPER (SECTION_LANGUAGE + 100)

/* The window speaks the language it opened with, like every application. */
static const char* text(const prefs_app* app, const char* en, const char* zh)
{
    return app->chinese ? zh : en;
}

#include "pages.h"

static int save_status(prefs_app* app, int error)
{
    char line[160];
    if (error == ESTALE || error == EEXIST)
    {
        snprintf(line, sizeof(line), "%s", text(app, "Save conflict: settings changed", "保存冲突：设置已更改"));
    }
    else if (error)
    {
        const char* format =
            error < 0
                ? text(app, "Changed, but may be lost after restart. Try again.", "已更改，但重启后可能丢失。请重试。")
                : text(app, "Not saved. Check space and access.", "未保存。请检查空间和权限。");
        snprintf(line, sizeof(line), "%s", format);
    }
    else
    {
        snprintf(
            line,
            sizeof(line),
            "%s",
            text(
                app,
                "Saved. The desktop follows now, apps when they restart.",
                "已保存。桌面马上生效，应用重新打开后生效。"
            )
        );
    }
    gui_set_text(app->status, line);
    return error <= 0;
}

static int save(prefs_app* app, const char* key, const char* value)
{
    return save_status(app, app->io.save(app->io.context, key, value));
}

static void show_title(prefs_app* app)
{
    const char* title = prefs_title(app);
    if (!title || !app->chrome || !strcmp(app->chrome->name, title))
    {
        return;
    }
    snprintf(app->chrome->name, sizeof(app->chrome->name), "%s", title);
    app->retitled = 1;
}

static void names_action(gui_widget* widget, int index, void* user)
{
    prefs_app* app = user;
    if (!save(app, "names", index == 1 ? "plain" : "fun"))
    {
        widget->selected = app->plain;
        return;
    }
    app->plain = index == 1;
    show_title(app);
}

static void language_action(gui_widget* widget, int index, void* user)
{
    prefs_app* app = user;
    if (!save(app, "locale", index == PREFS_LOCALE_AUTO ? NULL : index == PREFS_LOCALE_ZH ? "zh" : "en"))
    {
        widget->selected = app->locale_mode;
        return;
    }
    app->locale_mode = index;
}

static void wallpaper_action(gui_widget* widget, int index, void* user)
{
    prefs_app* app = user;
    if (!save(app, "wallpaper", gui_wallpaper_name(index)))
    {
        widget->selected = app->wallpaper_choice;
        return;
    }
    app->wallpaper_choice = index;
}

static void done_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    ((prefs_app*)user)->quit = 1;
}

#ifdef OK_GUI_NATIVE
enum
{
    MOTION,
    LARGE,
    CONTRAST,
    DESKTOPS,
    FIRST_KEY
};

static void desktop_rows(prefs_app* app)
{
    gui_widget* list = app->options;
    int selected = list->selected, offset = list->top;
    gui_list_clear(list);
    const char* names[] = {
        text(app, "Reduced motion", "减少动态效果"),
        text(app, "Larger text", "大号文字"),
        text(app, "High contrast", "高对比度")
    };
    char line[128];
    for (int i = 0; i < 3; ++i)
    {
        snprintf(
            line,
            sizeof(line),
            "%s    %s",
            names[i],
            app->access & (1u << i) ? text(app, "On", "开") : text(app, "Off", "关")
        );
        gui_list_add(list, line);
    }
    snprintf(line, sizeof(line), text(app, "Virtual desktops    %d", "虚拟桌面    %d"), app->desktops);
    gui_list_add(list, line);
    for (int i = 0; i < GUI_SC_COUNT; ++i)
    {
        gui_shortcut_line(&app->keys, i, app->chinese, line, sizeof(line));
        gui_list_add(list, line);
    }
    list->selected = selected >= 0 && selected < list->item_count ? selected : 0;
    list->top = offset;
}

void prefs_refresh_desktop(prefs_app* app)
{
    gui_shortcuts_load(&app->keys);
    app->access = gui_access_read();
    app->desktops = gui_desktops_read();
    desktop_rows(app);
}

struct desktop_edit
{
    int row, conflict;
    unsigned chord;
    char value[GUI_SC_COUNT * 4 + 1];
};

static int prepare_desktop(void* context, const gui_settings_view* view)
{
    struct desktop_edit* change = context;
    int row = change->row;
    if (row >= FIRST_KEY)
    {
        gui_shortcuts keys;
        gui_shortcuts_read(&keys, view);
        int conflict = gui_binding_for(&keys, change->chord);
        if (conflict >= 0 && conflict != row - FIRST_KEY)
        {
            change->conflict = 1;
            return EEXIST;
        }
        keys.chord[row - FIRST_KEY] = change->chord;
        gui_shortcuts_write(&keys, change->value);
    }
    else if (row == DESKTOPS || row == -1)
    {
        int count = gui_desktops_value(view) + (row == -1 ? -1 : 1);
        change->value[0] = '0' + (count > 8 ? 2 : count < 2 ? 8 : count);
    }
    else
    {
        change->value[0] = '0' + (gui_access_value(view) ^ (1u << row));
    }
    return 0;
}

static void edit_desktop(prefs_app* app, int row, unsigned chord)
{
    struct desktop_edit change = {.row = row, .chord = chord};
    const char* key = row >= FIRST_KEY ? "shortcuts" : row == DESKTOPS || row == -1 ? "desktops" : "access";
    gui_settings_edit edit = {prepare_desktop, &change};
    int error;
    if (app->io.edit)
    {
        error = app->io.edit(app->io.context, key, change.value, &edit);
    }
    else
    {
        error = prepare_desktop(&change, NULL);
        if (!error)
        {
            error = app->io.save(app->io.context, key, change.value);
        }
    }
    if (change.conflict)
    {
        gui_set_text(app->status, text(app, "Another action already uses that shortcut.", "其他操作已使用此快捷键。"));
    }
    else
    {
        save_status(app, error);
    }
    prefs_refresh_desktop(app);
}

static void desktop_action(gui_widget* widget, int index, void* user)
{
    prefs_app* app = user;
    app->capture = 0;
    if (widget == app->desktop || widget == app->return_home)
    {
        int open = widget == app->desktop;
        gui_ui_pointer_cancel(&app->ui);
        app->names->visible = app->language->visible = app->wallpaper->visible = app->done->visible =
            app->sound->visible = app->display->visible = app->password->visible = app->system->visible =
                app->network->visible = app->desktop->visible = !open;
        app->options->visible = app->return_home->visible = app->defaults->visible = open;
        if (open)
        {
            prefs_refresh_desktop(app);
        }
        gui_focus(&app->ui, open ? app->options : app->desktop);
        gui_set_text(
            app->status,
            open ? text(app, "Enter changes a row. Esc goes back.", "回车更改选项，Esc 返回。")
                 : text(app, "Changes save at once.", "改动会立即保存。")
        );
        return;
    }
    if (widget == app->defaults)
    {
        gui_shortcuts next;
        gui_shortcuts_parse(&next, "");
        char value[GUI_SC_COUNT * 4 + 1];
        gui_shortcuts_write(&next, value);
        if (save(app, "shortcuts", value))
        {
            app->keys = next;
        }
    }
    else if (index >= FIRST_KEY)
    {
        app->capture = 1;
        app->keys.super_down = 0;
        gui_set_text(app->status, text(app, "Press a shortcut or Esc to cancel.", "请按快捷键，或按 Esc 取消。"));
        return;
    }
    else if (index >= -1)
    {
        edit_desktop(app, index, 0);
        return;
    }
    desktop_rows(app);
}

static void capture_key(prefs_app* app, const gui_key* key)
{
    if (key->pressed == 2)
    {
        return;
    }
    unsigned chord = gui_chord(key->code, key->mods);
    if (key->code == 125 || key->code == 126)
    {
        if (key->pressed)
        {
            app->keys.super_down = key->code;
            return;
        }
        if (app->keys.super_down != (int)key->code)
        {
            return;
        }
        chord = 125;
    }
    else if (!key->pressed || key->sym == GUI_KEY_MODIFIER)
    {
        return;
    }
    app->capture = 0;
    int index = app->options->selected - FIRST_KEY;
    if (key->sym == GUI_KEY_ESCAPE || (unsigned)index >= GUI_SC_COUNT)
    {
        gui_set_text(app->status, text(app, "Shortcut unchanged.", "快捷键未更改。"));
        return;
    }
    if (!chord)
    {
        gui_set_text(app->status, text(app, "This key cannot be used for shortcuts.", "此按键不能用作快捷键。"));
        return;
    }
    if (!gui_valid_chord(chord))
    {
        gui_set_text(app->status, text(app, "Reserved or unsupported shortcut.", "快捷键已保留或不受支持。"));
        return;
    }
    edit_desktop(app, index + FIRST_KEY, chord);
}
#endif

static void show_page(prefs_app* app, int display)
{
    gui_ui_pointer_cancel(&app->ui);
    app->display_page = display;
#ifdef OK_GUI_NATIVE
    app->desktop->visible = !display;
#endif
    app->names->visible = app->language->visible = app->wallpaper->visible = app->done->visible = app->sound->visible =
        app->display->visible = app->system->visible = app->network->visible = app->password->visible = !display;
    app->sizes->visible = app->apply->visible = app->back->visible = display;
    gui_focus(&app->ui, display ? (app->apply->disabled ? app->back : app->sizes) : app->display);
    app->ui.dirty = 1;
}

void prefs_clear_password(prefs_app* app)
{
    gui_wipe(app->secrets, sizeof(app->secrets));
    app->ui.dirty = 1;
}

void prefs_password_result(prefs_app* app, enum pw_result result)
{
    prefs_clear_password(app);
    app->waiting = result == PW_WAITING;
    for (int i = 0; i < 3; ++i)
    {
        app->fields[i]->disabled = app->waiting;
    }
    app->cancel->disabled = app->change->disabled = app->waiting;
    gui_focus(&app->ui, app->waiting ? NULL : app->fields[0]);
    gui_set_text(app->status, pw_message(result));
}

enum
{
    NET_STATUS,
    NET_IPV4,
    NET_IPV6,
    NET_SAVE
};

static int network_capture(prefs_app* app)
{
    if (app->network_tab != NET_IPV4 && app->network_tab != NET_IPV6)
    {
        return 0;
    }
    int base = app->network_tab == NET_IPV4 ? 0 : 3;
    for (int i = 0; i < 3; i++)
    {
        if (app->values[i]->length >= sizeof(app->policy.values[0]))
        {
            gui_set_text(app->status, text(app, "Address too long.", "地址过长。"));
            return -1;
        }
        strcpy(app->policy.values[base + i], app->values[i]->text);
    }
    app->policy.mode = app->mode->selected;
    app->policy.temporary = app->temporary->selected;
    return 0;
}

void prefs_network_result(prefs_app* app, int status)
{
    prefs_clear_password(app);
    app->saving_network = status < 0;
    app->cancel->disabled = app->change->disabled = app->tabs->disabled = app->net_admin->disabled =
        app->saving_network;
    gui_focus(&app->ui, app->saving_network ? NULL : app->net_admin);
    gui_set_text(
        app->status,
        app->saving_network ? text(app, "Saving…", "正在保存…")
        : !status           ? text(app, "Saved. Check Status for changes.", "已保存。请查看状态。")
        : status == 2       ? text(app, "Check addresses, prefixes and routers.", "请检查地址、前缀和路由器。")
        : status == 3       ? text(app, "Wrong administrator password.", "管理员口令不正确。")
                            : text(app, "Save unconfirmed. Check network settings.", "保存未确认。请检查网络设置。")
    );
}

static void network_action(gui_widget* w, int index, void* user)
{
    prefs_app* app = user;
    if (app->saving_network)
    {
        return;
    }
    int open = w != app->cancel;
    if (w == app->change || w == app->net_admin)
    {
        int started = app->io.network_save && !app->io.network_save(app->io.context, &app->policy, &app->secrets[0]);
        prefs_network_result(app, started ? -1 : 1);
        return;
    }
    if (w == app->network)
    {
        app->policy = (prefs_network){0};
        if (app->io.network_read)
        {
            app->io.network_read(app->io.context, &app->policy, app->net_status);
        }
        app->mode->selected = app->policy.mode;
        app->temporary->selected = app->policy.temporary;
        index = NET_STATUS;
    }
    else if (open && network_capture(app))
    {
        app->tabs->selected = app->network_tab;
        return;
    }
    gui_ui_pointer_cancel(&app->ui);
    prefs_clear_password(app);
    app->network_page = open;
    app->names->visible = app->language->visible = app->wallpaper->visible = app->done->visible = app->sound->visible =
        app->display->visible = app->password->visible = app->system->visible = app->network->visible = !open;
#ifdef OK_GUI_NATIVE
    app->desktop->visible = !open;
#endif
    app->network_tab = app->tabs->selected = open ? index : NET_STATUS;
    app->tabs->visible = app->cancel->visible = open;
    app->net_admin->visible = app->change->visible = open && index == NET_SAVE;
    gui_set_text(
        app->change,
        open ? text(app, "Save network", "保存网络设置") : text(app, "Change password", "更改口令")
    );
    app->net_status->visible = open && index == NET_STATUS;
    app->mode->visible = app->temporary->visible = open && index == NET_IPV6;
    for (int i = 0; i < 3; i++)
    {
        gui_widget* input = app->values[i];
        input->visible = open && (index == NET_IPV4 || index == NET_IPV6);
        if (input->visible)
        {
            gui_set_text(input, app->policy.values[i + (index == NET_IPV6 ? 3 : 0)]);
            input->caret = input->length;
        }
    }
    gui_set_text(
        app->status,
        !open               ? text(app, "Changes save at once.", "改动会立即保存。")
        : index == NET_IPV4 ? text(app, "Leave the address blank for DHCP.", "地址留空使用 DHCP。")
        : index == NET_IPV6
            ? text(app, "Include /prefix. Clear manual entries for Auto.", "地址需带前缀长度。清空手动设置可自动配置。")
        : index == NET_SAVE ? text(app, "Applies to all users.", "设置对所有用户生效。")
                            : text(app, "Edit IPv4 or IPv6, then choose Save.", "编辑 IPv4 或 IPv6 后选择保存。")
    );
    gui_focus(&app->ui, !open ? app->network : index == NET_SAVE ? app->net_admin : app->tabs);
}

static void password_action(gui_widget* widget, int index, void* user)
{
    (void)index;
    prefs_app* app = user;
    if (app->network_page)
    {
        network_action(widget, index, app);
        return;
    }
    if (app->waiting)
    {
        return;
    }
    if (widget == app->password || widget == app->cancel)
    {
        int open = widget == app->password;
        gui_ui_pointer_cancel(&app->ui);
        prefs_clear_password(app);
        app->password_page = open;
        app->names->visible = app->language->visible = app->wallpaper->visible = app->done->visible =
            app->sound->visible = app->display->visible = app->system->visible = app->network->visible =
                app->password->visible = !open;
#ifdef OK_GUI_NATIVE
        app->desktop->visible = !open;
#endif
        app->change->visible = app->cancel->visible = open;
        for (int i = 0; i < 3; ++i)
        {
            app->fields[i]->visible = open;
        }
        gui_focus(&app->ui, open ? app->fields[0] : app->password);
        gui_set_text(
            app->status,
            open ? text(app, "Enter advances. Esc clears and goes back.", "回车进入下一项，Esc 清空并返回。")
                 : text(app, "Changes save at once.", "改动会立即保存。")
        );
    }
    else if (widget == app->fields[0] || widget == app->fields[1])
    {
        gui_focus(&app->ui, app->fields[widget == app->fields[0] ? 1 : 2]);
    }
    else
    {
        prefs_password_result(app, app->io.change ? app->io.change(app->io.context, app->secrets) : PW_FAILED);
    }
}

static const char* output_name(void* user, int row)
{
    prefs_app* app = user;
    return row ? app->audio.programs[row - 1].name : gui_text("Master", "总音量");
}

static void update_sound(prefs_app* app, enum audio_action action, int value)
{
    int selected = app->outputs->selected;
    const char* name = selected > 0 && selected <= app->audio.count ? app->audio.programs[selected - 1].name : NULL;
    if (selected != 0 && !name && (action == AUDIO_STEP || action == AUDIO_MUTE))
    {
        return;
    }
    struct audio_state state = {0};
    int available = app->io.sound && !app->io.sound(action, name, value, &state);
    if (action == AUDIO_GET && app->available == available && !memcmp(&state, &app->audio, sizeof state))
    {
        return;
    }
    int top = app->outputs->top;
    gui_list_clear(app->outputs);
    if (selected != 0)
    {
        app->outputs->selected = -1;
    }
    app->outputs->disabled = app->quieter->disabled = app->louder->disabled = app->mute->disabled =
        app->test->disabled = app->notices->disabled = !available;
    for (unsigned i = 0; available && i <= state.count; i++)
    {
        const struct audio_level* l = i ? &state.programs[i - 1] : &state.master;
        char line[96];
        snprintf(
            line,
            sizeof line,
            "%3d%%  %s  %s",
            l->volume,
            l->muted ? text(app, "Muted", "静音") : "",
            i ? l->name : text(app, "Master", "总音量")
        );
        if (gui_list_add(app->outputs, line))
        {
            break;
        }
        if (name && i && !strcmp(name, l->name))
        {
            app->outputs->selected = (int)i;
        }
    }
    /* A disappearing stream must never redirect its controls to Master. */
    int gone = app->outputs->selected < 0;
    if (!gone)
    {
        gui_list_restore(app->outputs, app->outputs->selected, top);
    }
    if (!available || !app->outputs->item_count)
    {
        gui_focus(&app->ui, app->sound_back);
    }
    else if (gone && selected >= 0)
    {
        gui_focus(&app->ui, app->outputs);
    }
    app->audio = state;
    app->available = available;
    gui_set_text(
        app->notices,
        state.notices ? text(app, "Notices on", "通知音开") : text(app, "Notices off", "通知音关")
    );
    gui_set_text(
        app->status,
        available ? text(app, "Select an output to adjust its level.", "选择要调整的音量。")
                  : text(app, "Sound unavailable.", "声音不可用。")
    );
    app->ui.dirty = 1;
}

void prefs_refresh_sound(prefs_app* app)
{
    if (app->sound_page)
    {
        update_sound(app, AUDIO_GET, 0);
    }
}

static void sound_action(gui_widget* widget, int index, void* user)
{
    (void)index;
    prefs_app* app = user;
    if (widget == app->sound || widget == app->sound_back)
    {
        int open = widget == app->sound;
        gui_ui_pointer_cancel(&app->ui);
        app->sound_page = open;
        app->names->visible = app->language->visible = app->wallpaper->visible = app->done->visible =
            app->sound->visible = app->display->visible = app->system->visible = app->network->visible =
                app->password->visible = !open;
#ifdef OK_GUI_NATIVE
        app->desktop->visible = !open;
#endif
        app->outputs->visible = app->quieter->visible = app->louder->visible = app->mute->visible = app->test->visible =
            app->notices->visible = app->sound_back->visible = open;
        if (open)
        {
            app->available = -1;
            prefs_refresh_sound(app);
        }
        else
        {
            gui_set_text(app->status, text(app, "Changes save at once.", "改动会立即保存。"));
        }
        gui_focus(&app->ui, open ? (app->available ? app->outputs : app->sound_back) : app->sound);
        app->ui.dirty = 1;
    }
    else if (widget == app->notices)
    {
        update_sound(app, AUDIO_NOTICES, -1);
    }
    else if (widget == app->test)
    {
        update_sound(app, AUDIO_TEST, 0);
    }
    else if (widget == app->mute)
    {
        update_sound(app, AUDIO_MUTE, -1);
    }
    else
    {
        update_sound(app, AUDIO_STEP, widget == app->quieter ? -5 : 5);
    }
}

static void page_action(gui_widget* widget, int index, void* user)
{
    (void)index;
    prefs_app* app = user;
    gui_display* output = &app->output;
    if (widget == app->display)
    {
        show_page(app, 1);
    }
    else if (output->status == GUI_DISPLAY_TRIAL)
    {
        if (widget == app->back || (widget == app->apply && !widget->disabled))
        {
            output->finish(output->context, widget == app->apply);
        }
    }
    else if (widget == app->back)
    {
        show_page(app, 0);
    }
    else if (!app->apply->disabled && (unsigned)app->sizes->selected < output->count)
    {
        output->try_mode(output->context, (unsigned)app->sizes->selected);
    }
}

void prefs_display(prefs_app* app, const gui_display* output)
{
    const int trial = output->status == GUI_DISPLAY_TRIAL;
    const int was_trial = app->output.status == GUI_DISPLAY_TRIAL;
    const int busy = output->status == GUI_DISPLAY_BUSY;
    int selected = app->sizes->selected;
    if (!app->output.count || output->active != app->output.active || trial != was_trial)
    {
        selected = (int)output->active;
    }
    if (app->output.count != output->count || output->active != app->output.active
        || output->suggested != app->output.suggested)
    {
        int top = app->sizes->top;
        gui_list_clear(app->sizes);
        for (unsigned i = 0; i < output->count; ++i)
        {
            char row[96];
            snprintf(
                row,
                sizeof(row),
                "%u x %u%s%s",
                output->modes[i].width,
                output->modes[i].height,
                i == output->active ? text(app, "   Current", "   当前") : "",
                (int)i == output->suggested ? text(app, "   Host suggestion", "   主机建议") : ""
            );
            if (gui_list_add(app->sizes, row))
            {
                break;
            }
        }
        gui_list_restore(app->sizes, selected, top);
    }
    else if (trial != was_trial)
    {
        gui_list_restore(app->sizes, selected, app->sizes->top);
    }
    if (trial && (!was_trial || app->output.active != output->active))
    {
        ++app->trial;
        app->visible_trial = app->trial - 1;
    }
    app->output = *output;
    app->sizes->disabled = trial || busy || !output->count;
    app->apply->disabled = busy || !output->count || (trial && app->visible_trial != app->trial);
    gui_set_text(app->apply, trial ? text(app, "Keep", "保留") : text(app, "Try size", "试用"));
    gui_set_text(app->back, trial ? text(app, "Revert", "还原") : text(app, "Back", "返回"));
    if (!app->display_page)
    {
        return;
    }
    if (trial != was_trial || busy || !output->count)
    {
        gui_ui_pointer_cancel(&app->ui);
        gui_focus(&app->ui, trial || busy || !output->count ? app->back : app->sizes);
    }
    app->ui.dirty = 1;
}

static const char* display_status(prefs_app* app)
{
    if (!app->output.count)
    {
        return text(app, "Display controls unavailable.", "无法调整显示器。");
    }
    switch (app->output.status)
    {
        case GUI_DISPLAY_BUSY:
            return text(app, "Display change in progress.", "正在调整显示器。");
        case GUI_DISPLAY_FAILED:
            return text(app, "Could not switch. Try a smaller size.", "切换失败。请尝试较小的尺寸。");
        case GUI_DISPLAY_SAVED:
            return text(app, "Saved for this machine.", "已为本机保存。");
        case GUI_DISPLAY_UNSAVED:
            return text(app, "Kept for now. Could not save.", "暂时保留。无法保存。");
        case GUI_DISPLAY_REVERTED:
            return text(app, "Previous size restored.", "已恢复原来的尺寸。");
        case GUI_DISPLAY_TRIAL:
            return text(app, "Keep saves this size for all users.", "保留会为所有用户保存此尺寸。");
        default:
            return text(app, "Choose a size, then press Enter.", "选择尺寸后按回车。");
    }
}

int prefs_init(prefs_app* app, gui_fontset* fonts, gui_chrome* chrome, const prefs_io* io, int width, int height)
{
    memset(app, 0, sizeof(*app));
    app->fonts = fonts;
    app->chrome = chrome;
    app->io = *io;
    app->width = width;
    app->height = height;
    app->chinese = gui_names_locale() == GUI_LOCALE_ZH;
    gui_ui_init(&app->ui, fonts);
    app->ui.bold = chrome ? chrome->title : NULL;
    gui_ui* ui = &app->ui;
    const int left = GUI_CONTENT_X + 16, right = width - GUI_CONTENT_X - 16;
    app->names = gui_segmented(ui, left, SECTION_NAMES + 44, 240, 32, names_action, app);
    app->language = gui_segmented(ui, left, SECTION_LANGUAGE + 44, 296, 32, language_action, app);
    app->wallpaper = gui_segmented(ui, left, SECTION_WALLPAPER + 44, 300, 32, wallpaper_action, app);
    app->done = gui_button(
        ui,
        right - 88,
        height - GUI_CONTENT_X - OK_THEME_STATUS_HEIGHT - 16 - 30,
        88,
        30,
        text(app, "Done", "完成"),
        done_action,
        app
    );
    app->status =
        gui_label(ui, left, height - GUI_CONTENT_X - OK_THEME_STATUS_HEIGHT, right - left, OK_THEME_STATUS_HEIGHT, "");
    if (!app->names || !app->language || !app->wallpaper || !app->done || !app->status
        || gui_list_add(app->names, "整活名") || gui_list_add(app->names, "正常名")
        || gui_list_add(app->language, text(app, "Auto", "自动")) || gui_list_add(app->language, "中文")
        || gui_list_add(app->language, "English") || gui_list_add(app->wallpaper, text(app, "Night hills", "夜山"))
        || gui_list_add(app->wallpaper, text(app, "Paper", "白日"))
        || gui_list_add(app->wallpaper, text(app, "Plain ink", "纯墨")))
    {
        return -1;
    }
    int y = app->done->y;
    app->display =
        kit_control(ui, AK_BUTTON, (ak_rect){left, y, 92, 30}, text(app, "Display", "显示器"), page_action, app);
    app->sound =
        kit_control(ui, AK_BUTTON, (ak_rect){left + 100, y, 84, 30}, text(app, "Sound", "声音"), sound_action, app);
    app->system = kit_control(
        ui,
        AK_BUTTON,
        (ak_rect){right - 88, SECTION_WALLPAPER + 44, 88, 32},
        text(app, "System", "系统"),
        system_action,
        app
    );
#ifdef OK_GUI_NATIVE
    app->desktop = kit_control(
        ui,
        AK_BUTTON,
        (ak_rect){right - 138, SECTION_NAMES + 44, 138, 32},
        text(app, "Desktop keys", "桌面与快捷键"),
        desktop_action,
        app
    );
#endif
    app->network =
        gui_button(ui, right - 96, SECTION_LANGUAGE + 44, 96, 32, text(app, "Network", "网络"), network_action, app);
    app->password = kit_control(
        ui,
        AK_BUTTON,
        (ak_rect){left + 192, y, 108, 30},
        text(app, "Password", "口令"),
        password_action,
        app
    );
    for (int i = 0; i < 3; ++i)
    {
        app->fields[i] = gui_secret_field(
            ui,
            left,
            SECTION_NAMES + 76 + i * 78,
            right - left,
            32,
            &app->secrets[i],
            password_action,
            app
        );
        if (!app->fields[i])
        {
            return -1;
        }
        app->fields[i]->visible = 0;
    }
    app->cancel = gui_button(ui, left, y, 96, 30, text(app, "Back", "返回"), password_action, app);
    app->change =
        gui_button(ui, right - 176, y, 176, 30, text(app, "Change password", "更改口令"), password_action, app);
    if (!app->password || !app->change || !app->cancel)
    {
        return -1;
    }
    app->change->primary = 1;
    app->cancel->visible = app->change->visible = 0;
    app->sizes = gui_list(ui, left, SECTION_NAMES + 46, right - left, y - SECTION_NAMES - 62, page_action, app);
    app->back = gui_button(ui, left, y, 96, 30, text(app, "Back", "返回"), page_action, app);
    app->apply = gui_button(ui, right - 112, y, 112, 30, text(app, "Try size", "试用"), page_action, app);
    if (!app->display || !app->sizes || !app->back || !app->apply)
    {
        return -1;
    }
    app->sizes->visible = app->back->visible = app->apply->visible = 0;
    app->sizes->disabled = app->apply->disabled = 1;
    app->outputs = gui_list(ui, left, SECTION_NAMES + 48, right - left, y - SECTION_NAMES - 104, NULL, app);
    app->quieter = gui_button(ui, left, y - 44, 64, 30, "-5%", sound_action, app);
    app->louder = gui_button(ui, left + 72, y - 44, 64, 30, "+5%", sound_action, app);
    app->mute = gui_button(ui, left + 144, y - 44, 116, 30, text(app, "Mute / on", "静音切换"), sound_action, app);
    app->test = gui_button(ui, right - 118, y - 44, 118, 30, text(app, "Test sound", "测试声音"), sound_action, app);
    app->notices = gui_button(ui, right - 140, y, 140, 30, "", sound_action, app);
    app->sound_back = gui_button(ui, left, y, 96, 30, text(app, "Back", "返回"), sound_action, app);
    if (!app->sound || !app->outputs || !app->quieter || !app->louder || !app->mute || !app->test || !app->notices
        || !app->sound_back)
    {
        return -1;
    }
    app->outputs->visible = app->quieter->visible = app->louder->visible = app->mute->visible = app->test->visible =
        app->notices->visible = app->sound_back->visible = 0;
    if (system_init(app, left, right, y))
    {
        return -1;
    }
#ifdef OK_GUI_NATIVE
    app->options = gui_list(ui, left, SECTION_NAMES + 48, right - left, y - SECTION_NAMES - 62, desktop_action, app);
    app->return_home = gui_button(ui, left, y, 88, 30, text(app, "Back", "返回"), desktop_action, app);
    app->defaults =
        gui_button(ui, right - 180, y, 180, 30, text(app, "Reset shortcuts", "重置快捷键"), desktop_action, app);
    if (!app->desktop || !app->options || !app->return_home || !app->defaults)
    {
        return -1;
    }
    app->options->visible = app->return_home->visible = app->defaults->visible = 0;
#endif
    app->tabs = gui_segmented(ui, left, SECTION_NAMES, right - left, 30, network_action, app);
    app->mode = gui_segmented(ui, left + 146, SECTION_NAMES + 40, right - left - 146, 28, NULL, app);
    app->temporary = gui_segmented(ui, left + 146, SECTION_NAMES + 76, right - left - 146, 28, NULL, app);
    app->net_status = gui_list(ui, left, SECTION_NAMES + 40, right - left, y - SECTION_NAMES - 52, NULL, app);
    app->net_admin =
        gui_secret_field(ui, left, SECTION_NAMES + 110, right - left, 32, &app->secrets[0], network_action, app);
    if (!app->network || !app->tabs || !app->mode || !app->temporary || !app->net_status || !app->net_admin
        || gui_list_add(app->tabs, text(app, "Status", "状态")) || gui_list_add(app->tabs, "IPv4")
        || gui_list_add(app->tabs, "IPv6") || gui_list_add(app->tabs, text(app, "Save", "保存"))
        || gui_list_add(app->mode, text(app, "Auto", "自动")) || gui_list_add(app->mode, text(app, "On", "开启"))
        || gui_list_add(app->mode, text(app, "Off", "关闭")) || gui_list_add(app->temporary, text(app, "Off", "关闭"))
        || gui_list_add(app->temporary, text(app, "On", "开启")))
    {
        return -1;
    }
    app->tabs->visible = app->mode->visible = app->temporary->visible = app->net_status->visible =
        app->net_admin->visible = 0;
    for (int i = 0; i < 3; i++)
    {
        app->values[i] = gui_entry(ui, left + 126, SECTION_NAMES + 120 + i * 48, right - left - 126, 32, "", NULL, app);
        if (!app->values[i])
        {
            return -1;
        }
        app->values[i]->visible = 0;
    }
    app->apply->primary = 1;
    app->done->primary = 1;
    app->plain = 1; /* 正常名 until prefs_set says otherwise */
    app->names->selected = 1;
    app->status->visible = 0; /* drawn in the status bar */
    gui_set_text(app->status, text(app, "Changes save at once.", "改动会立即保存。"));
    app->net_status->empty_text = gui_text("No network data. Reopen Status.", "暂无网络信息。请重新打开状态页。");
    app->pages->empty_text = gui_text("No information available. Go back and retry.", "暂无信息。请返回后重试。");
    app->outputs->row_name = output_name;
    app->outputs->empty_text = gui_text("No outputs. Check the sound device.", "没有输出。请检查音频设备。");
    app->sizes->empty_text = gui_text("No sizes available. Go back and retry.", "没有可用尺寸。请返回后重试。");
    gui_focus(ui, app->names);
    return 0;
}

void prefs_free(prefs_app* app)
{
    prefs_clear_password(app);
    gui_ui_free(&app->ui);
}

void prefs_set(prefs_app* app, int plain, int locale_mode, int wallpaper)
{
    app->plain = plain != 0;
    app->locale_mode = locale_mode >= 0 && locale_mode <= PREFS_LOCALE_EN ? locale_mode : PREFS_LOCALE_AUTO;
    app->wallpaper_choice = wallpaper >= 0 && wallpaper < GUI_WALLPAPERS ? wallpaper : GUI_WALLPAPER_MOUNTAINS;
    app->names->selected = app->plain;
    app->language->selected = app->locale_mode;
    app->wallpaper->selected = app->wallpaper_choice;
    app->ui.dirty = 1;
    show_title(app);
}

void prefs_titles(prefs_app* app, const char* fun, const char* plain)
{
    snprintf(app->titles[0], sizeof(app->titles[0]), "%s", fun);
    snprintf(app->titles[1], sizeof(app->titles[1]), "%s", plain);
    show_title(app);
}

const char* prefs_title(const prefs_app* app)
{
    const char* title = app->titles[app->plain ? 1 : 0];
    return title[0] ? title : NULL;
}

void prefs_key(prefs_app* app, const gui_key* key)
{
#ifdef OK_GUI_NATIVE
    if (app->capture)
    {
        capture_key(app, key);
        return;
    }
    if (key->pressed == 1 && app->options->visible)
    {
        if (key->sym == GUI_KEY_ESCAPE)
        {
            desktop_action(app->return_home, 0, app);
            return;
        }
        if (gui_focused(&app->ui) == app->options && app->options->selected == DESKTOPS
            && (key->sym == GUI_KEY_LEFT || key->sym == GUI_KEY_RIGHT))
        {
            desktop_action(app->options, key->sym == GUI_KEY_LEFT ? -1 : DESKTOPS, app);
            return;
        }
    }
#endif
    if (!key->pressed)
    {
        return;
    }
    if (key->pressed == 1 && (key->mods & GUI_MOD_CTRL) && key->sym == GUI_KEY_CHAR
        && (key->utf8[0] == 'q' || key->utf8[0] == 'Q'))
    {
        prefs_clear_password(app);
        app->quit = 1;
        return;
    }
    if (app->page && key->sym == GUI_KEY_ESCAPE)
    {
        system_action(app->return_button, 0, app);
        return;
    }
    if (app->network_page && key->sym == GUI_KEY_ESCAPE)
    {
        network_action(app->cancel, 0, app);
        return;
    }
    if (app->sound_page && key->sym == GUI_KEY_ESCAPE)
    {
        sound_action(app->sound_back, 0, app);
        return;
    }
    if (app->password_page && key->sym == GUI_KEY_ESCAPE)
    {
        password_action(app->cancel, 0, app);
        return;
    }
    if (app->display_page && key->sym == GUI_KEY_ESCAPE)
    {
        page_action(app->back, 0, app);
        return;
    }
    if (app->page == PREFS_TIME && app->pages->visible && gui_focused(&app->ui) == app->value
        && (key->sym == GUI_KEY_DOWN || key->sym == GUI_KEY_UP))
    {
        gui_focus(&app->ui, app->pages);
        return;
    }
    gui_ui_key(&app->ui, key);
    prefs_filter_cities(app);
}

void prefs_pointer_button(prefs_app* app, int x, int y, unsigned button, int pressed)
{
    if (button == 0x110u && pressed && gui_chrome_hit(app->width, x, y) == GUI_CHROME_CLOSE)
    {
        prefs_clear_password(app);
        app->quit = 1;
        return;
    }
#ifdef OK_GUI_NATIVE
    if (pressed)
    {
        app->capture = 0;
    }
#endif
    gui_ui_pointer_button(&app->ui, x, y, button, pressed);
}

void prefs_wheel(prefs_app* app, int x, int y, int steps)
{
    if (
        app->display_page || app->sound_page || app->network_page || app->page
#ifdef OK_GUI_NATIVE
        || app->options->visible
#endif
    )
    {
        gui_ui_wheel(&app->ui, x, y, steps);
    }
}

static void heading(prefs_app* app, gui_canvas* canvas, int y, const char* title, const char* note)
{
    const int left = GUI_CONTENT_X + 16;
    gui_fontset* bold = app->chrome ? app->chrome->title : app->fonts;
    gui_draw_text(canvas, bold, left, y + gui_fontset_ascent(bold), title, strlen(title), OK_THEME_TEXT);
    if (app->chrome)
    {
        gui_fontset* small = app->chrome->status;
        gui_draw_text(canvas, small, left, y + 22 + gui_fontset_ascent(small), note, strlen(note), OK_THEME_MUTED);
    }
}

/* okgui allows one submitted frame awaiting presentation. */
int prefs_presented(prefs_app* app)
{
    if (app->output.status != GUI_DISPLAY_TRIAL || !app->display_page || app->drawn_trial != app->trial
        || !app->apply->disabled)
    {
        return 0;
    }
    app->visible_trial = app->trial;
    app->apply->disabled = 0;
    app->ui.dirty = 1;
    return 1;
}

void prefs_draw(prefs_app* app, gui_canvas* canvas)
{
    app->drawn_trial = app->trial - 1;
    kit_background(&app->ui, canvas, app->width, app->height);
#ifdef OK_GUI_NATIVE
    if (app->options->visible)
    {
        heading(
            app,
            canvas,
            SECTION_NAMES,
            text(app, "Desktop and accessibility", "桌面与辅助功能"),
            text(app, "Enter to change. Use arrows for the desktop count.", "按回车修改，用左右键调整桌面数量。")
        );
    }
    else
#endif
        if (app->page)
    {
        heading(app, canvas, SECTION_NAMES, page_title(app, app->page), app->info.summary);
        if (app->second->visible || app->value->visible)
        {
            gui_widget* w = app->second->visible ? app->first : app->value;
            gui_draw_text(
                canvas,
                app->fonts,
                w->x,
                w->y - 6,
                app->first_label,
                strlen(app->first_label),
                OK_THEME_TEXT
            );
        }
        if (app->second->visible || app->router->visible)
        {
            gui_widget* w = app->second->visible ? app->second : app->router;
            gui_draw_text(
                canvas,
                app->fonts,
                w->x,
                w->y - 6,
                app->second_label,
                strlen(app->second_label),
                OK_THEME_TEXT
            );
        }
        if (app->admin->visible)
        {
            const char* label = text(app, "Administrator password", "管理员口令");
            gui_draw_text(canvas, app->fonts, app->admin->x, app->admin->y - 6, label, strlen(label), OK_THEME_TEXT);
        }
    }
    else if (app->network_page)
    {
        const char* labels[] = {
            "IPv6",
            text(app, "Temporary IP", "临时地址"),
            text(app, "Address / bits", "地址 / 前缀长度"),
            text(app, "Router", "路由器"),
            text(app, "DNS server", "DNS 服务器"),
            text(app, "Administrator password", "管理员口令")
        };
        gui_widget* rows[] =
            {app->mode, app->temporary, app->values[0], app->values[1], app->values[2], app->net_admin};
        for (int i = 0; i < 6; i++)
        {
            if (rows[i]->visible)
            {
                gui_draw_text(
                    canvas,
                    app->fonts,
                    GUI_CONTENT_X + 16,
                    rows[i]->y + (i == 5 ? -10 : 20),
                    labels[i],
                    strlen(labels[i]),
                    OK_THEME_TEXT
                );
            }
        }
    }
    else if (app->sound_page)
    {
        heading(
            app,
            canvas,
            SECTION_NAMES,
            text(app, "Sound", "声音"),
            app->available
                ? text(app, "Virtio output   48 kHz   Stereo   S16LE", "Virtio 输出   48 kHz   立体声   S16LE")
                : text(app, "No playback device", "无播放设备")
        );
    }
    else if (app->password_page)
    {
        heading(
            app,
            canvas,
            SECTION_NAMES,
            text(app, "Change password", "更改口令"),
            text(app, "Use 1–128 printable ASCII characters.", "请使用 1–128 个可打印的 ASCII 字符。")
        );
        const char* labels[] = {
            text(app, "Current password", "当前口令"),
            text(app, "New password", "新口令"),
            text(app, "Repeat new password", "再次输入新口令")
        };
        for (int i = 0; i < 3; ++i)
        {
            gui_widget* field = app->fields[i];
            gui_draw_text(canvas, app->fonts, field->x, field->y - 7, labels[i], strlen(labels[i]), OK_THEME_TEXT);
        }
    }
    else if (app->display_page)
    {
        char note[128];
        if (app->output.status == GUI_DISPLAY_TRIAL)
        {
            app->drawn_trial = app->trial;
            snprintf(
                note,
                sizeof(note),
                text(app, "Keep this size? Reverting in %u s.", "保留此尺寸？%u 秒后还原。"),
                app->output.seconds
            );
        }
        else
        {
            snprintf(
                note,
                sizeof(note),
                "%s",
                text(app, "Try a size for 15 seconds before saving.", "保存前可试用 15 秒。")
            );
        }
        heading(app, canvas, SECTION_NAMES, text(app, "Screen size", "屏幕尺寸"), note);
    }
    else
    {
        heading(
            app,
            canvas,
            SECTION_NAMES,
            text(app, "Display names", "显示名称"),
            text(app, "Plain by default. Commands keep their technical names.", "默认用正常名。命令始终用技术名称。")
        );
        heading(
            app,
            canvas,
            SECTION_LANGUAGE,
            text(app, "Language", "语言"),
            text(app, "Auto follows the system. Applies to every window.", "自动即跟随系统。对所有窗口生效。")
        );
        heading(
            app,
            canvas,
            SECTION_WALLPAPER,
            text(app, "Wallpaper", "壁纸"),
            text(app, "Drawn on the spot; no photograph was harmed.", "当场画的，没有照片受到伤害。")
        );
        gui_fill(
            canvas,
            GUI_CONTENT_X + 16,
            SECTION_LANGUAGE - 12,
            app->width - 2 * GUI_CONTENT_X - 32,
            1,
            OK_THEME_AGED_LINE
        );
        gui_fill(
            canvas,
            GUI_CONTENT_X + 16,
            SECTION_WALLPAPER - 12,
            app->width - 2 * GUI_CONTENT_X - 32,
            1,
            OK_THEME_AGED_LINE
        );
    }
    gui_ui_draw(&app->ui, canvas);
    kit_frame(
        app->chrome,
        canvas,
        app->width,
        app->height,
        app->display_page ? display_status(app) : app->status->text
    );
}
