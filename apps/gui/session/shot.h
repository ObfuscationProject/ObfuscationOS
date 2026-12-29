#ifndef OK_SESSION_SHOT_H
#define OK_SESSION_SHOT_H

#include <stdint.h>

#define SHOT_PROGRAM "/bin/wlshot"
#define SHOT_CHANNEL "OK_SHOT_FD"
#ifndef SHOT_SOCKET
#define SHOT_SOCKET "/run/wayland/screenshot"
#endif

enum shot_mode
{
    SHOT_CHOOSER,
    SHOT_SCREEN,
    SHOT_WINDOW,
    SHOT_AREA
};

/* sessiond writes the grant before passing the connected socket to wlshot.
 * One mode byte from the program, then the extent and packed XRGB words back. */
struct shot_grant
{
    uint32_t desktop, uid;
};

struct shot_extent
{
    uint32_t width, height;
};

#endif
