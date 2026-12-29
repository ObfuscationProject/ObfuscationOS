#ifndef OK_DESKTOP_INBOX_H
#define OK_DESKTOP_INBOX_H

int dk_post_allowed(dk_inbox* box, const char* id, uint64_t now)
{
    if (!*id || strlen(id) >= 32)
    {
        return 0;
    }
    if (now - box->since >= 10000)
    {
        box->since = now;
        box->posted = 0;
    }
    if (box->posted >= 16)
    {
        return 0;
    }
    int slot = -1;
    for (int i = 0; i < DK_NOTICES; i++)
    {
        if (!strcmp(id, box->senders[i].id))
        {
            slot = i;
            break;
        }
        if (!box->senders[i].count || now - box->senders[i].since >= 10000)
        {
            slot = i;
        }
    }
    if (slot < 0)
    {
        return 0;
    }
    if (!box->senders[slot].count || now - box->senders[slot].since >= 10000)
    {
        strcpy(box->senders[slot].id, id);
        box->senders[slot].since = now;
        box->senders[slot].count = 0;
    }
    if (box->senders[slot].count >= 4)
    {
        return 0;
    }
    box->senders[slot].count++;
    box->posted++;
    return 1;
}

int dk_post_parse(const char* line, size_t length, char body[160], int* reopen)
{
    if (length < 12 || length > 170 || line[length - 1] != '\n' || memcmp(line, "OKNOTE1 ", 8)
        || (line[8] != 'O' && line[8] != '-') || line[9] != ' ')
    {
        return -1;
    }
    size_t n = length - 11;
    for (size_t i = 0; i < n;)
    {
        uint32_t c;
        i += gui_utf8_next(line + 10 + i, n - i, &c);
        if (c < 32 || (c >= 127 && c <= 159) || c == GUI_REPLACEMENT || (c >= 0x202a && c <= 0x202e)
            || (c >= 0x2066 && c <= 0x2069))
        {
            return -1;
        }
    }
    memcpy(body, line + 10, n);
    body[n] = 0;
    *reopen = line[8] == 'O';
    return 0;
}

void dk_remember(dk_inbox* box, const dk_notice* notice, const char* reopen)
{
    if (box->count < DK_NOTICES)
    {
        ++box->count;
    }
    memmove(box->items + 1, box->items, (size_t)(box->count - 1) * sizeof(dk_item));
    box->items[0] = (dk_item){.notice = *notice};
    if (reopen && strlen(reopen) < 32)
    {
        strcpy(box->items[0].reopen, reopen);
    }
    if (box->count > 1 && box->selected < box->count - 1)
    {
        box->selected++;
    }
}

void dk_remove(dk_inbox* box)
{
    if (!box->count)
    {
        return;
    }
    int at = box->selected;
    --box->count;
    memmove(&box->items[at], &box->items[at + 1], (size_t)(box->count - at) * sizeof(dk_item));
    box->items[box->count] = (dk_item){0};
    if (at && at == box->count)
    {
        --box->selected;
    }
}

int dk_low_space(int low, uint64_t available, uint64_t total)
{
    return total && available <= total ? available <= total / (low ? 10 : 20) : low;
}

void dk_inbox_draw(const dk_inbox* box, const dk_fonts* fonts, gui_canvas* canvas)
{
    card(canvas, OK_THEME_PAPER, OK_THEME_INK);
    char heading[80];
    snprintf(heading, sizeof(heading), gui_text("Notifications (%d)", "通知（%d）"), box->count);
    dk_draw_cut(canvas, fonts->bold, 16, 30, 174, heading, OK_THEME_TEXT);
    const char* label =
        box->quiet ? gui_text("D  Allow alerts", "D  允许提醒") : gui_text("D  Do not disturb", "D  免打扰");
    gui_fill_round(canvas, 192, 9, 162, 30, 6, box->quiet ? OK_THEME_CINNABAR : OK_THEME_DAI);
    dk_draw_cut(canvas, fonts->ui, 202, 30, 144, label, OK_THEME_PAPER);
    int first = box->selected / DK_VISIBLE * DK_VISIBLE;
    if (!box->count)
    {
        dk_draw_cut(
            canvas,
            fonts->ui,
            16,
            86,
            330,
            gui_text("No messages yet. Esc to close.", "暂时没有消息。按 Esc 关闭。"),
            OK_THEME_MUTED
        );
    }
    for (int i = first; i < box->count && i < first + DK_VISIBLE; i++)
    {
        int y = 48 + (i - first) * 52, chosen = i == box->selected;
        const dk_item* item = &box->items[i];
        gui_fill_round(canvas, 12, y, 344, 49, 6, chosen ? OK_THEME_DAI : OK_THEME_PAPER_HI);
        dk_draw_cut(canvas, fonts->bold, 20, y + 19, 238, item->notice.title, chosen ? OK_THEME_PAPER : OK_THEME_TEXT);
        dk_draw_cut(
            canvas,
            fonts->small,
            20,
            y + 40,
            326,
            item->notice.body,
            chosen ? OK_THEME_NOTE_TEXT : OK_THEME_MUTED
        );
        if (item->reopen[0])
        {
            dk_draw_cut(
                canvas,
                fonts->small,
                270,
                y + 19,
                80,
                gui_text("Open ›", "打开 ›"),
                chosen ? OK_THEME_GAMBOGE : OK_THEME_CINNABAR
            );
        }
    }
    dk_draw_cut(
        canvas,
        fonts->small,
        16,
        326,
        340,
        gui_text("↑ ↓ Select   Enter Open   Del Clear   Esc Close", "↑ ↓ 选择   回车打开   Del 清除   Esc 关闭"),
        OK_THEME_TEXT
    );
}
#endif
