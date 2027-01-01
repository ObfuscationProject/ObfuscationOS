#include <ok/uapi/input.h>
#include "native_ime_dict.h"

#include <errno.h>
#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct ime_service service;
static uint32_t id = 100, picture;
static int pressure, reuse;
static int wide, high, opened, presented, returned, destroyed;
static uint32_t configure;
static FILE* file;

/* The engine's share holds two pictures that fit together. */
static uint32_t share_left(void)
{
    int held = 0;
    for (unsigned i = 0; i < OK_WINDOW_MAX_BUFFERS; ++i)
    {
        held += service.popup.live.buffers[i] != 0;
    }
    return held < 2 ? 32768 : 0;
}

int __wrap_ioctl(int fd, unsigned long op, ...)
{
    assert(fd == fileno(file));
    va_list args;
    va_start(args, op);
    switch (op)
    {
        case OK_WINDOW_IOC_GET_BUDGET:
        {
            struct ok_window_budget* b = va_arg(args, struct ok_window_budget*);
            assert(b->size == sizeof(*b));
            b->available_pixels = b->pair_pixels = b->max_pixels = 65536;
            b->service_pixels = share_left();
            break;
        }
        case OK_WINDOW_IOC_CREATE_WINDOW:
        {
            struct ok_window_create* c = va_arg(args, struct ok_window_create*);
            assert(
                c->kind == OK_WINDOW_KIND_CANDIDATE && c->field == service.active && !c->parent && !c->serial
                && !c->flags && !c->x && !c->y
            );
            assert(c->width >= 128);
            c->window = reuse ? id : ++id;
            break;
        }
        case OK_WINDOW_IOC_CREATE_BUFFER:
        {
            struct ok_window_buffer* b = va_arg(args, struct ok_window_buffer*);
            assert(b->window == id && (int)b->width == wide && (int)b->height == high);
            assert(b->flags == (share_left() ? OK_WINDOW_BUFFER_SERVICE : 0));
            if (pressure)
            {
                va_end(args);
                errno = pressure;
                pressure = 0;
                return -1;
            }
            b->buffer = ++picture;
            b->pitch = wide * 4 + 8;
            b->length = (uint64_t)high * b->pitch;
            assert(!ftruncate(fd, (off_t)b->length));
            break;
        }
        case OK_WINDOW_IOC_PRESENT:
        {
            struct ok_window_present* p = va_arg(args, struct ok_window_present*);
            assert(p->serial == configure && p->buffer == picture && p->window == id);
            uint32_t pixel;
            assert(pread(fd, &pixel, sizeof(pixel), 0) == sizeof(pixel) && pixel == OK_THEME_INK);
            ++presented;
            break;
        }
        case OK_WINDOW_IOC_DESTROY_WINDOW:
            assert(va_arg(args, unsigned long) <= id);
            ++destroyed;
            break;
        case OK_WINDOW_IOC_DESTROY_BUFFER:
            assert(va_arg(args, unsigned long) <= picture);
            ++returned;
            break;
        default:
            abort();
    }
    va_end(args);
    return 0;
}

gui_fontset* gui_open_ui_fonts(const char* path, int size)
{
    assert(!path && size == 17);
    ++opened;
    return (gui_fontset*)&service;
}

int gui_fontset_line_height(const gui_fontset* fonts)
{
    (void)fonts;
    return 20;
}

int gui_fontset_ascent(const gui_fontset* fonts)
{
    (void)fonts;
    return 16;
}

int gui_text_width(gui_fontset* fonts, const char* text, size_t n)
{
    (void)fonts;
    assert(text && n);
    return (int)n * 8;
}

int gui_draw_text(gui_canvas* c, gui_fontset* fonts, int x, int y, const char* text, size_t n, uint32_t rgb)
{
    gui_fill(c, x, y, 1, 1, rgb);
    return gui_text_width(fonts, text, n);
}

int ti_current(int fd, uint32_t window, uint64_t field, pid_t peer)
{
    return fd == service.windows && window == 5 && field == service.active && peer == 70;
}

int ti_return(int fd, uint64_t field, uint32_t serial, uint32_t action)
{
    (void)fd;
    (void)field;
    (void)serial;
    (void)action;
    abort();
}

static void send_event(unsigned type, unsigned window, int a, int b, int x, int y)
{
    ti_event e = {.size = sizeof(e), .type = type, .window = window, .serial = ++configure, .values = {a, b, x, y}};
    assert(ime_event(&service, &e));
}

int main(void)
{
    const char* dir = getenv("XDG_RUNTIME_DIR");
    char path[1024];
    snprintf(path, sizeof(path), "%s/candidate", dir);
    file = fopen(path, "w+");
    assert(file);
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    ime_learn learn;
    assert(!ime_learn_init(&learn) && !ime_engine_init(&service.engine, &dictionary, &learn));
    service.windows = fileno(file);
    service.active = UINT64_MAX;
    service.window = 5;
    service.engine.chinese = 1;
    struct ime_stream owner = {.peer = 70, .fd = pair[1]};
    service.owner = &owner;
    service.ready = 1;
    struct ti_request* r = &service.context;
    r->tag = (struct ti_tag){TI_VERSION, 5, service.active, 1, sizeof(*r), 0, TI_CONTEXT_READY};
    struct ti_popup* p = &service.popup;
    struct ti_reply page;
    ime_answer(&service.engine, r, (gui_key){.sym = GUI_KEY_CHAR, .pressed = 1, .utf8 = "n"}, &page);
    ime_answer(&service.engine, r, (gui_key){.sym = GUI_KEY_CHAR, .pressed = 1, .utf8 = "i"}, &page);
    assert(page.rows);
    ti_popup_show(p, service.windows, &page, "1/1");
    assert(!presented);
    send_event(OK_WINDOW_EVENT_CONFIGURE, id, wide = 60, high = 35, 0, 0);
    ti_popup_draw(p, service.windows);
    assert(presented == 1);
    send_event(OK_WINDOW_EVENT_CONFIGURE, id, wide, high, 12, 13);
    ti_popup_draw(p, service.windows);
    assert(presented == 1 && p->redraw);
    send_event(OK_WINDOW_EVENT_FRAME, id, 0, 0, 0, 0);
    pressure = ENOMEM;
    ti_popup_draw(p, service.windows);
    assert(p->visible && p->redraw && presented == 1);
    assert(ti_popup_timeout(p, 2000) <= 16);
    p->retry = 1;
    pressure = ENOSPC;
    ti_popup_draw(p, service.windows);
    assert(p->delay == 32 && p->redraw);
    pressure = EOVERFLOW;
    p->retry = 1;
    ti_popup_draw(p, service.windows);
    assert(p->redraw && p->width * p->height <= wide * high / 2 && !p->rows && p->hit_rows == 1);
    send_event(OK_WINDOW_EVENT_CONFIGURE, id, wide = 50, high = 33, 0, 0);
    ti_popup_draw(p, service.windows);
    assert(presented == 2 && !returned);
    send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, id, 1, 0, 0, 0);
    send_event(OK_WINDOW_EVENT_DISMISSED, id, 0, 0, 0, 0);
    assert(returned == 1 && destroyed == 1 && !p->live.window && ime_engine_composing(&service.engine));
    send_event(OK_WINDOW_EVENT_BUFFER_RELEASED, id, 2, 0, 0, 0);
    assert(destroyed == 1 && returned == 1);
    ti_popup_show(p, service.windows, &page, "1/1");
    send_event(OK_WINDOW_EVENT_CONFIGURE, id, wide = 128, high = 60, 0, 0);
    ti_popup_draw(p, service.windows);
    assert(opened == 1 && presented == 3);
    ti_event footer = {.type = OK_WINDOW_EVENT_BUTTON, .window = id, .values = {OK_INPUT_BTN_LEFT, 1, 10, 40}};
    assert(ti_popup_event(p, service.windows, &footer) == -1);
    footer.values[2] = 64;
    assert(!ti_popup_event(p, service.windows, &footer));
    footer.values[2] = 117;
    assert(ti_popup_event(p, service.windows, &footer) == -2);
    send_event(OK_WINDOW_EVENT_BUTTON, id - 1, OK_INPUT_BTN_LEFT, 1, 10, 10);
    send_event(OK_WINDOW_EVENT_BUTTON, id, OK_INPUT_BTN_LEFT, 1, 140, 10);
    assert(ime_engine_composing(&service.engine));
    service.ready = 0;
    service.proposal = page;
    service.proposal.tag.serial = 29;
    owner.last = r->tag;
    unsigned shown = id;
    send_event(OK_WINDOW_EVENT_BUTTON, id, OK_INPUT_BTN_LEFT, 1, 10, 10);
    send_event(OK_WINDOW_EVENT_WHEEL, id, -1, 0, 10, 10);
    assert(service.count == 2);
    struct ti_request refreshed = *r;
    ++refreshed.tag.sequence;
    refreshed.tag.serial = 29;
    assert(
        write(pair[0], &refreshed, sizeof(refreshed)) == sizeof(refreshed) && ime_receive(&service, &owner, pair[1])
    );
    assert(id == shown && !service.ready);
    assert(read(pair[0], &page, sizeof(page)) == sizeof(page) && ti_reply_valid(&page, &r->tag));
    assert(page.tag.kind == TI_POINTER && !strcmp(page.commit, "你"));
    assert(ime_engine_composing(&service.engine) && !learn.count);
    owner.last = r->tag;
    struct ti_request result = *r;
    result.tag.serial = page.tag.serial;
    result.tag.kind = TI_POINTER_REJECTED;
    ++result.tag.sequence;
    /* Replace the page under the same number before the second action. */
    struct ti_reply changed = p->page;
    strcpy(changed.candidates[0], "different");
    reuse = 1;
    ti_popup_show(p, service.windows, &changed, "1/1");
    assert(id == shown);
    assert(write(pair[0], &result, sizeof(result)) == sizeof(result) && ime_receive(&service, &owner, pair[1]));
    assert(id == shown);
    assert(service.ready && !service.count && ime_engine_composing(&service.engine) && !learn.count);
    send_event(OK_WINDOW_EVENT_CONFIGURE, id, wide = 84, high = 32, 0, 0);
    ti_popup_draw(p, service.windows);
    send_event(OK_WINDOW_EVENT_BUTTON, id, OK_INPUT_BTN_LEFT, 1, 10, 10);
    assert(read(pair[0], &page, sizeof(page)) == sizeof(page) && !strcmp(page.commit, "你"));
    result.tag.serial = page.tag.serial;
    result.tag.kind = TI_POINTER_ACCEPTED;
    ++result.tag.sequence;
    assert(write(pair[0], &result, sizeof(result)) == sizeof(result) && ime_receive(&service, &owner, pair[1]));
    assert(service.ready && !ime_engine_composing(&service.engine) && learn.count == 1);
    ti_popup_close(p, service.windows);
    close(pair[0]);
    close(pair[1]);
    fclose(file);
    ime_engine_free(&service.engine);
    ime_learn_free(&learn);
    puts("native IME candidate passed");
}
