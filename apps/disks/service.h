#pragma once
#include "protocol.h"

struct disk
{
    unsigned count;
    struct disk_row rows[PART_MAX + 1];
};

struct disk_service
{
    void* context;
    /* A claim pins the medium and excludes mounts until close. */
    int (*scan)(void*, unsigned slot, struct disk*);
    int (*claim)(void*, const struct disk_row*, int* fd);
    int (*control)(void*, const struct disk_row*, unsigned action, unsigned uid);
    int (*active)(void*, unsigned uid);
    int (*send)(void*, unsigned event, const struct disk_row*);
};

int disk_serve(struct disk_service* service, unsigned uid, const struct disk_request* request);
int disk_probe(int fd, struct disk* disk);
int disk_format(int fd, const struct disk_row* row, unsigned action, unsigned uid, int check_only);
int disk_error(int error);
int disk_boot(const char* text, struct disk_row* disks, unsigned* count);
int disk_session(const char* text, unsigned uid);
int disk_devices(struct disk_service* service);
