/* Candidate pages belong to the engine. Queue actions against the displayed page. */
#include "textinput_popup.h"

#ifndef OK_IME_HEADLESS
#include <ok/uapi/input.h>
#include "native.h"

#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <string.h>

#define EDGE OK_THEME_BORDER_WINDOW

static void destroy(struct ti_page* page, int windows)
{
    if (page->window)
    {
        ioctl(windows, OK_WINDOW_IOC_DESTROY_WINDOW, (unsigned long)page->window);
        *page = (struct ti_page){0};
    }
}

void ti_popup_close(struct ti_popup* popup, int windows)
{
    destroy(&popup->live, windows);
    popup->retry = popup->delay = 0;
    popup->redraw = popup->visible = popup->waiting = popup->failures = 0;
}

static void draw(struct ti_popup* popup, gui_canvas* canvas)
{
    gui_fill(canvas, 0, 0, canvas->width, canvas->height, OK_THEME_PAPER_HI);
    const struct ti_reply* page = &popup->page;
    for (unsigned row = 0; row < (unsigned)popup->rows; ++row)
    {
        int y = EDGE + (int)row * popup->step;
        int baseline = y + 3 + gui_fontset_ascent(popup->fonts);
        int here = row == page->selected;
        if (here)
        {
            gui_fill(canvas, EDGE, y, canvas->width - 2 * EDGE, popup->step, OK_THEME_INK);
        }
        char number = (char)('1' + row);
        gui_draw_text(canvas, popup->fonts, 10, baseline, &number, 1, here ? OK_THEME_GAMBOGE : OK_THEME_CINNABAR);
        const char* word = page->candidates[row];
        gui_draw_text(canvas, popup->fonts, 30, baseline, word, strlen(word), here ? OK_THEME_PAPER_HI : OK_THEME_TEXT);
    }
    /* Give rows priority if the service shortened the window. */
    int top = EDGE + popup->rows * popup->step;
    if (top + popup->step <= canvas->height - EDGE)
    {
        int baseline = top + 3 + gui_fontset_ascent(popup->fonts);
        gui_fill(canvas, EDGE, top, canvas->width - 2 * EDGE, popup->step, OK_THEME_AGED);
        gui_draw_text(canvas, popup->fonts, 10, baseline, "-", 1, OK_THEME_MUTED_ON_AGED);
        size_t length = strlen(popup->status);
        int x = (canvas->width - gui_text_width(popup->fonts, popup->status, length)) / 2;
        gui_draw_text(canvas, popup->fonts, x, baseline, popup->status, length, OK_THEME_MUTED_ON_AGED);
        gui_draw_text(canvas, popup->fonts, canvas->width - 21, baseline, "=", 1, OK_THEME_MUTED_ON_AGED);
    }
    gui_frame(canvas, 0, 0, canvas->width, canvas->height, EDGE, OK_THEME_INK);
}

int ti_popup_timeout(const struct ti_popup* p, int timeout)
{
    if (p->retry && p->redraw)
    {
        int64_t wait = p->retry - ti_now();
        if (wait <= 0)
        {
            return 0;
        }
        if (wait < timeout || timeout < 0)
        {
            return (int)wait;
        }
    }
    return timeout;
}

static void retry(struct ti_popup* p, int error)
{
    if ((error == ENOSPC || error == ENOMEM) && ++p->failures >= GUI_PRESSURE_LIMIT)
    {
        return;
    }
    if (error == EAGAIN || error == EINTR || error == ENOSPC || error == ENOMEM || error == EBUSY)
    {
        p->delay = p->delay == 0 ? 16 : p->delay < 256 ? p->delay * 2 : 256;
        p->retry = ti_now() + p->delay;
    }
    else
    {
        p->redraw = 0;
    }
}

void ti_popup_draw(struct ti_popup* popup, int windows)
{
    if (popup->waiting || popup->failures >= GUI_PRESSURE_LIMIT || !popup->redraw || !popup->live.window
        || (popup->retry && ti_now() < popup->retry))
    {
        return;
    }
    popup->retry = 0;
    unsigned i = 0;
    while (i < OK_WINDOW_MAX_BUFFERS && popup->live.buffers[i])
    {
        ++i;
    }
    if (i == OK_WINDOW_MAX_BUFFERS)
    {
        return;
    }
    struct ok_window_budget space = gui_native_space(windows);
    unsigned area = popup->width * popup->height;
    int service = space.service_pixels >= area;
    if (!service && area > space.available_pixels)
    {
        retry(popup, ENOSPC);
        return;
    }
    struct ok_window_buffer b = {
        .flags = service ? OK_WINDOW_BUFFER_SERVICE : 0,
        .size = sizeof(b),
        .window = popup->live.window,
        .width = (uint32_t)popup->width,
        .height = (uint32_t)popup->height,
        .format = OK_WINDOW_FORMAT_XRGB8888
    };
    if (ioctl(windows, OK_WINDOW_IOC_CREATE_BUFFER, &b))
    {
        if (errno == EOVERFLOW && b.width * b.height > 1)
        {
            gui_native_fit(&popup->width, &popup->height, gui_native_overflow(windows, b.width * b.height));
            int rows = (popup->height - 2 * EDGE) / popup->step;
            if (rows < popup->rows)
            {
                popup->rows = rows;
            }
            retry(popup, EAGAIN);
        }
        else
        {
            retry(popup, errno);
        }
        return;
    }
    errno = EPROTO;
    if (b.length <= SIZE_MAX && !(b.pitch % 4) && b.pitch >= b.width * 4 && b.pitch <= OK_WINDOW_MAX_EDGE * 4
        && b.length >= (uint64_t)b.pitch * b.height)
    {
        void* pixels = mmap(NULL, (size_t)b.length, PROT_READ | PROT_WRITE, MAP_SHARED, windows, (off_t)b.offset);
        if (pixels != MAP_FAILED)
        {
            gui_canvas canvas;
            gui_canvas_init(&canvas, pixels, popup->width, popup->height, (int)(b.pitch / 4));
            draw(popup, &canvas);
            munmap(pixels, (size_t)b.length);
            struct ok_window_present present =
                {.size = sizeof(present), .window = b.window, .buffer = b.buffer, .serial = popup->serial};
            if (!ioctl(windows, OK_WINDOW_IOC_PRESENT, &present))
            {
                popup->live.buffers[i] = b.buffer;
                popup->failures = 0;
                popup->waiting = popup->visible = 1;
                popup->hit_width = popup->width;
                popup->hit_height = popup->height;
                popup->hit_rows = popup->rows;
                popup->delay = popup->redraw = 0;
                return;
            }
        }
    }
    retry(popup, errno);
    ioctl(windows, OK_WINDOW_IOC_DESTROY_BUFFER, (unsigned long)b.buffer);
}

void ti_popup_show(struct ti_popup* popup, int windows, const struct ti_reply* reply, const char* status)
{
    if (strlen(status) >= sizeof(popup->status))
    {
        ti_popup_close(popup, windows);
        return;
    }
    const struct ti_reply* old = &popup->page;
    if (popup->live.window && !strcmp(popup->status, status) && old->tag.field == reply->tag.field
        && old->rows == reply->rows && old->selected == reply->selected && !strcmp(old->preedit, reply->preedit)
        && !memcmp(old->candidates, reply->candidates, reply->rows * TI_CANDIDATE))
    {
        return;
    }
    ti_popup_close(popup, windows);
    if (!reply->rows)
    {
        return;
    }
    if (!popup->fonts)
    {
        popup->fonts = gui_open_ui_fonts(NULL, 17);
        if (!popup->fonts)
        {
            return;
        }
        popup->step = gui_fontset_line_height(popup->fonts) + 6;
    }
    int wide = gui_text_width(popup->fonts, status, strlen(status)) + 64;
    if (wide < 128)
    {
        wide = 128;
    }
    for (unsigned i = 0; i < reply->rows; ++i)
    {
        const char* word = reply->candidates[i];
        int size = gui_text_width(popup->fonts, word, strlen(word)) + 42;
        if (size > wide)
        {
            wide = size > 560 ? 560 : size;
        }
    }
    int high = (reply->rows + 1) * popup->step + 2 * EDGE;
    struct ok_window_budget space = gui_native_space(windows);
    gui_native_fit(&wide, &high, space.service_pixels > space.max_pixels ? space.service_pixels : space.max_pixels);
    if (wide <= 2 * EDGE || high < popup->step + 2 * EDGE)
    {
        return;
    }
    struct ok_window_create create = {
        .size = sizeof(create),
        .kind = OK_WINDOW_KIND_CANDIDATE,
        .field = reply->tag.field,
        .width = (uint32_t)wide,
        .height = (uint32_t)high
    };
    if (!ioctl(windows, OK_WINDOW_IOC_CREATE_WINDOW, &create))
    {
        ++popup->generation;
        popup->live.window = create.window;
        popup->page = *reply;
        strcpy(popup->status, status);
    }
}

static void release(struct ti_page* page, int windows, uint32_t buffer)
{
    for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
    {
        if (buffer && page->buffers[i] == buffer)
        {
            ioctl(windows, OK_WINDOW_IOC_DESTROY_BUFFER, (unsigned long)buffer);
            page->buffers[i] = 0;
        }
    }
}

int ti_popup_event(struct ti_popup* p, int windows, const ti_event* e)
{
    if (!e->window)
    {
        return 0;
    }
    if (e->type == OK_WINDOW_EVENT_BUFFER_RELEASED)
    {
        if (e->window == p->live.window)
        {
            p->retry = p->failures = 0;
            release(&p->live, windows, e->values[0]);
        }
        return 0;
    }
    if (e->window != p->live.window)
    {
        return 0;
    }
    const int32_t* v = e->values;
    if (e->type == OK_WINDOW_EVENT_DISMISSED)
    {
        ti_popup_close(p, windows);
    }
    else if (e->type == OK_WINDOW_EVENT_FRAME)
    {
        p->waiting = 0;
    }
    else if (e->type == OK_WINDOW_EVENT_CONFIGURE)
    {
        if (v[0] < p->hit_width || v[1] < p->hit_height)
        {
            p->visible = 0;
        }
        p->retry = p->redraw = p->failures = 0;
        if (v[0] > 0 && v[1] > 0 && v[0] <= (int)OK_WINDOW_MAX_EDGE && v[1] <= (int)OK_WINDOW_MAX_EDGE)
        {
            p->width = v[0];
            p->height = v[1];
            p->serial = e->serial;
            p->rows = (v[1] - 2 * EDGE) / p->step;
            if (p->rows > (int)p->page.rows)
            {
                p->rows = (int)p->page.rows;
            }
            p->redraw = 1;
        }
    }
    else if (
        p->visible && e->type == OK_WINDOW_EVENT_BUTTON && v[0] == OK_INPUT_BTN_LEFT && v[1] && v[2] >= EDGE
        && v[2] < p->hit_width - EDGE && v[3] >= EDGE && v[3] < p->hit_height - EDGE
    )
    {
        int row = (v[3] - EDGE) / p->step;
        if (row < p->hit_rows)
        {
            return row + 1;
        }
        if (row == p->hit_rows && (row + 1) * p->step + 2 * EDGE <= p->hit_height)
        {
            return v[2] < 26 ? -1 : v[2] >= p->hit_width - 26 ? -2 : 0;
        }
    }
    else if (p->visible && e->type == OK_WINDOW_EVENT_WHEEL && v[0])
    {
        return v[0] > 0 ? -1 : -2;
    }
    return 0;
}
#endif
