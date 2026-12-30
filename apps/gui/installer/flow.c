#include "../../time/zone.h"
#include "setup.h"

#include <stdio.h>
#include <string.h>

void setup_init(struct setup* a, int first, const char* checkpoint)
{
    *a = (struct setup){.first = first, .fd = -1, .focus = NEXT, .prefs = {.magic = "OKS1", .kind = SETUP_PREFS}};
    int city = first && checkpoint ? ts_checkpoint_zone(checkpoint, strlen(checkpoint)) : -1;
    if (city >= 0)
    {
        a->page = a->prefs.step = checkpoint[8] - '0';
        if (a->page == KEYBOARD)
        {
            a->focus = FIELD;
        }
        a->prefs.language = checkpoint[9] - '0';
        a->prefs.keyboard = checkpoint[10] - '0';
        a->prefs.zone = city;
        a->prefs.look = checkpoint[12] - '0';
        a->prefs.large = checkpoint[13] - '0';
    }
}

int setup_choices(const struct setup* a)
{
    switch (a->page)
    {
        case LANGUAGE:
        case KEYBOARD:
            return 2;
        case ZONE:
            return TS_CITY_COUNT;
        case LOOK:
            return 3;
        case DISKS:
            return (int)a->count;
        default:
            return 0;
    }
}

unsigned setup_selection(const struct setup* a)
{
    switch (a->page)
    {
        case LANGUAGE:
            return a->prefs.language;
        case KEYBOARD:
            return a->prefs.keyboard;
        case ZONE:
            return a->prefs.zone;
        case LOOK:
            return a->prefs.look;
        default:
            return a->selected;
    }
}

static void select_row(struct setup* a, unsigned n)
{
    if (n >= (unsigned)setup_choices(a))
    {
        return;
    }
    switch (a->page)
    {
        case LANGUAGE:
            a->prefs.language = n;
            break;
        case KEYBOARD:
            a->prefs.keyboard = n;
            a->typed[0] = 0;
            break;
        case ZONE:
            a->prefs.zone = n;
            break;
        case LOOK:
            a->prefs.look = n;
            break;
        case DISKS:
            a->selected = n;
            if (n < a->top)
            {
                a->top = n;
            }
            if (n >= a->top + VISIBLE)
            {
                a->top = n + 1 - VISIBLE;
            }
            break;
        default:
            break;
    }
    a->focus = a->page == KEYBOARD ? FIELD : a->page == DISKS && a->rows[n].state != AVAILABLE ? CHOICE + (int)n : NEXT;
}

static void go(struct setup* a, enum page page)
{
    a->prefix.text[0] = 0;
    a->page = page;
    a->focus = page == REVIEW || page == KEYBOARD ? FIELD : NEXT;
    a->typed[0] = 0;
    a->error = 0;
    a->show_log = 0;
    a->total = 0;
}

static void ask(struct setup* a, int operation)
{
    a->request = (struct setup_request){.magic = "OKS1", .kind = operation};
    if (operation == SETUP_LIST)
    {
        a->selected = a->count = a->top = a->lines = 0;
        a->stage = a->percent = 0;
        a->saved = 0;
        go(a, SCAN);
    }
}

static void log_event(struct setup* a, int event)
{
    if (a->lines < 8)
    {
        snprintf(a->log[a->lines++], sizeof(a->log[0]), "%s", setup_event_text(a, event));
    }
}

int setup_matches(const struct setup* a)
{
    return a->page == REVIEW && a->selected < a->count && a->typed[0] && !strcmp(a->typed, a->rows[a->selected].target);
}

void setup_action(struct setup* a, int action)
{
    if (action == SIZE)
    {
        a->prefs.large ^= 1;
        return;
    }
    if ((a->page == PROGRESS || a->page == DONE || a->page == FAILED) && action == LOG)
    {
        a->show_log ^= 1;
        a->focus = LOG;
        return;
    }
    if (action == SAVE && a->lines)
    {
        a->saved = 1;
        return;
    }
    if (a->request.kind || a->fd >= 0 || a->page == PROGRESS || a->page == SCAN)
    {
        return;
    }
    if (action == FIELD)
    {
        a->focus = FIELD;
        return;
    }
    if (action >= CHOICE)
    {
        select_row(a, (unsigned)(action - CHOICE));
        return;
    }
    if (action == PREVIOUS || action == FOLLOWING)
    {
        unsigned current = a->focus >= CHOICE ? (unsigned)(a->focus - CHOICE) : setup_selection(a);
        select_row(a, current + (action == PREVIOUS ? -1 : 1));
        return;
    }
    if (action == RESCAN && a->page == DISKS)
    {
        ask(a, SETUP_LIST);
    }
    if (action == BACK)
    {
        if (a->page == DISKS)
        {
            go(a, ZONE);
        }
        else if (a->page == REVIEW)
        {
            go(a, DISKS);
        }
        else if (a->page > LANGUAGE && a->page <= LOOK)
        {
            go(a, a->page - 1);
        }
        return;
    }
    if (action != NEXT && !(a->page == NETWORK && action == SKIP))
    {
        return;
    }
    if (a->first)
    {
        if (a->page == NETWORK || a->page <= LOOK)
        {
            a->prefs.step = a->page == NETWORK ? ACCOUNT : a->page + 1;
            a->prefs.network = a->page == NETWORK && a->network && action == NEXT;
            a->request = a->prefs;
        }
        return;
    }
    switch (a->page)
    {
        case LANGUAGE:
            go(a, KEYBOARD);
            break;
        case KEYBOARD:
            go(a, ZONE);
            break;
        case ZONE:
            ask(a, SETUP_LIVE_ZONE);
            a->request.zone = a->prefs.zone;
            break;
        case FAILED:
            ask(a, SETUP_LIST);
            break;
        case DISKS:
            if (a->selected < a->count && a->rows[a->selected].state == AVAILABLE)
            {
                go(a, REVIEW);
            }
            break;
        case REVIEW:
        {
            const struct setup_reply* row = &a->rows[a->selected];
            if (!setup_matches(a))
            {
                a->focus = FIELD;
                break;
            }
            ask(a, SETUP_INSTALL);
            a->request.row = a->selected;
            memcpy(a->request.ticket, row->ticket, sizeof(row->ticket));
            strcpy(a->request.confirmation, a->typed);
            a->lines = 2;
            snprintf(a->log[1], sizeof(a->log[1]), "%s", row->model);
            snprintf(
                a->log[0],
                sizeof(a->log[0]),
                "%s   %llu MiB",
                row->target,
                (unsigned long long)(row->sectors / 2048)
            );
            a->stage = 0;
            a->saved = 0;
            go(a, PROGRESS);
            a->focus = LOG;
            break;
        }
        case DONE:
            ask(a, SETUP_REBOOT);
            break;
        default:
            break;
    }
}

static const char* city_name(void* context, int row)
{
    const gui_key* key = context;
    return (unsigned char)key->utf8[0] < 128 ? ts_cities[row].en : ts_cities[row].zh;
}

static const char* target_name(void* context, int row)
{
    struct setup* a = context;
    return a->rows[row].target;
}

void setup_key(struct setup* a, const gui_key* key)
{
    if (!key->pressed || key->sym == GUI_KEY_MODIFIER || key->sym == GUI_KEY_NONE)
    {
        return;
    }
    if (a->page == ZONE || (a->page == DISKS && a->count))
    {
        int city = a->page == ZONE;
        unsigned current = setup_selection(a);
        int last = setup_choices(a) - 1;
        int index = gui_prefix_key(
            &a->prefix,
            key,
            current,
            last + 1,
            city ? city_name : target_name,
            city ? (void*)key : (void*)a
        );
        if (key->sym == GUI_KEY_HOME)
        {
            index = 0;
        }
        else if (key->sym == GUI_KEY_END)
        {
            index = last;
        }
        else if (key->sym == GUI_KEY_PAGE_UP)
        {
            index = current > VISIBLE ? (int)current - VISIBLE : 0;
        }
        else if (key->sym == GUI_KEY_PAGE_DOWN)
        {
            index = (int)current + VISIBLE < last ? (int)current + VISIBLE : last;
        }
        if (index >= 0)
        {
            setup_action(a, CHOICE + index);
            return;
        }
    }
    if (key->sym == GUI_KEY_TAB && a->total)
    {
        int i = 0;
        while (i < a->total && a->controls[i].action != a->focus)
        {
            ++i;
        }
        do
        {
            i = (i + ((key->mods & GUI_MOD_SHIFT) ? a->total - 1 : 1)) % a->total;
            a->focus = a->controls[i].action;
        } while (a->page == REVIEW && a->focus == NEXT && !setup_matches(a));
    }
    else if (key->sym == GUI_KEY_ENTER && key->pressed == 1)
    {
        setup_action(a, a->focus == FIELD ? NEXT : a->focus);
    }
    else if (key->sym == GUI_KEY_ESCAPE && key->pressed == 1)
    {
        setup_action(a, a->show_log ? LOG : BACK);
        if (!a->show_log && (a->page == DONE || a->page == FAILED))
        {
            a->focus = NEXT;
        }
    }
    else if (key->sym == GUI_KEY_UP || key->sym == GUI_KEY_LEFT)
    {
        setup_action(a, PREVIOUS);
    }
    else if (key->sym == GUI_KEY_DOWN || key->sym == GUI_KEY_RIGHT)
    {
        setup_action(a, FOLLOWING);
    }
    else if (key->sym == GUI_KEY_F2 && key->pressed == 1)
    {
        setup_action(a, SIZE);
    }
    else if (key->sym == GUI_KEY_F3 && key->pressed == 1)
    {
        setup_action(a, LOG);
    }
    else if (
        (a->page == REVIEW || a->page == KEYBOARD)
        && (key->sym == GUI_KEY_BACKSPACE
            || (key->sym == GUI_KEY_CHAR && !(key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT | GUI_MOD_SUPER))))
    )
    {
        size_t n = strlen(a->typed);
        if (key->sym == GUI_KEY_BACKSPACE && n)
        {
            a->typed[n - 1] = 0;
        }
        if (key->sym == GUI_KEY_CHAR && !(key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT)) && n + 1 < sizeof(a->typed)
            && key->utf8[0] >= 32 && key->utf8[0] <= 126 && !key->utf8[1])
        {
            a->typed[n] = key->utf8[0];
            a->typed[n + 1] = 0;
        }
        a->focus = FIELD;
        a->error = 0;
    }
}

void setup_click(struct setup* a, int x, int y)
{
    for (int i = 0; i < a->total; ++i)
    {
        gui_rect r = a->controls[i].area;
        if (x >= r.x && y >= r.y && x < r.x + r.width && y < r.y + r.height)
        {
            setup_action(a, a->controls[i].action);
            break;
        }
    }
}

void setup_reply(struct setup* a, const struct setup_reply* r)
{
    if (a->first)
    {
        if (r->event != SAVED)
        {
            a->error = SAVE_FAILED;
        }
        else
        {
            a->submitted = a->page == NETWORK;
            go(a, a->prefs.step);
        }
        return;
    }
    if (a->page == ZONE)
    {
        if (r->event == SAVED)
        {
            ask(a, SETUP_LIST);
        }
        else
        {
            a->error = SAVE_FAILED;
        }
        return;
    }
    if (a->page == SCAN && r->event == TARGET && r->value == a->count && a->count < SETUP_MAX_ROWS
        && r->state < STATE_COUNT && r->content < CONTENT_COUNT && !r->target[31] && !r->model[sizeof(r->model) - 1])
    {
        a->rows[a->count++] = *r;
        return;
    }
    if (a->page == SCAN && r->event == LISTED && !a->count)
    {
        go(a, FAILED);
        a->error = LISTED;
        log_event(a, LISTED);
        return;
    }
    if (a->page == SCAN && r->event == LISTED && a->count)
    {
        for (unsigned i = 0; i < a->count; ++i)
        {
            if (a->rows[i].state == AVAILABLE)
            {
                a->selected = i;
                break;
            }
        }
        go(a, DISKS);
        select_row(a, a->selected);
        return;
    }
    if (a->page == PROGRESS && r->event >= CHECKING && r->event <= VERIFYING && r->value <= 100)
    {
        if (a->stage != r->event)
        {
            log_event(a, r->event);
        }
        a->stage = r->event;
        a->percent = r->value;
        return;
    }
    if (a->page == PROGRESS && r->event == COMPLETE)
    {
        log_event(a, COMPLETE);
        go(a, DONE);
        return;
    }
    if (a->page == DONE)
    {
        a->error = r->event == RESTARTING ? RESTARTING : REBOOT_FAILED;
        return;
    }
    go(a, FAILED);
    a->error = r->event >= DENIED && r->event <= REBOOT_FAILED ? (int)r->event : READ_FAILED;
    log_event(a, a->error);
}
