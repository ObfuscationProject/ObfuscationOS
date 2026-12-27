/* Run the probe's input loop with the controller model's nodes and one
 * optional mouse event. An unpolled read on an idle node fails immediately. */
#include <ok/uapi/input.h>

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <string.h>

static const struct ok_input_device_info* nodes;
static const struct ok_input_event* motion;
static int polled, reads;

static int probe_open(const char* path, int flags)
{
    (void)flags;
    int index = path[16] - '0';
    return index >= 0 && index < 3 ? index : -1;
}

static int probe_info(int fd, unsigned long request, void* data)
{
    if (request != OK_INPUT_IOC_GET_INFO)
    {
        return -1;
    }
    memcpy(data, &nodes[fd], sizeof(nodes[fd]));
    return 0;
}

static int probe_poll(struct pollfd* watch, nfds_t count, int timeout)
{
    if (timeout < 0 || timeout > 10 || watch[0].fd != 0 || count != (motion && reads ? 1u : 2u))
    {
        return -1;
    }
    polled = 1;
    if (motion && !reads && watch[1].fd == 1)
    {
        watch[1].revents = POLLIN;
        return 1;
    }
    return poll(NULL, 0, timeout);
}

static ssize_t probe_read(int fd, void* buffer, size_t length)
{
    if (!polled || fd != 1 || !motion || reads || length < sizeof(*motion))
    {
        return -1;
    }
    ++reads;
    memcpy(buffer, motion, sizeof(*motion));
    return sizeof(*motion);
}

#define main seatprobe_main
#define open probe_open
#define close(fd) ((void)(fd))
#define ioctl(fd, request, data) probe_info(fd, request, (void*)(data))
#define read probe_read
#define poll probe_poll
#include "apps/seatprobe/main.c"

int run_seatprobe(const struct ok_input_device_info* devices, const struct ok_input_event* event, int blocking)
{
    nodes = devices;
    motion = event;
    polled = reads = 0;
    return read_input(10, blocking) == 0 && polled && reads == (event != NULL);
}
