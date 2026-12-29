// Run the actual volume generator on a sparse file for offline inspection.
#include "apps/setupd/layout.h"

#include <fcntl.h>
#include <unistd.h>

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static unsigned phase;

static void progress(unsigned stage, unsigned percent)
{
    assert(stage >= phase && percent <= 100);
    phase = stage;
}

int main(int argc, char** argv)
{
    assert(argc == 4);
    int image = open(argv[1], O_RDONLY | O_NOFOLLOW);
    int target = open(argv[2], O_RDWR | O_CREAT | O_EXCL, 0600);
    uint64_t sectors = strtoull(argv[3], NULL, 10) * 2048;
    uint64_t used = sectors > SETUP_MAX_SECTORS ? SETUP_MAX_SECTORS : sectors;
    assert(image >= 0 && target >= 0 && !ftruncate(target, sectors * 512));
    assert(!setup_prepare(image, sectors, progress));
    struct setup_disk disk = {.logical = 4096, .sectors = sectors, .writable = 1};
    assert(!setup_volume(image, target, 0, &disk, 1, progress) && phase == VERIFYING);
    uint8_t first[4096];
    assert(setup_read(target, first, sizeof(first), 0) && !memcmp(first, SETUP_SYSTEM, sizeof(SETUP_SYSTEM)));
    assert(disk_le32(first + 1028) == used / 8);
    assert(!close(target) && !close(image));
}
