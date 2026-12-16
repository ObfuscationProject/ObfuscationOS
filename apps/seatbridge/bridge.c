/*
 * seatbridge core loop (see bridge.h and protocol.h).
 *
 *  1. seat_open: take the seat0 lease, open the display and the input devices,
 *     allocate and map the scanout buffer.
 *  2. Create the shared frame (a memfd of the scanout's size), start the
 *     compositor with its socketpair end as descriptor 3, and send HELLO (with
 *     the frame descriptor) and one DEVICE record per input device.
 *  3. Serve: PRESENT copies the frame into the scanout buffer, reads the
 *     requested rectangle back, presents with a vblank event and answers
 *     PRESENTED once that vblank started; input events are forwarded as INPUT;
 *     a revoked lease is reported as REVOKED.
 *  4. When the compositor says BYE or closes its end: release the lease, reap
 *     the compositor and exit with its status.
 *
 * Markers:
 *   OK_SEAT_BRIDGE lease=pass generation=G display=NAME node=PATH mode=WxH pitch=P refresh_mhz=R inputs=N
 *   OK_SEAT_BRIDGE input index=I device=NAME node=PATH capabilities=0xC
 *   OK_SEAT_BRIDGE present serial=N sequence=S rect=X,Y,WxH rect_digest=0x... frame_digest=0x...
 *   OK_SEAT_BRIDGE forward device=NAME type=1 code=C value=V        (keys and buttons only)
 *   OK_SEAT_BRIDGE revoked=pass
 *   OK_SEAT_BRIDGE release=pass|fail child_exit=STATUS
 *   OK_SEAT_BRIDGE fail=STEP errno=E
 */
#include "bridge.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

void line_begin(struct bridge_line *line, const char *prefix)
{
    line->length = 0;
    line_text(line, prefix);
}

void line_text(struct bridge_line *line, const char *text)
{
    while (*text && line->length + 2 < sizeof(line->text))
        line->text[line->length++] = *text++;
}

void line_unsigned(struct bridge_line *line, uint64_t value)
{
    char digits[24];
    int count = 0;
    do {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value && count < (int)sizeof(digits));
    while (count && line->length + 2 < sizeof(line->text))
        line->text[line->length++] = digits[--count];
}

void line_hex(struct bridge_line *line, uint32_t value)
{
    static const char table[] = "0123456789abcdef";
    line_text(line, "0x");
    for (int shift = 28; shift >= 0; shift -= 4)
        if (line->length + 2 < sizeof(line->text))
            line->text[line->length++] = table[(value >> shift) & 0xfu];
}

void line_emit(struct bridge_line *line)
{
    line->text[line->length++] = '\n';
    size_t written = 0;
    while (written < line->length) {
        ssize_t count = write(1, line->text + written, line->length - written);
        if (count <= 0)
            return;
        written += (size_t)count;
    }
}

static int failure(const char *step, int error)
{
    struct bridge_line line;
    line_begin(&line, "OK_SEAT_BRIDGE fail=");
    line_text(&line, step);
    line_text(&line, " errno=");
    line_unsigned(&line, (uint64_t)(error < 0 ? -error : error));
    line_emit(&line);
    return 1;
}

static int parse_mode(const char *text, uint32_t *width, uint32_t *height)
{
    uint32_t values[2] = {0, 0};
    int index = 0;
    for (; *text; ++text) {
        if (*text == 'x' && index == 0) {
            index = 1;
            continue;
        }
        if (*text < '0' || *text > '9' || values[index] > 100000)
            return -1;
        values[index] = values[index] * 10 + (uint32_t)(*text - '0');
    }
    if (index != 1 || !values[0] || !values[1])
        return -1;
    *width = values[0];
    *height = values[1];
    return 0;
}

int bridge_parse(int argc, char **argv, struct bridge_options *options)
{
    memset(options, 0, sizeof(*options));
    int index = 1;
    for (; index < argc; ++index) {
        if (!strcmp(argv[index], "--")) {
            ++index;
            break;
        }
        if (!strcmp(argv[index], "--display") && index + 1 < argc) {
            options->display_name = argv[++index];
        } else if (!strcmp(argv[index], "--mode") && index + 1 < argc) {
            if (parse_mode(argv[++index], &options->mode_width, &options->mode_height))
                break;
        } else {
            break;
        }
    }
    if (index >= argc || strcmp(argv[index - 1], "--")) {
        static const char usage[] = "usage: seatbridge [--display NAME] [--mode WxH] -- PROGRAM [ARGS...]\n";
        if (write(2, usage, sizeof(usage) - 1) < 0)
            return -1;
        return -1;
    }
    options->child_argv = argv + index;
    return 0;
}

struct reader {
    unsigned char buffer[OKSB_RECORD_SIZE * 8];
    size_t used;
};

/* Reads what is available; returns 1 when data arrived, 0 at end of file and a
 * negative errno on failure. */
static int reader_fill(struct reader *reader, int fd)
{
    ssize_t count = read(fd, reader->buffer + reader->used, sizeof(reader->buffer) - reader->used);
    if (count < 0)
        return errno == EAGAIN || errno == EINTR ? 1 : -errno;
    if (count == 0)
        return 0;
    reader->used += (size_t)count;
    return 1;
}

static int reader_next(struct reader *reader, struct oksb_record *record)
{
    if (reader->used < OKSB_RECORD_SIZE)
        return 0;
    memcpy(record, reader->buffer, OKSB_RECORD_SIZE);
    reader->used -= OKSB_RECORD_SIZE;
    memmove(reader->buffer, reader->buffer + OKSB_RECORD_SIZE, reader->used);
    return 1;
}

static void copy_name(char *destination, const char *source)
{
    size_t index = 0;
    for (; source[index] && index + 1 < OKSB_NAME_CAPACITY; ++index)
        destination[index] = source[index];
    destination[index] = '\0';
}

struct pending_present {
    int active;
    uint32_t serial;
    uint64_t sequence;
    uint32_t rect_digest, frame_digest;
};

struct bridge {
    struct seat seat;
    int socket;
    uint32_t *frame;
    size_t frame_length;
    struct pending_present pending;
    int revoked;
    uint32_t presents;
};

static int send_record(struct bridge *bridge, const struct oksb_record *record)
{
    int status = bridge_send(bridge->socket, record, -1);
    return status < 0 ? status : 0;
}

static int handle_present(struct bridge *bridge, const struct oksb_record *request)
{
    struct seat_display *display = &bridge->seat.display;
    if (bridge->revoked) {
        struct oksb_record reply;
        memset(&reply, 0, sizeof(reply));
        reply.type = OKSB_REVOKED;
        return send_record(bridge, &reply);
    }
    if (bridge->pending.active)
        return -EBUSY; /* the compositor waits for PRESENTED before the next frame */
    memcpy(display->pixels, bridge->frame, (size_t)display->pitch * display->height);
    uint32_t pitch_pixels = display->pitch / 4;
    uint32_t x = request->arg[0], y = request->arg[1], width = request->arg[2], height = request->arg[3];
    if (x > display->width || width > display->width - x || y > display->height || height > display->height - y)
        width = height = 0;
    bridge->pending.rect_digest = width ? oksb_digest_rect(display->pixels, pitch_pixels, x, y, width, height) : 0;
    bridge->pending.frame_digest = oksb_digest_rect(display->pixels, pitch_pixels, 0, 0, display->width,
                                                    display->height);
    uint64_t sequence = 0;
    int status = seat_present(&bridge->seat, &sequence);
    if (status < 0)
        return status;
    bridge->pending.active = 1;
    bridge->pending.serial = request->serial;
    bridge->pending.sequence = sequence;
    ++bridge->presents;
    if (request->serial <= 64 || request->serial % 600 == 0) {
        struct bridge_line line;
        line_begin(&line, "OK_SEAT_BRIDGE present serial=");
        line_unsigned(&line, request->serial);
        line_text(&line, " sequence=");
        line_unsigned(&line, sequence);
        line_text(&line, " rect=");
        line_unsigned(&line, x);
        line_text(&line, ",");
        line_unsigned(&line, y);
        line_text(&line, ",");
        line_unsigned(&line, width);
        line_text(&line, "x");
        line_unsigned(&line, height);
        line_text(&line, " rect_digest=");
        line_hex(&line, bridge->pending.rect_digest);
        line_text(&line, " frame_digest=");
        line_hex(&line, bridge->pending.frame_digest);
        line_emit(&line);
    }
    return 0;
}

static int handle_display(struct bridge *bridge)
{
    for (;;) {
        uint64_t sequence = 0, timestamp = 0;
        int event = seat_read_display(&bridge->seat, &sequence, &timestamp);
        if (event < 0)
            return event == -EACCES ? 0 : event;
        if (event == SEAT_EVENT_NONE)
            return 0;
        if (event == SEAT_EVENT_REVOKED && !bridge->revoked) {
            bridge->revoked = 1;
            struct bridge_line line;
            line_begin(&line, "OK_SEAT_BRIDGE revoked=pass");
            line_emit(&line);
            struct oksb_record record;
            memset(&record, 0, sizeof(record));
            record.type = OKSB_REVOKED;
            if (send_record(bridge, &record) < 0)
                return -EPIPE;
        } else if (event == SEAT_EVENT_VBLANK && bridge->pending.active && sequence >= bridge->pending.sequence) {
            struct oksb_record record;
            memset(&record, 0, sizeof(record));
            record.type = OKSB_PRESENTED;
            record.serial = bridge->pending.serial;
            record.arg[0] = bridge->pending.rect_digest;
            record.arg[1] = bridge->pending.frame_digest;
            record.wide[0] = sequence;
            record.wide[1] = timestamp;
            bridge->pending.active = 0;
            if (send_record(bridge, &record) < 0)
                return -EPIPE;
        }
    }
}

static int handle_input(struct bridge *bridge, unsigned index)
{
    struct seat_input_event events[16];
    for (;;) {
        int count = seat_read_input(&bridge->seat, index, events, 16);
        if (count <= 0)
            return count == -EACCES ? 0 : count;
        for (int item = 0; item < count; ++item) {
            struct oksb_record record;
            memset(&record, 0, sizeof(record));
            record.type = OKSB_INPUT;
            record.arg[0] = index;
            record.arg[1] = events[item].type;
            record.arg[2] = events[item].code;
            record.arg[3] = (uint32_t)events[item].value;
            record.wide[0] = events[item].timestamp_ns;
            if (send_record(bridge, &record) < 0)
                return -EPIPE;
            if (events[item].type == OKSB_EV_KEY && events[item].value != 2) {
                struct bridge_line line;
                line_begin(&line, "OK_SEAT_BRIDGE forward device=");
                line_text(&line, bridge->seat.inputs[index].name);
                line_text(&line, " type=1 code=");
                line_unsigned(&line, events[item].code);
                line_text(&line, " value=");
                line_unsigned(&line, (uint64_t)(uint32_t)events[item].value);
                line_emit(&line);
            }
        }
    }
}

static int announce(struct bridge *bridge, int frame_fd)
{
    struct seat_display *display = &bridge->seat.display;
    struct oksb_record record;
    memset(&record, 0, sizeof(record));
    record.type = OKSB_HELLO;
    record.arg[0] = OKSB_VERSION;
    record.arg[1] = display->width;
    record.arg[2] = display->height;
    record.arg[3] = display->pitch;
    record.arg[4] = bridge->seat.input_count;
    record.arg[5] = display->refresh_mhz;
    record.wide[0] = bridge->frame_length;
    record.wide[1] = display->generation;
    copy_name(record.text, display->name);
    int status = bridge_send(bridge->socket, &record, frame_fd);
    if (status < 0)
        return status;
    for (unsigned index = 0; index < bridge->seat.input_count; ++index) {
        memset(&record, 0, sizeof(record));
        record.type = OKSB_DEVICE;
        record.arg[0] = index;
        record.arg[1] = bridge->seat.inputs[index].capabilities;
        copy_name(record.text, bridge->seat.inputs[index].name);
        if ((status = send_record(bridge, &record)) < 0)
            return status;
    }
    return 0;
}

static void report_seat(const struct seat *seat)
{
    struct bridge_line line;
    line_begin(&line, "OK_SEAT_BRIDGE lease=pass generation=");
    line_unsigned(&line, seat->display.generation);
    line_text(&line, " display=");
    line_text(&line, seat->display.name);
    line_text(&line, " node=");
    line_text(&line, seat->display.node);
    line_text(&line, " mode=");
    line_unsigned(&line, seat->display.width);
    line_text(&line, "x");
    line_unsigned(&line, seat->display.height);
    line_text(&line, " pitch=");
    line_unsigned(&line, seat->display.pitch);
    line_text(&line, " refresh_mhz=");
    line_unsigned(&line, seat->display.refresh_mhz);
    line_text(&line, " inputs=");
    line_unsigned(&line, seat->input_count);
    line_emit(&line);
    for (unsigned index = 0; index < seat->input_count; ++index) {
        line_begin(&line, "OK_SEAT_BRIDGE input index=");
        line_unsigned(&line, index);
        line_text(&line, " device=");
        line_text(&line, seat->inputs[index].name);
        line_text(&line, " node=");
        line_text(&line, seat->inputs[index].node);
        line_text(&line, " capabilities=");
        line_hex(&line, seat->inputs[index].capabilities);
        line_emit(&line);
    }
}

static int serve(struct bridge *bridge)
{
    struct reader reader;
    reader.used = 0;
    for (;;) {
        struct pollfd fds[2 + SEAT_MAX_INPUTS];
        unsigned count = 0;
        fds[count].fd = bridge->socket;
        fds[count++].events = POLLIN;
        fds[count].fd = bridge->revoked ? -1 : bridge->seat.display.fd;
        fds[count++].events = POLLIN;
        for (unsigned index = 0; index < bridge->seat.input_count; ++index) {
            fds[count].fd = bridge->revoked ? -1 : bridge->seat.inputs[index].fd;
            fds[count++].events = POLLIN;
        }
        for (unsigned index = 0; index < count; ++index)
            fds[index].revents = 0;
        int ready = poll(fds, count, -1);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            int status = reader_fill(&reader, bridge->socket);
            if (status <= 0)
                return status; /* the compositor closed its end */
            struct oksb_record record;
            while (reader_next(&reader, &record)) {
                if (record.type == OKSB_BYE)
                    return 0;
                if (record.type == OKSB_PRESENT && (status = handle_present(bridge, &record)) < 0)
                    return status;
            }
        }
        if (!bridge->revoked && (fds[1].revents & (POLLIN | POLLERR))) {
            int status = handle_display(bridge);
            if (status < 0)
                return status;
        }
        for (unsigned index = 0; index < bridge->seat.input_count && !bridge->revoked; ++index) {
            if (fds[2 + index].revents & (POLLIN | POLLERR)) {
                int status = handle_input(bridge, index);
                if (status < 0)
                    return status;
            }
        }
    }
}

int bridge_run(const struct bridge_options *options)
{
    static struct bridge bridge;
    memset(&bridge, 0, sizeof(bridge));
    int status = seat_open(&bridge.seat, options);
    if (status < 0)
        return failure(seat_failure(), status);
    report_seat(&bridge.seat);
    struct seat_display *display = &bridge.seat.display;
    /* Whole pages: the kernel sizes shared files in pages. */
    bridge.frame_length = ((size_t)display->pitch * display->height + 4095u) & ~(size_t)4095u;
    int frame_fd = bridge_frame_memfd(bridge.frame_length);
    if (frame_fd < 0)
        return failure("frame-memfd", frame_fd);
    void *frame = mmap(0, bridge.frame_length, PROT_READ | PROT_WRITE, MAP_SHARED, frame_fd, 0);
    if (frame == MAP_FAILED)
        return failure("frame-mmap", errno);
    bridge.frame = frame;
    memset(bridge.frame, 0, bridge.frame_length);
    memset(display->pixels, 0, (size_t)display->pitch * display->height);
    int pair[2];
    if ((status = bridge_socketpair(pair)) < 0)
        return failure("socketpair", status);
    pid_t child = fork();
    if (child < 0)
        return failure("fork", errno);
    if (child == 0) {
        /* The socketpair is close-on-exec; dup2 gives descriptor 3 a copy
         * without the flag. A pair[1] that already is 3 is moved away first. */
        close(pair[0]);
        close(frame_fd);
        int end = pair[1];
        if (end == OKSB_DEFAULT_FD && (end = dup(end)) < 0)
            exit(failure("dup", errno) ? 127 : 127);
        if (dup2(end, OKSB_DEFAULT_FD) < 0)
            exit(failure("dup2", errno) ? 127 : 127);
        close(end);
        execve(options->child_argv[0], options->child_argv, options->child_envp);
        failure("exec", errno);
        exit(127);
    }
    close(pair[1]);
    bridge.socket = pair[0];
    if ((status = announce(&bridge, frame_fd)) < 0) {
        failure("hello", status);
    } else if ((status = serve(&bridge)) < 0) {
        failure("serve", status);
    }
    close(frame_fd);
    close(bridge.socket);
    int released = bridge.revoked ? 0 : seat_release(&bridge.seat);
    int child_status = 0;
    pid_t reaped;
    do {
        reaped = waitpid(child, &child_status, 0);
    } while (reaped < 0 && errno == EINTR);
    int exit_code = reaped == child && WIFEXITED(child_status) ? WEXITSTATUS(child_status) : 128;
    struct bridge_line line;
    line_begin(&line, bridge.revoked ? "OK_SEAT_BRIDGE release=revoked" : released == 0 ? "OK_SEAT_BRIDGE release=pass"
                                                                                       : "OK_SEAT_BRIDGE release=fail");
    line_text(&line, " presents=");
    line_unsigned(&line, bridge.presents);
    line_text(&line, " child_exit=");
    line_unsigned(&line, (uint64_t)exit_code);
    line_emit(&line);
    if (status < 0 || released != 0)
        return 1;
    return exit_code;
}
