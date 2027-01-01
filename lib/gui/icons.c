/* Written by tools/desktop/icons.py from its path strings; do not edit.
 * Polylines in 1/64 of the 24-unit grid: a point count, then x and y of
 * each point; a count of 0 ends the drawing. */
#include "gui.h"

#include <string.h>

static const int16_t app_ink[] = {
    5, 256, 320, 1280, 320, 1280, 1216, 256, 1216, 256, 320, 2, 256, 576, 1280, 576, 0,
};
static const int16_t app_mark[] = {
    2, 448, 448, 449, 448, 0,
};
static const int16_t terminal_ink[] = {
    30, 256, 320, 1280, 320, 1297, 322, 1312, 329, 1325, 339, 1335, 352, 1342, 367, 1344, 384, 1344, 1152, 1342,
    1169, 1335, 1184, 1325, 1197, 1312, 1207, 1297, 1214, 1280, 1216, 256, 1216, 239, 1214, 224, 1207, 211, 1197,
    201, 1184, 194, 1169, 192, 1152, 192, 384, 194, 367, 201, 352, 211, 339, 224, 329, 239, 322, 256, 320, 256, 320,
    3, 448, 640, 640, 768, 448, 896, 0,
};
static const int16_t terminal_mark[] = {
    2, 800, 960, 1088, 960, 0,
};
static const int16_t editor_ink[] = {
    6, 384, 192, 960, 192, 1216, 448, 1216, 1344, 384, 1344, 384, 192, 3, 960, 192, 960, 448, 1216, 448, 2, 576,
    704, 1024, 704, 2, 576, 896, 1024, 896, 0,
};
static const int16_t editor_mark[] = {
    2, 576, 1120, 672, 1120, 2, 800, 1120, 896, 1120, 0,
};
static const int16_t files_ink[] = {
    8, 192, 448, 192, 320, 576, 320, 704, 448, 1344, 448, 1344, 1216, 192, 1216, 192, 448, 0,
};
static const int16_t files_mark[] = {
    9, 544, 864, 595, 906, 650, 936, 708, 954, 768, 960, 828, 954, 886, 936, 941, 906, 992, 864, 2, 608, 992, 544,
    1069, 2, 928, 992, 992, 1069, 0,
};
static const int16_t settings_ink[] = {
    2, 768, 192, 768, 384, 2, 768, 1152, 768, 1344, 2, 192, 768, 384, 768, 2, 1152, 768, 1344, 768, 2, 358, 358,
    493, 493, 2, 1043, 1043, 1178, 1178, 2, 358, 1178, 493, 1043, 2, 1043, 493, 1178, 358, 26, 768, 448, 685, 459,
    608, 491, 542, 542, 491, 608, 459, 685, 448, 768, 459, 851, 491, 928, 542, 994, 608, 1045, 685, 1077, 768, 1088,
    851, 1077, 928, 1045, 994, 994, 1045, 928, 1077, 851, 1088, 768, 1077, 685, 1045, 608, 994, 542, 928, 491, 851,
    459, 768, 448, 768, 448, 0,
};
static const int16_t settings_mark[] = {
    2, 672, 768, 864, 768, 0,
};
static const int16_t tasks_ink[] = {
    5, 320, 256, 1216, 256, 1216, 1280, 320, 1280, 320, 256, 3, 512, 576, 608, 672, 768, 512, 2, 896, 608, 1088,
    608, 2, 896, 992, 1088, 992, 0,
};
static const int16_t tasks_mark[] = {
    2, 512, 896, 704, 1088, 2, 704, 896, 512, 1088, 0,
};
static const int16_t clock_ink[] = {
    25, 768, 192, 619, 212, 480, 269, 361, 361, 269, 480, 212, 619, 192, 768, 212, 917, 269, 1056, 361, 1175, 480,
    1267, 619, 1324, 768, 1344, 917, 1324, 1056, 1267, 1175, 1175, 1267, 1056, 1324, 917, 1344, 768, 1324, 619,
    1267, 480, 1175, 361, 1056, 269, 917, 212, 768, 192, 0,
};
static const int16_t clock_mark[] = {
    3, 768, 384, 768, 768, 1024, 896, 0,
};
static const int16_t calc_ink[] = {
    5, 320, 192, 1216, 192, 1216, 1344, 320, 1344, 320, 192, 2, 512, 448, 1024, 448, 2, 512, 704, 576, 704, 2, 768,
    704, 769, 704, 2, 960, 704, 1024, 704, 2, 512, 960, 576, 960, 2, 768, 960, 769, 960, 2, 512, 1152, 768, 1152, 0,
};
static const int16_t calc_mark[] = {
    2, 960, 960, 1024, 1152, 0,
};
static const int16_t screenshot_ink[] = {
    3, 192, 576, 192, 256, 512, 256, 3, 1024, 256, 1344, 256, 1344, 576, 3, 1344, 960, 1344, 1280, 1024, 1280, 3,
    512, 1280, 192, 1280, 192, 960, 9, 448, 768, 507, 663, 584, 588, 673, 543, 768, 528, 863, 543, 952, 588, 1029,
    663, 1088, 768, 0,
};
static const int16_t screenshot_mark[] = {
    9, 448, 832, 507, 916, 584, 976, 673, 1012, 768, 1024, 863, 1012, 952, 976, 1029, 916, 1088, 832, 0,
};
static const int16_t logs_ink[] = {
    8, 256, 320, 1280, 320, 1280, 1024, 640, 1024, 384, 1280, 384, 1024, 256, 1024, 256, 320, 0,
};
static const int16_t logs_mark[] = {
    4, 640, 544, 896, 544, 640, 800, 896, 800, 0,
};
static const int16_t viewer_ink[] = {
    5, 192, 320, 1344, 320, 1344, 1216, 192, 1216, 192, 320, 5, 192, 1024, 576, 640, 896, 960, 1088, 768, 1344,
    1024, 0,
};
static const int16_t viewer_mark[] = {
    25, 1024, 480, 1049, 483, 1072, 493, 1092, 508, 1107, 528, 1117, 551, 1120, 576, 1117, 601, 1107, 624, 1092,
    644, 1072, 659, 1049, 669, 1024, 672, 999, 669, 976, 659, 956, 644, 941, 624, 931, 601, 928, 576, 931, 551, 941,
    528, 956, 508, 976, 493, 999, 483, 1024, 480, 0,
};
static const int16_t music_ink[] = {
    4, 512, 1088, 512, 384, 1216, 192, 1216, 896, 25, 512, 1088, 505, 1129, 486, 1168, 456, 1201, 416, 1227, 370,
    1243, 320, 1248, 270, 1243, 224, 1227, 184, 1201, 154, 1168, 135, 1129, 128, 1088, 135, 1047, 154, 1008, 184,
    975, 224, 949, 270, 933, 320, 928, 370, 933, 416, 949, 456, 975, 486, 1008, 505, 1047, 512, 1088, 0,
};
static const int16_t music_mark[] = {
    25, 1216, 960, 1209, 1001, 1190, 1040, 1160, 1073, 1120, 1099, 1074, 1115, 1024, 1120, 974, 1115, 928, 1099,
    888, 1073, 858, 1040, 839, 1001, 832, 960, 839, 919, 858, 880, 888, 847, 928, 821, 974, 805, 1024, 800, 1074,
    805, 1120, 821, 1160, 847, 1190, 880, 1209, 919, 1216, 960, 0,
};
static const int16_t pkg_ink[] = {
    7, 256, 480, 768, 224, 1280, 480, 1280, 1056, 768, 1312, 256, 1056, 256, 480, 3, 256, 480, 768, 736, 1280, 480,
    2, 768, 736, 768, 1312, 0,
};
static const int16_t pkg_mark[] = {
    2, 1024, 800, 1024, 1056, 2, 896, 928, 1152, 928, 0,
};
static const int16_t lockscreen_ink[] = {
    5, 384, 704, 1152, 704, 1152, 1280, 384, 1280, 384, 704, 15, 544, 704, 544, 512, 552, 454, 574, 400, 610, 354,
    656, 318, 710, 296, 768, 288, 826, 296, 880, 318, 926, 354, 962, 400, 984, 454, 992, 512, 992, 704, 0,
};
static const int16_t lockscreen_mark[] = {
    2, 608, 992, 672, 992, 2, 864, 992, 928, 992, 0,
};
static const int16_t logout_ink[] = {
    4, 832, 256, 320, 256, 320, 1280, 832, 1280, 2, 640, 768, 1280, 768, 0,
};
static const int16_t logout_mark[] = {
    3, 1056, 544, 1280, 768, 1056, 992, 0,
};
static const int16_t restart_ink[] = {
    23, 1216, 768, 1202, 879, 1161, 983, 1095, 1074, 1009, 1145, 908, 1193, 799, 1215, 687, 1209, 580, 1175, 485,
    1116, 408, 1035, 353, 937, 324, 829, 323, 717, 349, 609, 402, 510, 477, 427, 571, 366, 676, 329, 788, 320, 898,
    339, 1000, 385, 1088, 454, 0,
};
static const int16_t restart_mark[] = {
    3, 1088, 224, 1088, 454, 858, 454, 0,
};
static const int16_t shutdown_ink[] = {
    20, 480, 480, 415, 561, 371, 655, 353, 757, 360, 861, 392, 959, 449, 1047, 524, 1117, 616, 1167, 716, 1193, 820,
    1193, 920, 1167, 1012, 1117, 1087, 1047, 1144, 959, 1176, 861, 1183, 757, 1165, 655, 1121, 561, 1056, 480, 0,
};
static const int16_t shutdown_mark[] = {
    2, 768, 224, 768, 672, 0,
};
static const int16_t network_ink[] = {
    5, 576, 256, 960, 256, 960, 576, 576, 576, 576, 256, 5, 224, 960, 608, 960, 608, 1280, 224, 1280, 224, 960, 5,
    928, 960, 1312, 960, 1312, 1280, 928, 1280, 928, 960, 2, 768, 576, 768, 768, 4, 416, 960, 416, 768, 1120, 768,
    1120, 960, 0,
};
static const int16_t network_mark[] = {
    0,
};
static const int16_t network_wait_ink[] = {
    5, 576, 256, 960, 256, 960, 576, 576, 576, 576, 256, 5, 224, 960, 608, 960, 608, 1280, 224, 1280, 224, 960, 5,
    928, 960, 1312, 960, 1312, 1280, 928, 1280, 928, 960, 2, 768, 576, 768, 768, 4, 416, 960, 416, 768, 1120, 768,
    1120, 960, 0,
};
static const int16_t network_wait_mark[] = {
    2, 768, 1120, 769, 1120, 0,
};
static const int16_t network_off_ink[] = {
    5, 576, 256, 960, 256, 960, 576, 576, 576, 576, 256, 5, 224, 960, 608, 960, 608, 1280, 224, 1280, 224, 960, 5,
    928, 960, 1312, 960, 1312, 1280, 928, 1280, 928, 960, 2, 768, 576, 768, 768, 4, 416, 960, 416, 768, 1120, 768,
    1120, 960, 0,
};
static const int16_t network_off_mark[] = {
    2, 256, 1280, 1280, 256, 0,
};

static const struct {
    const char *name;
    const int16_t *ink, *mark;
} icons[] = {
    {"app", app_ink, app_mark},
    {"terminal", terminal_ink, terminal_mark},
    {"editor", editor_ink, editor_mark},
    {"files", files_ink, files_mark},
    {"settings", settings_ink, settings_mark},
    {"tasks", tasks_ink, tasks_mark},
    {"clock", clock_ink, clock_mark},
    {"calc", calc_ink, calc_mark},
    {"screenshot", screenshot_ink, screenshot_mark},
    {"logs", logs_ink, logs_mark},
    {"viewer", viewer_ink, viewer_mark},
    {"music", music_ink, music_mark},
    {"pkg", pkg_ink, pkg_mark},
    {"lockscreen", lockscreen_ink, lockscreen_mark},
    {"logout", logout_ink, logout_mark},
    {"restart", restart_ink, restart_mark},
    {"shutdown", shutdown_ink, shutdown_mark},
    {"network", network_ink, network_mark},
    {"network-wait", network_wait_ink, network_wait_mark},
    {"network-off", network_off_ink, network_off_mark},
};

int gui_icon_find(const char *name)
{
    for (int index = 0; name && index < (int)(sizeof(icons) / sizeof(icons[0])); ++index)
        if (!strcmp(icons[index].name, name))
            return index;
    return -1;
}

static void strokes(gui_canvas *canvas, const int16_t *data, int x, int y, int size, int width_quarters, uint32_t rgb)
{
    gui_mask mask;
    if (!*data || gui_mask_init(&mask, x, y, size, size))
        return;
    /* The stroke's half width: width_quarters / 4 units of the 24-unit grid. */
    const int radius = width_quarters * size * GUI_UNIT / (24 * 4 * 2);
    while (*data) {
        int count = *data++;
        int px = 0, py = 0;
        for (int point = 0; point < count; ++point, data += 2) {
            int nx = x * GUI_UNIT + data[0] * size / 24, ny = y * GUI_UNIT + data[1] * size / 24;
            if (point || count == 1)
                gui_mask_segment(&mask, point ? px : nx, point ? py : ny, nx, ny, radius);
            px = nx;
            py = ny;
        }
    }
    gui_mask_paint(canvas, &mask, rgb);
    gui_mask_free(&mask);
}

void gui_icon_draw(gui_canvas *canvas, int icon, int x, int y, int size, uint32_t ink, uint32_t mark)
{
    if (icon < 0 || icon >= (int)(sizeof(icons) / sizeof(icons[0])))
        icon = 0;
    strokes(canvas, icons[icon].ink, x, y, size, 7, ink);
    strokes(canvas, icons[icon].mark, x, y, size, 8, mark);
}

void gui_icon_tile(gui_canvas *canvas, int icon, int x, int y, int size)
{
    /* The specified tile: radius 12, a 1.5 px border and a 3 px hard shadow at 60 px. */
    const int radius = OK_THEME_RADIUS_ICON * size / 60, border = size >= 40 ? 2 : 1, inner = size * 34 / 60;
    gui_box_shadow(canvas, x, y, size, size, radius, size >= 40 ? OK_THEME_SHADOW_BUTTON : 1, OK_THEME_SHADOW);
    gui_box(canvas, x, y, size, size, radius, OK_THEME_PAPER, OK_THEME_INK, border);
    gui_icon_draw(canvas, icon, x + (size - inner) / 2, y + (size - inner) / 2, inner, OK_THEME_TEXT,
                  OK_THEME_CINNABAR);
}
