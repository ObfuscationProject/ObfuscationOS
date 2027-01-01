/* The selected service is pinned by name before asking for credentials. */
#ifndef OK_TASKS_SERVICES_H
#define OK_TASKS_SERVICES_H

static const char* phase_name(const char* phase)
{
    static const char* const words[][3] = {
        {"ready", "Running", "运行中"},
        {"starting", "Starting", "正在启动"},
        {"retiring", "Stopping", "正在停止"},
        {"wait", "Waiting", "等待中"},
        {"stopped", "Stopped", "已停止"},
        {"failed", "Failed", "失败"},
        {"reserved", "Reserved", "已预留"}
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++)
    {
        if (!strcmp(phase, words[i][0]))
        {
            return gui_text(words[i][1], words[i][2]);
        }
    }
    return "?";
}

void tasks_refresh_services(tasks_app* app)
{
    if (!app->services || app->authorizing)
    {
        return;
    }
    gui_widget* list = app->service_list;
    char selected[32] = "";
    if (list->selected >= 0 && list->selected < app->service_count)
    {
        strcpy(selected, app->service[list->selected].service);
    }
    int top = list->top, previous = list->selected;
    int empty = !app->service_count;
    app->service_count = app->io.services ? app->io.services(app->io.context, app->service) : -1;
    gui_list_clear(list);
    list->selected = previous;
    for (int i = 0; i < app->service_count; i++)
    {
        struct nc_status* row = &app->service[i];
        char line[128];
        snprintf(
            line,
            sizeof(line),
            "%s     %s     PID %llu",
            row->service,
            phase_name(row->phase),
            (unsigned long long)row->pid
        );
        if (gui_list_add(list, line))
        {
            break;
        }
        if (!strcmp(row->service, selected))
        {
            list->selected = i;
        }
    }
    app->service_count = list->item_count;
    gui_list_restore(list, list->selected, top);
    app->start->disabled = app->stop->disabled = !list->item_count;
    if (selected[0] && (!list->item_count || strcmp(app->service[list->selected].service, selected)))
    {
        gui_focus(&app->ui, list);
    }
    list->empty_text =
        gui_text("No services listed. Go back and reopen Services.", "没有服务信息。请返回并重新打开服务。");
    if (app->service_count <= 0)
    {
        gui_set_text(app->status, gui_text("Service status unavailable.", "无法获取服务状态。"));
    }
    else if (empty)
    {
        gui_set_text(app->status, gui_text("Choose a service, then Start or Stop.", "选择服务后启动或停止。"));
    }
    app->ui.dirty = 1;
}

static void show_services(tasks_app* app, int show, int authorize)
{
    gui_ui_pointer_cancel(&app->ui);
    gui_secret_clear(&app->secret);
    app->services = show;
    app->authorizing = authorize;
    app->search_label->visible = app->search->visible = app->tree_button->visible = app->processor->visible =
        app->pause->visible = app->end_button->visible = app->list->visible = app->service_button->visible = !show;
    app->back->visible = show;
    app->service_list->visible = app->start->visible = app->stop->visible = show && !authorize;
    app->admin->visible = authorize && !app->io.administrator;
    app->authorize->visible = authorize;
    if (show)
    {
        app->question->visible = app->confirm_button->visible = app->cancel_button->visible = 0;
        if (!authorize)
        {
            gui_set_text(app->status, gui_text("Choose a service, then Start or Stop.", "选择服务后启动或停止。"));
            tasks_refresh_services(app);
        }
    }
    else
    {
        app->resample = 1;
        update(app);
    }
    gui_focus(
        &app->ui,
        !show                 ? app->list
        : !authorize          ? app->service_list
        : app->admin->visible ? app->admin
                              : app->back
    );
    app->ui.dirty = 1;
}

void tasks_control_result(tasks_app* app, enum pw_result result)
{
    gui_secret_clear(&app->secret);
    app->waiting = result == PW_WAITING;
    app->admin->disabled = app->back->disabled = app->authorize->disabled = app->waiting;
    if (!app->waiting)
    {
        show_services(app, 1, 0);
    }
    gui_set_text(
        app->status,
        app->waiting             ? gui_text("Checking…", "正在验证…")
        : result == PW_CHANGED   ? gui_text("Request accepted.", "已接受请求。")
        : result == PW_REQUIRED  ? gui_text(
                                       "Cannot stop this service because restarts depend on it.",
                                       "无法停止此服务，重新启动服务时需要它。"
                                   )
        : result == PW_UNCERTAIN ? gui_text("No confirmation. Check the current state.", "未收到确认，请检查当前状态。")
        : result == PW_DENIED    ? gui_text("Incorrect administrator password.", "管理员口令不正确。")
                                 : gui_text("Service request failed. Check its state.", "操作失败，请检查服务状态。")
    );
    app->ui.dirty = 1;
}

static void service_action(gui_widget* widget, int index, void* user)
{
    (void)index;
    tasks_app* app = user;
    if (app->waiting || app->step != TASKS_IDLE)
    {
        return;
    }
    if (widget == app->back || widget == app->service_button)
    {
        show_services(app, widget == app->service_button || app->authorizing, 0);
    }
    else if (app->authorizing)
    {
        if (!app->io.administrator && (!app->secret.length || app->secret.overflow))
        {
            gui_secret_clear(&app->secret);
            gui_set_text(app->status, gui_text("Enter the administrator password.", "请输入管理员口令。"));
            return;
        }
        tasks_control_result(
            app,
            app->io.control ? app->io.control(app->io.context, app->command, &app->secret) : PW_FAILED
        );
    }
    else
    {
        int at = app->service_list->selected;
        if (at < 0 || at >= app->service_count)
        {
            return;
        }
        int start = widget == app->start;
        const struct nc_status* target = &app->service[at];
        if (start != !strcmp(target->phase, "stopped"))
        {
            gui_set_text(app->status, gui_text("Check the service state first.", "请先检查服务状态。"));
            return;
        }
        snprintf(app->command, sizeof(app->command), NC_PREFIX "%s %s", start ? "START" : "STOP", target->service);
        char question[112];
        snprintf(
            question,
            sizeof(question),
            start ? gui_text("Start %s?", "启动 %s？")
                  : gui_text("Stop %s and its dependents?", "停止 %s 及依赖它的服务？"),
            target->service
        );
        gui_set_text(app->status, question);
        gui_set_text(app->authorize, start ? gui_text("Start", "启动") : gui_text("Stop", "停止"));
        show_services(app, 1, 1);
    }
}
#endif
