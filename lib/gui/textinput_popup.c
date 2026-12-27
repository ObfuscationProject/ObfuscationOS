/* The popup and its parent must have the same window service connection. */
#include "textinput_popup.h"

#include <ok/uapi/window.h>

#include <sys/ioctl.h>
#include <sys/mman.h>

#include <string.h>

#define EDGE OK_THEME_BORDER_WINDOW

void ti_popup_close(struct ti_popup* popup, int windows)
{
    if (popup->window)
    {
        ioctl(windows, OK_WINDOW_IOC_DESTROY_WINDOW, (unsigned long)popup->window);
        popup->window = 0;
    }
}

static void draw(struct ti_popup* popup, gui_canvas* canvas)
{
    gui_fill(canvas, 0, 0, canvas->width, canvas->height, OK_THEME_PAPER_HI);
    const struct ti_reply* page = &popup->page;
    for (unsigned row = 0; row < page->rows; ++row)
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
    gui_frame(canvas, 0, 0, canvas->width, canvas->height, EDGE, OK_THEME_INK);
}

static int present(struct ti_popup* popup, int windows, pid_t peer, const struct ok_window_create* create)
{
    struct ok_window_buffer buffer = {
        .size = sizeof(buffer),
        .window = create->window,
        .width = create->width,
        .height = create->height,
        .format = OK_WINDOW_FORMAT_XRGB8888
    };
    if (ioctl(windows, OK_WINDOW_IOC_CREATE_BUFFER, &buffer) || buffer.length > SIZE_MAX || buffer.pitch % 4
        || buffer.pitch < create->width * 4 || buffer.pitch > OK_WINDOW_MAX_EDGE * 4
        || buffer.length < (uint64_t)buffer.pitch * create->height)
    {
        return 0;
    }
    void* pixels = mmap(NULL, (size_t)buffer.length, PROT_READ | PROT_WRITE, MAP_SHARED, windows, (off_t)buffer.offset);
    if (pixels == MAP_FAILED)
    {
        return 0;
    }
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, (int)create->width, (int)create->height, (int)(buffer.pitch / 4));
    draw(popup, &canvas);
    munmap(pixels, (size_t)buffer.length);
    struct ok_window_present picture = {.size = sizeof(picture), .window = create->window, .buffer = buffer.buffer};
    return ti_current(windows, create->parent, popup->page.tag.field, peer)
           && !ioctl(windows, OK_WINDOW_IOC_PRESENT, &picture);
}

static int clamp(int64_t value, int limit)
{
    return value < 0 || limit < 0 ? 0 : value > limit ? limit : (int)value;
}

void ti_popup_show(
    struct ti_popup* popup,
    int windows,
    pid_t peer,
    int width,
    int height,
    const gui_text_state* caret,
    const struct ti_reply* reply
)
{
    if (!reply->rows || width <= 0 || height <= 0)
    {
        ti_popup_close(popup, windows);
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
    int wide = popup->width;
    if (reply != &popup->page)
    {
        wide = 128;
        for (unsigned i = 0; i < reply->rows; ++i)
        {
            const char* word = reply->candidates[i];
            int size = gui_text_width(popup->fonts, word, strlen(word)) + 42;
            if (size > wide)
            {
                wide = size > 560 ? 560 : size;
            }
        }
    }
    int high = (int)reply->rows * popup->step + 2 * EDGE;
    int x = clamp(caret->x, width - wide);
    int64_t below = (int64_t)caret->y + caret->height;
    int y = clamp(below > height - high && caret->y >= high ? (int64_t)caret->y - high : below, height - high);
    if (popup->window && reply == &popup->page && x == popup->x && y == popup->y)
    {
        return;
    }
    /* A new window number keeps an old click from selecting a different row. */
    ti_popup_close(popup, windows);
    popup->page = *reply;
    popup->x = x;
    popup->y = y;
    popup->width = wide;
    struct ok_window_create create = {
        .size = sizeof(create),
        .kind = OK_WINDOW_KIND_POPUP,
        .parent = reply->tag.window,
        .width = (uint32_t)wide,
        .height = (uint32_t)high,
        .x = x,
        .y = y
    };
    if (!ioctl(windows, OK_WINDOW_IOC_CREATE_WINDOW, &create))
    {
        popup->window = create.window;
        if (!present(popup, windows, peer, &create))
        {
            ti_popup_close(popup, windows);
        }
    }
}
