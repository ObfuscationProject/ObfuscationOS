#include <gui/appkit.h>
#include <gui/gui.h>
#include <image/image.h>
#include <stdlib.h>

struct browser
{
    int index, count;
    char** files;
    ak_view *title, *area, *next;
    char* data;
    image picture;
};

static int scaled_height(const image* im, int width)
{
    int height = (int)(im->rows * width / im->cols);
    return height > 0 ? height : 1;
}

static void paint_picture(ak_view* area, gui_canvas* canvas, int x, int y, void* user)
{
    image* im = user;
    if (!im->pixels)
    {
        return;
    }
    int width = ak_bounds(area).width - 12;
    int height = scaled_height(im, width);
    int left = canvas->clip_x0 > x ? canvas->clip_x0 : x;
    int top = canvas->clip_y0 > y ? canvas->clip_y0 : y;
    for (int py = top; py < canvas->clip_y1 && py - y < height; py++)
    {
        unsigned row = (unsigned)(((uint64_t)(py - y) * im->rows) / height);
        for (int px = left; px < canvas->clip_x1 && px - x < width; px++)
        {
            unsigned col = (unsigned)(px - x) * im->cols / width;
            canvas->pixels[py * canvas->stride + px] = im->pixels[row * im->cols + col] & 0xffffffu;
        }
    }
}

static void browse(ak_view* sender, int value, void* user)
{
    (void)value;
    struct browser* b = user;
    if (sender)
    {
        b->index = (b->index + (sender == b->next ? 1 : b->count - 1)) % b->count;
    }
    image_free(&b->picture);
    free(b->data);
    b->data = NULL;
    size_t size;
    const char* path = b->files[b->index];
    int height = 0;
    if (ak_read(path, IMAGE_FILE_LIMIT, &b->data, &size) || image_decode(&b->picture, b->data, size))
    {
        path = "Cannot open picture";
    }
    else
    {
        height = scaled_height(&b->picture, ak_bounds(b->area).width - 12);
    }
    ak_set_text(b->title, path);
    ak_content(b->area, height, paint_picture, &b->picture);
    ak_set_value(b->area, 0);
}

int main(int argc, char** argv)
{
    char* sample = "/usr/share/desktop-apps/ridge.ppm";
    struct browser b = {.files = argc > 1 ? argv + 1 : &sample, .count = argc > 1 ? argc - 1 : 1};
    ak_app* app = NULL;
    ak_view* previous;
    int error = ak_create(&app, "org.example.pictures", NULL);
    if (!error)
    {
        error = ak_add(app, AK_LABEL, (ak_rect){16, 8, 412, 28}, "", NULL, NULL, &b.title);
    }
    if (!error)
    {
        error = ak_add(app, AK_SCROLL, (ak_rect){16, 40, 412, 260}, "", NULL, NULL, &b.area);
    }
    if (!error)
    {
        error = ak_add(app, AK_BUTTON, (ak_rect){16, 316, 120, 32}, "Previous", browse, &b, &previous);
    }
    if (!error)
    {
        error = ak_add(app, AK_BUTTON, (ak_rect){308, 316, 120, 32}, "Next", browse, &b, &b.next);
    }
    if (!error)
    {
        browse(NULL, 0, &b);
        error = ak_run(app, "Pictures", 444, 364);
    }
    ak_destroy(app);
    image_free(&b.picture);
    free(b.data);
    return !!error;
}
