#ifndef OK_SEAT_SESSION_MODEL_H
#define OK_SEAT_SESSION_MODEL_H

#include <stdint.h>

enum model_event
{
    GRANT,
    DENY,
    DISABLE,
    REVOKE,
    TIMEOUT,
    FRAME,
    SEAT_LOST,
    SEAT_BACK,
    SWITCH,
    HOLD,
    CHORD,
    CONTROL_LOST,
    CONTROL_BACK,
    LOGIN,
    SEND_FAILURE,
    REPLY,
    ACK,
    CHILD_EXIT,
    LOCK,
    LOGOUT,
    MODEL_EVENTS
};

void model_seat_start(void);
int model_seat_step(enum model_event event, uint64_t now);
void model_seat_finish(uint64_t now);

#endif
