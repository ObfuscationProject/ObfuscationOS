#include <gui/appkit.h>
#include <gui/gui.h>

static void paint(ak_view* view, gui_canvas* canvas, int x, int y, void* user)
{
    (void)view;
    (void)user;
    /* The scroll view moves the content origin and clips every draw. */
    gui_fill(canvas, x, y, 300, 320, OK_THEME_INK);
    for (int row = 0; row < 8; ++row)
    {
        int center = y + 20 + 40 * row;
        gui_disc(canvas, x + 24, center, 12, OK_THEME_GAMBOGE);
        gui_fill(canvas, x + 48, center - 6, 28 * (row + 1), 12, OK_THEME_CINNABAR);
    }
}

int main(void)
{
    ak_app* app = NULL;
    ak_view* chart;
    int error = ak_create(&app, "org.example.drawing", NULL);
    if (!error)
    {
        error = ak_add(app, AK_SCROLL, (ak_rect){12, 12, 300, 200}, "", NULL, NULL, &chart);
    }
    if (!error)
    {
        error = ak_content(chart, 320, paint, NULL);
    }
    if (!error)
    {
        error = ak_run(app, "Scroll the chart", 324, 224);
    }
    ak_destroy(app);
    return !!error;
}
