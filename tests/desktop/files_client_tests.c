/* Check the displayed rows against the files that commands would use. */
#define main files_main
#include "../../apps/gui/files/main.c"
#undef main
#include <assert.h>

static int refuse_row;

int __real_gui_list_add(gui_widget* widget, const char* text);

int __wrap_gui_list_add(gui_widget* widget, const char* text)
{
    if (refuse_row && !--refuse_row)
    {
        return -1;
    }
    return __real_gui_list_add(widget, text);
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    gui_fontset* fonts = gui_open_ui_fonts(argv[1], 15);
    static files_app app;
    files_io io = {.list = real_list, .copy = real_copy, .rename = real_rename};
    assert(fonts && !files_init(&app, fonts, NULL, &io, 560, 432));
    assert(!mkdir("rows", 0700));
    assert(!gui_durable_create("rows/a", "a", 1));
    assert(!gui_durable_create("rows/b", "b", 1));
    assert(real_copy(NULL, "rows/a", "rows/b") == EEXIST);
    assert(real_rename(NULL, "rows/a", "rows/b") == EEXIST);
    for (int row = 1; row <= 2; ++row)
    {
        refuse_row = row;
        files_chdir(&app, "rows");
        assert(!app.count && !app.entries && !app.list->item_count && strstr(app.message, "errno"));
        gui_set_text(app.name_entry, "wrong");
        gui_key key;
        gui_key_translate(63, 0, 1, &key);
        files_key(&app, &key);
        assert(access("rows/wrong", F_OK) && errno == ENOENT);
    }
    refuse_row = 0;
    files_chdir(&app, "rows");
    assert(app.count == 2 && app.list->item_count == 2);
    refuse_row = 2;
    gui_set_text(app.name_entry, "new");
    gui_key key;
    gui_key_translate(63, 0, 1, &key);
    files_key(&app, &key);
    assert(!app.count && strstr(app.message, "Refresh failed") && strstr(app.message, "Copied"));
    assert(!unlink("rows/new") && !unlink("rows/a") && !unlink("rows/b") && !rmdir("rows"));
    files_free(&app);
    gui_fontset_close(fonts);
    return 0;
}
