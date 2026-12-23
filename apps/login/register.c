#include "register.h"

#include "../seat/seat_transport.h"
#include "../session/session.h"

#include <unistd.h>

#include <string.h>

enum
{
    REGISTER_MS = 2000
};

int ok_login_register_session(void)
{
    static const char request[] = "OKSESS1 CREATE tty=console\n";
    char buffer[2 * SP_LINE], line[SP_LINE + 1];
    size_t used = 0;
    uint64_t now;
    struct ss_message reply;
    int fd = st_connect_to(SS_PATH), result = 0;
    if (fd < 0)
    {
        return 0;
    }
    if (st_clock(&now) == 0 && st_send_all(fd, request, sizeof(request) - 1, now + REGISTER_MS) == 0)
    {
        int length = st_read_line(fd, buffer, &used, line, now + REGISTER_MS);
        result = length > 0 && ss_parse(line, (size_t)length, &reply) == 0 && reply.kind == SS_CREATED;
    }
    close(fd);
    return result;
}
