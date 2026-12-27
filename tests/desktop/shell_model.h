#define _GNU_SOURCE
/* Hosted ioctl doubles only. The test uses private request numbers. */
#ifndef OK_HOSTED_GUI_TEST
#error "not a kernel interface"
#endif
#include <ok/uapi/window.h>
#ifndef OK_WINDOW_CREATE_UNDECORATED
#define OK_WINDOW_CREATE_UNDECORATED 1U
#define OK_WINDOW_CREATE_GRABBED 2U
#define OK_WINDOW_CREATE_PASSIVE 4U
#define OK_WINDOW_SCENE_UNDECORATED 2U
#define ok_window_create test_create

struct test_create
{
    uint32_t size, kind, parent, width, height;
    int32_t x, y;
    uint32_t window, flags, serial;
    uint64_t field;
};
#endif

#ifndef OK_WINDOW_IOC_GET_OUTPUT
#define OK_WINDOW_IOC_GET_OUTPUT 101
#define OK_WINDOW_EVENT_OUTPUT_CHANGED 102

struct ok_window_output
{
    uint32_t size, width, height;
};
#endif
#ifndef OK_WINDOW_ROLE_SHELL
#define OK_WINDOW_ROLE_SHELL 71
#define OK_WINDOW_KIND_LAYER 72
#define OK_WINDOW_IOC_SET_LAYER 73
#define OK_WINDOW_IOC_TASK 74
#define OK_WINDOW_IOC_GET_TOPLEVEL 75
#define OK_WINDOW_EVENT_LIST_CHANGED 76
#define OK_WINDOW_LAYER_BACKGROUND 77
#define OK_WINDOW_LAYER_PANEL 78
#define OK_WINDOW_LAYER_OVERLAY 79
#define OK_WINDOW_LAYER_LOCK 80
#define OK_WINDOW_KEYBOARD_NONE 81
#define OK_WINDOW_KEYBOARD_ON_DEMAND 82
#define OK_WINDOW_KEYBOARD_EXCLUSIVE 83
#define OK_WINDOW_TASK_ACTIVATE 84
#define OK_WINDOW_TASK_MINIMIZE 85
#define OK_WINDOW_TASK_CLOSE 86
#define OK_WINDOW_SCENE_UNRESPONSIVE 4U

struct ok_window_task
{
    uint32_t size, window, action;
};

struct ok_window_layer
{
    uint32_t size, window, layer, anchors, width, height, left, right, top, bottom, exclusive, keyboard;
};

struct ok_window_toplevel
{
    uint32_t size, cursor, window, pid, state, flags;
    char application[256], title[256];
};
#endif

#ifndef OK_WINDOW_UAPI_VERSION_2
#define OK_WINDOW_UAPI_VERSION_2 2

struct ok_window_event_v2
{
    uint32_t size, type, window, serial;
    int32_t values[4];
    uint32_t modifiers, milliseconds, flags, reserved;
    uint64_t field;
};
#endif

#ifndef OK_WINDOW_IOC_REPOSITION
#define OK_WINDOW_IOC_REPOSITION 87

struct ok_window_reposition
{
    uint32_t size, window;
    int32_t x, y;
    uint32_t width, height;
};
#endif

#ifndef OK_WINDOW_INPUT_METHOD_VERSION
#define OK_WINDOW_INPUT_METHOD_VERSION 1
#define OK_WINDOW_EVENT_REPEAT_STOP 1010
#define OK_WINDOW_EVENT_TEXT_FIELD 91
#define OK_WINDOW_EVENT_KEY_CONSUMED 92
#define OK_WINDOW_IOC_SET_TEXT_FIELD 93
#define OK_WINDOW_IOC_RETURN_KEY 94
#define OK_WINDOW_FIELD_BEGIN 95
#define OK_WINDOW_FIELD_UPDATE 96
#define OK_WINDOW_FIELD_END 97
#define OK_WINDOW_FIELD_CHECK 98
#define OK_WINDOW_KEY_DISPATCHED 99
#define OK_WINDOW_KEY_CONSUME 100

struct ok_window_text_field
{
    uint32_t size, window;
    uint64_t field;
    uint32_t action, peer_pid;
    struct ok_window_rectangle caret;
};

struct ok_window_return_key
{
    uint32_t size, serial;
    uint64_t field;
    uint32_t action;
};
#endif
