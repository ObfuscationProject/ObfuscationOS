// Install into a new regular file, using the actual raw write path.
#include "apps/setupd/install.h"

#include <fcntl.h>
#include <unistd.h>

#include <assert.h>

static unsigned phase;

static void progress(unsigned stage, unsigned percent)
{
    assert(stage >= phase && percent <= 100);
    phase = stage;
}

int main(int argc, char** argv)
{
    assert(argc == 3);
    int image = open(argv[1], O_RDONLY | O_NOFOLLOW);
    int target = open(argv[2], O_RDWR | O_CREAT | O_EXCL, 0600);
    assert(image >= 0 && target >= 0 && !ftruncate(target, SETUP_BYTES));
    struct setup_disk disk = {.name = "vdb", .writable = 1, .sectors = SETUP_BYTES / 512};
    struct setup_reply row;
    assert(setup_inspect(target, &disk, 0, &row) && row.state == AVAILABLE);
    assert(setup_write(image, target, &disk, 0, &row, progress) == COMPLETE && phase == VERIFYING);
    assert(setup_inspect(target, &disk, 0, &row) && row.content == CONTENT_SYSTEM);
    assert(!close(target) && !close(image));
}
