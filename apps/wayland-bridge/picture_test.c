/* An independent screen updated only by the rectangles in PRESENT. */
#define _GNU_SOURCE
#include "picture.h"

#include <sys/mman.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static struct ok_window_buffer buffers[4];
static struct ok_window_present last;
static int refuse;
static uint32_t screen[32][32];

int __wrap_ioctl(int fd, unsigned long op, ...)
{
    va_list ap;
    va_start(ap, op);
    if (op == OK_WINDOW_IOC_GET_BUDGET)
    {
        struct ok_window_budget* b = va_arg(ap, struct ok_window_budget*);
        b->available_pixels = b->pair_pixels = b->max_pixels = 65536;
    }
    else if (op == OK_WINDOW_IOC_CREATE_BUFFER)
    {
        struct ok_window_buffer* b = va_arg(ap, struct ok_window_buffer*);
        unsigned id = 1;
        while (id <= 3 && buffers[id].buffer)
        {
            ++id;
        }
        assert(id <= 3 && b->window == 42 && b->size == sizeof(*b) && b->format == OK_WINDOW_FORMAT_ARGB8888);
        b->buffer = id;
        b->pitch = 128;
        b->length = 4096;
        b->offset = id * 4096;
        buffers[id] = *b;
    }
    else if (op == OK_WINDOW_IOC_DESTROY_BUFFER)
    {
        unsigned long id = va_arg(ap, unsigned long);
        assert(id <= 3 && id != last.buffer && buffers[id].buffer);
        buffers[id].buffer = 0;
    }
    else
    {
        assert(op == OK_WINDOW_IOC_PRESENT);
        struct ok_window_present* p = va_arg(ap, struct ok_window_present*);
        assert(p->window == 42 && p->size == sizeof(*p) && p->buffer != last.buffer && p->damage_count <= 16);
        if (refuse)
        {
            errno = refuse;
            va_end(ap);
            return -1;
        }
        last = *p;
        struct ok_window_buffer b = buffers[p->buffer];
        uint32_t pixels[32][32];
        assert(pread(fd, pixels, sizeof(pixels), b.offset) == sizeof(pixels));
        for (unsigned i = 0; i < (p->damage_count ? p->damage_count : 1); ++i)
        {
            struct ok_window_rectangle r =
                p->damage_count ? p->damage[i] : (struct ok_window_rectangle){0, 0, b.width, b.height};
            assert(r.width && r.height && r.x + r.width <= b.width && r.y + r.height <= b.height);
            for (unsigned y = r.y; y < r.y + r.height; ++y)
            {
                memcpy(screen[y] + r.x, pixels[y] + r.x, r.width * 4);
            }
        }
        for (unsigned y = 0; y < b.height; ++y)
        {
            assert(!memcmp(screen[y], pixels[y], b.width * 4));
        }
    }
    va_end(ap);
    return 0;
}

static unsigned seed = 7811;

static unsigned next(unsigned range)
{
    seed = seed * 1664525 + 1013904223;
    return (seed >> 8) % range;
}

static void damage_child(struct picture* p, struct comp_surface* child)
{
    if (child->mapped)
    {
        picture_damage(p, (gui_rect){child->x, child->y, child->width, child->height});
    }
}

int main(void)
{
    int fd = memfd_create("test", MFD_CLOEXEC);
    assert(fd >= 0 && !ftruncate(fd, 16384));
    struct picture p = {.native.window = 42};
    uint32_t base[12][16] = {0}, tile[5][7] = {0};
    struct comp_surface root = {
        .mapped = 1,
        .width = 16,
        .height = 12,
        .image = pixman_image_create_bits(PIXMAN_x8r8g8b8, 16, 12, &base[0][0], 64)
    };
    struct comp_surface child = {
        .mapped = 1,
        .width = 7,
        .height = 5,
        .image = pixman_image_create_bits(PIXMAN_a8r8g8b8, 7, 5, &tile[0][0], 28)
    };
    struct comp_subsurface sub = {.surface = &child, .parent = &root, .above = 1};
    wl_list_init(&root.children);
    wl_list_init(&child.children);
    wl_list_insert(&root.children, &sub.link);
    gui_rect box = picture_bounds(&root);
    picture_place(&p, box);
    uint32_t now = UINT32_MAX - 10;
    for (int step = 0; step < 5000; ++step)
    {
        if (step > 2 && !next(4))
        {
            damage_child(&p, &child);
            child.x = (int)next(22) - 5;
            child.y = (int)next(17) - 4;
            child.mapped = next(4) != 0;
            sub.above = next(2);
            damage_child(&p, &child);
            box = picture_bounds(&root);
            if (next(2))
            {
                box = (gui_rect){(int)next(3), 1, 13, 10};
            }
            picture_place(&p, box);
        }
        if (step > 2 && child.mapped && next(2))
        {
            int x = next(7), y = next(5);
            tile[y][x] = next(2) ? 0x80800000 : 0xff123456;
            picture_damage(&p, (gui_rect){child.x + x, child.y + y, 1, 1});
        }
        int x = 3 + next(10), y = 2 + next(8);
        base[y][x] = next(256);
        picture_damage(&p, (gui_rect){x, y, 1, 1});
        unsigned old = last.buffer;
        size_t work = 0;
        if (!step)
        {
            work = BRIDGE_WORK_LIMIT - 16 * 12 * 4;
            assert(picture_present(&p, &root, fd, now, &work) == PICTURE_DEFERRED);
            assert(work == BRIDGE_WORK_LIMIT - 16 * 12 * 4 && !last.buffer);
            work = 0;
        }
        if (!step || !next(8))
        {
            refuse = EAGAIN;
            assert(!picture_present(&p, &root, fd, now, &work));
            refuse = 0;
            assert(!picture_present(&p, &root, fd, now + 24, &work));
            now += 25;
        }
        assert(picture_present(&p, &root, fd, now, &work) == 1);
        if (!step)
        {
            /* Clear, root, overlapping child. Retry reuses the painted slot. */
            assert(work == (2 * 16 * 12 + 7 * 5) * 4);
        }
        if (step == 2)
        {
            assert(last.damage_count == 1 && last.damage[0].width == 1 && last.damage[0].height == 1);
        }
        for (int j = 0; j < box.height; ++j)
        {
            for (int i = 0; i < box.width; ++i)
            {
                int a = i + box.x, b = j + box.y, tx = a - child.x, ty = b - child.y;
                int inside = a >= 0 && a < 16 && b >= 0 && b < 12;
                uint32_t want = inside ? 0xff000000 | base[b][a] : 0;
                if (child.mapped && (sub.above || !inside) && tx >= 0 && tx < 7 && ty >= 0 && ty < 5)
                {
                    uint32_t top = tile[ty][tx];
                    want = top == 0x80800000 && inside ? 0xff800000 | ((want & 255) * 127 + 127) / 255
                           : top                       ? top
                                                       : want;
                }
                assert(screen[j][i] == want);
            }
        }
        if (old)
        {
            gui_native_event(
                &p.native,
                &(struct ok_window_event){.type = OK_WINDOW_EVENT_BUFFER_RELEASED, .window = 42, .values = {(int)old}}
            );
            assert(p.native.waiting);
            int changed = buffers[old].width != (unsigned)box.width || buffers[old].height != (unsigned)box.height;
            picture_reclaim(&p, fd, 0);
            assert((buffers[old].buffer == 0) == changed && buffers[last.buffer].buffer);
        }
        assert(
            gui_native_event(&p.native, &(struct ok_window_event){.type = OK_WINDOW_EVENT_FRAME, .window = 42})
            == GUI_NATIVE_FRAME
        );
    }
    picture_finish(&p);
    pixman_image_unref(child.image);
    pixman_image_unref(root.image);
    close(fd);
    puts("picture: 5000 native updates passed");
}
