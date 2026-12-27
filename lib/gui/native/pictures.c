/* FRAME paces drawing. Only BUFFER_RELEASED returns a picture for writing. */
#include "window.h"

#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

static int retire(gui_window* window, struct picture* picture)
{
    int result;
    do
    {
        result = ioctl(window->fd, OK_WINDOW_IOC_DESTROY_BUFFER, (unsigned long)picture->number);
    } while (result < 0 && errno == EINTR);
    if (result < 0)
    {
        return -1;
    }
    if (picture->length)
    {
        munmap(picture->canvas.pixels, picture->length);
    }
    *picture = (struct picture){0};
    return 0;
}

static int allocate(gui_window* window, struct picture* picture)
{
    struct ok_window_buffer request = {
        .size = sizeof(request),
        .window = window->number,
        .width = window->width,
        .height = window->height,
        .format = OK_WINDOW_FORMAT_XRGB8888
    };
    if (native_request(window, OK_WINDOW_IOC_CREATE_BUFFER, &request) < 0)
    {
        return -1;
    }
    picture->number = request.buffer;
    if (!request.buffer || request.pitch % 4 || request.pitch < request.width * 4
        || request.length < (uint64_t)request.pitch * request.height || request.length > SIZE_MAX
        || request.offset > UINT32_MAX)
    {
        errno = EPROTO;
        return -1;
    }
    void* pixels =
        mmap(NULL, (size_t)request.length, PROT_READ | PROT_WRITE, MAP_SHARED, window->fd, (off_t)request.offset);
    if (pixels == MAP_FAILED)
    {
        return -1;
    }
    picture->length = (size_t)request.length;
    gui_canvas_init(&picture->canvas, pixels, window->width, window->height, request.pitch / 4);
    return 0;
}

int native_draw(gui_window* window)
{
    if (window->retry_ms && gui_now_ms() < window->retry_at)
    {
        return 0;
    }
    struct picture* picture = NULL;
    for (unsigned i = 0; i < 2; ++i)
    {
        struct picture* each = &window->pictures[i];
        if (!each->busy)
        {
            picture = each;
            break;
        }
    }
    if (!picture)
    {
        return 0; /* Keep the redraw until a release. */
    }
    if (picture->number && (picture->canvas.width != window->width || picture->canvas.height != window->height))
    {
        if (retire(window, picture) < 0)
        {
            return -1;
        }
    }
    if (!picture->number && allocate(window, picture) < 0)
    {
        int error = errno;
        /* Creation may have succeeded before validation or mapping failed. */
        if (picture->number && retire(window, picture) < 0)
        {
            return -1;
        }
        if (error != ENOMEM && error != ENOSPC)
        {
            errno = error;
            return -1;
        }
        if (window->retry_ms < 512)
        {
            window->retry_ms = window->retry_ms ? 2 * window->retry_ms : 16;
        }
        window->retry_at = gui_now_ms() + window->retry_ms;
        return 0;
    }
    window->retry_ms = 0;
    gui_canvas canvas = picture->canvas;
    window->redraw = 0;
    gui_fill(&canvas, 0, 0, canvas.width, canvas.height, GUI_CANVAS_BG);
    if (window->handlers.draw)
    {
        window->handlers.draw(window->user, &canvas);
    }
    if (window->quit)
    {
        return 0;
    }
    window->digest = gui_canvas_digest(&picture->canvas);
    struct ok_window_present present =
        {.size = sizeof(present), .window = window->number, .buffer = picture->number, .serial = window->configure};
    if (native_request(window, OK_WINDOW_IOC_PRESENT, &present) < 0)
    {
        return -1;
    }
    picture->busy = 1;
    window->pending = 1;
    return 0;
}

void native_release(gui_window* window, uint32_t number)
{
    for (unsigned i = 0; i < 2; ++i)
    {
        if (window->pictures[i].number == number)
        {
            window->pictures[i].busy = 0;
        }
    }
}

void native_unmap(gui_window* window)
{
    /* DESTROY_WINDOW retires even the picture still on screen. */
    for (unsigned i = 0; i < 2; ++i)
    {
        struct picture* picture = &window->pictures[i];
        if (picture->length)
        {
            munmap(picture->canvas.pixels, picture->length);
        }
    }
}
