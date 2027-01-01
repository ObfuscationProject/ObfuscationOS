/* Native shell actions. Keep the full task list for logout and fault recovery. */
#ifndef OK_DESKTOP_ACTIONS_H
#define OK_DESKTOP_ACTIONS_H

enum
{
    OPEN_LAUNCHER,
    OPEN_POWER,
    OPEN_CLOCK,
    OPEN_SOUND,
    OPEN_NET,
    OPEN_IME,
    OPEN_SPACES,
    OPEN_TASK,
    OPEN_PROGRAM,
    LAUNCH,
    OPEN_HELP,
    PIN,
    PIN_LEFT,
    PIN_RIGHT,
    ACTIVATE,
    MINIMIZE,
    CLOSE_TASK,
    CHANGE_SPACE,
    MOVE_SPACE,
    EVERY_SPACE,
    RECENT,
    CAPTURE,
    CANCEL,
    REOPEN,
    DISMISS
};

static void net_notice(struct desktop* d);
static void im_send_toggle(struct desktop* d);

static int entry_named(const struct desktop* d, const char* id)
{
    for (int i = 0; i < d->entry_count; ++i)
    {
        if (!strcmp(d->entries[i].id, id))
        {
            return i;
        }
    }
    return -1;
}

static int task_entry(const struct desktop* d, int task)
{
    for (int i = 0; task >= 0 && task < d->panel.task_count && i < d->entry_count; ++i)
    {
        if (!strcmp(d->entries[i].app_id, d->panel.tasks[task].app_id))
        {
            return i;
        }
    }
    return -1;
}

static int local_task(const struct desktop* d, uint32_t id)
{
    int i = dk_find_task(&d->panel, id);
    return i >= 0 && dk_here(&d->spaces, i) ? i : -1;
}

static int active_task(const struct desktop* d)
{
    for (int i = 0; i < d->panel.task_count; ++i)
    {
        if ((d->panel.tasks[i].state & GUI_TOPLEVEL_ACTIVATED) && dk_here(&d->spaces, i))
        {
            return i;
        }
    }
    return -1;
}

static void arrange(struct desktop* d)
{
    dk_spaces* spaces = &d->spaces;
    if (!spaces->count)
    {
        return;
    }
    d->panel.desktop = spaces->current;
    d->panel.desktops = spaces->count;
    d->panel.first = 0;
    uint32_t focus = spaces->focus[spaces->current];
    int restore = 0;
    for (int i = 0; i < d->panel.task_count; ++i)
    {
        dk_task* task = &d->panel.tasks[i];
        task->state &= ~DK_OTHER_DESKTOP;
        if (!dk_here(spaces, i))
        {
            task->state |= DK_OTHER_DESKTOP;
        }
        int action = dk_visibility(spaces, i, task->state);
        if (action < 0)
        {
            gui_shell_minimize(d->shell, task->id);
        }
        if (action > 0)
        {
            if (task->id == focus)
            {
                restore = 1;
            }
            else
            {
                gui_shell_activate(d->shell, task->id);
            }
        }
    }
    if (restore)
    {
        gui_shell_activate(d->shell, focus);
    }
    panel_changed(d);
}

static void change_space(struct desktop* d, int number)
{
    if (number < 0 || number >= d->spaces.count || d->surfaces[SURFACE_CONFIRM].layer)
    {
        return;
    }
    close_popups(d);
    d->spaces.current = number;
    d->spaces.showing = 0;
    arrange(d);
}

static void move_task(struct desktop* d, int i, int number)
{
    if (i < 0 || number >= d->spaces.count)
    {
        return;
    }
    dk_member* member = &d->spaces.tasks[i];
    member->all = number < 0 && !member->all;
    member->home = number < 0 ? d->spaces.current : number;
    arrange(d);
}

static int read_pins(struct desktop* d, const gui_settings_view* view)
{
    int missing = 0;
    d->panel.pin_count = 0;
    for (int i = 0; i < DK_PINS; ++i)
    {
        char key[] = "pin1", id[64] = "";
        key[3] += i;
        int saved = gui_settings_lookup(view, key, id, sizeof(id));
        if (!saved && i < 3)
        {
            const char* initial[] = {"terminal", "files", "settings"};
            strcpy(id, initial[i]);
        }
        if (entry_named(d, id) < 0)
        {
            missing |= saved && *id && strcmp(id, "-");
        }
        else if (dk_pin_index(&d->panel, id) < 0)
        {
            dk_pin_edit(&d->panel, id, 0);
        }
    }
    return missing;
}

static int update_pins(struct desktop* d, const gui_settings_view* view)
{
    char previous[DK_PINS][sizeof(d->panel.pins[0])];
    int old_count = d->panel.pin_count;
    memcpy(previous, d->panel.pins, sizeof(previous));
    int missing = read_pins(d, view);
    if (d->surfaces[SURFACE_SHEET].layer && d->sheet.kind == DK_CHOICES
        && (old_count != d->panel.pin_count || memcmp(previous, d->panel.pins, old_count * sizeof(previous[0]))))
    {
        close_popups(d);
    }
    return missing;
}

static void panel_settings(void* context, const gui_settings_view* view)
{
    struct desktop* d = context;
    gui_shortcuts_read(&d->keys, view);
    int count = gui_desktops_value(view);
    if (count != d->spaces.count)
    {
        if (!d->surfaces[SURFACE_CONFIRM].layer)
        {
            close_popups(d);
        }
        dk_spaces_resize(&d->spaces, count);
        arrange(d);
    }
    /* A saved package pin needs its launcher before the first menu. */
    if (update_pins(d, view) && !d->store_loaded)
    {
        refresh_entries_view(d, view);
    }
    unsigned access = gui_access_value(view);
    /* The first settings snapshot follows dk_fonts_open, which already
     * selected the user's size. Compare the actual fonts so a failed
     * change can also be retried on a later settings event. */
    int size = OK_THEME_FONT_UI + (access & GUI_LARGE_TEXT ? 2 : 0);
    if (d->fonts.ui && gui_fontset_size(d->fonts.ui) != size)
    {
        dk_fonts next;
        if (!dk_fonts_open(&next, d->fonts.data))
        {
            dk_fonts_close(&d->fonts);
            d->fonts = next;
            d->confirm.ui.fonts = next.ui;
            d->confirm.ui.bold = next.bold;
        }
    }
    d->access = access;
}

struct pin_edit
{
    struct desktop* desktop;
    const char* id;
    int step, remove;
    const char* values[DK_PINS];
};

static int prepare_pins(void* context, const gui_settings_view* view)
{
    struct pin_edit* change = context;
    struct desktop* d = change->desktop;
    read_pins(d, view);
    /* An earlier menu may already have made the requested change. */
    int pinned = dk_pin_index(&d->panel, change->id) >= 0;
    if ((change->step || pinned == change->remove) && !dk_pin_edit(&d->panel, change->id, change->step))
    {
        return change->step ? ESTALE : ENOSPC;
    }
    for (int i = 0; i < DK_PINS; ++i)
    {
        change->values[i] = i < d->panel.pin_count ? d->panel.pins[i] : "-";
    }
    return 0;
}

static void change_pin(struct desktop* d, const char* id, int step, int remove)
{
    struct pin_edit change = {.desktop = d, .id = id, .step = step, .remove = remove};
    gui_settings_edit edit = {prepare_pins, &change};
    const char* keys[DK_PINS];
    char names[DK_PINS][5];
    for (int i = 0; i < DK_PINS; ++i)
    {
        strcpy(names[i], "pin1");
        names[i][3] += i;
        keys[i] = names[i];
    }
    int replaced;
    int error = gui_settings_apply(keys, change.values, DK_PINS, &replaced, &edit);
    if (error)
    {
        read_pins(d, NULL);
        notify(
            d,
            gui_text("Panel", "面板"),
            error == ENOSPC && d->panel.pin_count == DK_PINS
                ? gui_text("The panel holds nine pins.", "面板最多可固定九个程序。")
                : gui_text("Could not save the pins.", "无法保存固定的程序。")
        );
    }
    panel_changed(d);
}

static void sheet_begin(struct desktop* d, int kind, const char* heading)
{
    close_popups(d);
    dk_sheet* sheet = &d->sheet;
    memset(sheet, 0, sizeof(*sheet));
    sheet->kind = kind;
    sheet->pressed = -1;
    snprintf(sheet->heading, sizeof(sheet->heading), "%s", heading);
}

static void row(dk_sheet* sheet, int action, uint32_t value, const char* label)
{
    if (sheet->count == (int)(sizeof(sheet->rows) / sizeof(sheet->rows[0])))
    {
        return;
    }
    dk_choice* item = &sheet->rows[sheet->count++];
    item->action = action;
    item->value = value;
    snprintf(item->label, sizeof(item->label), "%s", label);
}

static void show_sheet(struct desktop* d, int x)
{
    dk_sheet* sheet = &d->sheet;
    int preview = sheet->kind == DK_PREVIEW || sheet->kind == DK_SWITCH;
    int rows = sheet->count < DK_ROWS ? sheet->count : DK_ROWS;
    int height = preview ? 210 : sheet->kind == DK_DATE ? 276 : 54 + 32 * rows;
    int width, screen;
    gui_shell_output(d->shell, &width, &screen);
    gui_layer_options options = {
        .layer = GUI_LAYER_OVERLAY,
        .keyboard = preview && !d->local_switch ? GUI_KEYBOARD_NONE : GUI_KEYBOARD_EXCLUSIVE,
        .anchor = GUI_ANCHOR_LEFT | GUI_ANCHOR_TOP,
        .transparent = 1,
        .width = 296 + OK_THEME_SHADOW_WINDOW,
        .height = height + OK_THEME_SHADOW_WINDOW,
        .top = OK_THEME_PANEL_HEIGHT + 6,
        .zone = d->zone,
        .preview = preview ? sheet->target : 0
    };
    if (x < 0)
    {
        x = (width - options.width) / 2;
        options.top = (screen - options.height) / 2;
        if (options.top < 0)
        {
            options.top = 0;
        }
    }
    if (x > width - options.width - 8)
    {
        x = width - options.width - 8;
    }
    options.left = x < 8 ? 8 : x;
    open_surface(d, SURFACE_SHEET, &options);
}

static void show_calendar(struct desktop* d)
{
    sheet_begin(d, DK_DATE, "");
    d->sheet.date = d->panel.now;
    d->sheet.today = d->panel.now.tm_mday;
    d->sheet.selected = 1;
    set_open(d, DK_HIT_CLOCK);
    show_sheet(d, d->panel.width);
}

static void show_spaces(struct desktop* d)
{
    sheet_begin(d, DK_CHOICES, gui_text("Virtual desktops", "虚拟桌面"));
    for (int i = 0; i < d->spaces.count; ++i)
    {
        char label[64];
        snprintf(label, sizeof(label), gui_text("Desktop %d", "桌面 %d"), i + 1);
        row(&d->sheet, CHANGE_SPACE, i, label);
    }
    d->sheet.selected = d->spaces.current;
    set_open(d, DK_HIT_SPACE);
    show_sheet(d, d->visible.layout.menu_width);
}

static void preview_task(struct desktop* d, int index, int x, int local)
{
    if (index < 0 || index >= d->panel.task_count)
    {
        return;
    }
    const dk_task* task = &d->panel.tasks[index];
    sheet_begin(d, x < 0 ? DK_SWITCH : DK_PREVIEW, task->title[0] ? task->title : task->app_id);
    d->sheet.target = task->id;
    d->local_switch = local;
    if (x >= 0)
    {
        d->hover = task->id;
    }
    show_sheet(d, x);
}

static void program_menu(struct desktop* d, int entry, int index, int x)
{
    const dk_task* task = index >= 0 ? &d->panel.tasks[index] : NULL;
    if (entry < 0 && !task)
    {
        return;
    }
    dk_sheet* s = &d->sheet;
    sheet_begin(d, DK_CHOICES, entry >= 0 ? dk_entry_name(&d->entries[entry]) : task->title);
    if (task)
    {
        s->target = task->id;
        row(s, ACTIVATE, 0, gui_text("Activate", "切换到窗口"));
        if (!(task->state & GUI_TOPLEVEL_MINIMIZED))
        {
            row(s, MINIMIZE, 0, gui_text("Minimise", "最小化"));
        }
        row(s,
            EVERY_SPACE,
            0,
            d->spaces.tasks[index].all ? gui_text("Only this desktop", "仅当前桌面")
                                       : gui_text("On all desktops", "在所有桌面显示"));
        row(s, MOVE_SPACE, 0, gui_text("Move to desktop…", "移动到桌面…"));
        row(s, CLOSE_TASK, 0, gui_text("Close window", "关闭窗口"));
    }
    if (entry >= 0)
    {
        dk_entry* e = &d->entries[entry];
        strcpy(s->program, e->id);
        strcpy(s->owner, e->owner);
        row(s, LAUNCH, 0, gui_text("Open new window", "打开新窗口"));
        int pin = dk_pin_index(&d->panel, e->id);
        row(s, PIN, pin >= 0, pin < 0 ? gui_text("Pin to panel", "固定到面板") : gui_text("Unpin", "取消固定"));
        if (pin > 0)
        {
            row(s, PIN_LEFT, 0, gui_text("Move pin left", "向左移动"));
        }
        if (pin >= 0 && pin + 1 < d->panel.pin_count)
        {
            row(s, PIN_RIGHT, 0, gui_text("Move pin right", "向右移动"));
        }
        int help = entry_named(d, "help");
        if (!e->owner[0] && help >= 0 && help != entry && !d->entries[help].owner[0])
        {
            row(s, OPEN_HELP, 0, gui_text("Help", "帮助"));
        }
        int n = e->owner[0] ? 0 : gui_recent_list(e->id, &d->recent, NULL);
        for (int i = 0; i < n; ++i)
        {
            char text[128];
            snprintf(text, sizeof(text), gui_text("Recent    %.104s", "最近    %.104s"), d->recent.path[i]);
            row(s, RECENT, i, text);
        }
    }
    show_sheet(d, x);
}

static void panel_menu(struct desktop* d)
{
    sheet_begin(d, DK_CHOICES, gui_text("Panel", "面板"));
    dk_sheet* s = &d->sheet;
    row(s, OPEN_LAUNCHER, 0, gui_text("Launcher", "启动器"));
    row(s, OPEN_SPACES, 0, gui_text("Virtual desktops", "虚拟桌面"));
    if (d->panel.im[0])
    {
        row(s, OPEN_IME, 0, gui_text("Input method", "输入法"));
    }
    if (d->panel.sound)
    {
        row(s, OPEN_SOUND, 0, gui_text("Volume", "音量"));
    }
    row(s, OPEN_NET, 0, gui_text("Network", "网络"));
    row(s, OPEN_CLOCK, 0, gui_text("Calendar", "日历"));
    row(s, OPEN_POWER, 0, gui_text("Power", "电源"));
    if (d->notice.fault && d->fault_count)
    {
        row(s, DISMISS, 0, gui_text("Dismiss notice", "关闭通知"));
        row(s, REOPEN, 0, gui_text("Open again", "重新打开"));
    }
    for (int i = 0; i < d->panel.pin_count; ++i)
    {
        int entry = entry_named(d, d->panel.pins[i]);
        if (entry >= 0)
        {
            row(s, OPEN_PROGRAM, i, dk_entry_name(&d->entries[entry]));
        }
    }
    for (int i = 0; i < d->panel.task_count; ++i)
    {
        const dk_task* t = &d->panel.tasks[i];
        if (dk_here(&d->spaces, i))
        {
            row(s, OPEN_TASK, t->id, t->title[0] ? t->title : t->app_id);
        }
    }
    show_sheet(d, 8);
}

static void request_shot(struct desktop* d, int mode)
{
    if (ending(d) || d->surfaces[SURFACE_CONFIRM].layer)
    {
        return;
    }
    for (int i = 0; i < d->entry_count; ++i)
    {
        if (!strcmp(d->entries[i].exec, SHOT_PROGRAM))
        {
            close_popups(d);
            int error = submit(d, NATIVE_RUN, i, mode, NULL);
            if (error)
            {
                program_failed(d, i, error);
            }
            return;
        }
    }
}

static void number_program(struct desktop* d, int number, int menu)
{
    if (number >= d->panel.pin_count)
    {
        int n = number - d->panel.pin_count;
        for (int i = 0; i < d->panel.task_count; ++i)
        {
            if (dk_here(&d->spaces, i) && !n--)
            {
                close_popups(d);
                gui_shell_activate(d->shell, d->panel.tasks[i].id);
                return;
            }
        }
        return;
    }
    int entry = entry_named(d, d->panel.pins[number]);
    if (entry < 0)
    {
        return;
    }
    int index = -1;
    for (int i = 0; i < d->panel.task_count; ++i)
    {
        if (dk_here(&d->spaces, i) && task_entry(d, i) == entry)
        {
            index = i;
            break;
        }
    }
    if (menu)
    {
        program_menu(d, entry, index, d->visible.layout.pin_x + number * d->visible.layout.pin_width);
    }
    else if (index < 0)
    {
        menu_open_entry(d, entry);
    }
    else
    {
        close_popups(d);
        gui_shell_activate(d->shell, d->panel.tasks[index].id);
    }
}

static void sheet_action(struct desktop* d, int index)
{
    dk_sheet* s = &d->sheet;
    if (s->kind == DK_DATE)
    {
        dk_month(&s->date, index ? 1 : -1);
        s->today =
            s->date.tm_year == d->panel.now.tm_year && s->date.tm_mon == d->panel.now.tm_mon ? d->panel.now.tm_mday : 0;
        s->selected = index;
        gui_layer_redraw(d->surfaces[SURFACE_SHEET].layer);
        return;
    }
    uint32_t target = s->target;
    int task = local_task(d, target);
    if (s->kind == DK_PREVIEW || s->kind == DK_SWITCH)
    {
        close_popups(d);
        if (task >= 0)
        {
            gui_shell_activate(d->shell, target);
        }
        return;
    }
    if (index < 0 || index >= s->count)
    {
        return;
    }
    dk_choice choice = s->rows[index];
    int entry = entry_named(d, s->program);
    if (entry >= 0 && strcmp(s->owner, d->entries[entry].owner))
    {
        entry = -1;
    }
    close_popups(d);
    switch (choice.action)
    {
        case OPEN_LAUNCHER:
            open_popup(d, SURFACE_MENU);
            break;
        case OPEN_POWER:
            open_popup(d, SURFACE_POWER);
            break;
        case OPEN_SOUND:
            if (d->panel.sound)
            {
                open_popup(d, SURFACE_VOLUME);
            }
            break;
        case OPEN_NET:
            net_notice(d);
            break;
        case OPEN_IME:
            im_send_toggle(d);
            break;
        case OPEN_CLOCK:
            show_calendar(d);
            break;
        case OPEN_SPACES:
            show_spaces(d);
            break;
        case OPEN_PROGRAM:
            number_program(d, choice.value, 1);
            break;
        case OPEN_TASK:
            task = local_task(d, choice.value);
            if (task >= 0)
            {
                program_menu(d, task_entry(d, task), task, 8);
            }
            break;
        case CAPTURE:
            request_shot(d, choice.value);
            break;
        case CHANGE_SPACE:
            change_space(d, choice.value);
            break;
        case MOVE_SPACE:
            if (task < 0)
            {
                break;
            }
            if (choice.value)
            {
                move_task(d, task, (int)choice.value - 1);
            }
            else
            {
                show_spaces(d);
                s->target = target;
                for (int i = 0; i < s->count; ++i)
                {
                    s->rows[i].action = MOVE_SPACE;
                    s->rows[i].value = i + 1;
                }
            }
            break;
        case EVERY_SPACE:
            move_task(d, task, -1);
            break;
        case ACTIVATE:
            if (task >= 0)
            {
                gui_shell_activate(d->shell, target);
            }
            break;
        case MINIMIZE:
            if (task >= 0)
            {
                gui_shell_minimize(d->shell, target);
            }
            break;
        case CLOSE_TASK:
            if (task >= 0)
            {
                gui_shell_close_toplevel(d->shell, target);
            }
            break;
        case LAUNCH:
            if (entry >= 0)
            {
                menu_open_entry(d, entry);
            }
            break;
        case OPEN_HELP:
        {
            int help = entry_named(d, "help");
            if (entry >= 0 && !d->entries[entry].owner[0] && help >= 0 && !d->entries[help].owner[0] && !ending(d))
            {
                int error = submit(d, NATIVE_RUN, help, 0, d->entries[entry].id);
                if (error)
                {
                    program_failed(d, help, error);
                }
            }
            break;
        }
        case PIN:
        case PIN_LEFT:
        case PIN_RIGHT:
            if (entry >= 0)
            {
                change_pin(d, s->program, choice.action == PIN ? 0 : choice.action == PIN_LEFT ? -1 : 1, choice.value);
            }
            break;
        case RECENT:
            if (entry >= 0 && !ending(d) && choice.value < GUI_RECENT_COUNT)
            {
                strcpy(d->document, d->recent.path[choice.value]);
                int error = submit(d, NATIVE_DOCUMENT, entry, 0, NULL);
                if (error)
                {
                    program_failed(d, entry, error);
                }
            }
            break;
        case DISMISS:
        case REOPEN:
            if (choice.action == REOPEN && launching(d))
            {
                launch_busy(d);
                break;
            }
            if (d->fault_count && d->notice.fault && (choice.action != REOPEN || !ending(d)))
            {
                int first = d->faults[0];
                --d->fault_count;
                memmove(d->faults, d->faults + 1, (size_t)d->fault_count * sizeof(d->faults[0]));
                close_surface(d, SURFACE_NOTICE);
                if (choice.action == REOPEN)
                {
                    menu_open_entry(d, first);
                }
                show_fault(d);
            }
            break;
    }
}

static const char* choice_name(void* context, int row)
{
    dk_sheet* sheet = context;
    return sheet->rows[row].label;
}

static void sheet_key(struct desktop* d, const gui_key* key)
{
    if (!key->pressed)
    {
        return;
    }
    dk_sheet* s = &d->sheet;
    int count = s->kind == DK_DATE ? 2 : s->count;
    if (s->kind == DK_SWITCH
        && (key->sym == GUI_KEY_LEFT || key->sym == GUI_KEY_RIGHT || key->sym == GUI_KEY_UP || key->sym == GUI_KEY_DOWN
            || key->sym == GUI_KEY_TAB))
    {
        int back = key->sym == GUI_KEY_LEFT || key->sym == GUI_KEY_UP
                   || (key->sym == GUI_KEY_TAB && (key->mods & GUI_MOD_SHIFT));
        int next = dk_cycle(&d->panel, &d->spaces, s->target, back ? -1 : 1);
        if (next >= 0)
        {
            preview_task(d, next, -1, d->local_switch);
        }
        return;
    }
    int match = gui_prefix_key(&s->prefix, key, s->selected, s->count, choice_name, s);
    if (match >= 0)
    {
        s->selected = match;
        gui_layer_redraw(d->surfaces[SURFACE_SHEET].layer);
        return;
    }
    int step = 0;
    switch (key->sym)
    {
        case GUI_KEY_ESCAPE:
            close_popups(d);
            return;
        case GUI_KEY_ENTER:
            if (key->pressed == 1 && d->surfaces[SURFACE_SHEET].shown)
            {
                sheet_action(d, s->selected);
            }
            return;
        case GUI_KEY_TAB:
            step = key->mods & GUI_MOD_SHIFT ? -1 : 1;
            break;
        case GUI_KEY_UP:
        case GUI_KEY_LEFT:
            step = -1;
            break;
        case GUI_KEY_DOWN:
        case GUI_KEY_RIGHT:
            step = 1;
            break;
        case GUI_KEY_HOME:
            s->selected = 0;
            break;
        case GUI_KEY_END:
            s->selected = count ? count - 1 : 0;
            break;
        case GUI_KEY_PAGE_UP:
            step = -DK_ROWS;
            break;
        case GUI_KEY_PAGE_DOWN:
            step = DK_ROWS;
            break;
        default:
            return;
    }
    if (s->kind == DK_DATE && step && key->sym != GUI_KEY_TAB)
    {
        sheet_action(d, step > 0);
        return;
    }
    if (count)
    {
        if (key->sym == GUI_KEY_PAGE_DOWN || key->sym == GUI_KEY_PAGE_UP)
        {
            int to = s->selected + step;
            s->selected = to < 0 ? 0 : to >= count ? count - 1 : to;
        }
        else
        {
            s->selected = (s->selected + step % count + count) % count;
        }
        gui_layer_redraw(d->surfaces[SURFACE_SHEET].layer);
    }
}

static void perform(struct desktop* d, int action, int remote)
{
    if (ending(d) || d->surfaces[SURFACE_CONFIRM].layer)
    {
        return;
    }
    if (action == GUI_SC_LOCK)
    {
        choose_power(d, DK_LOCK);
        return;
    }
    if (remote && d->surfaces[SURFACE_SHEET].layer && d->sheet.kind == DK_CAPTURE)
    {
        return;
    }
    int current = active_task(d);
    uint32_t active = current < 0 ? 0 : d->panel.tasks[current].id;
    int switching = d->surfaces[SURFACE_SHEET].layer && d->sheet.kind == DK_SWITCH;
    if (action == GUI_SC_ACCEPT || action == GUI_SC_CANCEL)
    {
        if (switching)
        {
            if (action == GUI_SC_ACCEPT)
            {
                sheet_action(d, 0);
            }
            else
            {
                close_popups(d);
            }
        }
        return;
    }
    if (action <= GUI_SC_AREA)
    {
        if (!remote)
        {
            request_shot(d, SHOT_SCREEN + action);
        }
        else
        {
            sheet_begin(d, DK_CAPTURE, gui_text("Screenshot", "截图"));
            row(&d->sheet, CANCEL, 0, gui_text("Cancel", "取消"));
            row(&d->sheet, CAPTURE, SHOT_SCREEN + action, gui_text(gui_bindings[action].en, gui_bindings[action].zh));
            d->sheet.selected = 1;
            show_sheet(d, -1);
        }
        return;
    }
    if (action == GUI_SC_NEXT || action == GUI_SC_PREVIOUS)
    {
        uint32_t start = switching ? d->sheet.target : active;
        int index = dk_cycle(&d->panel, &d->spaces, start, action == GUI_SC_NEXT ? 1 : -1);
        if (index >= 0)
        {
            preview_task(d, index, -1, !remote);
            d->switch_origin = remote ? active : 0;
        }
        return;
    }
    if (action == GUI_SC_LAUNCHER)
    {
        if (d->surfaces[SURFACE_MENU].layer)
        {
            close_popups(d);
        }
        else
        {
            open_popup(d, SURFACE_MENU);
        }
        return;
    }
    if (action == GUI_SC_CLOSE)
    {
        if (!remote)
        {
            close_popups(d);
        }
        return;
    }
    if (action >= GUI_SC_LEFT_HALF && action <= GUI_SC_BOTTOM_RIGHT)
    {
        if (remote && !(d->access & GUI_LESS_MOTION))
        {
            sheet_begin(d, DK_PREVIEW, gui_text(gui_bindings[action].en, gui_bindings[action].zh));
            d->sheet.target = active;
            d->zone = action - GUI_SC_LEFT_HALF + 1;
            show_sheet(d, -1);
            d->preview_due = gui_now_ms() + 450;
            schedule(d);
        }
        return;
    }
    close_popups(d);
    if (action == GUI_SC_DESKTOP)
    {
        d->spaces.showing = !d->spaces.showing;
        arrange(d);
    }
    else if (action == GUI_SC_FILES)
    {
        int i = entry_named(d, "files");
        if (i >= 0 && !d->entries[i].owner[0])
        {
            menu_open_entry(d, i);
        }
    }
    else if (action == GUI_SC_PANEL)
    {
        panel_menu(d);
    }
    else if (action == GUI_SC_ALL)
    {
        move_task(d, current, -1);
    }
    else if (action >= GUI_SC_FIRST_PROGRAM && action <= GUI_SC_LAST_PROGRAM)
    {
        number_program(d, action - GUI_SC_FIRST_PROGRAM, 0);
    }
    else if (d->spaces.count)
    {
        int step = action == GUI_SC_BACK || action == GUI_SC_MOVE_BACK ? -1 : 1;
        int number = (d->spaces.current + step + d->spaces.count) % d->spaces.count;
        if (action == GUI_SC_BACK || action == GUI_SC_FORWARD)
        {
            change_space(d, number);
        }
        else if (action == GUI_SC_MOVE_BACK || action == GUI_SC_MOVE_FORWARD)
        {
            move_task(d, current, number);
        }
    }
}

static void listen_keys(struct desktop* d)
{
    const char* runtime = getenv("XDG_RUNTIME_DIR");
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    if (!runtime || *runtime != '/'
        || snprintf(d->key_path, sizeof(d->key_path), "%s/keys.sock", runtime) >= (int)sizeof(d->key_path))
    {
        return;
    }
    strcpy(address.sun_path, d->key_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        return;
    }
    unlink(address.sun_path);
    mode_t old = umask(0177);
    int bad = bind(fd, (struct sockaddr*)&address, sizeof(address));
    umask(old);
    if (bad || listen(fd, 8) || gui_shell_watch(d->shell, fd, POLLIN))
    {
        close(fd);
    }
    else
    {
        d->key_listener = fd;
    }
}

static void drop_key(struct desktop* d)
{
    if (d->key_fd >= 0)
    {
        gui_shell_unwatch(d->shell, d->key_fd);
        close(d->key_fd);
        d->key_fd = -1;
        d->key_due = 0;
        gui_shell_watch(d->shell, d->key_listener, POLLIN);
    }
}

static void read_action(struct desktop* d)
{
    unsigned char action;
    ssize_t n = read(d->key_fd, &action, 1);
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
    {
        return;
    }
    drop_key(d);
    if (n != 1 || action > GUI_SC_CANCEL || action == GUI_SC_COUNT || !d->listed || d->overflow
        || gui_shell_list_toplevels(d->shell) < 0)
    {
        return;
    }
    int i = active_task(d);
    if (i >= 0 && d->spaces.tasks[i].pid == d->key_pid)
    {
        perform(d, action, 1);
    }
}

static void accept_action(struct desktop* d, int fd)
{
    if (fd < 0)
    {
        return;
    }
    struct ucred peer;
    socklen_t length = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) || length != sizeof(peer) || peer.uid != geteuid()
        || peer.pid <= 0 || gui_shell_watch(d->shell, fd, POLLIN))
    {
        close(fd);
        return;
    }
    gui_shell_unwatch(d->shell, d->key_listener);
    d->key_fd = fd;
    d->key_pid = peer.pid;
    d->key_due = gui_now_ms() + 250;
    read_action(d);
    if (d->key_fd >= 0)
    {
        schedule(d);
    }
}

static void panel_leave(void* user)
{
    struct surface* s = user;
    struct desktop* d = s->desktop;
    if (s->kind != SURFACE_PANEL)
    {
        return;
    }
    d->hover_due = 0;
    d->hover = 0;
    if (d->surfaces[SURFACE_SHEET].layer && d->sheet.kind == DK_PREVIEW && !d->zone)
    {
        close_popups(d);
    }
}
#endif
