/* Fold one mapped tree into its window's premultiplied picture. */
#include "picture.h"

#include <sys/mman.h>

#include <string.h>

static int smaller(int a, int b)
{
    return a < b ? a : b;
}

static int larger(int a, int b)
{
    return a > b ? a : b;
}

gui_rect picture_bounds(struct comp_surface* root)
{
    return picture_bounds_for(root, root->width, root->height);
}

gui_rect picture_bounds_for(struct comp_surface* root, int width, int height)
{
    int x = root->x, y = root->y, right = x + width, bottom = y + height;
    struct comp_subsurface* child;
    wl_list_for_each(child, &root->children, link)
    {
        if (child->surface->mapped)
        {
            gui_rect r = picture_bounds(child->surface);
            x = smaller(x, r.x);
            y = smaller(y, r.y);
            right = larger(right, r.x + r.width);
            bottom = larger(bottom, r.y + r.height);
        }
    }
    return (gui_rect){x, y, right - x, bottom - y};
}

void picture_place(struct picture* picture, gui_rect box)
{
    struct gui_native* native = &picture->native;
    gui_native_configure(native, box.width, box.height, native->serial);
    if (picture->x != box.x || picture->y != box.y)
    {
        picture->x = box.x;
        picture->y = box.y;
        picture_damage(picture, box);
    }
}

void picture_damage(struct picture* picture, gui_rect area)
{
    if (picture->native.failures >= GUI_PRESSURE_LIMIT)
    {
        picture->native.failures = 0;
    }
    area.x -= picture->x;
    area.y -= picture->y;
    gui_native_damage(&picture->native, area);
}

/* A null target measures the same clipped operations before touching the slot. */
static uint64_t compose(struct comp_surface* surface, pixman_image_t* target, gui_rect region, int dx, int dy)
{
    uint64_t bytes = 0;
    struct comp_subsurface* child;
    wl_list_for_each(child, &surface->children, link)
    {
        if (!child->above && child->surface->mapped)
        {
            bytes += compose(child->surface, target, region, dx, dy);
        }
    }
    int x = larger(surface->x, region.x), y = larger(surface->y, region.y);
    int right = smaller(surface->x + surface->width, region.x + region.width);
    int bottom = smaller(surface->y + surface->height, region.y + region.height);
    if (x < right && y < bottom)
    {
        bytes += (uint64_t)(right - x) * (bottom - y) * 4;
        if (target)
        {
            pixman_image_composite32(
                PIXMAN_OP_OVER,
                surface->image,
                NULL,
                target,
                x - surface->x,
                y - surface->y,
                0,
                0,
                x - dx,
                y - dy,
                right - x,
                bottom - y
            );
        }
    }
    wl_list_for_each(child, &surface->children, link)
    {
        if (child->above && child->surface->mapped)
        {
            bytes += compose(child->surface, target, region, dx, dy);
        }
    }
    return bytes;
}

static void unmap_slot(struct picture* picture, unsigned slot)
{
    pixman_image_t* image = picture->slots[slot].image;
    if (image)
    {
        void* pixels = pixman_image_get_data(image);
        pixman_image_unref(image);
        munmap(pixels, (size_t)picture->slots[slot].record.length);
        picture->slots[slot].image = NULL;
    }
}

void picture_finish(struct picture* picture)
{
    for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
    {
        unmap_slot(picture, i);
    }
}

int picture_reclaim(struct picture* picture, int fd, int all)
{
    int freed = 0;
    for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
    {
        if (!picture->native.busy[i] && picture->slots[i].image
            && (all || picture->slots[i].record.width != (unsigned)picture->native.width
                || picture->slots[i].record.height != (unsigned)picture->native.height)
            && !ioctl(fd, OK_WINDOW_IOC_DESTROY_BUFFER, (unsigned long)picture->slots[i].record.buffer))
        {
            unmap_slot(picture, i);
            picture->native.age[i] = (gui_buffer_age){0};
            ++freed;
        }
    }
    return freed;
}

static int prepare_slot(struct picture* picture, int slot, int fd)
{
    struct gui_native* native = &picture->native;
    struct ok_window_buffer* record = &picture->slots[slot].record;
    if (picture->slots[slot].image)
    {
        if ((int)record->width == native->width && (int)record->height == native->height)
        {
            return 0;
        }
        unmap_slot(picture, slot);
        if (ioctl(fd, OK_WINDOW_IOC_DESTROY_BUFFER, (unsigned long)record->buffer))
        {
            return -1;
        }
    }
    struct ok_window_budget space = gui_native_space(fd);
    unsigned room = native->displayed_width ? space.available_pixels : space.pair_pixels;
    if ((unsigned)native->width * native->height > room)
    {
        errno = ENOSPC;
        return -1;
    }
    *record = (struct ok_window_buffer){
        .size = sizeof(*record),
        .window = native->window,
        .width = native->width,
        .height = native->height,
        .format = OK_WINDOW_FORMAT_ARGB8888
    };
    if (ioctl(fd, OK_WINDOW_IOC_CREATE_BUFFER, record))
    {
        return -1;
    }
    void* pixels = mmap(NULL, (size_t)record->length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)record->offset);
    if (pixels == MAP_FAILED)
    {
        int error = errno;
        ioctl(fd, OK_WINDOW_IOC_DESTROY_BUFFER, (unsigned long)record->buffer);
        errno = error;
        return -1;
    }
    picture->slots[slot].image =
        pixman_image_create_bits(PIXMAN_a8r8g8b8, native->width, native->height, pixels, (int)record->pitch);
    if (!picture->slots[slot].image)
    {
        munmap(pixels, (size_t)record->length);
        ioctl(fd, OK_WINDOW_IOC_DESTROY_BUFFER, (unsigned long)record->buffer);
        errno = ENOMEM;
        return -1;
    }
    return 0;
}

int picture_present(struct picture* picture, struct comp_surface* root, int fd, uint32_t now, size_t* used)
{
    struct gui_native* native = &picture->native;
    int slot = gui_native_slot(native);
    if (slot < 0 || gui_native_timeout(native, now) > 0)
    {
        return 0;
    }
    if (prepare_slot(picture, slot, fd))
    {
        return -1;
    }
    gui_buffer_age* age = &native->age[slot];
    pixman_image_t* image = picture->slots[slot].image;
    if (!age->valid)
    {
        gui_damage_add(&age->missed, native->width, native->height, (gui_rect){0, 0, native->width, native->height});
        age->valid = 1;
    }
    uint64_t work = 0;
    for (int i = 0; i < age->missed.count; ++i)
    {
        gui_rect r = age->missed.rects[i];
        work += (uint64_t)r.width * r.height * 4; /* clear */
        r.x += picture->x;
        r.y += picture->y;
        work += compose(root, NULL, r, picture->x, picture->y);
    }
    if (work > BRIDGE_WORK_LIMIT)
    {
        errno = E2BIG;
        return -1;
    }
    if (work > BRIDGE_WORK_LIMIT - *used)
    {
        return PICTURE_DEFERRED;
    }
    *used += (size_t)work;
    for (int i = 0; i < age->missed.count; ++i)
    {
        gui_rect r = age->missed.rects[i];
        uint32_t* data = pixman_image_get_data(image);
        for (int row = r.y; row < r.y + r.height; ++row)
        {
            memset(data + row * (pixman_image_get_stride(image) / 4) + r.x, 0, (size_t)r.width * 4);
        }
        r.x += picture->x;
        r.y += picture->y;
        compose(root, image, r, picture->x, picture->y);
    }
    age->missed.count = 0;
    return gui_native_present(native, fd, slot, picture->slots[slot].record.buffer, now);
}
