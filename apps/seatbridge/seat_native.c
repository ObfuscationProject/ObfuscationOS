/*
 * seatbridge backend over the kernel seat0 UAPI (native personality, okcrt):
 * the lease on /dev/seat0, one /dev/displayN with a dumb buffer, and every
 * /dev/input/eventN. The ioctl sequence is the one apps/seatprobe qualifies.
 */
#include "bridge.h"

#include <errno.h>
#include <fcntl.h>
#include <ok/socket.h>
#include <ok/uapi/display.h>
#include <ok/uapi/input.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static const char *failed_step = "none";
static int seat_fd = -1;
static struct ok_display_buffer_request scanout;

const char *seat_failure(void)
{
    return failed_step;
}

static int fail(const char *step)
{
    failed_step = step;
    return errno ? -errno : -EIO;
}

static void set_node(char *node, const char *prefix, unsigned index)
{
    size_t length = strlen(prefix);
    memcpy(node, prefix, length);
    node[length] = (char)('0' + index);
    node[length + 1] = '\0';
}

static void copy_name(char *destination, const char *source, size_t capacity)
{
    size_t index = 0;
    for (; index + 1 < capacity && index < SEAT_NAME_CAPACITY - 1 && source[index]; ++index)
        destination[index] = source[index];
    destination[index] = '\0';
}

static int open_display(struct seat_display *display, const struct bridge_options *options)
{
    for (unsigned index = 0; index < OK_DISPLAY_MAX_DEVICES; ++index) {
        char node[24];
        set_node(node, "/dev/display", index);
        int fd = open(node, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        struct ok_display_info info;
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        if (ioctl(fd, OK_DISPLAY_IOC_GET_INFO, &info) != 0 || info.version != OK_DISPLAY_UAPI_VERSION ||
            info.mode_count < 1) {
            close(fd);
            continue;
        }
        info.name[OK_DISPLAY_NAME_CAPACITY - 1] = '\0';
        if (options->display_name && strcmp(options->display_name, info.name)) {
            close(fd);
            continue;
        }
        if (options->mode_width) {
            unsigned mode = 0;
            while (mode < info.mode_count && (info.modes[mode].width != options->mode_width ||
                                              info.modes[mode].height != options->mode_height))
                ++mode;
            if (mode == info.mode_count) {
                close(fd);
                errno = EINVAL;
                return fail("mode-unavailable");
            }
            if (mode != info.active_mode) {
                if (ioctl(fd, OK_DISPLAY_IOC_SET_MODE, (unsigned long)mode) != 0)
                    return fail("set-mode");
                struct ok_display_event event;
                memset(&event, 0, sizeof(event));
                if (read(fd, &event, sizeof(event)) != (ssize_t)sizeof(event) ||
                    event.type != OK_DISPLAY_EVENT_MODE_CHANGED)
                    return fail("mode-changed-event");
                memset(&info, 0, sizeof(info));
                info.size = sizeof(info);
                if (ioctl(fd, OK_DISPLAY_IOC_GET_INFO, &info) != 0 || info.active_mode != mode)
                    return fail("mode-info");
            }
        }
        const struct ok_display_mode *mode = &info.modes[info.active_mode];
        display->fd = fd;
        copy_name(display->name, info.name, sizeof(display->name));
        memcpy(display->node, node, sizeof(node));
        display->width = mode->width;
        display->height = mode->height;
        display->refresh_mhz = mode->refresh_mhz;
        memset(&scanout, 0, sizeof(scanout));
        scanout.size = sizeof(scanout);
        scanout.width = mode->width;
        scanout.height = mode->height;
        scanout.format = OK_DISPLAY_FORMAT_XRGB8888;
        if (ioctl(fd, OK_DISPLAY_IOC_CREATE_BUFFER, &scanout) != 0)
            return fail("create-buffer");
        void *mapped = mmap(0, (size_t)scanout.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)scanout.offset);
        if (mapped == MAP_FAILED)
            return fail("map-buffer");
        display->pixels = mapped;
        display->pitch = scanout.pitch;
        return 0;
    }
    errno = ENODEV;
    return fail(options->display_name ? "display-not-found" : "no-display");
}

int seat_open(struct seat *seat, const struct bridge_options *options)
{
    memset(seat, 0, sizeof(*seat));
    seat->display.fd = -1;
    errno = 0;
    seat_fd = open("/dev/seat0", O_RDWR | O_CLOEXEC);
    if (seat_fd < 0)
        return fail("open-seat");
    struct ok_seat_lease lease;
    memset(&lease, 0, sizeof(lease));
    lease.size = sizeof(lease);
    lease.version = OK_SEAT_UAPI_VERSION;
    if (ioctl(seat_fd, OK_SEAT_IOC_ACQUIRE, &lease) != 0)
        return fail("acquire");
    seat->display.generation = lease.generation;
    int status = open_display(&seat->display, options);
    if (status < 0)
        return status;
    for (unsigned index = 0; index < OK_INPUT_MAX_DEVICES && seat->input_count < SEAT_MAX_INPUTS; ++index) {
        struct seat_input *input = &seat->inputs[seat->input_count];
        set_node(input->node, "/dev/input/event", index);
        int fd = open(input->node, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        struct ok_input_device_info info;
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        if (ioctl(fd, OK_INPUT_IOC_GET_INFO, &info) != 0 || info.version != OK_INPUT_UAPI_VERSION) {
            close(fd);
            continue;
        }
        info.name[OK_INPUT_DEVICE_NAME_CAPACITY - 1] = '\0';
        input->fd = fd;
        input->capabilities = info.capabilities;
        copy_name(input->name, info.name, sizeof(input->name));
        ++seat->input_count;
    }
    return 0;
}

int seat_present(struct seat *seat, uint64_t *sequence)
{
    struct ok_display_present request;
    memset(&request, 0, sizeof(request));
    request.size = sizeof(request);
    request.handle = scanout.handle;
    request.flags = OK_DISPLAY_PRESENT_EVENT;
    if (ioctl(seat->display.fd, OK_DISPLAY_IOC_PRESENT, &request) != 0)
        return -errno;
    *sequence = request.sequence;
    return 0;
}

int seat_read_display(struct seat *seat, uint64_t *sequence, uint64_t *timestamp_ns)
{
    struct ok_display_event event;
    memset(&event, 0, sizeof(event));
    ssize_t count = read(seat->display.fd, &event, sizeof(event));
    if (count < 0)
        return errno == EAGAIN ? SEAT_EVENT_NONE : -errno;
    if (count != (ssize_t)sizeof(event))
        return -EIO;
    *sequence = event.sequence;
    *timestamp_ns = event.timestamp_ns;
    if (event.type == OK_DISPLAY_EVENT_VBLANK)
        return SEAT_EVENT_VBLANK;
    if (event.type == OK_DISPLAY_EVENT_LEASE_REVOKED)
        return SEAT_EVENT_REVOKED;
    return SEAT_EVENT_OTHER;
}

int seat_read_input(struct seat *seat, unsigned index, struct seat_input_event *events, unsigned capacity)
{
    struct ok_input_event raw[16];
    if (capacity > 16)
        capacity = 16;
    ssize_t count = read(seat->inputs[index].fd, raw, sizeof(raw[0]) * capacity);
    if (count < 0)
        return errno == EAGAIN ? 0 : -errno;
    int records = (int)(count / (ssize_t)sizeof(raw[0]));
    for (int item = 0; item < records; ++item) {
        events[item].timestamp_ns = raw[item].timestamp_ns;
        events[item].type = raw[item].type;
        events[item].code = raw[item].code;
        events[item].value = raw[item].value;
    }
    return records;
}

int seat_release(struct seat *seat)
{
    (void)seat;
    return ioctl(seat_fd, OK_SEAT_IOC_RELEASE, 0) == 0 ? 0 : -errno;
}

int bridge_socketpair(int descriptors[2])
{
    return ok_socketpair(OK_AF_UNIX, OK_SOCK_STREAM | OK_SOCK_CLOEXEC, 0, descriptors) == 0 ? 0 : -errno;
}

int bridge_send(int fd, const struct oksb_record *record, int pass_fd)
{
    struct ok_iovec vector = {(uintptr_t)record, sizeof(*record)};
    union {
        struct ok_cmsghdr header;
        unsigned char bytes[OK_CMSG_SPACE(sizeof(int))];
    } control;
    struct ok_msghdr message;
    memset(&message, 0, sizeof(message));
    message.vectors = (uintptr_t)&vector;
    message.vector_count = 1;
    if (pass_fd >= 0) {
        memset(&control, 0, sizeof(control));
        control.header.length = OK_CMSG_LEN(sizeof(int));
        control.header.level = OK_SOL_SOCKET;
        control.header.type = OK_SCM_RIGHTS;
        memcpy(control.bytes + sizeof(struct ok_cmsghdr), &pass_fd, sizeof(int));
        message.control = (uintptr_t)control.bytes;
        message.control_length = OK_CMSG_SPACE(sizeof(int));
    }
    size_t sent = 0;
    while (sent < sizeof(*record)) {
        ssize_t count = ok_sendmsg(fd, &message, OK_MSG_NOSIGNAL);
        if (count < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        sent += (size_t)count;
        vector.base += (uintptr_t)count;
        vector.length -= (uintptr_t)count;
        message.control = 0;
        message.control_length = 0;
    }
    return 0;
}

int bridge_frame_memfd(size_t length)
{
    int fd = memfd_create("seatbridge-frame", OK_MFD_CLOEXEC | OK_MFD_ALLOW_SEALING);
    if (fd < 0)
        return -errno;
    /* The kernel sizes a shared file once, in whole pages, and maps it only
     * after it is sealed against shrinking and growing. */
    if (ftruncate(fd, (off_t)length) != 0 || fcntl(fd, OK_F_ADD_SEALS, OK_F_SEAL_SHRINK | OK_F_SEAL_GROW) != 0) {
        int error = errno;
        close(fd);
        return -error;
    }
    return fd;
}
