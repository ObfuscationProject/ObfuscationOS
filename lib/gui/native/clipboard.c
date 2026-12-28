/* The service keeps the item. Always ask it again, even after our own copy. */
#include "window.h"

#include <errno.h>

#include <stdlib.h>
#include <string.h>

#define TEXT_TYPE "text/plain;charset=utf-8"
_Static_assert(GUI_PASTE_LIMIT == OK_WINDOW_MAX_CLIPBOARD, "clipboard limit");

int gui_window_copy(gui_window* window, const char* text, size_t length)
{
    if (!text && length)
    {
        errno = EINVAL;
        return -1;
    }
    if (length > GUI_PASTE_LIMIT)
    {
        errno = EFBIG;
        return -1;
    }
    if (window->lost || !window->focused || !window->press)
    {
        errno = ENOTCONN;
        return -1;
    }
    struct ok_window_clipboard item = {
        .size = sizeof(item),
        .serial = window->press,
        .data = length ? (uintptr_t)text : 0,
        .length = (uint32_t)length,
        .type = TEXT_TYPE
    };
    return native_request(window, OK_WINDOW_IOC_SET_CLIPBOARD, &item);
}

void gui_window_paste(gui_window* window)
{
    gui_paste_begin(&window->paste, window->handlers.widgets, window->focused ? 0 : EPERM);
}

void native_paste(gui_window* window)
{
    int error = gui_paste_error(&window->paste, window->handlers.widgets);
    window->paste.pending = 0;
    char* data = NULL;
    struct ok_window_clipboard item = {.size = sizeof(item), .length = GUI_PASTE_LIMIT};
    if (!error)
    {
        /* One GET keeps the type, size and bytes from the same item. */
        data = malloc(GUI_PASTE_LIMIT + 1);
        item.data = (uintptr_t)data;
        if (!data)
        {
            error = ENOMEM;
        }
        else if (native_request(window, OK_WINDOW_IOC_GET_CLIPBOARD, &item) < 0)
        {
            error = errno;
        }
        else if (item.length > GUI_PASTE_LIMIT)
        {
            error = EFBIG;
        }
        else if (
            !item.length
            || (strcmp(item.type, TEXT_TYPE) && strcmp(item.type, "text/plain") && strcmp(item.type, "UTF8_STRING"))
        )
        {
            error = ENOENT;
        }
        else
        {
            data[item.length] = 0;
        }
    }
    if (window->handlers.paste)
    {
        if (!error && window->input)
        {
            gui_text_input_finish(window->input);
        }
        window->handlers.paste(window->user, error ? "" : data, error ? 0 : item.length, error);
    }
    free(data);
}

static int widget_copy(void* context, const char* text, size_t length)
{
    return gui_window_copy(context, text, length);
}

static void widget_paste(void* context)
{
    gui_window_paste(context);
}

gui_clipboard gui_window_clipboard(gui_window* window)
{
    return (gui_clipboard){.copy = widget_copy, .paste = widget_paste, .context = window};
}
