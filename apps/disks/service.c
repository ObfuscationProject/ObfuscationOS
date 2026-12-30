#include "service.h"

#include "../../modules/boot/partition_table.h"
#include "../login/users.h"

#include <errno.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

int disk_error(int e)
{
    switch (e)
    {
        case EBUSY:
        case EAGAIN:
            return DISK_BUSY;
        case ENOSPC:
            return DISK_FULL;
        case EROFS:
            return DISK_RO;
        case EACCES:
        case EPERM:
            return DISK_DENIED;
        case ENODEV:
        case ENXIO:
        case ENOENT:
        case ESTALE:
            return DISK_CHANGED;
        case ENOTTY:
        case ENOSYS:
        case EOPNOTSUPP:
            return DISK_UNSUPPORTED;
        default:
            return DISK_IO;
    }
}

int disk_session(const char* text, unsigned uid)
{
    unsigned count, active;
    int n;
    if (uid < OK_USER_FIRST_UID || sscanf(text, "OKSESS1 LIST sessions=%u active=%u%n", &count, &active, &n) != 2
        || text[n] != '\n' || !active || count > 8)
    {
        return 0;
    }
    text += n + 1;
    unsigned matches = 0;
    while (count--)
    {
        unsigned id, user, leader, sid, seat;
        char tty[16];
        if (sscanf(
                text,
                "SESSION id=%u uid=%u leader=%u sid=%u tty=%15s seat=%u%n",
                &id,
                &user,
                &leader,
                &sid,
                tty,
                &seat,
                &n
            ) != 6
            || text[n] != '\n' || !id || !leader || !sid || seat != (id == active))
        {
            return 0;
        }
        if (seat && user != uid)
        {
            return 0;
        }
        matches += seat;
        text += n + 1;
    }
    return matches == 1 && !strcmp(text, "END\n");
}

static struct disk_row* target(struct disk* d, unsigned part)
{
    struct disk_row* row = NULL;
    unsigned flags = d->rows[0].flags;
    for (unsigned i = 0; i < d->count; ++i)
    {
        if (d->rows[i].mount[0] || d->rows[i].flags & DISK_IN_USE)
        {
            flags |= DISK_IN_USE;
        }
        if (d->rows[i].part == part)
        {
            row = &d->rows[i];
        }
    }
    if (row)
    {
        row->flags |= flags & (DISK_SYSTEM | DISK_SNAPSHOT | DISK_IN_USE | DISK_READONLY);
        if (!(flags & DISK_REMOVABLE))
        {
            row->flags &= ~DISK_REMOVABLE;
        }
    }
    return row;
}

static int change(
    struct disk_service* s,
    unsigned uid,
    const struct disk_request* request,
    struct disk* d,
    unsigned slot
)
{
    void* c = s->context;
    unsigned action = request->action;
    struct disk_row* row = target(d, request->part);
    if (!row)
    {
        return DISK_CHANGED;
    }
    int error = disk_allowed(row, action);
    if (error)
    {
        return error;
    }
    if (row->review != request->review)
    {
        return DISK_CHANGED;
    }
    if (action >= DISK_TABLE)
    {
        error = disk_format(-1, row, action, uid, 1);
        if (error)
        {
            return error;
        }
        if (!s->send(c, DISK_CONFIRM, NULL))
        {
            return DISK_CANCELLED;
        }
    }
    /* Confirmation can take arbitrarily long in the UI. Reacquire all authority. */
    if (!s->active(c, uid))
    {
        return DISK_DENIED;
    }
    error = s->scan(c, slot, d);
    if (error || !(row = target(d, request->part)) || strcmp(row->name, request->name)
        || row->review != request->review)
    {
        return error ? error : DISK_CHANGED;
    }
    if ((error = disk_allowed(row, action)))
    {
        return error;
    }
    if (action < DISK_TABLE)
    {
        return s->control(c, row, action, uid);
    }
    int fd = -1;
    if ((error = s->claim(c, row, &fd)))
    {
        return error;
    }
    struct disk_row expected = *row;
    /* Partition locations are read again through the exclusively held descriptor. */
    if (!(error = disk_probe(fd, d)))
    {
        row = target(d, request->part);
        if (!row || expected.start != row->start || expected.length != row->length || expected.fs != row->fs
            || (expected.flags & DISK_BAD_TABLE) != (row->flags & DISK_BAD_TABLE))
        {
            error = DISK_CHANGED;
        }
        else if (!(error = disk_allowed(row, action)))
        {
            if (!s->active(c, uid))
            {
                error = DISK_DENIED;
            }
            else if (!s->send(c, DISK_WRITING, NULL))
            {
                error = DISK_CANCELLED;
            }
            else
            {
                error = disk_format(fd, row, action, uid, 0);
                s->send(c, DISK_SYNCING, NULL);
                if (fsync(fd) && !error)
                {
                    error = disk_error(errno);
                }
            }
        }
    }
    if (close(fd) && !error)
    {
        error = DISK_IO;
    }
    return error;
}

int disk_serve(struct disk_service* s, unsigned uid, const struct disk_request* request)
{
    static struct disk d;
    if (!disk_valid(request))
    {
        return DISK_INVALID;
    }
    if (uid < OK_USER_FIRST_UID)
    {
        return DISK_DENIED;
    }
    if (request->action)
    {
        if (!s->active(s->context, uid))
        {
            return DISK_DENIED;
        }
        if (!s->send(s->context, DISK_CHECKING, NULL))
        {
            return DISK_CANCELLED;
        }
    }
    for (unsigned slot = 0; slot < DISK_MAX; slot++)
    {
        d.count = 0;
        int error = s->scan(s->context, slot, &d);
        if (error)
        {
            return error;
        }
        if (!d.count)
        {
            continue;
        }
        if (d.count > PART_MAX + 1 || d.rows[0].part)
        {
            return DISK_INVALID;
        }
        if (request->action)
        {
            if (!strcmp(d.rows[0].name, request->name))
            {
                return change(s, uid, request, &d, slot);
            }
        }
        else
        {
            for (unsigned i = 0; i < d.count; i++)
            {
                if (!s->send(s->context, DISK_ROW, &d.rows[i]))
                {
                    return DISK_CANCELLED;
                }
            }
        }
    }
    return request->action ? DISK_CHANGED : DISK_OK;
}
