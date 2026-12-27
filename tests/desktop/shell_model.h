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
