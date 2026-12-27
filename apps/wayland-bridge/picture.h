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

gui_rect picture_bounds_for(struct comp_surface* root, int width, int height);
gui_rect picture_bounds(struct comp_surface* root);
void picture_place(struct picture* picture, gui_rect box);
void picture_damage(struct picture* picture, gui_rect area);
#define BRIDGE_WORK_LIMIT (32u << 20)
#define PICTURE_DEFERRED 2
/* 1 accepted, 0 waiting, -1 fatal, PICTURE_DEFERRED needs a fresh dispatch. */
int picture_present(struct picture* picture, struct comp_surface* root, int fd, uint32_t now, size_t* used);
/* Destroying the window returns even its busy buffers. */
int picture_reclaim(struct picture* picture, int fd, int all);
void picture_finish(struct picture* picture);

#endif
