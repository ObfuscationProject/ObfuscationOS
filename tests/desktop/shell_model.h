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
