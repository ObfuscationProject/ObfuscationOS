#include "disks.h"
#include "gui.h"

#include <stdlib.h>
#include <string.h>

int main(int argc, char** argv)
{
    const char* dir = NULL;
    if (argc == 3 && !strcmp(argv[1], "--font-dir"))
    {
        dir = argv[2];
    }
    else if (argc != 1)
    {
        return 2;
    }
    struct disks d = {.client.fd = -1};
    const char* title = gui_display_name("disks", gui_text("Disks", "磁盘"));
    int error = ak_create(&d.app, "org.obfuscationos.disks", dir);
    if (!error)
    {
        error = disks_build(&d);
    }
    if (!error)
    {
        error = ak_timer(d.app, 1, 80, 1, disks_tick, &d);
    }
    if (!error)
    {
        disks_refresh(&d);
        error = ak_run(d.app, title, DISKS_WIDTH, DISKS_HEIGHT);
    }
    disk_close(&d.client);
    ak_destroy(d.app);
    free(d.rows);
    return !!error;
}
