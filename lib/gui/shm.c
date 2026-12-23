/* okgui wl_shm buffers and the clock of the Wayland clients (wayland.h). */
#define _GNU_SOURCE
#include "wayland.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <string.h>

uint64_t gui_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}

static void buffer_release(void* data, struct wl_buffer* buffer)
{
    (void)buffer;
    ((struct gui_shm_buffer*)data)->busy = 0;
}

static const struct wl_buffer_listener buffer_listener = {.release = buffer_release};

int gui_shm_create(struct gui_shm* pool, struct wl_shm* shm, int width, int height, int count, uint32_t format)
{
    size_t stride = (size_t)width * 4, size = stride * (size_t)height;
    memset(pool, 0, sizeof(*pool));
    size_t total = (size * (size_t)count + 4095u) & ~(size_t)4095u;
    int fd = memfd_create("okgui-shm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0)
    {
        return -1;
    }
    if (ftruncate(fd, (off_t)total) != 0 || fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW) != 0)
    {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    pool->data = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pool->data == MAP_FAILED)
    {
        int saved = errno;
        pool->data = NULL;
        close(fd);
        errno = saved;
        return -1;
    }
    pool->size = total;
    struct wl_shm_pool* shared = wl_shm_create_pool(shm, fd, (int32_t)total);
    for (int index = 0; index < count; ++index)
    {
        struct gui_shm_buffer* buffer = &pool->buffers[index];
        buffer->pixels = (uint32_t*)pool->data + (size / 4) * (size_t)index;
        buffer->buffer =
            wl_shm_pool_create_buffer(shared, (int32_t)(size * (size_t)index), width, height, (int32_t)stride, format);
        wl_buffer_add_listener(buffer->buffer, &buffer_listener, buffer);
    }
    wl_shm_pool_destroy(shared);
    close(fd);
    return 0;
}

void gui_shm_destroy(struct gui_shm* pool)
{
    for (int index = 0; index < 2; ++index)
    {
        if (pool->buffers[index].buffer)
        {
            wl_buffer_destroy(pool->buffers[index].buffer);
        }
    }
    if (pool->data)
    {
        munmap(pool->data, pool->size);
    }
    memset(pool, 0, sizeof(*pool));
}

struct gui_shm_buffer* gui_shm_idle(struct gui_shm* pool)
{
    for (int index = 0; index < 2; ++index)
    {
        if (pool->buffers[index].buffer && !pool->buffers[index].busy)
        {
            return &pool->buffers[index];
        }
    }
    return NULL;
}
