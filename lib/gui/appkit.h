/* AppKit 1. See docs/APPKIT.md for lifetime and event rules. */
#ifndef OK_APPKIT_H
#define OK_APPKIT_H

#include <stddef.h>
#include <stdint.h>

#define AK_VERSION 1
#ifdef __cplusplus
extern "C"
{
#endif

    typedef struct ak_app ak_app;
    typedef struct ak_view ak_view;
    typedef struct gui_canvas gui_canvas;

    typedef struct ak_rect
    {
        int x, y, width, height;
    } ak_rect;

    enum
    {
        AK_LABEL = 1,
        AK_BUTTON,
        AK_FIELD,
        AK_LIST,
        AK_TABLE,
        AK_TABS,
        AK_SCROLL,
        AK_TREE,
        AK_PROGRESS,
        AK_SPLIT,
        AK_DIALOG,
        AK_TOAST
    };

    enum
    {
        AK_DARK = 1,
        AK_REDUCED_MOTION = 2,
        AK_RTL = 4
    };

    typedef void (*ak_action)(ak_view*, int value, void*);
    typedef void (*ak_paint)(ak_view*, gui_canvas*, int x, int y, void*);
    typedef void (*ak_drop)(ak_view* target, ak_view* source, int row, void*);
    typedef void (*ak_tick)(ak_app*, int id, void*);
    typedef int (*ak_work)(void*);
    typedef void (*ak_complete)(ak_app*, int result, void*);
    typedef int (*ak_notifier)(void*, const char* app_id, const char* message);

    /* Status results are zero or a positive errno. The app owns all views. */
    int ak_create(ak_app** out, const char* id, const char* font_dir);
    void ak_destroy(ak_app* app);
    int ak_style(ak_app* app, unsigned flags, int pixels);
    int ak_run(ak_app* app, const char* title, int width, int height);
    void ak_quit(ak_app* app);
    int ak_add(ak_app* app, int kind, ak_rect bounds, const char* text, ak_action action, void* user, ak_view** out);
    int ak_menu(ak_view* button, ak_action action, void* user, ak_view** out);
    int ak_cell(ak_rect area, int columns, int rows, int gap, int index, unsigned flags, ak_rect* out);
    int ak_place(ak_view* view, ak_rect bounds);
    ak_rect ak_bounds(const ak_view* view);
    int ak_show(ak_view* view, int visible);
    int ak_enable(ak_view* view, int enabled);
    int ak_focus(ak_view* view);
    ak_view* ak_focused(const ak_app* app);
    /* Escape invokes this button when visible and enabled, after overlays. */
    int ak_escape(ak_view* button);
    int ak_primary(ak_view* button, int primary);
    int ak_set_text(ak_view* view, const char* text);
    const char* ak_text(const ak_view* view);
    int ak_append(ak_view* view, int depth, const char* text);
    int ak_clear(ak_view* view);
    int ak_set_value(ak_view* view, int value);
    int ak_value(const ak_view* view);
    int ak_panes(ak_view* split, ak_view* first, ak_view* second);
    int ak_content(ak_view* scroll, int height, ak_paint paint, void* user);
    int ak_accept(ak_view* target, ak_drop drop, void* user);
    int ak_copy(ak_app* app, const char* text);
    int ak_paste(ak_view* field);
    int ak_timer(ak_app* app, int id, int milliseconds, int repeat, ak_tick tick, void* user);
    int ak_cancel_timer(ak_app* app, int id);
    int ak_background(ak_app* app, ak_work work, ak_complete complete, void* user);
    void ak_set_notifier(ak_app* app, ak_notifier notify, void* user);
    int ak_notify(ak_app* app, const char* message);
    int ak_read(const char* path, size_t limit, char** data, size_t* length);
    int ak_write(const char* path, const void* data, size_t length);
    int ak_load(const ak_app* app, const char* key, char** value);
    int ak_save(const ak_app* app, const char* key, const char* value);

#ifdef __cplusplus
}
#endif
#endif
