/* Exercise the guest policy without changing the host's /etc or credentials. */
#include "gui.h"

#include <errno.h>
#include <sys/stat.h>

#include <string.h>

static const char* marker;
static unsigned hashes;

uint32_t gui_canvas_digest(const gui_canvas* canvas)
{
    (void)canvas;
    return ++hashes;
}

int report_stat(const char* path, struct stat* st)
{
    if (strcmp(path, "/etc/gui-reports") || !strcmp(marker, "absent"))
    {
        errno = ENOENT;
        return -1;
    }
    *st = (struct stat){.st_mode = S_IFREG | 0644};
    if (!strcmp(marker, "link"))
    {
        st->st_mode = S_IFLNK | 0777;
    }
    if (!strcmp(marker, "user"))
    {
        st->st_uid = 1000;
    }
    if (!strcmp(marker, "writable"))
    {
        st->st_mode |= 0020;
    }
    if (!strcmp(marker, "nonempty"))
    {
        st->st_size = 1;
    }
    return 0;
}

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return 2;
    }
    marker = argv[1];
    int expected = !strcmp(marker, "root");
    unsigned key = 41;
    errno = EIO;
    gui_report("OK_TERM key=%u\n", ++key);
    if (errno != EIO || key != 41u + expected || gui_frame_digest(NULL, 1)
        || gui_frame_digest(NULL, 0) != (unsigned)expected || hashes != (unsigned)expected)
    {
        return 1;
    }
    marker = "root";
    const gui_text_edit edit = {.commit = "abc", .commit_length = 3, .preedit = "xy", .preedit_length = 2};
    gui_report_text("OK_EDIT", 1, &edit);
    gui_report("%s", "OK_TERM row=1 text=616263\n");
    return 0;
}
