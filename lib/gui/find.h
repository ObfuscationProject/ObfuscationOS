/* Literal search and the shared find bar. */
#ifndef OK_GUI_FIND_H
#define OK_GUI_FIND_H

#include "gui.h"

#ifdef __cplusplus
extern "C"
{
#endif

    typedef struct gui_pattern
    {
        char text[GUI_ENTRY_LIMIT + 1];
        uint16_t prefix[GUI_ENTRY_LIMIT];
        size_t length;
        int exact;
    } gui_pattern;

    void gui_pattern_set(gui_pattern* pattern, const gui_widget* entry, int exact);
    /* The next whole-cluster match at or after start, or length. */
    size_t gui_pattern_next(const gui_pattern* pattern, const char* text, size_t length, size_t start);

    enum gui_find_mode
    {
        GUI_FIND_CLOSED,
        GUI_FIND,
        GUI_REPLACE,
        GUI_FILTER,
        GUI_LINE
    };

    enum gui_find_action
    {
        GUI_FIND_UPDATE,
        GUI_FIND_NEXT,
        GUI_FIND_PREVIOUS,
        GUI_FIND_ONE,
        GUI_FIND_ALL,
        GUI_FIND_GO,
        GUI_FIND_CLOSE
    };

    typedef void (*gui_find_handler)(void*, enum gui_find_action);

    typedef struct gui_find
    {
        gui_widget *label, *query, *extra, *extra_label, *previous, *next, *match_case, *count_label, *close, *one,
            *all, *go;
        gui_pattern pattern;
        enum gui_find_mode mode;
        gui_find_handler handle;
        void* user;
        uint32_t* offsets;
        size_t count, capacity, current;
        int failed, height;
    } gui_find;

    int gui_find_init(
        gui_find* bar,
        gui_ui* ui,
        int x,
        int y,
        int width,
        enum gui_find_mode option,
        gui_find_handler handle,
        void* user
    );
    void gui_find_free(gui_find* bar);
    void gui_find_show(gui_find* bar, enum gui_find_mode mode);
    void gui_find_sync(gui_find* bar);
    int gui_find_key(gui_find* bar, const gui_key* key);
    /* Append matches in one span to the index, numbered from base. */
    void gui_find_clear(gui_find* bar);
    void gui_find_scan(gui_find* bar, const char* text, size_t length, uint32_t base);
    void gui_find_scan_words(gui_find* bar, const char* text, size_t length);
    void gui_find_step(gui_find* bar, int direction);
    void gui_find_count(gui_find* bar);

#ifdef __cplusplus
}
#endif

#endif
