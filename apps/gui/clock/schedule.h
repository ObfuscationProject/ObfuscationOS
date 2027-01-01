/* The session stores local minutes for daily alarms and absolute monotonic
 * milliseconds for countdowns. A stale window can only remove the ID it saw. */
#ifndef OK_CLOCK_SCHEDULE_H
#define OK_CLOCK_SCHEDULE_H

#include <time.h>

#include <stdint.h>
#include <string.h>

enum
{
    CLOCK_ROWS = 4,
    CLOCK_HOURS = 100
};

typedef struct
{
    uint64_t id, value;
} clock_item;

typedef struct
{
    clock_item alarms[CLOCK_ROWS], timers[CLOCK_ROWS];
    uint64_t rejected;
} clock_snapshot;

typedef struct
{
    clock_snapshot view;
    uint64_t serial;
    int last_day[CLOCK_ROWS];
    int day, minute;
} clock_schedule;

typedef struct
{
    char op;
    uint64_t value;
} clock_request;

static inline int clock_parse(const char* line, size_t size, clock_request* out)
{
    if (size < 13 || size > 32 || memcmp(line, "OKCLOCK1 ", 9) || line[10] != ' ' || line[size - 1] != '\n')
    {
        return 0;
    }
    uint64_t n = 0;
    for (size_t i = 11; i < size - 1; i++)
    {
        unsigned digit = (unsigned)(line[i] - '0');
        if (digit > 9 || n > (UINT64_MAX - digit) / 10)
        {
            return 0;
        }
        n = n * 10 + digit;
    }
    char op = line[9];
    if (!((op == 'G' && !n) || (op == 'A' && n < 1440) || (op == 'T' && n && n < CLOCK_HOURS * 3600)
          || (op == 'X' && n)))
    {
        return 0;
    }
    *out = (clock_request){op, n};
    return 1;
}

static inline int clock_change(clock_schedule* s, clock_request request, uint64_t now)
{
    if (request.op == 'G')
    {
        return 1;
    }
    clock_item* free_slot = NULL;
    int alarm = request.op == 'A';
    for (int i = 0; i < CLOCK_ROWS; i++)
    {
        clock_item *a = &s->view.alarms[i], *t = &s->view.timers[i];
        if (request.op == 'X')
        {
            if (a->id == request.value)
            {
                *a = (clock_item){0};
                return 1;
            }
            if (t->id == request.value)
            {
                *t = (clock_item){0};
                return 1;
            }
            continue;
        }
        if (alarm && a->id && a->value == request.value)
        {
            return 0;
        }
        clock_item* item = alarm ? a : t;
        if (!item->id && !free_slot)
        {
            free_slot = item;
        }
    }
    if (!free_slot || s->serial == UINT64_MAX)
    {
        return 0;
    }
    *free_slot = (clock_item){++s->serial, alarm ? request.value : now + request.value * 1000};
    if (alarm)
    {
        int i = (int)(free_slot - s->view.alarms);
        s->last_day[i] = s->minute == (int)request.value ? s->day : 0;
    }
    return 1;
}

static inline uint64_t clock_deadline(const clock_schedule* s, uint64_t due)
{
    for (int i = 0; i < CLOCK_ROWS; i++)
    {
        clock_item item = s->view.timers[i];
        if (item.id && item.value < due)
        {
            due = item.value;
        }
    }
    return due;
}

typedef void (*clock_ring)(void*, int, clock_item);

static inline void clock_check(
    clock_schedule* s,
    const struct tm* local,
    int zone_changed,
    uint64_t now,
    clock_ring ring,
    void* user
)
{
    int day = local ? (local->tm_year + 1900) * 1000 + local->tm_yday : 0;
    int minute = local ? local->tm_hour * 60 + local->tm_min : 0;
    for (int i = 0; i < CLOCK_ROWS; i++)
    {
        clock_item* t = &s->view.timers[i];
        if (t->id && now >= t->value)
        {
            clock_item finished = *t;
            *t = (clock_item){0};
            ring(user, 0, finished);
        }
        clock_item a = s->view.alarms[i];
        if (!day || !a.id || s->last_day[i] == day)
        {
            continue;
        }
        /* A forward clock step can skip the target minute. Changing city
         * instead adopts its local schedule without replaying earlier hours. */
        int target = (int)a.value;
        if (minute == target
            || (!zone_changed && s->day && minute > target && (day > s->day || (day == s->day && s->minute < target))))
        {
            s->last_day[i] = day;
            ring(user, 1, a);
        }
    }
    if (day)
    {
        s->day = day;
        s->minute = minute;
    }
}
#endif
