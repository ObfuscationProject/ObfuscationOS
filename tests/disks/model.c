#include "../../apps/disks/client.h"

#define MIB (1024u * 1024u)
static const struct disk_row rows[] = {
    {.bytes = 256 * MIB,
     .length = 256 * MIB,
     .free_bytes = 92 * MIB,
     .logical = 512,
     .flags = DISK_SYSTEM | DISK_SNAPSHOT,
     .name = "vda",
     .model = "Virtio Block",
     .fs = FS_EXT4,
     .mount = "/"},
    {.bytes = 1024 * MIB,
     .length = 1024 * MIB,
     .free_bytes = DISK_UNKNOWN,
     .logical = 512,
     .flags = DISK_REMOVABLE | DISK_HAS_EXFAT,
     .name = "sata32p2",
     .model = "Atlas SD Reader",
     .review = 3},
    {.bytes = 1024 * MIB,
     .start = MIB,
     .length = 768 * MIB,
     .free_bytes = 446 * MIB,
     .logical = 512,
     .flags = DISK_REMOVABLE | DISK_HAS_EXFAT,
     .name = "sata32p2",
     .model = "Atlas SD Reader",
     .review = 3,
     .part = 1,
     .fs = FS_EXFAT},
    {.bytes = 1024 * MIB,
     .start = 769 * MIB,
     .length = 254 * MIB,
     .free_bytes = 0,
     .logical = 512,
     .flags = DISK_REMOVABLE | DISK_READONLY,
     .name = "sata32p2",
     .model = "Atlas SD Reader",
     .review = 3,
     .part = 2,
     .fs = FS_EXT4}
};

unsigned disk_model_count = 4;
int disk_model_offline, disk_model_wait, disk_model_failure;

uint64_t disk_now(void)
{
    return 100;
}

void disk_close(struct disk_client* c)
{
    c->fd = -1;
}

int disk_start(struct disk_client* c, const struct disk_request* r)
{
    if (disk_model_offline)
    {
        return DISK_OFFLINE;
    }
    *c = (struct disk_client){.request = *r, .fd = 10};
    return DISK_OK;
}

int disk_next(struct disk_client* c)
{
    if (c->request.action)
    {
        return c->used++ ? -1 : DISK_CONFIRM;
    }
    if (disk_model_wait)
    {
        return -1;
    }
    if (disk_model_failure && c->used == 1)
    {
        return disk_model_failure;
    }
    if (c->used >= disk_model_count)
    {
        return DISK_OK;
    }
    c->reply.row = rows[c->used++];
    return DISK_ROW;
}

int disk_commit(struct disk_client* c)
{
    return 1;
}
