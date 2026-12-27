/* One mapped seat buffer. Mode switches keep the old one until the
 * replacement can be drawn to. Closing the descriptor alone frees neither. */
#ifndef OS_SEAT_SCANOUT_H
#define OS_SEAT_SCANOUT_H

#include <ok/uapi/display.h>
#include "present.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <string.h>

struct scanout
{
    struct ok_display_buffer_request buffer;
    uint32_t* pixels;
    uint32_t index;
    int retry_restore;
};

static inline int scanout_info(int fd, struct ok_display_info* info)
{
    memset(info, 0, sizeof(*info));
    info->size = sizeof(*info);
    if (ioctl(fd, OK_DISPLAY_IOC_GET_INFO, info) != 0 || info->version != OK_DISPLAY_UAPI_VERSION
        || info->mode_count > OK_DISPLAY_MAX_MODES || info->active_mode >= info->mode_count)
    {
        return -1;
    }
    info->name[OK_DISPLAY_NAME_CAPACITY - 1] = 0;
    return 0;
}

static inline uint32_t scanout_hint(const struct ok_display_info* info)
{
    if (strcmp(info->name, "virtio-gpu0"))
    {
        return 0;
    }
    int fd = open("/dev/virtio-gpu-size", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return 0;
    }
    uint32_t hint;
    ssize_t n = read(fd, &hint, sizeof(hint));
    close(fd);
    return n == sizeof(hint) && hint < info->mode_count ? hint : 0;
}

static inline int scanout_set(int fd, uint32_t index)
{
    return ioctl(fd, OK_DISPLAY_IOC_SET_MODE, (unsigned long)index);
}

/* An old-resource unref can still own the queue after SET_MODE. */
static inline int scanout_restore(int fd, struct scanout* frame)
{
    int result = scanout_set(fd, frame->index);
    frame->retry_restore = result && present_retryable(errno);
    return result;
}

static inline void scanout_drop(int fd, struct scanout* frame)
{
    if (frame->pixels)
    {
        munmap(frame->pixels, (size_t)frame->buffer.length);
    }
    if (frame->buffer.handle)
    {
        ioctl(fd, OK_DISPLAY_IOC_DESTROY_BUFFER, (unsigned long)frame->buffer.handle);
    }
    memset(frame, 0, sizeof(*frame));
}

static inline int scanout_map(int fd, const struct ok_display_info* info, uint32_t index, struct scanout* frame)
{
    memset(frame, 0, sizeof(*frame));
    frame->index = index;
    struct ok_display_buffer_request* b = &frame->buffer;
    b->size = sizeof(*b);
    b->width = info->modes[index].width;
    b->height = info->modes[index].height;
    b->format = OK_DISPLAY_FORMAT_XRGB8888;
    if (ioctl(fd, OK_DISPLAY_IOC_CREATE_BUFFER, b) != 0)
    {
        return -1;
    }
    void* pixels = mmap(NULL, (size_t)b->length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)b->offset);
    if (pixels == MAP_FAILED)
    {
        int error = errno;
        scanout_drop(fd, frame);
        errno = error;
        return -1;
    }
    frame->pixels = (uint32_t*)pixels;
    return 0;
}
#endif
