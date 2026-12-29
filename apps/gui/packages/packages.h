#ifndef OK_GUI_PACKAGES_H
#define OK_GUI_PACKAGES_H

#include "../../admind/protocol.h"
#include "gui.h"

#include <sys/types.h>

enum pkg_page
{
    READING,
    BROWSE,
    REVIEW,
    PASSWORD,
    AUTHORIZING,
    CHANGING,
    CLOSING
};

enum pkg_kind
{
    INSTALLED,
    SYSTEM,
    INSTALL,
    UPDATE,
    CURRENT,
    NEWER
};

struct package
{
    enum pkg_kind kind;
    char name[25], version[24], token[128], summary[121], license[121];
    unsigned size, download, entries;
    char* additions;
    int visible;
};

struct packages
{
    gui_ui ui;
    gui_chrome* chrome;
    gui_widget *search, *tabs, *list, *details, *refresh, *online, *repair, *all, *change, *remove;
    gui_widget *secret, *cancel, *accept, *origin;
    gui_secret password;
    enum pkg_page page;
    struct package* items;
    int count, updates, selected, batch, total, done;
    unsigned long long download, space;
    unsigned index_download, index_space;
    int update_index, needs_repair, repairing;
    int complete, invalid, reload, submit, stop, final_commit, closing, failed, quit;
    const char *catalog_error, *error, *result, *phase;
    char active[25];
};

int packages_init(struct packages* p, gui_chrome* chrome);
void packages_free(struct packages* p);
void packages_draw(void* user, gui_canvas* canvas);
void packages_key(void* user, const gui_key* key);
void packages_button(void* user, int x, int y, unsigned button, int pressed);
void packages_wheel(void* user, int x, int y, int steps);
void packages_text(void* user, const gui_text_edit* edit);
void packages_filter(struct packages* p);
void packages_close(struct packages* p);
void packages_record(void* user, const char* text, size_t length);
void packages_finish(void* user, int status);
void packages_page(struct packages* p, enum pkg_page page);
int packages_chosen(const struct packages* p, int index);

struct pkg_job
{
    pid_t child;
    int fd, master, slave, exited, status;
    char reply[AD_LINE], line[1024];
    size_t received, used;
    int ticks, auth_failed;
    char request[AD_LINE + AD_BYTES];
    size_t sent, pending;
};

int pkg_read(struct pkg_job* job);
int pkg_auth(struct pkg_job* job, gui_secret* password);
int pkg_command(struct pkg_job* job, const struct packages* p);
int pkg_poll(struct pkg_job* job, struct packages* p, void (*record)(void*, const char*, size_t), void* user);
void pkg_dispose(struct pkg_job* job);

#endif
