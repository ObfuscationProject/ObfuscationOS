/* Production notice actions and Files navigation, with a simulated disk worker. */
#include "../../apps/gui/desktop/desktop.h"

#include "../../apps/disks/client.h"
#include "../../apps/gui/files/view.h"
#include "../../apps/gui/media.h"

#include <errno.h>

#include <assert.h>
#include <stdio.h>

struct desktop
{
    struct media_snapshot media;
    int media_seen, entry_count;
    uint64_t media_due;
    dk_notice notice;
    struct disk_client disk;
    struct disk_request mount;
    dk_entry entries[1];
};

static struct media_snapshot current;
static unsigned notices, opened;
static int reply;
static char body[160];

static void post(struct desktop* d, const char* title, const char* text, const char* reopen)
{
    assert(!strcmp(title, "usb1"));
    ++notices;
    strcpy(body, text);
}

static void post_item(struct desktop* d, dk_notice item, const char* title, const char* text, const char* reopen)
{
    d->notice = item;
    post(d, title, text, reopen);
}

int disk_start(struct disk_client* c, const struct disk_request* r)
{
    assert(disk_valid(r));
    c->fd = 1;
    c->request = *r;
    return DISK_OK;
}

void disk_close(struct disk_client* c)
{
    c->fd = -1;
}

int disk_next(struct disk_client* c)
{
    int result = reply;
    reply = DISK_OK;
    return result;
}

static void start_at(struct desktop* d, int entry, const char* path)
{
    assert(!entry && !strcmp(path, "/media/usb1"));
    ++opened;
}

#define media_read(dst) (*(dst) = current, 1)
#define ending(d) 0
#define schedule(d) ((void)0)
#define notify(d, title, text) post(d, title, text, NULL)
#define gui_now_ms() 1
#include "../../apps/gui/desktop/media_actions.h"

static void actions(void)
{
    struct desktop d = {.entry_count = 1, .entries = {{.id = "files"}}, .disk.fd = -1};
    struct media_state* slot = &current.slots[1];
    media_check(&d);
    *slot = (struct media_state){.name = "usb1", .sectors = 64, .arrival = 1, .review = 8};
    media_check(&d);
    media_check(&d);
    assert(notices == 1 && d.notice.review == 8);
    media_action(&d, 1);
    assert(d.disk.request.action == DISK_LIST);
    d.disk.reply.row =
        (struct disk_row){.name = "usb1", .review = 8, .flags = DISK_REMOVABLE, .part = 2, .fs = FS_EXT4};
    reply = DISK_ROW;
    media_reply(&d);
    assert(!opened && d.disk.request.action == DISK_MOUNT && d.disk.request.part == 2 && d.disk.request.review == 8);
    media_reply(&d);
    assert(opened == 1);
    slot->mounted = 1;
    ++slot->review;
    media_check(&d);
    uint64_t generation = 0;
    assert(notices == 1 && media_directory(&current, "/media/usb1/photos", &generation) && generation == 1);
    slot->mounted = slot->sectors = 0;
    media_check(&d);
    assert(notices == 2 && strstr(body, "No writes") && !media_directory(&current, "/media/usb1", &generation));
    assert(media_directory(&current, "/media/usb10", &generation));
    slot->sectors = 64;
    ++slot->arrival;
    media_check(&d);
    media_action(&d, 0);
    assert(d.disk.request.action == DISK_EJECT && d.disk.request.review == 9);
    media_reply(&d);
    slot->safe = slot->arrival;
    slot->sectors = 0;
    media_check(&d);
    assert(notices == 4 && strstr(body, "Safe"));
    slot->sectors = 64;
    ++slot->arrival;
    media_check(&d);
    slot->unwritten = 1;
    slot->sectors = 0;
    media_check(&d);
    media_check(&d);
    assert(notices == 6 && strstr(body, "not written"));
}

static int list(void* context, const char* path, files_entry** entries, size_t* count)
{
    return !strcmp(path, "/home/test") ? 0 : ENODEV;
}

const char* gui_text(const char* en, const char* zh)
{
    return en;
}

int gui_set_text(gui_widget* widget, const char* text)
{
    return 0;
}

void gui_list_clear(gui_widget* list)
{
}

int gui_list_add(gui_widget* list, const char* line)
{
    return 0;
}

gui_widget* gui_focused(gui_ui* ui)
{
    return NULL;
}

void gui_focus(gui_ui* ui, gui_widget* widget)
{
}

void files_controls(files_app* app)
{
}

void files_pointer_cancel(files_app* app)
{
}

void files_hide_preview(files_app* app)
{
}

int files_page(files_app* app)
{
    return 1;
}

void files_show_cursor(files_app* app)
{
}

void arc_free(archive* a)
{
}

int main(void)
{
    actions();
    static files_app app;
    gui_widget field = {.text = ""};
    app.name_entry = app.path_entry = app.list = app.status = app.preview = &field;
    app.io.list = list;
    app.places.count = 1;
    strcpy(app.places.paths[0], "/home/test");
    files_chdir(&app, "/media/usb1/photos");
    assert(!strcmp(app.cwd, "/home/test") && strstr(app.message, "returned home") && !app.pending);
    files_chdir(&app, "/local");
    assert(!strcmp(app.cwd, "/local") && strstr(app.message, "Cannot list"));
}
