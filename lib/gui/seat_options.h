#ifndef OK_GUI_SEAT_OPTIONS_H
#define OK_GUI_SEAT_OPTIONS_H
#include "gui.h"

#include <fcntl.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

static inline int gui_seat_options(const char* kind, int* first, int* second)
{
    char path[64], data[3];
    snprintf(path, sizeof(path), "/run/seat-%lu.%s", (unsigned long)geteuid(), kind);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    ssize_t n = read(fd, data, sizeof(data));
    close(fd);
    if (n != 2 || data[0] < '0' || data[0] > '1' || data[1] < '0' || data[1] > (!strcmp(kind, "defaults") ? '1' : '2'))
    {
        return -1;
    }
    *first = data[0] - '0';
    *second = data[1] - '0';
    return 0;
}

static inline int gui_use_logs(const char* path, int text, int logs)
{
    const char* suffix = strrchr(path, '.');
    return suffix && !strcmp(suffix, ".log") ? logs : text;
}

static inline void gui_seat_refresh(gui_repeat* repeat)
{
    int first, second;
    if (!gui_seat_options("keyboard", &first, &second))
    {
        repeat->qwertz = first;
        gui_repeat_configure(repeat, second == 0 ? 0 : second == 1 ? 25 : 40, second == 2 ? 250 : 400);
    }
    if (!gui_seat_options("mouse", &first, &second))
    {
        repeat->wheel = (first ? -1 : 1) * (second + 1);
    }
}

static inline uint32_t gui_seat_code(const gui_repeat* repeat, uint32_t code)
{
    return !repeat->qwertz ? code : code == 21 ? 44 : code == 44 ? 21 : code;
}

static inline int gui_seat_scroll(const gui_repeat* repeat, int steps)
{
    int64_t result = (int64_t)steps * (repeat->wheel ? repeat->wheel : 1);
    return result > INT32_MAX ? INT32_MAX : result < INT32_MIN ? INT32_MIN : (int)result;
}
#endif
