/*
 * okgui's shell client (shell.c): the surfaces of the greeter and the desktop
 * on ok_shell_v1 (protocols/ok-shell-v1.xml). One connection carries any
 * number of layer surfaces, the task list, watched descriptors and a timer.
 * Applications use the window in gui.h instead. Native shells use service layers.
 */
#ifndef OK_GUI_SHELL_H
#define OK_GUI_SHELL_H

#include "gui.h"

typedef struct gui_shell gui_shell;
typedef struct gui_layer gui_layer;

/* The protocol's values (checked in shell.c). */
enum
{
    GUI_LAYER_BACKGROUND,
    GUI_LAYER_PANEL,
    GUI_LAYER_OVERLAY,
    GUI_LAYER_LOCK
};

enum
{
    GUI_ANCHOR_TOP = 1,
    GUI_ANCHOR_BOTTOM = 2,
    GUI_ANCHOR_LEFT = 4,
    GUI_ANCHOR_RIGHT = 8,
    GUI_ANCHOR_ALL = 15
};

enum
{
    GUI_KEYBOARD_NONE,
    GUI_KEYBOARD_ON_DEMAND,
    GUI_KEYBOARD_EXCLUSIVE
};

enum
{
    GUI_TOPLEVEL_ACTIVATED = 1,
    GUI_TOPLEVEL_MINIMIZED = 2,
    GUI_TOPLEVEL_UNRESPONSIVE = 4
};

typedef struct gui_shell_handlers
{
    void (*ready)(void* user, int fd, short revents); /* a watched descriptor */
    void (*timer)(void* user);
    /* The session's toplevels: one appeared or changed, one went away. */
    void (*toplevel)(void* user, uint32_t id, uint32_t pid, uint32_t state, const char* app_id, const char* title);
    void (*toplevel_removed)(void* user, uint32_t id);
    void (*toplevel_done)(void* user); /* initial enumeration or a batch of changes */
} gui_shell_handlers;

typedef struct gui_layer_options
{
    int layer;
    unsigned anchor;
    int width, height;            /* 0 on an axis anchored to both edges: all of it */
    int top, right, bottom, left; /* margins */
    int exclusive;                /* pixels toplevels keep away from the edge */
    int keyboard;
    /* Pixels painted GUI_TRANSPARENT show what lies below. */
    int transparent;
    unsigned zone;
    uint32_t preview;      /* native overlay: the toplevel to show */
    int buffers;           /* 1 for a surface that hardly changes, else 2 */
    int paints_background; /* draw replaces every pixel of the damaged area */
} gui_layer_options;

/* The key colour of transparent layers; no theme colour is near it. */
#define GUI_TRANSPARENT 0x00ff00feu

typedef struct gui_layer_handlers
{
    void (*draw)(void* user, gui_canvas* canvas);
    void (*key)(void* user, const gui_key* key);
    void (*pointer_button)(void* user, int x, int y, uint32_t button, int pressed);
    void (*pointer_cancel)(void* user);
    void (*pointer_motion)(void* user, int x, int y);
    void (*wheel)(void* user, int x, int y, int steps);
    void (*focus)(void* user, int focused);
    int (*secret)(void* user); /* never digest this frame */
    void (*presented)(void* user, unsigned frame, uint32_t digest);
    /* A click outside an overlay, or the compositor removed the surface: the
     * handler closes the layer. */
    void (*dismissed)(void* user);
    void (*closed)(void* user);
    gui_ui* widgets; /* content cursor hints */
#ifdef OK_GUI_NATIVE
    void (*leave)(void* user);
    void (*key_cancel)(void* user);
    int (*text_state)(void* user, gui_text_state* out);
    void (*text_edit)(void* user, const gui_text_edit* edit);
#endif
} gui_layer_handlers;

/* Connects ($WAYLAND_DISPLAY) and binds the globals; NULL with errno
 * (ENOENT: the compositor has no ok_shell_v1 on this socket). */
gui_shell* gui_shell_open(const gui_shell_handlers* handlers, void* user);
/* Disconnects; the layers go with it. */
void gui_shell_close(gui_shell* shell);
#ifdef OK_GUI_NATIVE
int gui_shell_control(const gui_shell* shell);
#endif
void gui_shell_output(const gui_shell* shell, int* width, int* height);
#ifdef OK_GUI_SERVER_FRAME
int gui_shell_dismissed_press(const gui_shell* shell);
#endif
int gui_shell_list_toplevels(gui_shell* shell); /* from now on */
void gui_shell_activate(gui_shell* shell, uint32_t id);
void gui_shell_minimize(gui_shell* shell, uint32_t id);
void gui_shell_close_toplevel(gui_shell* shell, uint32_t id);
int gui_shell_watch(gui_shell* shell, int fd, short events);
void gui_shell_unwatch(gui_shell* shell, int fd);
void gui_shell_set_timer(gui_shell* shell, int interval_ms);
/* Until gui_shell_quit: its status, or 1 when the connection failed. */
int gui_shell_run(gui_shell* shell);
void gui_shell_quit(gui_shell* shell, int status);

/* A new surface; it draws after the compositor's first configure, at the
 * size that configure gives. NULL with errno. */
gui_layer* gui_layer_open(
    gui_shell* shell,
    const gui_layer_options* options,
    const gui_layer_handlers* handlers,
    void* user
);
/* May be called from any handler. */
#ifdef OK_GUI_NATIVE
void gui_panel_keyboard(gui_layer* layer, int idle);
#endif
void gui_layer_close(gui_layer* layer);
void gui_layer_redraw(gui_layer* layer);
/* Redraw, telling the compositor that only this rectangle changes. */
void gui_layer_damage(gui_layer* layer, int x, int y, int width, int height);

#endif
