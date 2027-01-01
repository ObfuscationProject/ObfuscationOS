/* The task manager's core (tasks.h). */
#include "tasks.h"

#include "history.h"

#include <errno.h>
#include <signal.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Status texts and names are cut to their buffers on purpose. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif

#define PAD 8
#define HEADER 24 /* the column titles above the list */
#define STRIP 26  /* the meters, or the question */

/* ---- /proc text ----------------------------------------------------------- */

int tasks_parse_stat(const char* text, size_t length, unsigned long page_kb, tasks_row* row)
{
    /* PID (NAME) STATE PPID ...: the name may hold anything, so the fields
     * count from the last parenthesis. */
    const char *open = memchr(text, '(', length), *close = NULL;
    for (size_t index = length; open && index-- > 0;)
    {
        if (text[index] == ')')
        {
            close = text + index;
            break;
        }
    }
    if (!open || !close || close < open)
    {
        return -1;
    }
    memset(row, 0, sizeof(*row));
    unsigned long long user = 0, system = 0;
    long resident = 0;
    char rest[512];
    size_t left = length - (size_t)(close + 1 - text);
    if (left >= sizeof(rest))
    {
        left = sizeof(rest) - 1;
    }
    memcpy(rest, close + 1, left);
    rest[left] = 0;
    row->pid = strtol(text, NULL, 10);
    if (row->pid <= 0
        || sscanf(
               rest,
               " %c %ld %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu %llu %*s %*s %*s %*s %u %*s %llu %*s %ld",
               &row->state,
               &row->parent,
               &user,
               &system,
               &row->threads,
               &row->start,
               &resident
           ) != 7)
    {
        return -1;
    }
    row->files = -1;
    row->ticks = user + system;
    row->resident_kb = resident > 0 ? (unsigned long)resident * page_kb : 0;
    size_t name_length = (size_t)(close - open - 1);
    size_t limit = gui_cluster_floor(open + 1, name_length, sizeof(row->name) - 1);
    size_t used = 0;
    for (const char* at = open + 1; used < limit; ++at)
    {
        row->name[used++] = (unsigned char)*at < 0x20 || *at == 0x7f ? '?' : *at;
    }
    row->name[used] = 0;
    return 0;
}

int tasks_parse_cpu(const char* text, unsigned long long* busy, unsigned long long* all)
{
    unsigned long long value[8] = {0};
    /* user nice system idle iowait irq softirq steal */
    if (sscanf(
            text,
            "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
            &value[0],
            &value[1],
            &value[2],
            &value[3],
            &value[4],
            &value[5],
            &value[6],
            &value[7]
        )
        < 4)
    {
        return -1;
    }
    *all = 0;
    for (int index = 0; index < 8; ++index)
    {
        *all += value[index];
    }
    *busy = *all - value[3] - value[4];
    return 0;
}

int tasks_parse_memory(const char* text, unsigned long* total_kb, unsigned long* free_kb)
{
    const char *total = strstr(text, "MemTotal:"), *available = strstr(text, "MemAvailable:");
    if (!available)
    {
        available = strstr(text, "MemFree:");
    }
    return total && available && sscanf(total, "%*s %lu", total_kb) == 1 && sscanf(available, "%*s %lu", free_kb) == 1
               ? 0
               : -1;
}

/* ---- order and search ------------------------------------------------------- */

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static int contains(const char* text, const char* part)
{
    for (;; ++text)
    {
        size_t index = 0;
        while (part[index] && lower(text[index]) == lower(part[index]))
        {
            ++index;
        }
        if (!part[index])
        {
            return 1;
        }
        if (!*text)
        {
            return 0;
        }
    }
}

static int matches(const tasks_app* app, const tasks_row* row)
{
    const char* wanted = app->search->text ? app->search->text : "";
    if (!*wanted || contains(row->name, wanted) || contains(row->user, wanted))
    {
        return 1;
    }
    char pid[24];
    snprintf(pid, sizeof(pid), "%ld", row->pid);
    return !strncmp(pid, wanted, strlen(wanted));
}

static int text_order(const char* a, const char* b)
{
    for (; *a && lower(*a) == lower(*b); ++a, ++b)
        ;
    return (unsigned char)lower(*a) - (unsigned char)lower(*b);
}

static int order(const tasks_app* app, const tasks_row* a, const tasks_row* b)
{
    int by = 0;
    switch (app->sort)
    {
        case TASKS_NAME_COLUMN:
            by = text_order(a->name, b->name);
            break;
        case TASKS_USER_COLUMN:
            by = text_order(a->user, b->user);
            break;
        case TASKS_STATE:
            by = a->state - b->state;
            break;
        case TASKS_CPU:
            by = a->permille - b->permille;
            break;
        case TASKS_MEMORY:
            by = (a->resident_kb > b->resident_kb) - (a->resident_kb < b->resident_kb);
            break;
        default:
            break;
    }
    if (by)
    {
        return app->descending ? -by : by;
    }
    by = (a->pid > b->pid) - (a->pid < b->pid);
    return app->sort == TASKS_PID && app->descending ? -by : by;
}

static int row_of(const tasks_app* app, long pid)
{
    for (int index = 0; index < app->count; ++index)
    {
        if (app->rows[index].pid == pid)
        {
            return index;
        }
    }
    return -1;
}

static int shown_of(const tasks_app* app, long pid)
{
    for (int index = 0; index < app->shown_count; ++index)
    {
        if (app->rows[app->shown[index]].pid == pid)
        {
            return index;
        }
    }
    return -1;
}

static int row_height(const tasks_app* app)
{
    return gui_fontset_line_height(app->fonts) + 4;
}

static void show_selection(tasks_app* app)
{
    const int at = shown_of(app, app->selected), height = row_height(app), view = app->list->height - 4;
    if (at < 0)
    {
        return;
    }
    if (at * height < app->list->offset)
    {
        gui_scroll_to(app->list, at * height);
    }
    else if ((at + 1) * height > app->list->offset + view)
    {
        gui_scroll_to(app->list, (at + 1) * height - view);
    }
}

/* Why this user cannot end the task, or NULL. */
static const char* refusal(const tasks_row* row)
{
    if (row->pid == 1)
    {
        return gui_text("runs the system; use Shut down instead", "是系统本身，请改用关机");
    }
    if (row->state == 'Z')
    {
        return gui_text("has already ended", "已经结束");
    }
    /* The kernel's own records have no memory and take no signal. */
    return row->may && row->resident_kb ? NULL
                                        : gui_text("belongs to another user or the system", "属于其他用户或系统");
}

/* Iterative pre-order keeps a cycle or a missing parent from hiding tasks. */
static void tree_order(tasks_app* app)
{
    int parent[TASKS_MAX], stack[TASKS_MAX], out = 0;
    unsigned char seen[TASKS_MAX] = {0};
    for (int i = 0; i < app->shown_count; i++)
    {
        parent[i] = shown_of(app, app->rows[app->shown[i]].parent);
    }
    int ordered[TASKS_MAX];
    for (int pass = 0; pass < 2; pass++)
    {
        for (int root = 0; root < app->shown_count; root++)
        {
            if (seen[root] || (!pass && parent[root] >= 0))
            {
                continue;
            }
            stack[0] = root;
            app->depth[app->shown[root]] = 0;
            int count = 1;
            while (count)
            {
                int at = stack[--count], row = app->shown[at];
                seen[at] = 1;
                ordered[out++] = row;
                for (int i = app->shown_count; i-- > 0;)
                {
                    if (!seen[i] && parent[i] == at)
                    {
                        app->depth[app->shown[i]] = app->depth[row] + 1;
                        stack[count++] = i;
                    }
                }
            }
        }
    }
    memcpy(app->shown, ordered, (size_t)out * sizeof(int));
}

static void update_controls(tasks_app* app)
{
    const int row = row_of(app, app->selected);
    app->end_button->disabled = row < 0 || refusal(&app->rows[row]) != NULL;
    const int asking = app->step == TASKS_ASK || app->step == TASKS_ASK_FORCE;
    app->pause->disabled = app->end_button->disabled || asking;
    int stopped = row >= 0 && (app->rows[row].state == 'T' || app->rows[row].state == 't');
    gui_set_text(app->pause, stopped ? gui_text("Continue", "继续") : gui_text("Stop", "停止"));
    app->question->visible = asking || app->message[0];
    gui_set_text(app->question, app->message);
    app->confirm_button->visible = app->cancel_button->visible = asking;
    gui_set_text(
        app->confirm_button,
        app->signal == SIGSTOP         ? gui_text("Stop", "停止")
        : app->signal == SIGCONT       ? gui_text("Continue", "继续")
        : app->step == TASKS_ASK_FORCE ? gui_text("Force end", "强制结束")
                                       : gui_text("End task", "结束任务")
    );
    app->ui.dirty = 1;
}

static void update(tasks_app* app)
{
    app->shown_count = 0;
    for (int index = 0; index < app->count; ++index)
    {
        if (matches(app, &app->rows[index]))
        {
            int at = app->shown_count++;
            for (; at > 0 && order(app, &app->rows[index], &app->rows[app->shown[at - 1]]) < 0; --at)
            {
                app->shown[at] = app->shown[at - 1];
            }
            app->shown[at] = index;
        }
    }
    if (app->tree)
    {
        tree_order(app);
    }
    if (app->selected && shown_of(app, app->selected) < 0)
    {
        app->selected = 0;
    }
    app->list->content_height = app->shown_count * row_height(app);
    gui_scroll_to(app->list, app->list->offset);

    update_controls(app);
}

#include "services.h"

/* ---- ending a task ------------------------------------------------------------ */

static void say(tasks_app* app, const char* text)
{
    snprintf(app->message, sizeof(app->message), "%s", text);
    app->message_until = app->uptime + 500;
}

static void leave(tasks_app* app, const char* text)
{
    const int asked = app->step == TASKS_ASK || app->step == TASKS_ASK_FORCE;
    app->step = TASKS_IDLE;
    say(app, text);
    if (asked)
    {
        gui_focus(&app->ui, app->list);
    }
}

static void ask(tasks_app* app, enum tasks_step step, const char* question)
{
    char text[160];
    app->step = step;
    snprintf(text, sizeof(text), question, app->target.name);
    if (!app->target.uid)
    {
        char warning[200];
        snprintf(warning, sizeof(warning), gui_text("System process. %s", "系统进程。%s"), text);
        say(app, warning);
    }
    else
    {
        say(app, text);
    }
    app->confirm_button->visible = app->cancel_button->visible = 1;
    /* Enter alone never ends a task: the safe answer has the focus. */
    gui_focus(&app->ui, app->cancel_button);
}

static void request(tasks_app* app, int signal)
{
    const int row = row_of(app, app->selected);
    if (row < 0)
    {
        return;
    }
    const char* why = refusal(&app->rows[row]);
    if (why)
    {
        char text[160];
        snprintf(text, sizeof(text), gui_text("%s %s.", "%s%s。"), app->rows[row].name, why);
        leave(app, text);
        return;
    }
    app->target = app->rows[row];
    app->signal = signal;
    if (signal == SIGSTOP || signal == SIGCONT)
    {
        ask(app,
            TASKS_ASK,
            signal == SIGSTOP ? gui_text("Stop %s?", "停止 %s？") : gui_text("Continue %s?", "继续 %s？"));
    }
    else if (signal == SIGKILL)
    {
        ask(app, TASKS_ASK_FORCE, gui_text("Force %s to end? It cannot save anything.", "强制结束 %s？它来不及保存。"));
    }
    else
    {
        ask(app, TASKS_ASK, gui_text("End %s? Unsaved work in it is lost.", "结束 %s？没保存的内容会丢失。"));
    }
}

static void confirm_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    tasks_app* app = user;
    if (app->step != TASKS_ASK && app->step != TASKS_ASK_FORCE)
    {
        return;
    }
    const int force = app->step == TASKS_ASK_FORCE;
    const int error = app->io.kill(app->io.context, app->target.pid, app->target.start, force ? SIGKILL : app->signal);
    if (app->signal == SIGSTOP || app->signal == SIGCONT)
    {
        leave(
            app,
            error                    ? gui_text("Signal failed. Check the process.", "信号发送失败，请检查进程。")
            : app->signal == SIGSTOP ? gui_text("Stop requested.", "已请求停止。")
                                     : gui_text("Continue requested.", "已请求继续。")
        );
        app->resample = 1;
        return;
    }
    char text[160];
    if (error == ESRCH)
    {
        snprintf(text, sizeof(text), gui_text("%s has ended.", "%s已结束。"), app->target.name);
    }
    else if (error == EPERM)
    {
        snprintf(
            text,
            sizeof(text),
            gui_text("%s belongs to another user or the system.", "%s属于其他用户或系统。"),
            app->target.name
        );
    }
    else if (error)
    {
        snprintf(
            text,
            sizeof(text),
            gui_text("Could not end %s. Check its status.", "无法结束 %s。请检查其状态。"),
            app->target.name
        );
    }
    else
    {
        snprintf(text, sizeof(text), gui_text("Asked %s to end...", "已请 %s结束……"), app->target.name);
    }
    leave(app, text);
    if (!error)
    {
        app->step = force ? TASKS_KILLED : TASKS_WAITING;
        app->deadline = app->uptime + TASKS_PATIENCE_CS;
    }
    app->resample = 1;
}

static void cancel_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    leave(user, "");
}

static void end_action(gui_widget* widget, int index, void* user)
{
    (void)widget, (void)index;
    tasks_app* app = user;
    if (app->step != TASKS_IDLE)
    {
        return;
    }
    int row = row_of(app, app->selected);
    if (row < 0)
    {
        return;
    }
    char state = app->rows[row].state;
    request(app, widget == app->pause ? (state == 'T' || state == 't' ? SIGCONT : SIGSTOP) : SIGTERM);
}

static void follow_target(tasks_app* app)
{
    if (app->step == TASKS_IDLE)
    {
        if (app->message[0] && app->uptime >= app->message_until)
        {
            app->message[0] = 0;
        }
        return;
    }
    const int row = row_of(app, app->target.pid);
    char text[160];
    if (row < 0 || app->rows[row].start != app->target.start || app->rows[row].state == 'Z')
    {
        snprintf(text, sizeof(text), gui_text("%s has ended.", "%s已结束。"), app->target.name);
        leave(app, text);
    }
    else if (app->step == TASKS_WAITING && app->uptime >= app->deadline)
    {
        ask(app, TASKS_ASK_FORCE, gui_text("%s has not ended. Force it to end?", "%s还没结束。要强制结束吗？"));
    }
    else if (app->step == TASKS_KILLED && app->uptime >= app->deadline)
    {
        snprintf(text, sizeof(text), gui_text("%s is still ending.", "%s仍在结束。"), app->target.name);
        leave(app, text);
    }
}

/* ---- samples -------------------------------------------------------------------- */

static int parse_row(const char* line, tasks_row* row)
{
    int at = 0;
    memset(row, 0, sizeof(*row));
    if (sscanf(
            line,
            "P %ld %ld %u %c %d %llu %llu %lu %31s %n",
            &row->pid,
            &row->parent,
            &row->uid,
            &row->state,
            &row->may,
            &row->start,
            &row->ticks,
            &row->resident_kb,
            row->user,
            &at
        ) != 9
        || !at)
    {
        return -1;
    }
    row->files = -1;
    size_t n = gui_cluster_floor(line + at, strlen(line + at), sizeof(row->name) - 1);
    memcpy(row->name, line + at, n);
    row->name[n] = 0;
    return 0;
}

void tasks_sample(tasks_app* app, const char* text, size_t length)
{
    static tasks_snapshot sample;
    sample.count = 0;
    sample.totals = (tasks_totals){0};
    sample.uptime = app->uptime;
    sample.busy = app->busy;
    sample.all = app->all;
    sample.total_kb = app->total_kb;
    sample.free_kb = app->free_kb;
    char line[256];
    for (size_t at = 0; at < length;)
    {
        const char* end = memchr(text + at, '\n', length - at);
        const size_t size = end ? (size_t)(end - (text + at)) : length - at;
        const size_t used = size < sizeof(line) ? size : sizeof(line) - 1;
        memcpy(line, text + at, used);
        line[used] = 0;
        at += size + 1;
        if (line[0] == 'T')
        {
            sscanf(
                line,
                "T %llu %llu %llu %lu %lu",
                &sample.uptime,
                &sample.busy,
                &sample.all,
                &sample.total_kb,
                &sample.free_kb
            );
        }
        else if (line[0] == 'C')
        {
            unsigned id;
            unsigned long long active, total;
            if (sscanf(line, "C %u %llu %llu", &id, &active, &total) == 3 && id < TASKS_CPUS)
            {
                sample.totals.busy[id] = active;
                sample.totals.all[id] = total;
            }
        }
        else if (line[0] == 'I')
        {
            sscanf(
                line,
                "I %d %llu %d %llu",
                &sample.totals.have_network,
                &sample.totals.network,
                &sample.totals.have_disk,
                &sample.totals.disk
            );
        }
        else if (line[0] == 'D' && sample.count)
        {
            tasks_row* row = &sample.rows[sample.count - 1];
            sscanf(
                line,
                "D %u %d %d %llu %llu",
                &row->threads,
                &row->files,
                &row->have_io,
                &row->read_bytes,
                &row->write_bytes
            );
        }
        else if (sample.count < TASKS_MAX && !parse_row(line, &sample.rows[sample.count]))
        {
            ++sample.count;
        }
    }
    tasks_apply(app, &sample, NULL);
}

/* procfs regenerates the file on each read, including the EOF probe. */
int tasks_complete(const char* name, const char* text)
{
    if (!strcmp(name, "meminfo"))
    {
        const char* available = strstr(text, "MemAvailable:");
        const char* total = strstr(text, "MemTotal:");
        return total && strchr(total, '\n') && available && strchr(available, '\n');
    }
    if (!strcmp(name, "net/dev") || !strcmp(name, "diskstats"))
    {
        return 0;
    }
    if (strchr(name, '/'))
    {
        /* Even a closing parenthesis followed by a newline can belong to the name. */
        const char* end = strrchr(text, ')');
        const char* newline = end ? strchr(end, '\n') : NULL;
        tasks_row row;
        return newline && !tasks_parse_stat(text, (size_t)(newline - text), 1, &row);
    }
    return strchr(text, '\n') != NULL;
}

static int same_row(const tasks_row* a, const tasks_row* b)
{
    return a->pid == b->pid && a->state == b->state && a->permille == b->permille && a->resident_kb == b->resident_kb
           && !strcmp(a->user, b->user) && !strcmp(a->name, b->name);
}

void tasks_apply(tasks_app* app, const tasks_snapshot* sample, gui_damage* changed)
{
    static tasks_row previous[TASKS_MAX];
    const int previous_count = app->count;
    const unsigned long long busy = app->busy, all = app->all;
    int order_before[TASKS_MAX], previous_depth[TASKS_MAX];
    const int selected_before = row_of(app, app->selected);
    const int cursor = shown_of(app, app->selected);
    if (app->tree)
    {
        memcpy(previous_depth, app->depth, sizeof(previous_depth));
    }
    const int shown = app->shown_count, disabled = app->end_button->disabled;
    const int cpu = app->permille;
    const unsigned long total = app->total_kb, free_kb = app->free_kb;
    int full = !app->sampled || app->resample;
    enum tasks_step step = app->step;
    char message[sizeof(app->message)];
    strcpy(message, app->message);
    memcpy(order_before, app->shown, sizeof(int) * (size_t)shown);
    memcpy(previous, app->rows, sizeof(previous[0]) * (size_t)previous_count);
    app->resample = 0;
    int graph_changed = sample->uptime != app->uptime
                        && (sample->all || sample->total_kb || sample->totals.have_disk || sample->totals.have_network);
    if (graph_changed || !app->sampled)
    {
        tasks_history_add(&app->history, sample, sample->uptime > app->uptime ? sample->uptime - app->uptime : 0);
    }
    app->uptime = sample->uptime;
    app->busy = sample->busy;
    app->all = sample->all;
    app->total_kb = sample->total_kb;
    app->free_kb = sample->free_kb;
    app->count = sample->count;
    memcpy(app->rows, sample->rows, sizeof(tasks_row) * (size_t)app->count);
    /* Shares of all CPUs since the last sample; the first has none yet. */
    const unsigned long long span = app->sampled && app->all > all ? app->all - all : 0;
    app->permille = span && app->busy > busy ? (int)((app->busy - busy) * 1000 / span) : 0;
    if (app->permille > 1000)
    {
        app->permille = 1000;
    }
    for (int index = 0; index < app->count; ++index)
    {
        tasks_row* row = &app->rows[index];
        unsigned long long before = 0;
        if (span && index < previous_count && previous[index].pid == row->pid && previous[index].start == row->start)
        {
            before = previous[index].ticks;
        }
        else if (span)
        {
            for (int old = 0; old < previous_count; ++old)
            {
                if (previous[old].pid == row->pid && previous[old].start == row->start)
                {
                    before = previous[old].ticks;
                    break;
                }
            }
        }
        const unsigned long long share = span && row->ticks > before ? (row->ticks - before) * 1000 / span : 0;
        row->permille = share > 1000 ? 1000 : (int)share;
    }
    app->sampled = 1;
    follow_target(app);

    char status[160];
    const unsigned long used_kb = app->total_kb > app->free_kb ? app->total_kb - app->free_kb : 0;
    const unsigned long long seconds = app->uptime / 100;
    snprintf(
        status,
        sizeof(status),
        gui_text(
            "%d tasks   CPU %d.%d%%   Memory %lu.%lu of %lu.%lu MiB   Up %llu:%02llu:%02llu",
            "%d 个任务   CPU %d.%d%%   内存 %lu.%lu / %lu.%lu MiB   已运行 %llu:%02llu:%02llu"
        ),
        app->count,
        app->permille / 10,
        app->permille % 10,
        used_kb / 1024,
        used_kb % 1024 * 10 / 1024,
        app->total_kb / 1024,
        app->total_kb % 1024 * 10 / 1024,
        seconds / 3600,
        seconds / 60 % 60,
        seconds % 60
    );
    int status_changed = strcmp(status, app->status->text);
    if (status_changed)
    {
        gui_set_text(app->status, status);
    }
    update(app);
    gui_widget* focus = gui_focused(&app->ui);
    if (focus && focus->disabled && !app->services)
    {
        gui_focus(&app->ui, app->list);
    }
    if (cursor >= 0 && !app->selected && app->shown_count && gui_focused(&app->ui) == app->list)
    {
        app->selected = app->rows[app->shown[cursor < app->shown_count ? cursor : app->shown_count - 1]].pid;
        update(app);
        show_selection(app);
        full = 1;
    }
    if (!changed)
    {
        return;
    }
    const int w = app->width, h = app->height;
    int selected_now = row_of(app, app->selected);
    if (full
        || (selected_before >= 0
            && (selected_now < 0 || previous[selected_before].state != app->rows[selected_now].state))
        || step != app->step || strcmp(message, app->message) || shown != app->shown_count
        || disabled != app->end_button->disabled)
    {
        gui_damage_add(changed, w, h, (gui_rect){0, 0, w, h});
        return;
    }
    if (graph_changed)
    {
        gui_damage_add(changed, w, h, (gui_rect){0, GUI_CONTENT_Y + 38, w, 84});
    }
    if (selected_before >= 0 && selected_now >= 0
        && memcmp(&previous[selected_before], &app->rows[selected_now], sizeof(tasks_row)))
    {
        gui_damage_add(changed, w, h, (gui_rect){0, app->question->y - 50, w, 50});
    }
    if (status_changed || cpu != app->permille || total != app->total_kb || free_kb != app->free_kb)
    {
        int y = app->question->y - 4;
        gui_damage_add(changed, w, h, (gui_rect){0, y, w, h - y});
    }
    const gui_widget* list = app->list;
    int height = row_height(app);
    for (int at = list->offset / height; at < shown; ++at)
    {
        int y = list->y + 2 + at * height - list->offset;
        if (y >= list->y + list->height - 2)
        {
            break;
        }
        if ((app->tree && previous_depth[order_before[at]] != app->depth[app->shown[at]])
            || !same_row(&previous[order_before[at]], &app->rows[app->shown[at]]))
        {
            gui_damage_add(changed, w, h, (gui_rect){list->x, y - 2, list->width, height + 4});
        }
    }
}

/* ---- drawing ---------------------------------------------------------------------- */

static const char* column_title(int column)
{
    static const char* const titles[TASKS_COLUMNS][2] =
        {{"Name", "名称"}, {"PID", "PID"}, {"User", "用户"}, {"State", "状态"}, {"CPU", "CPU"}, {"Memory", "内存"}};
    return gui_text(titles[column][0], titles[column][1]);
}

static const char* state_name(char state)
{
    switch (state)
    {
        case 'R':
            return gui_text("Running", "运行");
        case 'S':
            return gui_text("Sleeping", "休眠");
        case 'D':
            return gui_text("Waiting", "等待");
        case 'I':
            return gui_text("Idle", "空闲");
        case 'T':
        case 't':
            return gui_text("Stopped", "已停止");
        case 'Z':
            return gui_text("Ended", "已结束");
        default:
            return "?";
    }
}

/* Column edges inside the list; numbers are set right, texts left. */
static void column_box(const tasks_app* app, int column, int* x, int* width)
{
    static const int widths[TASKS_COLUMNS] = {0, 72, 88, 80, 64, 92};
    const int total = app->list->width - 12;
    int rest = total;
    for (int index = 0; index < TASKS_COLUMNS; ++index)
    {
        rest -= widths[index];
    }
    *x = 0;
    for (int index = 0; index < column; ++index)
    {
        *x += widths[index] ? widths[index] : rest;
    }
    *width = widths[column] ? widths[column] : rest;
}

static void draw_cell(
    tasks_app* app,
    gui_canvas* canvas,
    int column,
    int origin,
    int baseline,
    const char* text,
    uint32_t colour
)
{
    int x, width;
    column_box(app, column, &x, &width);
    size_t length = strlen(text);
    const int room = width - PAD, right = column == TASKS_PID || column == TASKS_CPU || column == TASKS_MEMORY;
    int measured = gui_text_width(app->fonts, text, length);
    if (measured > room)
    {
        const int dots = gui_text_width(app->fonts, "...", 3);
        char cut[TASKS_NAME + 20];
        while (length && gui_text_width(app->fonts, text, length) > room - dots)
        {
            length = gui_cluster_previous(text, length, length);
        }
        snprintf(cut, sizeof(cut), "%.*s...", (int)length, text);
        gui_draw_text(canvas, app->fonts, origin + x + PAD / 2, baseline, cut, strlen(cut), colour);
        return;
    }
    const int shift = right ? room - measured : 0;
    gui_draw_text(canvas, app->fonts, origin + x + PAD / 2 + shift, baseline, text, length, colour);
}

static void draw_rows(gui_widget* list, gui_canvas* canvas, int origin_x, int origin_y, void* user)
{
    tasks_app* app = user;
    const int height = row_height(app), ascent = gui_fontset_ascent(app->fonts);
    const int focused = gui_focused(&app->ui) == list;
    for (int at = list->offset / height; at < app->shown_count; ++at)
    {
        const int y = origin_y + at * height;
        if (y >= canvas->clip_y1 + 2)
        {
            break;
        }
        if (y + height + 2 <= canvas->clip_y0)
        {
            continue;
        }
        const tasks_row* row = &app->rows[app->shown[at]];
        const int selected = row->pid == app->selected;
        const uint32_t text = selected && focused ? OK_THEME_PAPER : GUI_TEXT;
        const uint32_t quiet = selected && focused ? OK_THEME_PAPER
                               : selected          ? OK_THEME_MUTED_ON_AGED
                                                   : GUI_TEXT_SECONDARY;
        if (selected)
        {
            gui_fill(canvas, origin_x, y, list->width, height, focused ? OK_THEME_INK : GUI_SELECTED_BG);
        }
        char value[48];
        char branch[TASKS_NAME + 16];
        int depth = app->tree ? app->depth[app->shown[at]] : 0;
        if (depth)
        {
            snprintf(branch, sizeof(branch), "%*s› %s", depth > 6 ? 12 : depth * 2, "", row->name);
        }
        draw_cell(app, canvas, TASKS_NAME_COLUMN, origin_x, y + ascent + 2, depth ? branch : row->name, text);
        snprintf(value, sizeof(value), "%ld", row->pid);
        draw_cell(app, canvas, TASKS_PID, origin_x, y + ascent + 2, value, quiet);
        draw_cell(app, canvas, TASKS_USER_COLUMN, origin_x, y + ascent + 2, row->user, quiet);
        draw_cell(app, canvas, TASKS_STATE, origin_x, y + ascent + 2, state_name(row->state), quiet);
        snprintf(value, sizeof(value), "%d.%d%%", row->permille / 10, row->permille % 10);
        draw_cell(app, canvas, TASKS_CPU, origin_x, y + ascent + 2, value, text);
        if (row->resident_kb < 1024)
        {
            snprintf(value, sizeof(value), "%lu KiB", row->resident_kb);
        }
        else
        {
            snprintf(value, sizeof(value), "%lu.%lu MiB", row->resident_kb / 1024, row->resident_kb % 1024 * 10 / 1024);
        }
        draw_cell(app, canvas, TASKS_MEMORY, origin_x, y + ascent + 2, value, text);
    }
    if (!app->shown_count && app->sampled)
    {
        const char* none =
            app->search->length
                ? gui_text("No task matches. Esc clears search.", "没有符合的任务。按 Esc 清空搜索。")
                : gui_text("No tasks reported. Wait for the next refresh.", "暂无任务信息。请等待下次刷新。");
        gui_draw_text(
            canvas,
            app->fonts,
            origin_x + PAD,
            origin_y + ascent + PAD,
            none,
            strlen(none),
            GUI_TEXT_SECONDARY
        );
    }
}

static void draw_header(tasks_app* app, gui_canvas* canvas)
{
    const int left = app->list->x, top = app->list->y - HEADER, ascent = gui_fontset_ascent(app->fonts);
    const int baseline = top + (HEADER - gui_fontset_line_height(app->fonts)) / 2 + ascent;
    gui_fill(canvas, left, top, app->list->width, HEADER, OK_THEME_AGED);
    for (int column = 0; column < TASKS_COLUMNS; ++column)
    {
        int x, width;
        column_box(app, column, &x, &width);
        draw_cell(
            app,
            canvas,
            column,
            left + 2,
            baseline,
            column_title(column),
            column == (int)app->sort ? GUI_TEXT : OK_THEME_MUTED_ON_AGED
        );
        if (column != (int)app->sort)
        {
            continue;
        }
        /* The order, as a small triangle after a left title, before a right one. */
        const int title = gui_text_width(app->fonts, column_title(column), strlen(column_title(column)));
        const int right = column == TASKS_PID || column == TASKS_CPU || column == TASKS_MEMORY;
        const int at = left + 2 + x + PAD / 2 + (right ? width - PAD - title - 13 : title + 5);
        for (int line = 0; line < 4; ++line)
        {
            gui_fill(
                canvas,
                at + 3 - (app->descending ? 3 - line : line),
                top + HEADER / 2 - 2 + line,
                2 * (app->descending ? 3 - line : line) + 1,
                1,
                OK_THEME_CINNABAR
            );
        }
    }
}

static void draw_meter(tasks_app* app, gui_canvas* canvas, int x, int width, const char* label, int permille)
{
    const int ascent = gui_fontset_ascent(app->fonts), top = app->question->y;
    const int text = gui_draw_text(
        canvas,
        app->fonts,
        x,
        top + (STRIP - gui_fontset_line_height(app->fonts)) / 2 + ascent,
        label,
        strlen(label),
        GUI_TEXT_SECONDARY
    );
    const int bar = x + text + PAD, length = width - text - PAD;
    gui_box(canvas, bar, top + 7, length, 12, 3, GUI_SURFACE, GUI_BORDER, 1);
    gui_fill(canvas, bar + 2, top + 9, (length - 4) * permille / 1000, 8, OK_THEME_DAI);
}

static void graph_label(tasks_app* app, gui_canvas* canvas, int x, int y, const char* text)
{
    gui_fontset* f = app->chrome ? app->chrome->status : app->fonts;
    gui_draw_text(canvas, f, x, y + gui_fontset_ascent(f), text, strlen(text), OK_THEME_TEXT);
}

static void draw_graphs(tasks_app* app, gui_canvas* canvas)
{
    tasks_history* h = &app->history;
    int top = GUI_CONTENT_Y + 42, width = app->list->width / 4;
    const char* names[] = {"CPU", gui_text("Memory", "内存"), gui_text("Network", "网络"), gui_text("Disk", "磁盘")};
    for (int i = 0; i < 4; i++)
    {
        int graph = i ? TASKS_MEMORY_GRAPH + i - 1 : h->cpu, x = app->list->x + width * i;
        int latest = h->count ? h->values[graph][(h->next + TASKS_POINTS - 1) % TASKS_POINTS] : -1;
        int scale = i < 2 ? 1000 : 1;
        if (i >= 2)
        {
            for (int j = 0; j < h->count; j++)
            {
                if (h->values[graph][j] > scale)
                {
                    scale = h->values[graph][j];
                }
            }
        }
        gui_box(canvas, x, top + 27, width - 5, 39, OK_THEME_RADIUS_CONTROL, GUI_SURFACE, GUI_BORDER, 1);
        for (int j = 0; j < h->count; j++)
        {
            int n = TASKS_POINTS - h->count + j;
            int value = h->values[graph][(h->next + n) % TASKS_POINTS];
            if (value < 0)
            {
                continue;
            }
            int height = 1 + (int)((long long)value * 29 / scale);
            int a = n * (width - 13) / TASKS_POINTS, b = (n + 1) * (width - 13) / TASKS_POINTS;
            gui_fill(canvas, x + 4 + a, top + 62 - height, b - a, height, i == 0 ? OK_THEME_CINNABAR : OK_THEME_DAI);
        }
        char line[64], amount[32] = "—";
        if (latest >= 0)
        {
            if (i < 2)
            {
                snprintf(amount, sizeof(amount), "%d%%", latest / 10);
            }
            else if (latest >= 1048576)
            {
                snprintf(amount, sizeof(amount), "%d MiB/s", latest / 1048576);
            }
            else if (latest >= 1024)
            {
                snprintf(amount, sizeof(amount), "%d KiB/s", latest / 1024);
            }
            else
            {
                snprintf(amount, sizeof(amount), "%d B/s", latest);
            }
        }
        if (i)
        {
            snprintf(line, sizeof(line), "%s  %s", names[i], amount);
            graph_label(app, canvas, x + 2, top + 6, line);
        }
        else
        {
            graph_label(app, canvas, x + 84, top + 6, amount);
        }
    }
    int at = row_of(app, app->selected);
    int y = app->question->y - 45;
    if (at < 0)
    {
        graph_label(
            app,
            canvas,
            app->list->x,
            y + 10,
            gui_text("Select a process for details.", "选择进程以查看详细信息。")
        );
        return;
    }
    tasks_row* row = &app->rows[at];
    char line[192], files[24] = "—";
    if (row->files >= 0)
    {
        snprintf(files, sizeof(files), "%d", row->files);
    }
    unsigned long long seconds = row->start / 100;
    snprintf(
        line,
        sizeof(line),
        gui_text(
            "Parent %ld    Threads %u    Open files %s    Started %llu:%02llu:%02llu after boot",
            "父进程 %ld    线程 %u    打开文件 %s    开机后 %llu:%02llu:%02llu 启动"
        ),
        row->parent,
        row->threads,
        files,
        seconds / 3600,
        seconds / 60 % 60,
        seconds % 60
    );
    graph_label(app, canvas, app->list->x, y, line);
    if (row->have_io)
    {
        snprintf(
            line,
            sizeof(line),
            gui_text("Disk read %llu B    Written %llu B", "磁盘读取 %llu B    写入 %llu B"),
            row->read_bytes,
            row->write_bytes
        );
    }
    else
    {
        strcpy(line, gui_text("Disk counters unavailable", "磁盘计数不可用"));
    }
    graph_label(app, canvas, app->list->x, y + 20, line);
}

void tasks_draw(tasks_app* app, gui_canvas* canvas)
{
    gui_fill(canvas, 0, 0, app->width, app->height, GUI_CANVAS_BG);
    if (app->services)
    {
        graph_label(app, canvas, app->list->x, GUI_CONTENT_Y + 15, gui_text("System services", "系统服务"));
        if (app->admin->visible)
        {
            graph_label(
                app,
                canvas,
                app->admin->x,
                app->admin->y - 24,
                gui_text("Administrator password", "管理员口令")
            );
        }
    }
    else
    {
        draw_graphs(app, canvas);
        if (canvas->clip_y0 < app->list->y)
        {
            draw_header(app, canvas);
        }
        if (!app->question->visible && canvas->clip_y1 >= app->question->y - 4)
        {
            const int half = (app->list->width - 24) / 2;
            const unsigned long used = app->total_kb > app->free_kb ? app->total_kb - app->free_kb : 0;
            draw_meter(app, canvas, app->list->x, half, "CPU", app->permille);
            draw_meter(
                app,
                canvas,
                app->list->x + half + 24,
                half,
                gui_text("Memory", "内存"),
                app->total_kb ? (int)((unsigned long long)used * 1000 / app->total_kb) : 0
            );
        }
    }
    gui_ui_draw(&app->ui, canvas);
    if (app->chrome)
    {
        gui_chrome_status(app->chrome, canvas, app->width, app->height, app->status->text);
        gui_chrome_draw(app->chrome, canvas, app->width, app->height, NULL);
    }
}

/* ---- input -------------------------------------------------------------------------- */

static void sort_by(tasks_app* app, int column)
{
    if ((int)app->sort == column)
    {
        app->descending = !app->descending;
    }
    else
    {
        app->sort = (enum tasks_column)column;
        app->descending = column == TASKS_CPU || column == TASKS_MEMORY; /* the largest first */
    }
    update(app);
    show_selection(app);
}

static void select_row(tasks_app* app, int at)
{
    if (!app->shown_count)
    {
        return;
    }
    at = at < 0 ? 0 : at >= app->shown_count ? app->shown_count - 1 : at;
    app->selected = app->rows[app->shown[at]].pid;
    if (app->step == TASKS_IDLE)
    {
        app->message[0] = 0;
    }
    show_selection(app);
}

static const char* task_name(void* context, int row)
{
    tasks_app* app = context;
    return app->rows[app->shown[row]].name;
}

static int list_key(gui_widget* list, const gui_key* key, void* user)
{
    tasks_app* app = user;
    const int at = shown_of(app, app->selected), page = (list->height - 4) / row_height(app) - 1;
    int match = gui_prefix_key(&app->ui.prefix, key, at, app->shown_count, task_name, app);
    if (match >= 0)
    {
        select_row(app, match);
        return 1;
    }
    switch (key->sym)
    {
        case GUI_KEY_UP:
            select_row(app, at < 0 ? 0 : at - 1);
            return 1;
        case GUI_KEY_DOWN:
            select_row(app, at + 1);
            return 1;
        case GUI_KEY_PAGE_UP:
            select_row(app, at - page);
            return 1;
        case GUI_KEY_PAGE_DOWN:
            select_row(app, at + page);
            return 1;
        case GUI_KEY_HOME:
            select_row(app, 0);
            return 1;
        case GUI_KEY_END:
            select_row(app, app->shown_count - 1);
            return 1;
        default:
            return 0;
    }
}

static void list_click(gui_widget* list, int x, int y, void* user)
{
    (void)list, (void)x;
    tasks_app* app = user;
    if (y >= 0 && y / row_height(app) < app->shown_count)
    {
        select_row(app, y / row_height(app));
    }
}

static void view_action(gui_widget* widget, int index, void* user)
{
    (void)index;
    tasks_app* app = user;
    if (widget == app->tree_button)
    {
        app->tree = !app->tree;
        gui_set_text(widget, app->tree ? gui_text("List", "列表") : gui_text("Tree", "树形"));
        update(app);
        show_selection(app);
    }
    else
    {
        for (int i = 1; i <= TASKS_CPUS; i++)
        {
            int cpu = (app->history.cpu + i) % TASKS_CPUS;
            if (app->history.last.all[cpu])
            {
                app->history.cpu = cpu;
                break;
            }
        }
        char label[32];
        snprintf(label, sizeof(label), "CPU %d ›", app->history.cpu);
        gui_set_text(widget, label);
        app->ui.dirty = 1;
    }
}

int tasks_init(tasks_app* app, gui_fontset* fonts, gui_chrome* chrome, const tasks_io* io, int width, int height)
{
    memset(app, 0, sizeof(*app));
    app->fonts = fonts;
    app->chrome = chrome;
    app->io = *io;
    app->width = width;
    app->height = height;
    app->sort = TASKS_CPU;
    app->descending = 1;
    gui_ui_init(&app->ui, fonts);
    app->ui.bold = chrome ? chrome->title : NULL;
    gui_ui* ui = &app->ui;
    const int left = GUI_CONTENT_X + 8, right = width - GUI_CONTENT_X - 8, top = GUI_CONTENT_Y + 8;
    const int strip = height - GUI_CONTENT_X - OK_THEME_STATUS_HEIGHT - 8 - STRIP, list = top + 108 + HEADER;
    app->search_label = gui_label(ui, left, top, 56, 26, gui_text("Search", "搜索"));
    app->search = gui_entry(ui, left + 60, top, right - left - 426, 26, "", NULL, app);
    app->end_button = gui_button(ui, right - 96, top, 96, 26, gui_text("End task", "结束任务"), end_action, app);
    app->pause = gui_button(ui, right - 188, top, 84, 26, gui_text("Stop", "停止"), end_action, app);
    app->tree_button = gui_button(ui, right - 358, top, 60, 26, gui_text("Tree", "树形"), view_action, app);
    app->service_button = gui_button(ui, right - 290, top, 94, 26, gui_text("Services", "服务"), service_action, app);
    app->processor = gui_button(ui, left, top + 34, 80, 24, "CPU 0 ›", view_action, app);
    app->list = gui_scroll(ui, left, list, right - left, strip - 52 - list, draw_rows, app);
    app->question = gui_label(ui, left, strip, right - left - 188, STRIP, "");
    app->confirm_button =
        gui_button(ui, right - 180, strip, 96, STRIP, gui_text("End task", "结束任务"), confirm_action, app);
    app->cancel_button = gui_button(ui, right - 76, strip, 76, STRIP, gui_text("Cancel", "取消"), cancel_action, app);
    app->service_list = gui_list(ui, left, top + 36, right - left, strip - top - 48, NULL, app);
    app->start = gui_button(ui, right - 192, strip, 92, 26, gui_text("Start", "启动"), service_action, app);
    app->stop = gui_button(ui, right - 92, strip, 92, 26, gui_text("Stop", "停止"), service_action, app);
    app->admin = gui_secret_field(ui, left, top + 104, right - left, 32, &app->secret, service_action, app);
    app->authorize = gui_button(ui, right - 110, strip, 110, 26, "", service_action, app);
    app->back = gui_button(ui, left, strip, 86, 26, gui_text("Back", "返回"), service_action, app);
    if (!app->service_list || !app->start || !app->stop || !app->admin || !app->authorize || !app->back
        || !app->tree_button || !app->processor || !app->service_button || !app->pause || !app->list)
    {
        return -1;
    }
    app->service_list->visible = app->start->visible = app->stop->visible = app->admin->visible =
        app->authorize->visible = app->back->visible = 0;
    app->status =
        gui_label(ui, left, height - GUI_CONTENT_X - OK_THEME_STATUS_HEIGHT, right - left, OK_THEME_STATUS_HEIGHT, "");
    if (!app->status)
    {
        return -1;
    }
    app->status->visible = 0; /* drawn in the status bar */
    app->confirm_button->primary = 1;
    app->list->focusable = 1;
    app->list->content_key = list_key;
    app->list->content_click = list_click;
    gui_focus(ui, app->list);
    update(app);
    return 0;
}

void tasks_free(tasks_app* app)
{
    gui_secret_clear(&app->secret);
    gui_ui_free(&app->ui);
}

void tasks_key(tasks_app* app, const gui_key* key)
{
    if (!key->pressed)
    {
        return;
    }
    const int asking = app->step == TASKS_ASK || app->step == TASKS_ASK_FORCE;
    gui_widget* focused = gui_focused(&app->ui);
    if (key->pressed == 1 && (key->mods & GUI_MOD_CTRL) && key->sym == GUI_KEY_CHAR)
    {
        const char c = lower(key->utf8[0]);
        if (c == 'q')
        {
            app->quit = 1;
            return;
        }
        if (c == 's' && !app->authorizing && app->step == TASKS_IDLE && key->pressed == 1)
        {
            show_services(app, !app->services, 0);
            return;
        }
        if (!app->services && !asking && key->pressed == 1)
        {
            if (c == 't' || c == 'g')
            {
                view_action(c == 't' ? app->tree_button : app->processor, 0, app);
                return;
            }
            if (c == 'p')
            {
                end_action(app->pause, 0, app);
                update(app);
                return;
            }
        }
        if (c == 'f' && !asking && !app->services)
        {
            gui_focus(&app->ui, app->search);
            return;
        }
        if (!asking && !app->services && c >= '1' && c < '1' + TASKS_COLUMNS)
        {
            sort_by(app, c - '1');
            return;
        }
    }
    if (app->services)
    {
        if (key->sym == GUI_KEY_ESCAPE)
        {
            service_action(app->back, 0, app);
        }
        else if (!app->waiting && !(key->pressed == 2 && key->sym == GUI_KEY_ENTER))
        {
            gui_ui_key(&app->ui, key);
        }
        return;
    }
    if (key->sym == GUI_KEY_ESCAPE)
    {
        if (asking)
        {
            cancel_action(NULL, 0, app);
        }
        else
        {
            gui_set_text(app->search, "");
            gui_focus(&app->ui, app->list);
        }
        update(app);
        return;
    }
    if (asking)
    {
        gui_widget* answers[] = {app->cancel_button, app->confirm_button};
        gui_answer_key(&app->ui, key, answers, 2);
        update(app);
        return;
    }
    /* A held key must neither ask nor answer. */
    if (key->pressed == 2
        && (key->sym == GUI_KEY_ENTER || key->sym == GUI_KEY_DELETE
            || (key->sym == GUI_KEY_CHAR && focused != app->search)))
    {
        return;
    }
    if (key->sym == GUI_KEY_DELETE && focused == app->list && !asking)
    {
        request(app, (key->mods & GUI_MOD_SHIFT) ? SIGKILL : SIGTERM);
        update(app);
        return;
    }
    /* From the search field straight to the first process found; Tab goes over the buttons. */
    if (focused == app->search && !asking && (key->sym == GUI_KEY_DOWN || key->sym == GUI_KEY_ENTER))
    {
        gui_focus(&app->ui, app->list);
        select_row(app, 0);
        update(app);
        return;
    }
    int used = gui_ui_key(&app->ui, key);
    if (used < 0)
    {
        if (asking)
        {
            leave(app, gui_text("Copy failed", "复制失败"));
        }
        else
        {
            say(app, gui_text("Copy failed", "复制失败"));
        }
    }
    if (used && focused == app->list)
    {
        update_controls(app);
    }
    else if (used)
    {
        update(app);
    }
}

void tasks_pointer_button(tasks_app* app, int x, int y, unsigned button, int pressed)
{
    if (button == 0x110u && pressed && gui_chrome_hit(app->width, x, y) == GUI_CHROME_CLOSE)
    {
        app->quit = 1;
        return;
    }
    if (!app->services && button == 0x110u && pressed && y >= app->list->y - HEADER && y < app->list->y)
    {
        for (int column = 0; column < TASKS_COLUMNS; ++column)
        {
            int left, width;
            column_box(app, column, &left, &width);
            if (x >= app->list->x + 2 + left && x < app->list->x + 2 + left + width)
            {
                sort_by(app, column);
            }
        }
        return;
    }
    gui_ui_pointer_button(&app->ui, x, y, button, pressed);
    if (!app->services && app->ui.dirty)
    {
        update(app);
    }
}

void tasks_pointer_motion(tasks_app* app, int x, int y)
{
    gui_ui_pointer_motion(&app->ui, x, y);
}

void tasks_wheel(tasks_app* app, int x, int y, int steps)
{
    gui_ui_wheel(&app->ui, x, y, steps);
}

void tasks_paste(tasks_app* app, const char* text, size_t length)
{
    if (app->services)
    {
        return;
    }
    gui_ui_paste(&app->ui, text, length);
    update(app);
}
