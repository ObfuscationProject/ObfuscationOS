#pragma once
#include "../../disks/client.h"
#include "appkit.h"

enum
{
    DISKS_WIDTH = 604,
    DISKS_HEIGHT = 368
};

struct disks
{
    ak_app* app;
    ak_view *caption, *list, *bar, *model, *identity, *capacity, *mount, *health, *status, *progress;
    ak_view *refresh, *actions[DISK_EXT4 + 1], *cancel, *erase;
    struct disk_row* rows;
    int count, selected, zh, busy, review, committed, result;
    struct disk_client client;
    uint64_t commit_at;
    char name[28];
    unsigned part;
};

int disks_build(struct disks* d);
int disks_append(struct disks* d, const struct disk_row* row);
void disks_select(struct disks* d, int index);
void disks_refresh(struct disks* d);
void disks_tick(ak_app* app, int id, void* user);
