/* Workspace membership is shell policy. The session still owns every task. */
#ifndef OK_DESKTOP_WORKSPACE_H
#define OK_DESKTOP_WORKSPACE_H
#include "desktop.h"

#include <string.h>

enum
{
    DK_AWAY = 1,
    DK_SHOWING = 2
};

typedef struct dk_member
{
    uint32_t pid;
    int home, all, hidden;
} dk_member;

typedef struct dk_spaces
{
    int count, current, showing;
    uint32_t focus[8];
    dk_member tasks[DK_MAX_TASKS];
} dk_spaces;

static inline int dk_here(const dk_spaces* spaces, int index)
{
    return spaces->tasks[index].all || spaces->tasks[index].home == spaces->current;
}

static inline void dk_spaces_resize(dk_spaces* spaces, int count)
{
    if (count < 2 || count > 8)
    {
        return;
    }
    spaces->count = count;
    if (spaces->current >= count)
    {
        spaces->current = count - 1;
        spaces->showing = 0;
    }
    for (int i = 0; i < DK_MAX_TASKS; ++i)
    {
        if (spaces->tasks[i].home >= count)
        {
            spaces->tasks[i].home = count - 1;
        }
    }
    for (int i = count; i < 8; ++i)
    {
        spaces->focus[i] = 0;
    }
}

static inline void dk_spaces_remove(dk_spaces* spaces, int index, uint32_t id)
{
    for (int i = 0; i < 8; ++i)
    {
        if (spaces->focus[i] == id)
        {
            spaces->focus[i] = 0;
        }
    }
    memmove(&spaces->tasks[index], &spaces->tasks[index + 1], (DK_MAX_TASKS - index - 1) * sizeof(dk_member));
    spaces->tasks[DK_MAX_TASKS - 1] = (dk_member){0};
}

/* Never restore a window the user minimised. */
static inline int dk_visibility(dk_spaces* spaces, int i, unsigned state)
{
    dk_member* member = &spaces->tasks[i];
    int hide = !dk_here(spaces, i) ? DK_AWAY : spaces->showing ? DK_SHOWING : 0;
    if (hide)
    {
        if (!member->hidden && (state & GUI_TOPLEVEL_MINIMIZED))
        {
            return 0;
        }
        member->hidden = hide;
        return state & GUI_TOPLEVEL_MINIMIZED ? 0 : -1;
    }
    if (!member->hidden)
    {
        return 0;
    }
    member->hidden = 0;
    return 1;
}

static inline int dk_cycle(const dk_panel* panel, const dk_spaces* spaces, uint32_t from, int step)
{
    int start = dk_find_task(panel, from);
    if (start < 0)
    {
        start = step > 0 ? -1 : 0;
    }
    for (int n = 1; n <= panel->task_count; ++n)
    {
        int i = (start + step * n + panel->task_count) % panel->task_count;
        if (dk_here(spaces, i))
        {
            return i;
        }
    }
    return -1;
}

static inline int dk_calendar_days(int year, int month)
{
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return days[month] + (month == 1 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
}

static inline void dk_month(struct tm* date, int step)
{
    int year = date->tm_year + 1900;
    int first = (date->tm_wday + 36 - date->tm_mday) % 7;
    if (step > 0)
    {
        first = (first + dk_calendar_days(year, date->tm_mon)) % 7;
    }
    int month = (date->tm_mon + step + 12) % 12;
    year += step > 0 && !month ? 1 : step < 0 && month == 11 ? -1 : 0;
    if (year < 1 || year > 9999)
    {
        return;
    }
    if (step < 0)
    {
        first = (first + 35 - dk_calendar_days(year, month)) % 7;
    }
    date->tm_year = year - 1900;
    date->tm_mon = month;
    date->tm_mday = 1;
    date->tm_wday = first;
}

static inline int dk_pin_index(const dk_panel* panel, const char* id)
{
    for (int i = 0; i < panel->pin_count; ++i)
    {
        if (!strcmp(panel->pins[i], id))
        {
            return i;
        }
    }
    return -1;
}

static inline int dk_pin_edit(dk_panel* panel, const char* id, int step)
{
    int index = dk_pin_index(panel, id);
    if (!step && index < 0)
    {
        if (panel->pin_count == DK_PINS || !*id || strlen(id) >= sizeof(panel->pins[0]))
        {
            return 0;
        }
        strcpy(panel->pins[panel->pin_count++], id);
    }
    else if (!step)
    {
        --panel->pin_count;
        if (index < panel->pin_count)
        {
            memmove(panel->pins[index], panel->pins[index + 1], (panel->pin_count - index) * sizeof(panel->pins[0]));
        }
    }
    else
    {
        if (index < 0 || index + step < 0 || index + step >= panel->pin_count)
        {
            return 0;
        }
        char old[32];
        strcpy(old, panel->pins[index]);
        strcpy(panel->pins[index], panel->pins[index + step]);
        strcpy(panel->pins[index + step], old);
    }
    return 1;
}
#endif
