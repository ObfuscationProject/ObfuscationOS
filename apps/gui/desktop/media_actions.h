/* Called from the shell timer. Only a click starts a disk worker. */
static void media_check(struct desktop* d)
{
    struct media_snapshot next;
    if (!media_read(&next))
    {
        return;
    }
    for (unsigned i = 0; d->media_seen && i < DISK_MAX; ++i)
    {
        const struct media_state *old = &d->media.slots[i], *now = &next.slots[i];
        if (media_pulled(old, now))
        {
            post(
                d,
                old->name,
                now->unwritten
                    ? gui_text("Drive removed. Some changes were not written.", "驱动器已拔出，部分更改未写入。")
                    : gui_text("Drive removed. No writes were pending.", "驱动器已拔出，没有待写入的数据。"),
                "disks"
            );
        }
        if (media_arrived(old, now))
        {
            dk_notice item = {.review = now->review};
            strcpy(item.disk, now->name);
            post_item(d, item, now->name, gui_text("USB drive connected", "已连接 USB 驱动器"), "disks");
        }
    }
    d->media_seen = 1;
    d->media = next;
}

static void media_error(struct desktop* d, int code)
{
    post(d, d->mount.name, gui_text(disk_message(code, 0), disk_message(code, 1)), "disks");
}

static void media_action(struct desktop* d, int open_drive)
{
    if (d->disk.fd >= 0 || ending(d))
    {
        return;
    }
    d->mount = (struct disk_request){
        .magic = DISK_MAGIC,
        .action = open_drive ? DISK_MOUNT : DISK_EJECT,
        .review = d->notice.review
    };
    strcpy(d->mount.name, d->notice.disk);
    const struct disk_request list = {.magic = DISK_MAGIC};
    int code = disk_start(&d->disk, open_drive ? &list : &d->mount);
    if (code)
    {
        media_error(d, code);
    }
    d->media_due = gui_now_ms();
    schedule(d);
}

static void media_reply(struct desktop* d)
{
    for (int i = 0; i < 64; ++i)
    {
        int code = disk_next(&d->disk);
        if (code < 0)
        {
            return;
        }
        if (code == DISK_ROW)
        {
            const struct disk_row* row = &d->disk.reply.row;
            if (!strcmp(row->name, d->mount.name) && row->review == d->mount.review && d->mount.part == 0
                && !disk_allowed(row, DISK_MOUNT))
            {
                d->mount.part = row->part;
            }
        }
        if (code >= DISK_READY)
        {
            continue;
        }
        unsigned action = d->disk.request.action;
        disk_close(&d->disk);
        if (!code && action == DISK_LIST)
        {
            code = disk_start(&d->disk, &d->mount);
            if (!code)
            {
                return;
            }
        }
        if (code)
        {
            media_error(d, code);
        }
        else if (action == DISK_EJECT)
        {
            notify(d, d->mount.name, gui_text("Safe to remove", "可以安全拔出"));
        }
        else
        {
            for (int j = 0; j < d->entry_count; ++j)
            {
                if (!strcmp(d->entries[j].id, "files"))
                {
                    char path[64];
                    snprintf(path, sizeof(path), "/media/%s", d->mount.name);
                    start_at(d, j, path);
                    break;
                }
            }
        }
        return;
    }
}
