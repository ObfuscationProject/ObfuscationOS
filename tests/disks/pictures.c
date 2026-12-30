#include "../../apps/gui/disks/disks.h"
#include "../../lib/image/png_encode.h"
#include "kit_internal.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern unsigned disk_model_count;
extern int disk_model_offline, disk_model_wait, disk_model_failure;

static void picture(struct disks* d, const char* dir, const char* name)
{
    static uint32_t pixels[DISKS_WIDTH * DISKS_HEIGHT], reference[DISKS_WIDTH * DISKS_HEIGHT];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, DISKS_WIDTH, DISKS_HEIGHT, DISKS_WIDTH);
    kit_draw(d->app, &canvas);
    gui_canvas_init(&canvas, reference, DISKS_WIDTH, DISKS_HEIGHT, DISKS_WIDTH);
    memset(reference, 0xff, sizeof(reference));
    kit_draw(d->app, &canvas);
    assert(!memcmp(pixels, reference, sizeof(pixels)));
    printf("%s %08x\n", name, gui_canvas_digest(&canvas));
    if (!dir)
    {
        return;
    }
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.png", dir, name);
    unsigned char* png;
    size_t length;
    assert(!png_encode(pixels, DISKS_WIDTH, DISKS_HEIGHT, DISKS_WIDTH, &png, &length));
    FILE* out = fopen(path, "wb");
    assert(out && fwrite(png, 1, length, out) == length && !fclose(out));
    free(png);
}

int main(int argc, char** argv)
{
    assert(argc == 2 || argc == 3);
    for (int zh = 0; zh <= 1; zh++)
    {
        struct disks d = {0};
        gui_names_configure(GUI_NAMES_PLAIN, zh ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
        assert(!ak_create(&d.app, "org.obfuscationos.disks", argv[1]) && !disks_build(&d));
        disk_model_count = 4;
        disks_refresh(&d);
        disks_tick(d.app, 1, &d);
        assert(d.count == 4 && !d.selected && ak_focus(d.actions[DISK_TABLE]));
        gui_key down = {.pressed = 1, .sym = GUI_KEY_DOWN}, enter = {.pressed = 1, .sym = GUI_KEY_ENTER};
        kit_key(d.app, &down);
        kit_key(d.app, &down);
        disks_tick(d.app, 1, &d);
        assert(d.selected == 2 && !d.busy);
        picture(&d, zh ? NULL : argv[2], "disks");
        assert(!ak_focus(d.actions[DISK_FAT32]));
        kit_key(d.app, &enter);
        assert(d.review == DISK_FAT32 && !ak_focus(d.erase));
        kit_key(d.app, &(gui_key){.pressed = 1, .sym = GUI_KEY_ESCAPE});
        assert(!d.review && !d.busy && ak_focused(d.app) == d.list);
        assert(!ak_focus(d.actions[DISK_FAT32]));
        kit_key(d.app, &enter);
        assert(d.review == DISK_FAT32 && ak_focused(d.app) == d.cancel);
        picture(&d, zh ? argv[2] : NULL, "disks-review-zh");
        kit_key(d.app, &(gui_key){.pressed = 2, .sym = GUI_KEY_ENTER});
        assert(d.review && !d.busy);
        kit_key(d.app, &enter);
        assert(!d.review && !d.busy);
        kit_pointer(d.app, 232, 280, 1);
        kit_pointer(d.app, 232, 280, 0);
        assert(d.review && !ak_focus(d.erase));
        kit_key(d.app, &enter);
        disks_tick(d.app, 1, &d);
        assert(d.busy == DISK_FAT32 && d.commit_at && ak_focused(d.app) == d.cancel);
        kit_key(d.app, &enter);
        assert(!d.busy && !d.committed && d.client.fd < 0);
        kit_key(d.app, &down);
        disks_tick(d.app, 1, &d);
        assert(d.selected == 3 && ak_focus(d.actions[DISK_EXT4]) && strstr(ak_text(d.mount), zh ? "已满" : "Full"));
        disk_model_count = 0;
        disks_refresh(&d);
        disks_tick(d.app, 1, &d);
        assert(d.selected == -1 && !d.count && ak_focused(d.app) == d.refresh);
        disk_model_offline = 1;
        disks_refresh(&d);
        assert(!d.busy && d.selected == -1 && !strcmp(ak_text(d.status), disk_message(DISK_OFFLINE, zh)));
        disk_model_offline = 0;
        disk_model_wait = 1;
        disk_model_count = 4;
        disks_refresh(&d);
        disks_tick(d.app, 1, &d);
        assert(d.busy && !d.count);
        disk_model_wait = 0;
        disk_model_failure = DISK_OFFLINE;
        disks_tick(d.app, 1, &d);
        assert(!d.busy && !d.count && d.selected == -1);
        disk_model_failure = DISK_CONFIRM;
        disks_refresh(&d);
        disks_tick(d.app, 1, &d);
        assert(!d.busy && !d.count && !d.commit_at && !d.committed);
        disk_model_failure = 0;
        struct disk_row row = {.name = "long", .bytes = 512, .length = 512, .logical = 512};
        memset(row.name, 'a', sizeof(row.name) - 1);
        assert(disks_append(&d, &row));
        row.start = 1;
        assert(!disks_append(&d, &row));
        row.start = 0;
        memset(row.name, 'b', sizeof(row.name));
        assert(!disks_append(&d, &row));
        ak_destroy(d.app);
        free(d.rows);
    }
}
