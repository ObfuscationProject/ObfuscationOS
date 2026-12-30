#include <ok/storage.h>
#include "../init/native_control_client.h"
#include "../seat/seat_text.h"
#include "../seat/seat_transport.h"
#include "first.h"
#include "install.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

static struct setup_disk disk, reviewed[SETUP_DISKS];
static struct setup_reply rows[SETUP_MAX_ROWS];
static unsigned char owner[SETUP_MAX_ROWS], part[SETUP_MAX_ROWS];
static unsigned count;
static int client, verified;

static int send_record(const struct setup_reply* reply)
{
    uint64_t now;
    return !st_clock(&now) && !st_send_all(client, (const char*)reply, sizeof(*reply), now + 5000);
}

static void report(unsigned event, unsigned value)
{
    struct setup_reply reply = {.event = event, .value = value};
    if (client >= 0 && !send_record(&reply))
    {
        client = -1;
    }
}

static int load(unsigned number)
{
    char path[16];
    setup_inventory_path(path, number);
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
    {
        return 0;
    }
    int ok = setup_read(fd, &disk, sizeof(disk), 0);
    close(fd);
    if (!ok || disk.count > SETUP_PARTS || !disk.name[0] || disk.name[24] || disk.model[40])
    {
        return -1;
    }
    for (const char* c = disk.name; *c; ++c)
    {
        if (!(*c >= 'a' && *c <= 'z') && !(*c >= '0' && *c <= '9'))
        {
            return -1;
        }
    }
    return 1;
}

static int volume(int mode)
{
    if (disk.mounted || !disk.writable)
    {
        return -1;
    }
    char path[32] = "/disk/";
    memcpy(path + 6, disk.name, sizeof(disk.name));
    return open(path, mode | O_NOFOLLOW | O_CLOEXEC);
}

static unsigned list(void)
{
    count = 0;
    for (unsigned d = 0; d < SETUP_DISKS; ++d)
    {
        int status = load(d);
        if (!status)
        {
            break;
        }
        if (status < 0)
        {
            return READ_FAILED;
        }
        int fd = volume(O_RDONLY);
        if (fd >= 0 && !setup_scan(fd, &disk))
        {
            disk.writable = 0;
        }
        reviewed[d] = disk;
        for (unsigned p = 0; p <= disk.count + !!disk.gap.sectors; ++p)
        {
            struct setup_reply* row = &rows[count];
            if (!setup_inspect(fd, &disk, p, row))
            {
                row->state = UNAVAILABLE;
            }
            if (row->state == AVAILABLE
                && getrandom(row->ticket, sizeof(row->ticket), 0) != (ssize_t)sizeof(row->ticket))
            {
                row->state = UNAVAILABLE;
            }
            owner[count] = d;
            part[count] = p;
            row->value = count++;
            if (!send_record(row))
            {
                if (fd >= 0)
                {
                    close(fd);
                }
                return READ_FAILED;
            }
            if (!p && row->content != CONTENT_TABLE)
            {
                break;
            }
        }
        if (fd >= 0)
        {
            close(fd);
        }
    }
    return count ? LISTED : READ_FAILED;
}

static unsigned install(const struct setup_request* r)
{
    unsigned i = r->row;
    if (!setup_confirm(r, rows, count))
    {
        return DENIED;
    }
    count = 0;
    verified = 0;
    if (load(owner[i]) != 1 || disk.mounted || !disk.writable || strcmp(disk.name, reviewed[owner[i]].name))
    {
        return CHANGED;
    }
    int fd = volume(O_RDWR);
    if (fd < 0)
    {
        return CHANGED;
    }
    int image = open(SETUP_IMAGE, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    unsigned result = image < 0 ? BAD_IMAGE : setup_write(image, fd, &reviewed[owner[i]], part[i], &rows[i], report);
    if (image >= 0)
    {
        close(image);
    }
    if (close(fd) && result == COMPLETE)
    {
        result = WRITE_FAILED;
    }
    verified = result == COMPLETE;
    return result;
}

static unsigned preferences(const struct setup_request* r)
{
    struct stat st;
    if (lstat(SETUP_FIRST, &st) || !S_ISREG(st.st_mode) || st.st_uid || !lstat("/etc/users.db", &st) || errno != ENOENT)
    {
        return DENIED;
    }
    int directory = open("/etc/okgui", O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (directory < 0)
    {
        return SAVE_FAILED;
    }
    unsigned result = setup_save(directory, r, ok_sync_persistent);
    return close(directory) ? SAVE_FAILED : result;
}

static int receive_request(struct setup_request* request)
{
    uint8_t bytes[sizeof(*request) + 1];
    size_t used = 0;
    uint64_t start, now;
    if (st_clock(&start))
    {
        return 0;
    }
    while (used < sizeof(*request) && !st_clock(&now) && now >= start && now - start < 5000)
    {
        struct pollfd wait = {.fd = client, .events = POLLIN};
        if (poll(&wait, 1, (int)(5000 - (now - start))) <= 0)
        {
            return 0;
        }
        ssize_t n = st_receive(client, bytes + used, sizeof(bytes) - used);
        if (n < 0 && (errno == EINTR || errno == EAGAIN))
        {
            continue;
        }
        if (n <= 0)
        {
            return 0;
        }
        used += n;
    }
    return setup_parse(bytes, used, request);
}

static unsigned serve(int live)
{
    struct ok_ucred peer;
    struct setup_request r;
    if (st_peer(client, &peer) || !receive_request(&r) || !setup_allowed(peer.uid, live, r.kind))
    {
        return DENIED;
    }
    if (r.kind == SETUP_LIVE_ZONE)
    {
        int dir = open(TS_ZONE_DIR, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
        if (dir < 0)
        {
            return SAVE_FAILED;
        }
        int failed = ts_zone_save(dir, ".setup-zone", (struct ts_zone){.city = r.zone}, fsync);
        return close(dir) || failed ? SAVE_FAILED : SAVED;
    }
    if (r.kind == SETUP_PREFS)
    {
        return preferences(&r);
    }
    if (r.kind == SETUP_LIST)
    {
        return list();
    }
    if (r.kind == SETUP_INSTALL)
    {
        return install(&r);
    }
    if (!verified)
    {
        return DENIED;
    }
    struct nc_buffer reply;
    static const char reboot[] = NC_PREFIX "REBOOT\n";
    return nc_exchange(reboot, sizeof(reboot) - 1, &reply) ? REBOOT_FAILED : RESTARTING;
}

int main(int argc, char** argv)
{
    (void)argv;
    struct stat st;
    int live = !lstat(SETUP_SESSION, &st) && S_ISREG(st.st_mode) && !st.st_uid;
    if (argc != 1 || geteuid() || getegid() || (!live && lstat(SETUP_FIRST, &st)))
    {
        return 1;
    }
    int listener = st_listen_at(SETUP_SOCKET);
    if (listener < 0)
    {
        return 1;
    }
    for (;;)
    {
        struct pollfd wait = {.fd = listener, .events = POLLIN};
        if (poll(&wait, 1, -1) < 0 && errno != EINTR)
        {
            return 1;
        }
        int fd = ok_accept4(listener, 0, 0, OK_SOCK_NONBLOCK | OK_SOCK_CLOEXEC);
        if (fd >= 0)
        {
            client = fd;
            unsigned event = serve(live);
            report(event, 0);
            close(fd);
        }
    }
}
