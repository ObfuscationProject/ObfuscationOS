#ifndef OK_BRIDGE_PICTURE_H
#define OK_BRIDGE_PICTURE_H

#include "../../lib/gui/native.h"
#include "compositor.h"

struct picture
{
    struct gui_native native;
    int x, y; /* origin of the native picture in root surface coordinates */

    struct
    {
        struct ok_window_buffer record;
        pixman_image_t* image;
    } slots[OK_WINDOW_MAX_BUFFERS];
};

gui_rect picture_bounds(struct comp_surface* root);
void picture_place(struct picture* picture, gui_rect box);
void picture_damage(struct picture* picture, gui_rect area);
/* 1 accepted, 0 waiting, -1 fatal. */
int picture_present(struct picture* picture, struct comp_surface* root, int fd, uint32_t now);
/* Destroying the window returns even its busy buffers. */
int picture_reclaim(struct picture* picture, int fd, int all);
void picture_finish(struct picture* picture);

#endif
