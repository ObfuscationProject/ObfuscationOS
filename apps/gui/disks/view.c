#include "disks.h"
#include "gui.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define T(en, zh) gui_text(en, zh)

static const char* label(unsigned action)
{
    switch (action)
    {
        case DISK_MOUNT:
            return T("Mount", "挂载");
        case DISK_UNMOUNT:
            return T("Unmount", "卸载");
        case DISK_EJECT:
            return T("Eject", "弹出");
        case DISK_TABLE:
            return T("New table…", "新建分区表…");
        case DISK_FAT32:
            return "FAT32";
        case DISK_EXFAT:
            return "exFAT";
        default:
            return "ext4";
    }
}

static void bar(ak_view* view, gui_canvas* c, int x, int y, void* user)
{
    struct disks* d = user;
    if (d->selected < 0)
    {
        return;
    }
    int width = ak_bounds(view).width - 16;
    gui_fill(c, x + 4, y + 4, width, 24, OK_THEME_AGED);
    struct disk_row* current = d->rows + d->selected;
    for (int i = 0; i < d->count; ++i)
    {
        const struct disk_row* r = &d->rows[i];
        if (strcmp(r->name, current->name) || !r->bytes || r->length == DISK_UNKNOWN)
        {
            continue;
        }
        if (!r->part && i + 1 < d->count && d->rows[i + 1].part)
        {
            continue;
        }
        int left = (int)((double)r->start / r->bytes * width);
        int right = (int)((double)(r->start + r->length) / r->bytes * width);
        uint32_t colour = i == d->selected ? OK_THEME_CINNABAR : i % 2 ? OK_THEME_DAI : OK_THEME_GAMBOGE;
        gui_fill(c, x + 4 + left, y + 4, right - left > 2 ? right - left - 2 : 1, 24, colour);
    }
}

static void controls(struct disks* d)
{
    int enabled = d->selected >= 0 && !d->review && !d->busy;
    ak_show(d->list, !d->review);
    ak_show(d->refresh, !d->review);
    ak_view* facts[] = {d->model, d->identity, d->capacity, d->mount, d->health, d->status};
    for (unsigned i = 0; i < sizeof(facts) / sizeof(*facts); ++i)
    {
        ak_rect area = ak_bounds(facts[i]);
        area.x = d->review ? 16 : 212;
        area.width = d->review ? 572 : 376;
        ak_place(facts[i], area);
    }
    ak_enable(d->list, !d->busy && !d->review);
    ak_enable(d->refresh, !d->busy && !d->review);
    for (unsigned a = 1; a <= DISK_EXT4; a++)
    {
        ak_enable(d->actions[a], enabled && !disk_allowed(&d->rows[d->selected], a));
        ak_show(d->actions[a], !d->review && !d->busy);
    }
    int mounted = d->selected >= 0 && d->rows[d->selected].mount[0];
    ak_show(d->actions[DISK_MOUNT], !d->review && !d->busy && !mounted);
    ak_show(d->actions[DISK_UNMOUNT], !d->review && !d->busy && mounted);
    ak_show(d->cancel, d->review || (d->busy >= DISK_TABLE && !d->committed));
    ak_show(d->erase, !!d->review);
    ak_show(d->progress, !!d->busy);
    ak_show(d->caption, !d->review && !d->busy);
    ak_show(d->bar, !d->review && d->selected >= 0);
}

static void status(struct disks* d, int code)
{
    ak_set_text(d->status, disk_message(code, d->zh));
}

void disks_select(struct disks* d, int index)
{
    d->selected = index >= 0 && index < d->count ? index : -1;
    controls(d);
    if (d->selected < 0)
    {
        ak_set_text(d->model, T("No disks found", "未找到磁盘"));
        ak_set_text(d->identity, T("Connect a disk, then choose Refresh.", "请连接磁盘，然后选择刷新。"));
        ak_set_text(d->capacity, "");
        ak_set_text(d->mount, "");
        ak_set_text(d->health, "");
        return;
    }
    struct disk_row* r = d->rows + d->selected;
    if (!d->busy)
    {
        gui_report(
            "OK_DISKS rows=%d selected=%d removable=%d part=%u fs=%u mounted=%d\n",
            d->count,
            d->selected,
            !!(r->flags & DISK_REMOVABLE),
            r->part,
            r->fs,
            !!*r->mount
        );
    }
    char text[192], size[32], free_space[32];
    disk_size(size, r->length);
    disk_size(free_space, r->free_bytes);
    ak_set_text(d->model, r->model[0] ? r->model : T("Unknown model", "未知型号"));
    const char* type = r->flags & DISK_SYSTEM      ? T("System", "系统盘")
                       : r->flags & DISK_REMOVABLE ? T("Removable", "可移动")
                                                   : T("Fixed", "固定磁盘");
    snprintf(
        text,
        sizeof(text),
        "%s   /   %s   ·   %u B%s",
        r->name,
        type,
        r->logical,
        r->flags & DISK_READONLY ? T("   ·   Read only", "   ·   只读") : ""
    );
    ak_set_text(d->identity, text);
    snprintf(text, sizeof(text), "%s    %s    %s  %s", disk_fs_name(r->fs), size, T("Free", "可用"), free_space);
    ak_set_text(d->capacity, text);
    snprintf(
        text,
        sizeof(text),
        "%s%s%s",
        r->flags & DISK_BAD_TABLE ? T("Invalid partition table", "分区表无效")
        : r->mount[0]             ? T("Mounted at   ", "挂载于   ")
        : r->flags & DISK_IN_USE  ? T("Disk in use", "磁盘正在使用")
                                  : T("Not mounted", "未挂载"),
        r->mount,
        r->free_bytes == 0 ? T("   ·   Full", "   ·   已满") : ""
    );
    ak_set_text(d->mount, text);
    char errors[32] = "—";
    if (r->errors != DISK_UNKNOWN)
    {
        snprintf(errors, sizeof(errors), "%" PRIu64, r->errors);
    }
    snprintf(
        text,
        sizeof(text),
        "%s  %s%s",
        T("I/O errors", "读写错误"),
        errors,
        r->flags & DISK_SNAPSHOT ? T("    ·    Boot snapshot", "    ·    启动时信息") : ""
    );
    ak_set_text(d->health, text);
}

int disks_append(struct disks* d, const struct disk_row* row)
{
    if (d->count >= 4096 || !row->name[0] || !row->bytes || row->part > PART_MAX || row->name[sizeof(row->name) - 1]
        || row->model[sizeof(row->model) - 1] || row->mount[sizeof(row->mount) - 1] || row->fs > FS_ISO
        || row->start > row->bytes || (row->length != DISK_UNKNOWN && row->length > row->bytes - row->start))
    {
        return 0;
    }
    if (!(d->count % 32))
    {
        void* rows = realloc(d->rows, (d->count + 32) * sizeof(*d->rows));
        if (!rows)
        {
            return 0;
        }
        d->rows = rows;
    }
    char text[96], size[32];
    disk_size(size, row->length);
    if (row->part)
    {
        snprintf(text, sizeof(text), "    %u    %s   %s", row->part, disk_fs_name(row->fs), size);
    }
    else
    {
        snprintf(text, sizeof(text), "%s    %s", row->name, size);
    }
    if (ak_append(d->list, 0, text))
    {
        return 0;
    }
    d->rows[d->count++] = *row;
    return 1;
}

static void start(struct disks* d, unsigned action)
{
    struct disk_request request = {.magic = DISK_MAGIC, .action = action};
    d->review = d->committed = 0;
    d->commit_at = 0;
    if (d->selected >= 0)
    {
        const struct disk_row* r = &d->rows[d->selected];
        strcpy(d->name, r->name);
        d->part = r->part;
        if (action)
        {
            strcpy(request.name, r->name);
            request.part = r->part;
            request.review = r->review;
        }
    }
    if (!action)
    {
        ak_clear(d->list);
        d->count = 0;
        d->selected = -1;
    }
    d->busy = action ? (int)action : -1;
    disks_select(d, d->selected);
    status(d, action ? DISK_CHECKING : DISK_ROW);
    ak_set_value(d->progress, 5);
    if (disk_start(&d->client, &request))
    {
        d->busy = 0;
        d->count = 0;
        ak_clear(d->list);
        disks_select(d, -1);
        status(d, DISK_OFFLINE);
        ak_focus(d->refresh);
    }
    else if (action >= DISK_TABLE)
    {
        ak_focus(d->cancel);
    }
}

void disks_refresh(struct disks* d)
{
    d->result = DISK_READY;
    start(d, DISK_LIST);
}

static void review(struct disks* d, unsigned action)
{
    const struct disk_row* r = &d->rows[d->selected];
    char text[160], size[32];
    d->review = (int)action;
    controls(d);
    disk_size(size, r->bytes);
    snprintf(text, sizeof(text), "%s    %s   (%" PRIu64 " B)", r->name, size, r->bytes);
    ak_set_text(d->identity, text);
    if (action == DISK_TABLE)
    {
        ak_set_text(d->capacity, T("Replace the table with one GPT partition?", "要重建分区表并创建一个 GPT 分区吗？"));
        ak_set_text(d->mount, T("All partitions on this disk will be lost.", "此磁盘的所有分区都将丢失。"));
    }
    else
    {
        snprintf(
            text,
            sizeof(text),
            T("Format partition %u as %s?", "要将分区 %u 格式化为 %s 吗？"),
            r->part,
            label(action)
        );
        ak_set_text(d->capacity, text);
        ak_set_text(d->mount, T("All files on this partition will be lost.", "此分区上的所有文件都将丢失。"));
    }
    ak_set_text(d->health, T("Check the model and size before erasing.", "擦除前请核对型号和容量。"));
    ak_set_text(d->status, T("This cannot be undone.", "此操作无法撤销。"));
    ak_focus(d->cancel);
}

static void press(ak_view* v, int value, void* user)
{
    struct disks* d = user;
    if (v == d->cancel && (d->review || (d->busy >= DISK_TABLE && !d->committed)))
    {
        disk_close(&d->client);
        d->busy = d->review = 0;
        disks_select(d, d->selected);
        status(d, DISK_CANCELLED);
        ak_focus(d->list);
        return;
    }
    if (d->busy)
    {
        return;
    }
    if (d->review)
    {
        if (v == d->erase)
        {
            start(d, d->review);
        }
        return;
    }
    if (v == d->refresh)
    {
        disks_refresh(d);
        return;
    }
    if (d->selected != ak_value(d->list))
    {
        disks_select(d, ak_value(d->list));
        return;
    }
    if (d->selected < 0)
    {
        return;
    }
    for (unsigned a = 1; a <= DISK_EXT4; ++a)
    {
        if (v == d->actions[a] && !disk_allowed(d->rows + d->selected, a))
        {
            if (a >= DISK_TABLE)
            {
                review(d, a);
            }
            else
            {
                start(d, a);
            }
        }
    }
}

static void finish(struct disks* d, int code)
{
    disk_close(&d->client);
    int action = d->busy;
    d->busy = 0;
    if (action > 0)
    {
        gui_report("OK_DISKS action=%d result=%d\n", action, code);
        d->result = code;
        start(d, DISK_LIST);
        return;
    }
    int selected = 0;
    if (code)
    {
        d->count = 0;
        ak_clear(d->list);
    }
    for (int i = 0; i < d->count; i++)
    {
        if (!strcmp(d->rows[i].name, d->name) && d->rows[i].part == d->part)
        {
            selected = i;
        }
    }
    if (d->count)
    {
        ak_set_value(d->list, selected);
    }
    disks_select(d, selected);
    ak_focus(d->count ? d->list : d->refresh);
    if (code || d->result != DISK_READY)
    {
        status(d, code ? code : d->result);
    }
    else
    {
        ak_set_text(
            d->status,
            T("↑ ↓ Select      Tab Move      Enter Choose", "↑ ↓ 选择      Tab 移动      Enter 确认")
        );
    }
}

void disks_tick(ak_app* app, int id, void* user)
{
    struct disks* d = user;
    if (!d->busy)
    {
        if (!d->review && d->selected != ak_value(d->list))
        {
            disks_select(d, ak_value(d->list));
        }
        return;
    }
    if (d->commit_at && disk_now() >= d->commit_at)
    {
        d->commit_at = 0;
        d->committed = 1;
        controls(d);
        if (!disk_commit(&d->client))
        {
            finish(d, DISK_OFFLINE);
            return;
        }
    }
    for (int i = 0; i < 64; i++)
    {
        int code = disk_next(&d->client);
        if (code < 0)
        {
            break;
        }
        if (code < DISK_READY)
        {
            finish(d, code);
            break;
        }
        /* A list cannot ask us to commit a change. Only an erase that
         * passed review may ask once, before writing begins. */
        if ((d->busy < 0 && code != DISK_READY && code != DISK_ROW) || (d->busy > 0 && code == DISK_ROW)
            || (code == DISK_CONFIRM && (d->busy < DISK_TABLE || d->commit_at || d->committed)))
        {
            finish(d, DISK_INVALID);
            break;
        }
        if (code == DISK_ROW)
        {
            if (!disks_append(d, &d->client.reply.row))
            {
                finish(d, DISK_INVALID);
                break;
            }
        }
        else if (code != DISK_READY)
        {
            status(d, code);
            if (code == DISK_CONFIRM)
            {
                d->commit_at = disk_now() + 1500;
            }
            ak_set_value(
                d->progress,
                code == DISK_CHECKING  ? 15
                : code == DISK_CONFIRM ? 30
                : code == DISK_WRITING ? 60
                                       : 95
            );
        }
    }
}

int disks_build(struct disks* d)
{
    d->selected = -1;
    d->client.fd = -1;
    d->zh = gui_names_locale() == GUI_LOCALE_ZH;
#define ADD(kind, field, x, y, w, h, text)                                                                             \
    if (ak_add(d->app, kind, (ak_rect){x, y, w, h}, text, press, d, &d->field))                                        \
    return 1
    ADD(AK_LIST, list, 16, 16, 180, 284, "");
    ADD(AK_BUTTON, refresh, 16, 316, 180, 32, T("Refresh", "刷新"));
    ADD(AK_LABEL, model, 212, 12, 376, 24, "");
    ADD(AK_LABEL, identity, 212, 36, 376, 24, "");
    ADD(AK_SCROLL, bar, 212, 68, 376, 36, "");
    ADD(AK_LABEL, capacity, 212, 112, 376, 24, "");
    ADD(AK_LABEL, mount, 212, 136, 376, 24, "");
    ADD(AK_LABEL, health, 212, 160, 376, 24, "");
    ADD(AK_BUTTON, actions[DISK_MOUNT], 212, 196, 104, 32, label(DISK_MOUNT));
    ADD(AK_BUTTON, actions[DISK_UNMOUNT], 212, 196, 104, 32, label(DISK_UNMOUNT));
    ADD(AK_BUTTON, actions[DISK_EJECT], 328, 196, 104, 32, label(DISK_EJECT));
    ADD(AK_BUTTON, actions[DISK_TABLE], 444, 196, 144, 32, label(DISK_TABLE));
    ADD(AK_LABEL, caption, 212, 236, 376, 24, T("Format partition", "格式化分区"));
    for (int a = DISK_FAT32; a <= DISK_EXT4; a++)
    {
        ADD(AK_BUTTON, actions[a], 212 + (a - DISK_FAT32) * 128, 268, 116, 32, label(a));
    }
    ADD(AK_LABEL, status, 212, 316, 376, 32, "");
    ADD(AK_PROGRESS, progress, 212, 208, 376, 16, "");
    ADD(AK_BUTTON, cancel, 212, 264, 168, 36, T("Cancel", "取消"));
    ADD(AK_BUTTON, erase, 396, 264, 192, 36, T("Erase data", "擦除数据"));
#undef ADD
    ak_escape(d->cancel);
    ak_primary(d->erase, 1);
    return ak_content(d->bar, 32, bar, d);
}
