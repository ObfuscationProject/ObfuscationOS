/* sntp: set the system clock from an NTP server (SNTPv4, RFC 4330).
 *
 *   sntp [-n] [-t TIMEOUT_MS] [-a ATTEMPTS] [SERVER]
 *
 * SERVER is an address or a name (resolved like resolve(1)); without it the
 * first `ntp` server of netd's state, then of /etc/netd.conf, is used. The
 * clock is stepped with clock_settime(CLOCK_REALTIME) by the measured offset
 * unless -n (query only) is given. */
#include "net.h"

#include <errno.h>
#include <time.h>

#include <stdlib.h>
#include <string.h>

static const char program[] = "sntp";

struct exchange
{
    uint64_t sent;
    struct np_ntp_reply reply;
    struct timespec received;
};

static uint64_t realtime_ntp(struct timespec* now)
{
    clock_gettime(CLOCK_REALTIME, now);
    return np_ntp_from_unix((int64_t)now->tv_sec, (uint32_t)now->tv_nsec);
}

static int accept_reply(void* context, const uint8_t* bytes, size_t size)
{
    struct exchange* e = context;
    clock_gettime(CLOCK_REALTIME, &e->received);
    np_ntp_response_parse(bytes, size, e->sent, &e->reply);
    if (e->reply.status == NP_NTP_MISMATCH)
    {
        return 0;
    }
    return e->reply.status == NP_NTP_OK ? 1 : -1;
}

/* UTC calendar date of a Unix day count (H. Hinnant's civil_from_days). */
static void utc_text(struct np_text* text, int64_t seconds)
{
    int64_t days = seconds >= 0 ? seconds / 86400 : (seconds - 86399) / 86400;
    int64_t rest = seconds - days * 86400;
    int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int64_t day = doy - (153 * mp + 2) / 5 + 1, month = mp < 10 ? mp + 3 : mp - 9;
    int64_t year = yoe + era * 400 + (month <= 2);
    int64_t fields[5] = {month, day, rest / 3600, rest / 60 % 60, rest % 60};
    static const char separators[] = "--T::";
    np_text_i64(text, year);
    for (unsigned i = 0; i < 5; ++i)
    {
        np_text_char(text, separators[i]);
        if (fields[i] < 10)
        {
            np_text_char(text, '0');
        }
        np_text_i64(text, fields[i]);
    }
    np_text_char(text, 'Z');
}

static int default_server(struct np_address* server)
{
    static char text[NET_FILE_MAX];
    char value[64];
    size_t size;
    if (net_read_file(NET_STATE_PATH, text, sizeof(text), &size) == 0
        && net_config_value(text, size, "ntp", 0, value, sizeof(value)) && net_address_parse(value, server) == 0)
    {
        return 0;
    }
    if (net_read_file(NET_CONFIG_PATH, text, sizeof(text), &size) == 0
        && net_config_value(text, size, "ntp", 0, value, sizeof(value)) && net_address_parse(value, server) == 0)
    {
        return 0;
    }
    return -1;
}

int main(int argc, char** argv)
{
    int query_only = 0;
    uint64_t timeout_ms = 2000, attempts = 4;
    const char* name = NULL;
    for (int i = 1; i < argc; ++i)
    {
        if (!strcmp(argv[i], "-n"))
        {
            query_only = 1;
        }
        else if (
            !strcmp(argv[i], "-t") && i + 1 < argc
            && np_u64_parse(argv[i + 1], strlen(argv[i + 1]), 60000, &timeout_ms) == 0 && timeout_ms >= 10
        )
        {
            ++i;
        }
        else if (
            !strcmp(argv[i], "-a") && i + 1 < argc && np_u64_parse(argv[i + 1], strlen(argv[i + 1]), 16, &attempts) == 0
            && attempts
        )
        {
            ++i;
        }
        else if (argv[i][0] != '-' && !name)
        {
            name = argv[i];
        }
        else
        {
            net_print(2, NULL, "usage: sntp [-n] [-t TIMEOUT_MS] [-a ATTEMPTS] [SERVER]");
            return 2;
        }
    }
    struct net_resolution r = {.count = 1};
    struct net_line line;
    if (name)
    {
        if (net_resolve(name, 0, NULL, &r) < 0 || !r.count)
        {
            net_line_begin(&line, program);
            np_text_str(&line.text, name);
            np_text_str(&line.text, ": cannot resolve");
            net_line_end(&line, 2);
            return 1;
        }
    }
    else if (default_server(r.addresses) < 0)
    {
        net_print(2, program, "no server given and none configured (netd state or " NET_CONFIG_PATH ")");
        return 2;
    }
    struct np_address server = r.addresses[0];
    size_t alternate = 1;
    while (alternate < r.count && r.addresses[alternate].family == server.family)
    {
        alternate++;
    }
    /* Each attempt gets a fresh transmit timestamp, so a late reply to an
     * earlier attempt can never match a later one. */
    struct exchange e;
    long got = -1;
    int error = ETIMEDOUT;
    struct timespec sent_at;
    uint8_t request[NP_NTP_PACKET], reply[128];
    for (uint64_t attempt = 0; attempt < attempts && got < 0; ++attempt)
    {
        /* Try the other family promptly if the preferred path is silent. */
        size_t index = (size_t)(attempt % r.count);
        if (alternate < r.count && index && index <= alternate)
        {
            index = index == 1 ? alternate : index - 1;
        }
        server = r.addresses[index];
        unsigned wait = (unsigned)timeout_ms;
        if (!attempt && attempts > 1 && alternate < r.count && wait > 250)
        {
            wait = 250;
        }
        memset(&e, 0, sizeof(e));
        e.sent = realtime_ntp(&sent_at);
        np_ntp_request_build(request, e.sent);
        got = net_udp_exchange(
            &server,
            NP_NTP_PORT,
            request,
            sizeof(request),
            reply,
            sizeof(reply),
            wait,
            1,
            accept_reply,
            &e
        );
        if (got < 0)
        {
            error = errno;
        }
        if (got < 0 && error == EPROTO)
        {
            break;
        }
    }
    if (got < 0)
    {
        net_line_begin(&line, program);
        net_address_text(&line.text, &server);
        np_text_str(&line.text, ": ");
        if (error == EPROTO && e.reply.status == NP_NTP_KISS)
        {
            np_text_str(&line.text, "kiss-o'-death ");
            np_text_str(&line.text, e.reply.kiss);
        }
        else if (error == EPROTO)
        {
            np_text_str(&line.text, "unsynchronized server");
        }
        else
        {
            np_text_str(&line.text, "no reply (");
            np_text_str(&line.text, net_errno_name(error));
            np_text_char(&line.text, ')');
        }
        net_line_end(&line, 2);
        return 1;
    }
    uint64_t t4 = np_ntp_from_unix((int64_t)e.received.tv_sec, (uint32_t)e.received.tv_nsec);
    int64_t offset_ns, delay_ns;
    np_ntp_offset(e.sent, e.reply.receive, e.reply.transmit, t4, &offset_ns, &delay_ns);
    net_line_begin(&line, program);
    net_address_text(&line.text, &server);
    np_text_str(&line.text, " stratum ");
    np_text_u64(&line.text, e.reply.stratum);
    np_text_str(&line.text, " offset ");
    np_text_fixed(&line.text, offset_ns / 1000, 3);
    np_text_str(&line.text, " ms delay ");
    np_text_fixed(&line.text, delay_ns / 1000, 3);
    np_text_str(&line.text, " ms");
    net_line_end(&line, 1);
    if (query_only)
    {
        return 0;
    }
    struct timespec now, target;
    clock_gettime(CLOCK_REALTIME, &now);
    int64_t nanoseconds = (int64_t)now.tv_sec * 1000000000 + now.tv_nsec + offset_ns;
    target.tv_sec = (time_t)(nanoseconds / 1000000000);
    target.tv_nsec = (long)(nanoseconds % 1000000000);
    if (target.tv_nsec < 0)
    {
        target.tv_nsec += 1000000000;
        --target.tv_sec;
    }
    if (clock_settime(CLOCK_REALTIME, &target) < 0)
    {
        net_line_begin(&line, program);
        np_text_str(&line.text, "clock_settime: ");
        np_text_str(&line.text, net_errno_name(errno));
        net_line_end(&line, 2);
        return 1;
    }
    clock_gettime(CLOCK_REALTIME, &now);
    net_line_begin(&line, program);
    np_text_str(&line.text, "clock set to ");
    np_text_i64(&line.text, (int64_t)now.tv_sec);
    np_text_str(&line.text, " (");
    utc_text(&line.text, (int64_t)now.tv_sec);
    np_text_char(&line.text, ')');
    net_line_end(&line, 1);
    return 0;
}
