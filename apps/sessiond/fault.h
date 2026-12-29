#ifndef OK_SESSIOND_FAULT_H
#define OK_SESSIOND_FAULT_H

#include "../gui/session/fault.h"
#include "../logging/logging.h"
#include "../seat/seat_text.h"
#include "../seat/seat_transport.h"
#include "../session/session.h"

#include <errno.h>
#include <poll.h>

enum
{
    FAULT_RECORDS = 16,
    FAULT_RETRY_MS = 100,
    FAULT_DRAIN_MS = 1500
};

struct fault_record
{
    char id[SS_NAME];
    unsigned signal;
};

/* Outlive a session, including replacement of its shell. */
struct fault_queue
{
    struct fault_record records[FAULT_RECORDS];
    unsigned head, count, submissions;
    uint64_t dropped, reported, due, resume;
    int fd;
    size_t length, sent, used;
    unsigned char frame[LG_FRAME], ack[26];
};

extern struct fault_queue fault_log;

/* Only launcher IDs cross into the root log. */
static inline int log_fault(const char* id, unsigned number)
{
    struct fault_queue* q = &fault_log;
    if (q->count == FAULT_RECORDS || strlen(id) >= SS_NAME)
    {
        ++q->dropped;
        return -1;
    }
    struct fault_record* r = &q->records[(q->head + q->count++) % FAULT_RECORDS];
    strcpy(r->id, id);
    r->signal = number;
    return 0;
}

static inline unsigned fault_poll(struct pollfd* out)
{
    struct fault_queue* q = &fault_log;
    if (q->fd < 0 || q->resume)
    {
        return 0;
    }
    *out = (struct pollfd){.fd = q->fd, .events = q->sent < q->length ? POLLOUT : POLLIN};
    return 1;
}

static inline void fault_finish(uint64_t now, int stored)
{
    struct fault_queue* q = &fault_log;
    if (q->fd >= 0)
    {
        close(q->fd);
        q->fd = -1;
    }
    q->sent = q->used = 0;
    q->resume = 0;
    q->due = stored ? 0 : now + FAULT_RETRY_MS;
    /* A complete write may be durable even when its reply is lost. */
    if (stored || q->submissions == 2)
    {
        if (stored)
        {
            q->dropped -= q->reported;
        }
        else
        {
            ++q->dropped;
        }
        q->submissions = 0;
        q->head = (q->head + 1) % FAULT_RECORDS;
        --q->count;
    }
}

static inline void fault_step(uint64_t now, short events)
{
    struct fault_queue* q = &fault_log;
    if (!q->count || (!events && now < (q->resume ? q->resume : q->due)))
    {
        return;
    }
    q->resume = 0;
    if (q->fd < 0)
    {
        q->fd = st_connect_to(LG_PATH);
        if (q->fd < 0)
        {
            q->due = now + FAULT_RETRY_MS;
            return;
        }
        if (!q->submissions)
        {
            const struct fault_record* r = &q->records[q->head];
            struct text_line t;
            text_reset(&t);
            text_add(&t, "desktop fault");
            text_ks(&t, "app", r->id);
            text_kv(&t, "signal", r->signal);
            q->reported = q->dropped;
            if (q->reported)
            {
                text_kv(&t, "dropped", q->reported);
            }
            q->length = (size_t)lg_frame((const unsigned char*)t.bytes, t.size, q->frame);
        }
        q->due = now + LG_DEADLINE;
    }
    ssize_t n;
    if (q->sent < q->length)
    {
        if (now >= q->due)
        {
            fault_finish(now, 0);
            return;
        }
        n = st_send(q->fd, q->frame + q->sent, q->length - q->sent);
        if (n > 0)
        {
            q->sent += (size_t)n;
            if (q->sent == q->length)
            {
                ++q->submissions;
                q->due = now + LG_PERSISTENCE_DEADLINE;
            }
            return;
        }
    }
    else
    {
        n = st_receive(q->fd, q->ack + q->used, sizeof(q->ack) - q->used);
        if (n > 0)
        {
            q->used += (size_t)n;
            if (q->used >= 25)
            {
                fault_finish(now, lg_ack(q->ack, q->used) != 0);
                return;
            }
            if (now < q->due)
            {
                return;
            }
        }
    }
    if (n < 0 && (errno == EINTR || errno == EAGAIN) && now < q->due && !(events & (POLLERR | POLLHUP | POLLNVAL)))
    {
        /* A readiness race must not spin on a permanently writable stream. */
        q->resume = q->due - now < FAULT_RETRY_MS ? q->due : now + FAULT_RETRY_MS;
        return;
    }
    fault_finish(now, 0);
}
#endif
