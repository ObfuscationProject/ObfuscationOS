/* Fail a real widget's text allocation without loading the font libraries. */
#include "greeter.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static int fail_empty;
void* __real_realloc(void*, size_t);

void* __wrap_realloc(void* data, size_t bytes)
{
    if (fail_empty && !data && bytes == 1)
    {
        fail_empty = 0;
        return NULL;
    }
    return __real_realloc(data, bytes);
}

gui_fontset* gui_font_data_open(const gui_font_data* data, enum gui_face face, int size)
{
    return (gui_fontset*)malloc(1);
}

void gui_fontset_close(gui_fontset* fonts)
{
    free(fonts);
}

int gui_fontset_line_height(const gui_fontset* fonts)
{
    return 16;
}

int gui_text_width(gui_fontset* fonts, const char* text, size_t length)
{
    return 8 * (int)length;
}

int main(void)
{
    static gr_app app;
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    assert(!gr_init(&app, NULL, 800, 600, 0));
    gr_begin(&app, 1, 7, "ann", NULL);
    assert(app.secret_field);
    fail_empty = 1;
    assert(gr_resize(&app, 640, 480) == -1);
    assert(!fail_empty && app.width == 800 && app.secret_field && gui_focused(&app.ui) == app.secret_field);
    gr_begin(&app, 0, 0, NULL, NULL);
    gr_call call;
    assert(gr_take(&app, &call) && call.request == SC_USERS);
    gr_reply(&app, &(struct sc_reply){.kind = SC_USER, .uid = 0, .text = "root"});
    gr_reply(&app, &(struct sc_reply){.kind = SC_END});
    assert(app.mode == GR_LOGIN);
    for (int i = 0; i < app.ui.count; ++i)
    {
        gui_widget* w = &app.ui.widgets[i];
        if (w->kind == GUI_BUTTON && !strcmp(w->text, "Create account"))
        {
            w->action(w, 0, w->user);
            break;
        }
    }
    assert(app.mode == GR_ENROLL && app.name_entry && app.secret_field);
    fail_empty = 1;
    gr_begin(&app, 1, 7, "ann", NULL);
    assert(!fail_empty && app.layout_failed && !app.ui.count && !gr_take(&app, &call));
    gr_free(&app);
    return 0;
}
