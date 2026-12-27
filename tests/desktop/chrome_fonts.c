/* Count backing stores separately from sizes, including partial opens. */
#include "gui.h"

#include <assert.h>

static int loads, faces, fail_at;
static char bytes, handle[3];

gui_font_data* gui_font_data_load(const char* directory)
{
    ++loads;
    return (gui_font_data*)&bytes;
}

gui_fontset* gui_font_data_open(const gui_font_data* data, enum gui_face face, int size)
{
    assert(data == (gui_font_data*)&bytes && loads == 1);
    if (faces == fail_at)
    {
        return NULL;
    }
    if (faces == 0)
    {
        assert(face == GUI_FACE_BOLD && size == OK_THEME_FONT_TITLE);
    }
    else if (faces == 1)
    {
        assert(face == GUI_FACE_UI && size == OK_THEME_FONT_STATUS);
    }
    else
    {
        assert(face == GUI_FACE_MONO && size == 14);
    }
    return (gui_fontset*)&handle[faces++];
}

void gui_fontset_close(gui_fontset* fonts)
{
    if (fonts)
    {
        assert(loads && faces > 0);
        --faces;
    }
}

void gui_font_data_free(gui_font_data* data)
{
    assert(data == (gui_font_data*)&bytes && !faces && loads == 1);
    --loads;
}

int main(void)
{
    gui_chrome chrome;
    fail_at = 3;
    assert(!gui_chrome_open(&chrome, NULL, "test"));
    assert(loads == 1 && faces == 2);
    gui_chrome_close(&chrome);
    for (fail_at = 0; fail_at <= 3; ++fail_at)
    {
        gui_fontset* mono = gui_chrome_open_app(&chrome, NULL, "test", GUI_FACE_MONO, 14);
        if (fail_at == 3)
        {
            assert(mono && loads == 1 && faces == 3);
            gui_chrome_close(&chrome);
        }
        else
        {
            assert(!mono);
        }
        assert(!loads && !faces);
    }
    return 0;
}
