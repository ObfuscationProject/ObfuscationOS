/*
 * seatctl: seatd control client (docs/SEAT_SESSION.md).
 *
 *   seatctl status        clients, the active one and counters
 *   seatctl switch ID     give seat0 to client ID (root)
 *   seatctl revoke        take seat0 from the active client (root)
 *
 * Prints seatd's reply. Exit status 0 on OK or a complete STATUS, 1 on an
 * ERROR reply, 2 on usage, 3 on a transport failure.
 */
#include "../seat/seat_transport.h"

#include <errno.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

enum
{
    DEADLINE_MS = 2000
};

static int usage(void)
{
    fputs("usage: seatctl status | switch ID | revoke\n", stderr);
    return 2;
}

int main(int argc, char** argv)
{
    struct sp_message request = {0};
    if (argc == 2 && !strcmp(argv[1], "status"))
    {
        request.kind = SP_STATUS;
    }
    else if (argc == 2 && !strcmp(argv[1], "revoke"))
    {
        request.kind = SP_REVOKE;
    }
    else if (argc == 3 && !strcmp(argv[1], "switch"))
    {
        request.kind = SP_SWITCH;
        if (sp_unsigned(argv[2], strlen(argv[2]), UINT32_MAX, &request.id) < 0 || !request.id)
        {
            return usage();
        }
    }
    else
    {
        return usage();
    }
    uint64_t now;
    if (st_clock(&now) < 0)
    {
        perror("seatctl");
        return 3;
    }
    const uint64_t deadline = now + (request.kind == SP_SWITCH ? 7000 : DEADLINE_MS);
    int fd = st_connect();
    if (fd < 0 || st_send_message(fd, &request, deadline) < 0)
    {
        perror("seatctl");
        return 3;
    }
    char buffer[2 * SP_LINE], line[SP_LINE + 1];
    size_t used = 0;
    int result = 3, status_open = 0;
    for (;;)
    {
        int length = st_read_line(fd, buffer, &used, line, deadline);
        if (length <= 0)
        {
            break;
        }
        if (write(STDOUT_FILENO, line, (size_t)length) != length)
        {
            break;
        }
        struct sp_message reply;
        if (status_open)
        {
            if (length == 4 && !memcmp(line, "END\n", 4))
            {
                result = 0;
                break;
            }
            continue;
        }
        if (request.kind == SP_STATUS && length > 15 && !memcmp(line, "OKSEAT1 STATUS ", 15))
        {
            status_open = 1;
            continue;
        }
        if (sp_parse(line, (size_t)length, &reply) < 0)
        {
            break;
        }
        result = reply.kind == SP_OK ? 0 : reply.kind == SP_ERROR ? 1 : 3;
        break;
    }
    if (result == 3)
    {
        perror("seatctl");
    }
    close(fd);
    return result;
}
