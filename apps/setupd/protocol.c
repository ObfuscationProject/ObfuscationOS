#include "protocol.h"

#include "../time/zone.h"

#include <string.h>

_Static_assert(sizeof(struct setup_request) == 64 && sizeof(struct setup_reply) == 120, "local setup frames");

int setup_parse(const void* bytes, size_t length, struct setup_request* out)
{
    if (length != sizeof(*out))
    {
        return 0;
    }
    struct setup_request r, expected = {.magic = "OKS1"};
    memcpy(&r, bytes, length);
    expected.kind = r.kind;
    switch (r.kind)
    {
        case SETUP_INSTALL:
        {
            size_t n = 0;
            while (n < sizeof(r.confirmation) && r.confirmation[n])
            {
                char c = r.confirmation[n++];
                if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '-')
                {
                    return 0;
                }
            }
            if (!n || n == sizeof(r.confirmation) || r.row >= SETUP_MAX_ROWS
                || !memcmp(r.ticket, expected.ticket, sizeof(r.ticket)))
            {
                return 0;
            }
            expected.row = r.row;
            memcpy(expected.ticket, r.ticket, sizeof(r.ticket));
            memcpy(expected.confirmation, r.confirmation, n);
            break;
        }
        case SETUP_PREFS:
            if (r.step > 4 || r.language > 1 || r.keyboard > 1 || r.zone >= TS_CITY_COUNT || r.look > 2 || r.large > 1
                || r.network > 1 || (r.network && r.step != 4))
            {
                return 0;
            }
            expected.step = r.step;
            expected.language = r.language;
            expected.keyboard = r.keyboard;
            expected.zone = r.zone;
            expected.look = r.look;
            expected.large = r.large;
            expected.network = r.network;
            break;
        case SETUP_LIVE_ZONE:
            if (r.zone >= TS_CITY_COUNT)
            {
                return 0;
            }
            expected.zone = r.zone;
            break;
        case SETUP_LIST:
        case SETUP_REBOOT:
            break;
        default:
            return 0;
    }
    if (memcmp(&r, &expected, length))
    {
        return 0;
    }
    *out = r;
    return 1;
}

int setup_allowed(unsigned uid, int live, unsigned kind)
{
    return live
               ? uid == 1000
                     && (kind == SETUP_LIST || kind == SETUP_INSTALL || kind == SETUP_REBOOT || kind == SETUP_LIVE_ZONE)
               : uid == 72 && kind == SETUP_PREFS;
}

int setup_confirm(const struct setup_request* request, const struct setup_reply* rows, unsigned count)
{
    if (request->kind != SETUP_INSTALL || request->row >= count)
    {
        return 0;
    }
    const struct setup_reply* row = &rows[request->row];
    return row->state == AVAILABLE && !memcmp(row->ticket, request->ticket, sizeof(row->ticket))
           && !memcmp(row->target, request->confirmation, sizeof(row->target));
}
