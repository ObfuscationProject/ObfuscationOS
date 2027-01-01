/* The system pages share a pair of choices and a bounded set of fields. */
#ifndef OK_PREFS_PAGES_H
#define OK_PREFS_PAGES_H
#include "../../time/zone.h"

#include <strings.h>

static const char* page_title(const prefs_app* app, enum prefs_page page)
{
    static const char* const titles[PREFS_PAGES][2] = {
        {"", ""},
        {"System", "系统"},
        {"Network", "网络"},
        {"Date and time", "日期和时间"},
        {"Keyboard", "键盘"},
        {"Mouse", "鼠标"},
        {"Storage", "存储"},
        {"About", "关于"},
        {"Defaults", "默认程序"}
    };
    return text(app, titles[page][0], titles[page][1]);
}

static void pair(gui_widget* choice, const char* a, const char* b, const char* c, int selected)
{
    gui_list_clear(choice);
    gui_list_add(choice, a);
    gui_list_add(choice, b);
    if (c)
    {
        gui_list_add(choice, c);
    }
    choice->selected = selected;
    choice->visible = 1;
}

/* The entry filters the bilingual list. A signed minute count remains
 * available for fixed-offset clocks and never selects a city. */
static int city_match(const struct ts_city* city, const char* query)
{
    size_t n = strlen(query);
    for (const char* p = city->en; *p; ++p)
    {
        if (!strncasecmp(p, query, n))
        {
            return 1;
        }
    }
    return strstr(city->zh, query) != NULL;
}

static void city_list(prefs_app* app)
{
    gui_widget* list = app->pages;
    gui_list_clear(list);
    const char* query = app->value->text;
    snprintf(app->city_query, sizeof(app->city_query), "%s", query);
    list->visible = 0;
    if (strlen(query) >= sizeof(app->city_query))
    {
        return;
    }
    int selected = 0;
    for (int i = 0; i < TS_CITY_COUNT; ++i)
    {
        if (city_match(&ts_cities[i], query))
        {
            char label[96];
            snprintf(label, sizeof(label), "%s   %s", ts_cities[i].en, ts_cities[i].zh);
            if (gui_list_add(list, label))
            {
                gui_list_clear(list);
                return;
            }
            app->city_rows[list->item_count - 1] = i;
            if (i == app->info.first)
            {
                selected = list->item_count - 1;
            }
        }
    }
    list->visible = list->item_count > 0;
    gui_list_restore(list, selected, selected);
}

void prefs_filter_cities(prefs_app* app)
{
    if (app->page == PREFS_TIME && app->value->visible && strcmp(app->city_query, app->value->text))
    {
        city_list(app);
    }
}

int prefs_refresh_time(prefs_app* app)
{
    if (app->page != PREFS_TIME || app->waiting || !app->io.inspect)
    {
        return 0;
    }
    prefs_info next = {0};
    app->io.inspect(PREFS_TIME, &next);
    int changed = app->info.first != next.first || strcmp(app->info.zone, next.zone);
    if (!changed && !strcmp(app->info.summary, next.summary))
    {
        return 0;
    }
    /* Refresh the selection only while the field and list still show the
     * old system value. Keep searches and unsubmitted edits intact. */
    int row = app->pages->selected;
    int untouched = !strcmp(app->value->text, app->info.zone)
                    && (app->info.first < 0
                        || (row >= 0 && row < app->pages->item_count && app->city_rows[row] == app->info.first));
    app->info = next;
    if (changed && untouched && app->value->visible)
    {
        gui_set_text(app->value, next.zone);
        app->value->caret = app->value->length;
        city_list(app);
    }
    app->ui.dirty = 1;
    return 1;
}

static void system_fields(prefs_app* app)
{
    int choice = app->first->selected;
    int network = app->page == PREFS_NETWORK;
    int zone = app->page == PREFS_TIME && !choice;
    app->value->visible = (network && choice) || zone;
    app->router->visible = network && choice == 1;
    app->pages->visible = 0;
    if (network)
    {
        gui_set_text(app->value, choice == 2 ? app->info.dns : app->info.address);
        gui_set_text(app->router, app->info.gateway);
        app->first_label =
            choice == 2 ? text(app, "IPv4 DNS (blank for automatic)", "IPv4 DNS（留空为自动）")
                        : text(app, "IPv4 address and prefix, e.g. 192.0.2.4/24", "IPv4 地址和前缀，例如 192.0.2.4/24");
        app->second_label = text(app, "Gateway (optional)", "网关（可选）");
    }
    else if (zone)
    {
        gui_set_text(app->value, app->info.zone);
        app->first_label = text(app, "Search city or enter minutes east of UTC", "搜索城市或输入相对 UTC 的分钟数");
        city_list(app);
    }
    app->value->caret = app->value->length;
    app->router->caret = app->router->length;
    prefs_clear_password(app);
}

static void system_page(prefs_app* app, enum prefs_page page)
{
    gui_ui_pointer_cancel(&app->ui);
    prefs_clear_password(app);
    app->page = page;
    int home = page == PREFS_HOME, menu = page == PREFS_SYSTEM, report = page == PREFS_STORAGE || page == PREFS_ABOUT;
    int privileged = page == PREFS_NETWORK || page == PREFS_TIME;
    app->names->visible = app->language->visible = app->wallpaper->visible = app->done->visible = app->sound->visible =
        app->display->visible = app->password->visible = app->system->visible = app->network->visible = home;
#ifdef OK_GUI_NATIVE
    app->desktop->visible = home;
#endif
    app->return_button->visible = !home;
    app->pages->visible = menu || report;
    app->pages->y = SECTION_NAMES + (page == PREFS_TIME ? 134 : 48);
    app->pages->height = page == PREFS_TIME ? 66 : app->submit->y - SECTION_NAMES - 60;
    app->value->visible = app->router->visible = app->first->visible = app->second->visible = 0;
    app->submit->visible = !home && !report;
    app->admin->visible = privileged && !app->io.administrator;
    gui_set_text(app->submit, menu ? text(app, "Open", "打开") : text(app, "Apply", "应用"));
    gui_set_text(
        app->status,
        home                 ? text(app, "Changes save at once.", "改动会立即保存。")
        : menu               ? text(app, "Choose a page and press Enter.", "选择页面并按回车。")
        : report             ? text(app, "Use arrows to read. Esc goes back.", "使用方向键阅读，Esc 返回。")
        : page == PREFS_TIME ? text(app, "Time zone is saved for everyone.", "时区设置保存后对所有人有效。")
        : privileged         ? text(
                                   app,
                                   "Temporary. Use Network on the main page to save.",
                                   "重启后失效。要长期使用，请在首页选“网络”。"
                               )
                             : text(app, "Applies to your apps for this boot.", "本次开机期间对您的应用生效。")
    );
    gui_list_clear(app->pages);
    app->info = (prefs_info){0};
    if (!home && !menu && app->io.inspect)
    {
        app->io.inspect(page, &app->info);
    }
    prefs_info* info = &app->info;
    if (menu)
    {
        for (int i = PREFS_NETWORK; i < PREFS_PAGES; i++)
        {
            gui_list_add(app->pages, page_title(app, (enum prefs_page)i));
        }
    }
    else if (report)
    {
        for (int i = 0; i < info->count; i++)
        {
            gui_list_add(app->pages, info->lines[i]);
        }
    }
    else if (privileged)
    {
        if (page == PREFS_NETWORK)
        {
            pair(app->first, "DHCP", text(app, "Fixed", "固定地址"), "DNS", info->first);
        }
        else
        {
            pair(app->first, text(app, "Time zone", "时区"), text(app, "Sync now", "立即同步"), NULL, 0);
        }
        system_fields(app);
    }
    else if (!home)
    {
        if (page == PREFS_KEYBOARD)
        {
            app->first_label = text(app, "Layout", "布局");
            app->second_label = text(app, "Key repeat", "按键重复");
            pair(app->first, "QWERTY", "QWERTZ", NULL, info->first);
            pair(
                app->second,
                text(app, "Off", "关闭"),
                text(app, "Normal", "正常"),
                text(app, "Fast", "快"),
                info->second
            );
        }
        else if (page == PREFS_MOUSE)
        {
            app->first_label = text(app, "Scroll direction", "滚动方向");
            app->second_label = text(app, "Wheel speed", "滚轮速度");
            pair(app->first, text(app, "Standard", "标准"), text(app, "Reverse", "反向"), NULL, info->first);
            pair(app->second, "1×", "2×", "3×", info->second);
        }
        else
        {
            app->first_label = text(app, "Text files", "文本文件");
            app->second_label = text(app, "Log files (.log)", "日志文件（.log）");
            pair(app->first, text(app, "Text Editor", "文本编辑器"), text(app, "Logs", "日志"), NULL, info->first);
            pair(app->second, text(app, "Text Editor", "文本编辑器"), text(app, "Logs", "日志"), NULL, info->second);
        }
    }
    app->first->y = SECTION_NAMES + (privileged ? 44 : 78);
    gui_focus(&app->ui, home ? app->system : menu || report ? app->pages : app->first);
    app->ui.dirty = 1;
}

int prefs_command(const prefs_app* app, char command[96])
{
    int a = app->first->selected, b = app->second->selected;
    const char* value = app->value->text;
    const char* router = app->router->text;
    if (app->page == PREFS_NETWORK)
    {
        if (!a)
        {
            strcpy(command, "OKN1 DHCP");
        }
        else
        {
            if (strlen(value) > 18 || strspn(value, a == 1 ? "0123456789./" : "0123456789.") != strlen(value))
            {
                return -1;
            }
            if (a == 1)
            {
                if (!strchr(value, '/') || strlen(router) > 15 || strspn(router, "0123456789.") != strlen(router))
                {
                    return -1;
                }
                snprintf(command, 96, "OKN1 FIXED %s %s", value, *router ? router : "-");
            }
            else
            {
                snprintf(command, 96, "OKR1 DNS %s", *value ? value : "auto");
            }
        }
    }
    else if (app->page == PREFS_TIME)
    {
        if (a)
        {
            strcpy(command, "OKT1 SYNC");
        }
        else if (
            app->pages->visible && app->pages->selected >= 0 && app->pages->selected < app->pages->item_count
            && !strcmp(value, app->city_query)
        )
        {
            snprintf(command, 96, "OKT1 ZONE @%d", app->city_rows[app->pages->selected]);
        }
        else
        {
            char* end;
            long minutes = strtol(value, &end, 10);
            if (end == value || *end || minutes < -720 || minutes > 840)
            {
                return -1;
            }
            snprintf(command, 96, "OKT1 ZONE %ld", minutes);
        }
    }
    else if (app->page == PREFS_KEYBOARD || app->page == PREFS_MOUSE || app->page == PREFS_DEFAULTS)
    {
        snprintf(
            command,
            96,
            "OKSEAT1 %s first=%d second=%d",
            app->page == PREFS_MOUSE      ? "MOUSE"
            : app->page == PREFS_DEFAULTS ? "DEFAULTS"
                                          : "KEYBOARD",
            a,
            b
        );
    }
    else
    {
        return -1;
    }
    return 0;
}

void prefs_system_result(prefs_app* app, enum pw_result result)
{
    prefs_clear_password(app);
    app->waiting = result == PW_WAITING;
    app->pages->disabled = app->first->disabled = app->second->disabled = app->value->disabled = app->router->disabled =
        app->admin->disabled = app->submit->disabled = app->return_button->disabled = app->waiting;
    if (result == PW_CHANGED)
    {
        system_page(app, app->page);
    }
    gui_set_text(
        app->status,
        app->waiting                                      ? text(app, "Checking…", "正在验证…")
        : result == PW_CHANGED && app->page == PREFS_TIME ? text(app, "Accepted.", "已接受。")
        : result == PW_CHANGED ? text(app, "Accepted. Reopen to refresh status.", "已接受。重新打开可刷新状态。")
        : result == PW_UNCERTAIN
            ? text(app, "No confirmation. Check the current state.", "未收到确认，请检查当前状态。")
        : result == PW_DENIED ? text(app, "Incorrect administrator password.", "管理员口令不正确。")
        : result == PW_POLICY ? text(app, "Enter the administrator password.", "请输入管理员口令。")
                              : text(app, "Could not apply. Check your entries.", "设置未生效，请核对输入的内容。")
    );
}

static void system_action(gui_widget* widget, int index, void* user)
{
    (void)index;
    prefs_app* app = user;
    if (app->waiting)
    {
        return;
    }
    if (widget == app->system)
    {
        system_page(app, PREFS_SYSTEM);
    }
    else if (widget == app->return_button)
    {
        int prior = app->page - PREFS_NETWORK;
        system_page(app, app->page == PREFS_SYSTEM ? PREFS_HOME : PREFS_SYSTEM);
        if (prior >= 0)
        {
            app->pages->selected = prior;
        }
    }
    else if (app->page == PREFS_SYSTEM)
    {
        if (app->pages->selected >= 0 && app->pages->selected < app->pages->item_count)
        {
            system_page(app, (enum prefs_page)(PREFS_NETWORK + app->pages->selected));
        }
    }
    else if (app->page == PREFS_TIME && widget == app->pages)
    {
        gui_focus(&app->ui, app->admin->visible ? app->admin : app->submit);
    }
    else if (widget == app->first)
    {
        if (app->page == PREFS_NETWORK || app->page == PREFS_TIME)
        {
            system_fields(app);
        }
    }
    else if (widget == app->submit || widget == app->admin)
    {
        char command[96];
        if (prefs_command(app, command))
        {
            prefs_clear_password(app);
            gui_set_text(app->status, text(app, "Check the value and try again.", "请检查数值后再试。"));
            return;
        }
        prefs_system_result(
            app,
            app->io.control ? app->io.control(app->io.context, command, &app->secrets[0]) : PW_FAILED
        );
    }
}

static int system_init(prefs_app* app, int left, int right, int y)
{
    gui_ui* ui = &app->ui;
    int width = right - left;
    app->pages = gui_list(ui, left, SECTION_NAMES + 48, width, y - SECTION_NAMES - 60, system_action, app);
    app->first = gui_segmented(ui, left, SECTION_NAMES + 44, width, 30, system_action, app);
    app->second = gui_segmented(ui, left, SECTION_NAMES + 154, width, 30, NULL, app);
    app->value = gui_entry(ui, left, SECTION_NAMES + 102, width, 28, "", NULL, app);
    app->router = gui_entry(ui, left, SECTION_NAMES + 162, width, 28, "", NULL, app);
    app->admin = gui_secret_field(ui, left, SECTION_NAMES + 224, width, 30, &app->secrets[0], system_action, app);
    app->submit = gui_button(ui, right - 104, y, 104, 30, "", system_action, app);
    app->return_button = gui_button(ui, left, y, 96, 30, text(app, "Back", "返回"), system_action, app);
    if (!app->system || !app->pages || !app->first || !app->second || !app->value || !app->router || !app->admin
        || !app->submit || !app->return_button)
    {
        return -1;
    }
    app->pages->visible = app->first->visible = app->second->visible = app->value->visible = app->router->visible =
        app->admin->visible = app->submit->visible = app->return_button->visible = 0;
    app->submit->primary = 1;
    return 0;
}
#endif
