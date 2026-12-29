#include "client.h"

#include <poll.h>

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static void show(const struct disk_row* r)
{
    printf("%s %u  %s  ", r->name, r->part, r->model);
    if (r->length == DISK_UNKNOWN)
    {
        printf("-");
    }
    else
    {
        printf("%" PRIu64 " bytes", r->length);
    }
    printf("  %s  %s", disk_fs_name(r->fs), r->mount[0] ? r->mount : "-");
    if (r->free_bytes != DISK_UNKNOWN)
    {
        printf("  free=%" PRIu64, r->free_bytes);
    }
    if (r->errors != DISK_UNKNOWN)
    {
        printf("  errors=%" PRIu64, r->errors);
    }
    if (r->flags & DISK_SYSTEM)
    {
        printf("  system");
    }
    if (r->flags & DISK_SNAPSHOT)
    {
        printf("  boot");
    }
    if (r->flags & DISK_REMOVABLE)
    {
        printf("  removable");
    }
    if (r->flags & DISK_READONLY)
    {
        printf("  read-only");
    }
    if (r->flags & DISK_BAD_TABLE)
    {
        printf("  invalid table");
    }
    putchar('\n');
}

static int run(struct disk_request* r, struct disk_row* selected)
{
    struct disk_client c;
    int error = disk_start(&c, r);
    if (error)
    {
        return error;
    }
    for (;;)
    {
        int code = disk_next(&c);
        if (code < 0)
        {
            struct pollfd wait = {c.fd, POLLIN, 0};
            if (poll(&wait, 1, 1000) < 0)
            {
                error = DISK_OFFLINE;
                break;
            }
        }
        else if (code == DISK_ROW)
        {
            struct disk_row* row = &c.reply.row;
            if (!selected)
            {
                show(row);
            }
            else if (!strcmp(selected->name, row->name) && selected->part == row->part)
            {
                *selected = *row;
            }
        }
        else if (code < DISK_READY)
        {
            error = code;
            break;
        }
        else if (code != DISK_READY)
        {
            fprintf(stderr, "%s\n", disk_message(code, 0));
            if (code == DISK_CONFIRM && !disk_commit(&c))
            {
                error = DISK_OFFLINE;
                break;
            }
        }
    }
    disk_close(&c);
    return error;
}

static int command(int argc, char** argv)
{
    struct disk_request query = {.magic = DISK_MAGIC};
    if (argc == 2 && !strcmp(argv[1], "list"))
    {
        return run(&query, NULL);
    }
    unsigned action = 1;
    while (action <= DISK_EXT4 && strcmp(argv[1], disk_action_name(action)))
    {
        ++action;
    }
    if (action > DISK_EXT4 || argc != ((action == DISK_EJECT || action == DISK_TABLE) ? 3 : 4)
        || strlen(argv[2]) >= sizeof(query.name))
    {
        return DISK_INVALID;
    }
    unsigned part = 0;
    if (argc == 4)
    {
        if (!argv[3][0] || (argv[3][0] == '0' && argv[3][1]))
        {
            return DISK_INVALID;
        }
        for (const char* p = argv[3]; *p; p++)
        {
            if (*p < '0' || *p > '9' || (part = part * 10 + *p - '0') > PART_MAX)
            {
                return DISK_INVALID;
            }
        }
    }
    struct disk_row selected = {.part = part};
    strcpy(selected.name, argv[2]);
    int error = run(&query, &selected);
    if (error)
    {
        return error;
    }
    if (!selected.bytes)
    {
        return DISK_CHANGED;
    }
    if ((error = disk_allowed(&selected, action)))
    {
        return error;
    }
    if (action >= DISK_TABLE)
    {
        char confirmation[32];
        fprintf(
            stderr,
            "Erase %s on %s (%s, %" PRIu64 " bytes) for %s?\n",
            part ? "the partition" : "the entire disk",
            selected.name,
            selected.model,
            selected.bytes,
            disk_action_name(action)
        );
        if (part)
        {
            fprintf(stderr, "Partition %u, %" PRIu64 " bytes\n", part, selected.length);
        }
        fprintf(stderr, "Type the disk name to continue: ");
        if (!fgets(confirmation, sizeof(confirmation), stdin) || !strchr(confirmation, '\n'))
        {
            return DISK_CANCELLED;
        }
        *strchr(confirmation, '\n') = 0;
        if (strcmp(confirmation, selected.name))
        {
            return DISK_CANCELLED;
        }
    }
    query.action = action;
    query.review = selected.review;
    query.part = part;
    strcpy(query.name, selected.name);
    return run(&query, NULL);
}

int main(int argc, char** argv)
{
    int code = argc < 2 ? DISK_INVALID : command(argc, argv);
    if (code == DISK_INVALID)
    {
        fputs("usage: diskctl list | eject|table DISK | mount|unmount|fat32|exfat|ext4 DISK PART\n", stderr);
    }
    else if (code)
    {
        fprintf(stderr, "diskctl: %s\n", disk_message(code, 0));
    }
    return code == DISK_INVALID ? 2 : !!code;
}
