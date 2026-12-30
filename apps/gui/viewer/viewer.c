#include "viewer.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int minimum(int a, int b)
{
    return a < b ? a : b;
}

static int maximum(int a, int b)
{
    return a > b ? a : b;
}

static const char* basename_of(const char* path)
{
    const char* p = strrchr(path, '/');
    return p ? p + 1 : path;
}

/* Keep just the nearest match and the wrap candidate, even in large folders. */
int viewer_neighbor(char path[VIEWER_PATH], int direction, const atomic_int* cancelled)
{
    char folder[VIEWER_PATH], match[VIEWER_PATH] = "", wrap[VIEWER_PATH] = "";
    const char* name = basename_of(path);
    size_t prefix = name - path;
    memcpy(folder, path, prefix);
    folder[prefix] = 0;
    DIR* dir = opendir(prefix ? folder : ".");
    if (!dir)
    {
        return 0;
    }
    struct dirent* entry;
    while (!atomic_load(cancelled) && (entry = readdir(dir)))
    {
        const char* item = entry->d_name;
        if (strlen(item) + prefix >= VIEWER_PATH || !strcmp(name, item))
        {
            continue;
        }
        /* Once a closer picture is known, the file type cannot affect the answer. */
        int after = direction > 0 ? strcmp(item, name) > 0 : strcmp(item, name) < 0;
        char* best = after ? match : wrap;
        if ((!after && *match) || (*best && (direction > 0 ? strcmp(item, best) >= 0 : strcmp(item, best) <= 0)))
        {
            continue;
        }
        struct stat st;
        if (fstatat(dirfd(dir), item, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode))
        {
            continue;
        }
        char full[VIEWER_PATH];
        memcpy(full, path, prefix);
        strcpy(full + prefix, item);
        int fd = open(full, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0)
        {
            continue;
        }
        unsigned char data[32];
        ssize_t n = read(fd, data, sizeof(data));
        close(fd);
        if (n <= 0 || !image_probe(data, n))
        {
            continue;
        }
        strcpy(best, item);
    }
    closedir(dir);
    if (atomic_load(cancelled) || (!*match && !*wrap))
    {
        return 0;
    }
    strcpy(path + prefix, *match ? match : wrap);
    return 1;
}

typedef struct surface
{
    int width, height, cols, rows, origin, dx, dy;
} surface;

static void transpose(surface* s)
{
    int tmp = s->width;
    s->width = s->height;
    s->height = tmp;
    tmp = s->cols;
    s->cols = s->rows;
    s->rows = tmp;
    tmp = s->dx;
    s->dx = s->dy;
    s->dy = tmp;
}

static void mirror(surface* s)
{
    s->origin += (s->cols - 1) * s->dx;
    s->dx = -s->dx;
}

/* Transform strides instead of copying pixels on each quarter turn. */
static surface oriented(const viewer* v)
{
    const image* im = &v->picture;
    surface s = {im->width, im->height, im->cols, im->rows, 0, 1, im->cols};
    unsigned o = im->orientation;
    if (o >= 5)
    {
        transpose(&s);
    }
    if (o == 2 || o == 3 || o == 6 || o == 7)
    {
        mirror(&s);
    }
    if (o == 3 || o == 4 || o == 7 || o == 8)
    {
        s.origin += (s.rows - 1) * s.dy;
        s.dy = -s.dy;
    }
    for (int i = 0; i < v->turns; i++)
    {
        transpose(&s);
        mirror(&s);
    }
    return s;
}

static void resize(viewer* v, int w, int h)
{
    v->width = w;
    v->height = h;
    int columns = w < 480 ? 4 : VIEWER_ACTIONS;
    int pitch = (w - 2 * GUI_CONTENT_X - 8) / columns;
    for (int i = 0; i < VIEWER_ACTIONS; i++)
    {
        gui_widget* b = &v->ui.widgets[i];
        b->x = GUI_CONTENT_X + 8 + (i % columns) * pitch;
        b->y = GUI_CONTENT_Y + 8 + (i / columns) * 34;
        b->width = maximum(1, pitch - 8);
    }
    v->top = GUI_CONTENT_Y + 8 + 34 * (columns == 4 ? 2 : 1);
    v->bottom = h - GUI_CONTENT_X - OK_THEME_STATUS_HEIGHT;
}

static void fit(viewer* v)
{
    if (v->picture.pixels)
    {
        surface s = oriented(v);
        int w = maximum(1, v->width - 2 * GUI_CONTENT_X), h = maximum(1, v->bottom - v->top);
        v->zoom = maximum(1, minimum(w * VIEWER_ONE / s.width, h * VIEWER_ONE / s.height));
    }
    v->fit = 1;
    v->pan_x = v->pan_y = 0;
}

static int scaled(int extent, int zoom)
{
    return maximum(1, (int)(((int64_t)extent * zoom + 32768) / VIEWER_ONE));
}

static int offset(int64_t pos, int size, int window)
{
    int range = maximum(0, (size + window) / 2 - minimum(24, minimum(window, size)));
    return pos < -range ? -range : pos > range ? range : (int)pos;
}

static void pan(viewer* v, int64_t x, int64_t y)
{
    surface s = oriented(v);
    v->pan_x = offset(x, scaled(s.width, v->zoom), v->width);
    v->pan_y = offset(y, scaled(s.height, v->zoom), v->bottom - v->top);
    v->fit = 0;
}

void viewer_wheel(viewer* v, int x, int y, int steps)
{
    if (!v->picture.pixels || !steps)
    {
        return;
    }
    int before = v->zoom;
    steps = maximum(-32, minimum(steps, 32));
    for (; steps < 0; steps++)
    {
        v->zoom = minimum(maximum(before, 64 * VIEWER_ONE), v->zoom + (v->zoom + 3) / 4);
    }
    for (; steps > 0; steps--)
    {
        v->zoom = maximum(1, v->zoom - (v->zoom + 4) / 5);
    }
    int64_t px = (int64_t)x - v->width / 2, py = (int64_t)y - (v->top + v->bottom) / 2;
    pan(v, px + (v->pan_x - px) * v->zoom / before, py + (v->pan_y - py) * v->zoom / before);
}

void viewer_command(viewer* v, enum viewer_action action)
{
    switch (action)
    {
        case NEXT:
        case PREVIOUS:
            v->navigate = action == NEXT ? 1 : -1;
            break;
        case FIT:
            fit(v);
            break;
        case ACTUAL:
            v->fit = 0;
            v->pan_x = v->pan_y = 0;
            v->zoom = VIEWER_ONE;
            break;
        case ROTATE:
            v->turns = (v->turns + 1) % 4;
            if (v->fit)
            {
                fit(v);
            }
            else
            {
                pan(v, -v->pan_y, v->pan_x);
            }
            break;
        case LARGER:
        case SMALLER:
            viewer_wheel(v, v->width / 2, (v->top + v->bottom) / 2, action == LARGER ? -1 : 1);
            break;
        default:
            break;
    }
}

static void action(gui_widget* widget, int index, void* user)
{
    viewer* v = user;
    viewer_command(v, widget - v->ui.widgets);
}

int viewer_init(viewer* v, gui_chrome* chrome, int width, int height)
{
    *v = (viewer){.chrome = chrome, .zoom = VIEWER_ONE, .fit = 1};
    gui_ui_init(&v->ui, chrome->content);
    v->ui.bold = chrome->title;
    const char* labels[] = {
        gui_text("Prev", "上一张"),
        gui_text("Next", "下一张"),
        gui_text("Fit", "适应"),
        "1:1",
        "−",
        "+",
        gui_text("Rotate", "旋转")
    };
    for (int i = 0; i < VIEWER_ACTIONS; i++)
    {
        if (!gui_button(&v->ui, 0, 0, 64, 26, labels[i], action, v))
        {
            return -1;
        }
    }
    resize(v, width, height);
    gui_focus(&v->ui, &v->ui.widgets[FIT]);
    return 0;
}

void viewer_key(viewer* v, const gui_key* key)
{
    if (!key->pressed)
    {
        return;
    }
    switch (key->sym)
    {
        case GUI_KEY_PAGE_UP:
            viewer_command(v, PREVIOUS);
            return;
        case GUI_KEY_PAGE_DOWN:
            viewer_command(v, NEXT);
            return;
        case GUI_KEY_LEFT:
            pan(v, v->pan_x + 32, v->pan_y);
            return;
        case GUI_KEY_RIGHT:
            pan(v, v->pan_x - 32, v->pan_y);
            return;
        case GUI_KEY_UP:
            pan(v, v->pan_x, v->pan_y + 32);
            return;
        case GUI_KEY_DOWN:
            pan(v, v->pan_x, v->pan_y - 32);
            return;
        case GUI_KEY_ESCAPE:
            v->quit = 1;
            return;
        default:
            break;
    }
    if (key->pressed != 1 || key->sym != GUI_KEY_CHAR)
    {
        gui_ui_key(&v->ui, key);
        return;
    }
    if ((key->mods & (GUI_MOD_ALT | GUI_MOD_SUPER))
        || ((key->mods & GUI_MOD_CTRL) && key->utf8[0] != 'q' && key->utf8[0] != 'Q'))
    {
        return;
    }
    switch (key->utf8[0])
    {
        case 'q':
        case 'Q':
            if (key->mods & GUI_MOD_CTRL)
            {
                v->quit = 1;
            }
            return;
        case '+':
        case '=':
            viewer_command(v, LARGER);
            return;
        case '-':
            viewer_command(v, SMALLER);
            return;
        case '1':
            viewer_command(v, ACTUAL);
            return;
        case '0':
        case 'f':
        case 'F':
            viewer_command(v, FIT);
            return;
        case 'r':
        case 'R':
            viewer_command(v, ROTATE);
            return;
        default:
            gui_ui_key(&v->ui, key);
    }
}

void viewer_button(viewer* v, int x, int y, unsigned button, int pressed)
{
    if (button != 0x110)
    {
        return;
    }
    if (pressed && gui_chrome_hit(v->width, x, y) == GUI_CHROME_CLOSE)
    {
        v->quit = 1;
        return;
    }
    if (pressed && y >= v->top && y < v->bottom && v->picture.pixels)
    {
        v->dragging = 1;
        v->last_x = x;
        v->last_y = y;
    }
    else
    {
        v->dragging = 0;
        gui_ui_pointer_button(&v->ui, x, y, button, pressed);
    }
}

void viewer_motion(viewer* v, int x, int y)
{
    if (!v->dragging)
    {
        return;
    }
    pan(v, (int64_t)v->pan_x + x - v->last_x, (int64_t)v->pan_y + y - v->last_y);
    v->last_x = x;
    v->last_y = y;
}

void viewer_cancel(viewer* v)
{
    v->dragging = 0;
    gui_ui_pointer_cancel(&v->ui);
}

/* Integrate the pixel footprint in 1/256 sample units, including the
 * fractional weights along its four edges. */
static uint32_t average(const uint32_t* pixels, surface s, int x, int y, int w, int h)
{
    int left = (int)((int64_t)x * s.cols * 256 / w), right = (int)((int64_t)(x + 1) * s.cols * 256 / w);
    int top = (int)((int64_t)y * s.rows * 256 / h), bottom = (int)((int64_t)(y + 1) * s.rows * 256 / h);
    if (w >= s.cols)
    {
        right = (left = (int)(((int64_t)x * 2 + 1) * s.cols / (2 * w)) * 256) + 1;
    }
    if (h >= s.rows)
    {
        bottom = (top = (int)(((int64_t)y * 2 + 1) * s.rows / (2 * h)) * 256) + 1;
    }
    if (right - left == 1 && bottom - top == 1)
    {
        return pixels[s.origin + left / 256 * s.dx + top / 256 * s.dy];
    }
    uint64_t total[4] = {0};
    for (int j = top; j < bottom;)
    {
        int next_y = minimum(bottom, (j / 256 + 1) * 256);
        for (int i = left; i < right;)
        {
            int next_x = minimum(right, (i / 256 + 1) * 256);
            unsigned weight = (next_y - j) * (next_x - i);
            uint32_t c = pixels[s.origin + i / 256 * s.dx + j / 256 * s.dy];
            for (int k = 0; k < 4; k++, c >>= 8)
            {
                total[k] += (c & 255) * weight;
            }
            i = next_x;
        }
        j = next_y;
    }
    uint64_t area = (uint64_t)(right - left) * (bottom - top);
    uint32_t out = 0;
    for (int k = 0; k < 4; k++)
    {
        out |= (uint32_t)((total[k] + area / 2) / area) << (8 * k);
    }
    return out;
}

static void paint(viewer* v, gui_canvas* c)
{
    surface s = oriented(v);
    int w = scaled(s.width, v->zoom), h = scaled(s.height, v->zoom);
    int left = (v->width - w) / 2 + v->pan_x, top = (v->top + v->bottom - h) / 2 + v->pan_y;
    int x0 = maximum(maximum(GUI_CONTENT_X, left), c->clip_x0),
        x1 = minimum(minimum(v->width - GUI_CONTENT_X, left + w), c->clip_x1);
    int y0 = maximum(maximum(v->top, top), c->clip_y0), y1 = minimum(minimum(v->bottom, top + h), c->clip_y1);
    for (int y = y0; y < y1; y++)
    {
        for (int x = x0; x < x1; x++)
        {
            uint32_t pixel = average(v->picture.pixels, s, x - left, y - top, w, h);
            unsigned bg = ((x / 12 + y / 12) & 1) ? OK_THEME_PAPER : OK_THEME_AGED_LINE;
            unsigned rest = 255 - (pixel >> 24);
            if (rest)
            {
                for (int k = 0; k < 24; k += 8)
                {
                    pixel += ((((bg >> k) & 255) * rest + 127) / 255) << k;
                }
            }
            c->pixels[(size_t)y * c->stride + x] = pixel & 0x00ffffffu;
        }
    }
}

void viewer_draw(viewer* v, gui_canvas* canvas)
{
    int w = canvas->width, h = canvas->height;
    if (v->width != w || v->height != h)
    {
        resize(v, w, h);
        if (!v->fit)
        {
            pan(v, v->pan_x, v->pan_y);
        }
    }
    if (v->fit)
    {
        fit(v);
    }
    gui_fill(canvas, 0, 0, w, h, OK_THEME_PAPER);
    gui_fill(canvas, GUI_CONTENT_X, v->top, w - 2 * GUI_CONTENT_X, v->bottom - v->top, OK_THEME_INK);
    v->ui.widgets[FIT].primary = v->fit;
    gui_ui_draw(&v->ui, canvas);
    const char* name = basename_of(v->path);
    char status[VIEWER_PATH + 128];
    if (v->picture.pixels)
    {
        paint(v, canvas);
        surface s = oriented(v);
        unsigned percent = ((int64_t)v->zoom * 1000 + VIEWER_ONE / 2) / VIEWER_ONE;
        snprintf(
            status,
            sizeof(status),
            "%d × %d    %u.%u%%    %s%s",
            s.width,
            s.height,
            percent / 10,
            percent % 10,
            v->picture.step > 1 ? gui_text("Preview    ", "预览    ") : "",
            name
        );
    }
    else
    {
        snprintf(status, sizeof(status), "%s", name);
    }
    if (v->message)
    {
        gui_fontset* font = v->chrome->content;
        int x = maximum(8, (w - gui_text_width(font, v->message, strlen(v->message))) / 2);
        gui_draw_text(canvas, font, x, (v->top + v->bottom) / 2, v->message, strlen(v->message), OK_THEME_PAPER_HI);
    }
    gui_chrome_status(v->chrome, canvas, w, h, status);
    gui_chrome_draw(v->chrome, canvas, w, h, name);
}
