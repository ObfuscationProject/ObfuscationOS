#ifndef OK_SESSIOND_FAULT_H
#define OK_SESSIOND_FAULT_H

#include "../gui/session/fault.h"
#include "../logging/logging.h"
#include "../seat/seat_text.h"
#include "../seat/seat_transport.h"

/* Only launcher IDs cross into the root log. Never wait for disk in the seat loop. */
static inline int log_fault(const char* id, unsigned number)
{
    struct text_line t;
    unsigned char frame[LG_FRAME];
    text_reset(&t);
    text_add(&t, "desktop fault");
    text_ks(&t, "app", id);
    text_kv(&t, "signal", number);
    int size = lg_frame((const unsigned char*)t.bytes, t.size, frame);
    int fd = st_connect_to(LG_PATH);
    if (fd < 0)
    {
        return -1;
    }
    int sent = size > 0 && st_send(fd, frame, (size_t)size) == size;
    close(fd);
    return sent ? 0 : -1;
}
#endif
