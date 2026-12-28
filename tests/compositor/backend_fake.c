/*
 * Hosted model of the compositor's seat backend (scope=model): an in-memory
 * display and two scripted input devices (0: keyboard and relative mouse, 1: a
 * tablet whose X and Y run from 0 to 32767, as QEMU's), linked instead of
 * apps/compositor/backend_seat0.c so the real compositor and its clients run
 * on the host (tests/compositor/run_host_tests.py).
 *
 * Environment:
 *   COMPOSITOR_FAKE_MODE=WxH   display size (default 640x480)
 *   COMPOSITOR_FAKE_INPUT=PATH a FIFO of commands, one per line:
 *                              key CODE VALUE | button CODE VALUE | rel DX DY | wheel N | revoke |
 *                              abs X Y | absbutton X Y CODE VALUE (one frame, the button first) | abswheel N
 *                              vblank hold | vblank go (presents complete late: on "go") |
 *                              withhold 0|1 (the clipboard, as a session lock does) |
 *                              block-present (wait for input during the next present) |
 *                              retire (refuse the next two presents) |
 *                              lose (the next present's vblank never comes) |
 *                              unplug (the tablet is lost: marker, SYN)
 *   COMPOSITOR_FAKE_RECLAIM=PATH   activation stays busy while this file exists
 *   COMPOSITOR_FAKE_DUMP=DIR   write DIR/frame-N.ppm at each present (N = vblank sequence)
 * A present completes at once: its vblank is queued on a pipe in the event
 * loop, with sequence = present count. The lease markers mirror seat0's;
 * input and presents without the lease are errors of the model.
 */
#define _GNU_SOURCE
#include "compositor.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct
{
    int events[2];
    int input;
    uint64_t sequence;
    struct wl_event_source* sources[2];
    int leased, hold, held, revoked, lit;
} fake = {{-1, -1}, -1, 0, {NULL, NULL}, 0, 0, 0, 0, 0};

static char line[256];
static size_t line_used;

struct fake_event
{
    uint32_t type; /* 1 vblank, 2 revoked */
    uint64_t sequence;
};

static uint64_t now_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}

static int display_event(int fd, uint32_t mask, void* data)
{
    struct comp_server* server = data;
    (void)mask;
    struct fake_event event;
    while (read(fd, &event, sizeof(event)) == (ssize_t)sizeof(event))
    {
        if (event.type == 2)
        {
            fake.revoked = 1;
            comp_revoked(server);
        }
        else if (server->present_pending && event.sequence >= fake.sequence)
        {
            comp_frame_presented(server, event.sequence, (uint32_t)(now_ns() / 1000000u));
        }
    }
    return 0;
}

static int lose_vblank, retiring, block_present;

static void emit_from(struct comp_server* server, unsigned device, uint32_t type, uint32_t code, int32_t value)
{
    if (fake.leased) /* as the kernel: queues fill only for a lease holder */
    {
        if (type != COMP_EV_SYN)
        {
            server->last_input_ms = comp_now_ms();
        }
        comp_seat_input(server, device, type, code, value, now_ns());
    }
}

static void emit(struct comp_server* server, uint32_t type, uint32_t code, int32_t value)
{
    emit_from(server, 0, type, code, value);
}

static void command(struct comp_server* server, const char* text)
{
    int a = 0, b = 0, c = 0, d = 0;
    if (sscanf(text, "key %d %d", &a, &b) == 2 || sscanf(text, "button %d %d", &a, &b) == 2)
    {
        emit(server, COMP_EV_KEY, (uint32_t)a, b);
        emit(server, COMP_EV_SYN, COMP_SYN_REPORT, 0);
    }
    else if (sscanf(text, "rel %d %d", &a, &b) == 2)
    {
        emit(server, COMP_EV_REL, COMP_REL_X, a);
        emit(server, COMP_EV_REL, COMP_REL_Y, b);
        emit(server, COMP_EV_SYN, COMP_SYN_REPORT, 0);
    }
    else if (sscanf(text, "wheel %d", &a) == 1)
    {
        emit(server, COMP_EV_REL, COMP_REL_WHEEL, a);
        emit(server, COMP_EV_SYN, COMP_SYN_REPORT, 0);
    }
    else if (sscanf(text, "abs %d %d", &a, &b) == 2 || sscanf(text, "absbutton %d %d %d %d", &a, &b, &c, &d) == 4)
    {
        if (c)
        {
            emit_from(server, 1, COMP_EV_KEY, (uint32_t)c, d);
        }
        emit_from(server, 1, COMP_EV_ABS, COMP_ABS_X, a);
        emit_from(server, 1, COMP_EV_ABS, COMP_ABS_Y, b);
        emit_from(server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0);
    }
    else if (sscanf(text, "abswheel %d", &a) == 1)
    {
        emit_from(server, 1, COMP_EV_REL, COMP_REL_WHEEL, a);
        emit_from(server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0);
    }
    else if (!strcmp(text, "vblank hold"))
    {
        fake.hold = 1;
    }
    else if (!strcmp(text, "vblank go"))
    {
        fake.hold = 0;
        struct fake_event event = {1, fake.sequence};
        if (fake.held && write(fake.events[1], &event, sizeof(event)) != (ssize_t)sizeof(event))
        {
            return;
        }
        fake.held = 0;
    }
    else if (sscanf(text, "withhold %d", &a) == 1)
    {
        if (server->shown)
        {
            comp_selection_withhold(&server->shown->selection, a);
        }
    }
    else if (!strcmp(text, "unplug"))
    {
        comp_seat_input_lost(server, 1, 1, 0);
        emit_from(server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0);
    }
    else if (!strcmp(text, "block-present"))
    {
        block_present = 1;
    }
    else if (sscanf(text, "blank %d", &a) == 1) /* 0: blanking fails from now on */
    {
        fake.lit = !a;
    }
    else if (!strcmp(text, "retire"))
    {
        retiring = 2;
    }
    else if (!strcmp(text, "lose"))
    {
        lose_vblank = 1;
    }
    else if (!strncmp(text, "revoke", 6))
    {
        struct fake_event event = {2, fake.sequence};
        if (write(fake.events[1], &event, sizeof(event)) != (ssize_t)sizeof(event))
        {
            return;
        }
    }
}

static int input_event(int fd, uint32_t mask, void* data)
{
    (void)mask;
    if (line_used >= sizeof(line) - 1)
    {
        line_used = 0; /* an overlong command line is dropped */
    }
    ssize_t count = read(fd, line + line_used, sizeof(line) - 1 - line_used);
    if (count <= 0)
    {
        return 0;
    }
    line_used += (size_t)count;
    line[line_used] = '\0';
    char *start = line, *end;
    while ((end = strchr(start, '\n')))
    {
        *end = '\0';
        command(data, start);
        start = end + 1;
    }
    line_used = strlen(start);
    memmove(line, start, line_used + 1);
    return 0;
}

int backend_open(struct comp_server* server)
{
    unsigned width = 640, height = 480;
    const char* mode = getenv("COMPOSITOR_FAKE_MODE");
    if (mode && sscanf(mode, "%ux%u", &width, &height) != 2)
    {
        return -1;
    }
    if (pipe2(fake.events, O_CLOEXEC | O_NONBLOCK) != 0)
    {
        return -1;
    }
    server->width = width;
    server->modes.count = 2;
    server->modes.sizes[0].width = width;
    server->modes.sizes[0].height = height;
    server->modes.sizes[1].width = 1280;
    server->modes.sizes[1].height = 800;
    server->modes.path = getenv("COMPOSITOR_FAKE_PREFERENCE");
    server->height = height;
    server->pitch = width * 4;
    server->refresh_mhz = 60000;
    server->frame_pixels = calloc((size_t)width * height, 4);
    snprintf(server->output_name, sizeof(server->output_name), "fake-display0");
    if (!server->frame_pixels
        || !(
            fake.sources[0] =
                wl_event_loop_add_fd(server->loop, fake.events[0], WL_EVENT_READABLE, display_event, server)
        ))
    {
        return -1;
    }
    const char* input = getenv("COMPOSITOR_FAKE_INPUT");
    if (input)
    {
        fake.input = open(input, O_RDWR | O_NONBLOCK | O_CLOEXEC); /* RDWR: no EOF between writers */
        if (fake.input < 0
            || !(
                fake.sources[1] = wl_event_loop_add_fd(server->loop, fake.input, WL_EVENT_READABLE, input_event, server)
            ))
        {
            return -1;
        }
        snprintf(server->device_names[0], sizeof(server->device_names[0]), "fake-input0");
        snprintf(server->device_names[1], sizeof(server->device_names[1]), "fake-tablet0");
        server->device_axes[1][0].maximum = server->device_axes[1][1].maximum = 32767;
        server->device_count = 2;
    }
    if (input)
    {
        comp_log(
            "OK_COMPOSITOR input index=0 device=fake-input0 node=fifo capabilities=0x00000007\n"
            "OK_COMPOSITOR input index=1 device=fake-tablet0 node=fifo capabilities=0x0000000f\n"
        );
    }
    return 0;
}

int backend_acquire(struct comp_server* server)
{
    static uint64_t generation;
    const char* busy = getenv("COMPOSITOR_FAKE_BUSY"); /* a file that exists while another process has the lease */
    if (busy && access(busy, F_OK) == 0)
    {
        errno = EBUSY;
        return -1;
    }
    fake.leased = 1;
    server->lease_generation = ++generation;
    comp_log(
        "OK_COMPOSITOR seat lease=pass generation=%llu display=fake-display0 node=/fake/display0 mode=%ux%u "
        "pitch=%u refresh_mhz=60000 inputs=%u\n",
        (unsigned long long)generation,
        server->width,
        server->height,
        server->pitch,
        server->device_count
    );
    return 0;
}

int backend_release(struct comp_server* server)
{
    if (!fake.leased)
    {
        return 0;
    }
    fake.leased = 0;
    fake.held = 0;
    int revoked = server->revoked || fake.revoked;
    comp_log("OK_COMPOSITOR release=%s presents=%u\n", revoked ? "revoked" : "pass", server->presents);
    fake.revoked = 0;
    return revoked;
}

int backend_dark(struct comp_server* server)
{
    (void)server;
    return !fake.leased && !fake.lit;
}

static void dump(const struct comp_server* server)
{
    const char* directory = getenv("COMPOSITOR_FAKE_DUMP");
    if (!directory)
    {
        return;
    }
    char path[512];
    snprintf(path, sizeof(path), "%s/frame-%llu.ppm", directory, (unsigned long long)fake.sequence);
    FILE* file = fopen(path, "wb");
    if (!file)
    {
        return;
    }
    fprintf(file, "P6\n%u %u\n255\n", server->width, server->height);
    for (uint32_t y = 0; y < server->height; ++y)
    {
        for (uint32_t x = 0; x < server->width; ++x)
        {
            uint32_t pixel = server->frame_pixels[(size_t)y * (server->pitch / 4) + x];
            unsigned char rgb[3] = {(unsigned char)(pixel >> 16), (unsigned char)(pixel >> 8), (unsigned char)pixel};
            fwrite(rgb, 1, 3, file);
        }
    }
    fclose(file);
}

int backend_present(struct comp_server* server)
{
    if (!fake.leased)
    {
        errno = EACCES;
        return -1;
    }
    if (retiring)
    {
        --retiring;
        comp_log("OK_FAKE refused frame=%u pending=%d\n", server->frame_serial, server->present_pending);
        errno = EAGAIN;
        return -1;
    }
    if (block_present)
    {
        block_present = 0;
        struct pollfd input = {.fd = fake.input, .events = POLLIN};
        comp_log("OK_FAKE presenting\n");
        if (poll(&input, 1, 10000) <= 0)
        {
            errno = ETIMEDOUT;
            return -1;
        }
    }
    const char* reclaim = getenv("COMPOSITOR_FAKE_RECLAIM");
    if (reclaim && access(reclaim, F_OK) == 0)
    {
        comp_log("OK_FAKE activation=busy\n");
        errno = EBUSY;
        return -1;
    }
    ++fake.sequence;
    dump(server);
    if (fake.hold)
    {
        fake.held = 1;
        comp_log("OK_FAKE held sequence=%u\n", (unsigned)fake.sequence);
        return 0;
    }
    if (lose_vblank)
    {
        lose_vblank = 0;
        return 0;
    }
    struct fake_event event = {1, fake.sequence};
    return write(fake.events[1], &event, sizeof(event)) == (ssize_t)sizeof(event) ? 0 : -1;
}

void backend_close(struct comp_server* server)
{
    for (int index = 0; index < 2; ++index)
    {
        if (fake.sources[index])
        {
            wl_event_source_remove(fake.sources[index]);
        }
    }
    backend_release(server);
    free(server->frame_pixels);
    server->frame_pixels = NULL;
}

int backend_suggestion(struct comp_server* server)
{
    (void)server;
    return -1;
}

int backend_mode(struct comp_server* server, unsigned index)
{
    if (index >= server->modes.count)
    {
        return -1;
    }
    if (index == server->modes.active)
    {
        return 0;
    }
    unsigned w = server->modes.sizes[index].width, h = server->modes.sizes[index].height;
    uint32_t* old = server->frame_pixels;
    uint32_t* pixels = calloc((size_t)w * h, 4);
    if (!pixels || comp_output_resize(server, w, h, w * 4, 60000, pixels))
    {
        free(pixels);
        return -1;
    }
    free(old);
    server->modes.active = index;
    return 0;
}
