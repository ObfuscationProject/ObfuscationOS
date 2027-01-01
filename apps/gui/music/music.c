#include "music.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    ROW = 26,
    BAR = 140,
    SEEK_Y = GUI_CONTENT_Y + 134
};

static int bound(int x, int end)
{
    return x < 0 ? 0 : x > end ? end : x;
}

static void reveal(music* v)
{
    if (v->selected < v->scroll)
    {
        v->scroll = v->selected;
    }
    if (v->selected >= v->scroll + v->rows)
    {
        v->scroll = v->selected - v->rows + 1;
    }
    int max = v->list.count - v->rows;
    v->scroll = bound(v->scroll, max > 0 ? max : 0);
}

static void touch(music* v, enum change change)
{
    v->changed = 1;
    v->change = change > v->change ? change : v->change;
}

void music_select(music* v, int index, int play)
{
    v->drag = -1;
    v->seek = 0;
    v->selected = v->list.current = index;
    v->list.position = 0;
    v->playing = play && v->list.count;
    touch(v, RESTART);
    v->message = NULL;
    reveal(v);
}

static void command(music* v, int button)
{
    queue* q = &v->list;
    if (button == REMOVE || button == SHUFFLE || button == NEXT || button == PREV)
    {
        v->drag = -1;
        v->seek = 0;
    }
    if (button == ADD || button == PATH_FIELD)
    {
        v->load = 1;
        return;
    }
    if (button == LOUDER || button == QUIETER)
    {
        q->volume = bound(q->volume + (button == LOUDER ? 5 : -5), 100);
        v->changed = 1;
        return;
    }
    if (!q->count)
    {
        return;
    }
    switch (button)
    {
        case PLAY:
            v->playing = !v->playing;
            v->changed = 1;
            v->message = NULL;
            break;
        case PREV:
        case NEXT:
            music_select(v, (q->current + q->count + (button == NEXT ? 1 : -1)) % q->count, 1);
            break;
        case REPEAT:
            q->repeat = !q->repeat;
            touch(v, EDIT);
            break;
        case SHUFFLE:
            music_shuffle(q, ++v->seed);
            v->selected = 0;
            reveal(v);
            touch(v, EDIT);
            break;
        case REMOVE:
        {
            int at = v->selected;
            free(q->tracks[at].cover);
            q->count--;
            memmove(q->tracks + at, q->tracks + at + 1, (q->count - at) * sizeof(track));
            q->tracks[q->count] = (track){0};
            int removed = q->current == at;
            if (removed)
            {
                q->position = 0;
            }
            if (q->current > at || q->current >= q->count)
            {
                q->current = q->current ? q->current - 1 : 0;
            }
            if (v->selected >= q->count)
            {
                v->selected = q->current;
            }
            if (!q->count)
            {
                v->playing = 0;
            }
            reveal(v);
            touch(v, removed ? RESTART : EDIT);
            break;
        }
    }
}

static void action(gui_widget* w, int index, void* user)
{
    command(user, w - w->ui->widgets);
}

static void layout(music* v, int w, int h)
{
    v->width = w;
    v->height = h;
    gui_widget* b = v->ui.widgets;
    b[PATH_FIELD].x = 14;
    b[PATH_FIELD].width = w - 120;
    b[ADD].x = w - 98;
    b[ADD].width = 82;
    int pitch = (w - 24) / 8;
    for (int i = PREV; i < CONTROLS; i++)
    {
        b[i].x = 14 + (i - PREV) * pitch;
        b[i].y = GUI_CONTENT_Y + 166;
        b[i].width = pitch - 8;
    }
    v->top = GUI_CONTENT_Y + 232;
    v->rows = (h - OK_THEME_STATUS_HEIGHT - v->top - 8) / ROW;
    if (v->rows < 1)
    {
        v->rows = 1;
    }
    reveal(v);
}

int music_init(music* v, gui_chrome* chrome, int w, int h)
{
    v->chrome = chrome;
    gui_ui_init(&v->ui, chrome->content);
    v->ui.bold = chrome->title;
    v->list.volume = 80;
    v->drag = -1;
    if (!gui_entry(&v->ui, 0, GUI_CONTENT_Y + 10, 100, 26, "", action, v))
    {
        return -1;
    }
    const char* labels[] = {
        NULL,
        gui_text("Add", "添加"),
        gui_text("Prev", "上一首"),
        gui_text("Play", "播放"),
        gui_text("Next", "下一首"),
        gui_text("Repeat", "循环"),
        gui_text("Shuffle", "随机"),
        "−",
        "+",
        gui_text("Remove", "移除")
    };
    for (int i = ADD; i < CONTROLS; i++)
    {
        if (!gui_button(&v->ui, 0, GUI_CONTENT_Y + 10, 64, 26, labels[i], action, v))
        {
            return -1;
        }
    }
    layout(v, w, h);
    gui_focus(&v->ui, &v->ui.widgets[PLAY]);
    return 0;
}

static void stamp(char* s, uint64_t ms)
{
    snprintf(s, 32, "%llu:%02u", (unsigned long long)(ms / 60000), (unsigned)(ms / 1000 % 60));
}

static void label(gui_canvas* c, gui_fontset* font, int x, int y, int width, const char* s, uint32_t color)
{
    if (width <= 0)
    {
        return;
    }
    gui_canvas_clip(c, x, y - 18, width, 24);
    gui_draw_text(c, font, x, y, s, strlen(s), color);
    gui_canvas_unclip(c);
}

static void disc(gui_canvas* c, int x, int y, int r, uint32_t color)
{
    gui_disc(c, x * GUI_UNIT, y * GUI_UNIT, r * GUI_UNIT, color);
}

static void sleeve(gui_canvas* c, const track* t, int y)
{
    if (t && t->cover)
    {
        for (int i = 0; i < ART; i++)
        {
            for (int j = 0; j < ART; j++)
            {
                gui_fill(c, 22 + j, y + i, 1, 1, t->cover[i * ART + j]);
            }
        }
        return;
    }
    gui_fill(c, 22, y, ART, ART, OK_THEME_INK);
    for (int r = 41; r >= 23; r -= 6)
    {
        disc(c, 70, y + 48, r, OK_THEME_LINE_DARK);
        disc(c, 70, y + 48, r - 1, OK_THEME_INK);
    }
    disc(c, 70, y + 48, 16, OK_THEME_CINNABAR);
    disc(c, 70, y + 48, 4, OK_THEME_PAPER);
}

void music_draw(music* v, gui_canvas* c)
{
    int w = c->width, h = c->height, y = GUI_CONTENT_Y;
    if (v->width != w || v->height != h)
    {
        layout(v, w, h);
    }
    queue* q = &v->list;
    track* t = q->count ? &q->tracks[q->current] : NULL;
    gui_fontset *title = v->chrome->title, *body = v->chrome->content, *small = v->chrome->status;
    gui_fill(c, 0, 0, w, h, OK_THEME_PAPER);
    gui_fill(c, 14, y + 46, w - 28, 112, OK_THEME_DAI);
    sleeve(c, t, y + 54);
    char info[512], time[32], length[32];
    stamp(time, q->position);
    stamp(length, t ? t->length : 0);
    snprintf(info, sizeof info, "%s / %s", time, t && t->length ? length : "--:--");
    label(
        c,
        title,
        BAR,
        y + 75,
        w - BAR - 32,
        t ? t->title : gui_text("Add a file or folder", "添加文件或文件夹"),
        OK_THEME_PAPER_HI
    );
    char details[MEDIA_TEXT * 2 + 16];
    if (t)
    {
        snprintf(details, sizeof details, "%s%s%s", t->artist, *t->artist && *t->album ? "   /   " : "", t->album);
    }
    label(c, body, BAR, y + 99, w - BAR - 32, t ? details : "WAV   FLAC   MP3   Ogg Vorbis", OK_THEME_NOTE_TEXT);
    label(c, small, BAR, y + 121, w - BAR - 132, info, OK_THEME_GAMBOGE);
    snprintf(info, sizeof info, "%s  %d%%", gui_text("Volume", "音量"), q->volume);
    label(c, small, w - 122, y + 121, 100, info, OK_THEME_PAPER);
    int span = w - BAR - 36;
    int played = t && t->length && span > 0 ? (int)(q->position * span / t->length) : 0;
    if (span > 0)
    {
        played = bound(played, span);
        gui_fill(c, BAR, SEEK_Y - 2, span, 4, OK_THEME_LINE_DARK);
        gui_fill(c, BAR, SEEK_Y - 2, played, 4, OK_THEME_GAMBOGE);
        disc(c, BAR + played, SEEK_Y, 5, OK_THEME_PAPER_HI);
    }
    gui_widget* b = v->ui.widgets;
    const char* caption = v->playing ? gui_text("Pause", "暂停") : gui_text("Play", "播放");
    if (strcmp(b[PLAY].text, caption))
    {
        gui_set_text(b + PLAY, caption);
    }
    b[PLAY].primary = 1;
    b[REPEAT].primary = q->repeat;
    for (int i = PREV; i < CONTROLS; i++)
    {
        b[i].disabled = !t && i != QUIETER && i != LOUDER;
    }
    gui_ui_draw(&v->ui, c);
    snprintf(info, sizeof info, "%s   %d", gui_text("Play queue", "播放队列"), q->count);
    label(c, title, 16, v->top - 10, w / 2, info, OK_THEME_TEXT);
    label(c, small, w - 168, v->top - 10, 154, gui_text("Drag tracks to reorder", "拖动曲目调整顺序"), OK_THEME_MUTED);
    gui_fill(c, 14, v->top, w - 28, v->rows * ROW, OK_THEME_PAPER_HI);
    for (int i = 0; i < v->rows && v->scroll + i < q->count; i++)
    {
        int row = v->scroll + i, top = v->top + i * ROW, selected = row == v->selected;
        track* item = &q->tracks[row];
        int active = selected && v->chrome->focused && v->ui.focus < 0;
        if (selected)
        {
            gui_fill(c, 14, top, w - 28, ROW, active ? OK_THEME_INK : OK_THEME_AGED);
        }
        if (row == q->current)
        {
            gui_fill(c, 14, top, 4, ROW, OK_THEME_CINNABAR);
        }
        uint32_t color = active ? OK_THEME_PAPER : OK_THEME_TEXT, muted = active ? OK_THEME_NOTE_TEXT : OK_THEME_TEXT;
        snprintf(info, sizeof info, "%02d", row + 1);
        label(c, small, 24, top + 18, 28, info, muted);
        label(c, body, 56, top + 18, w / 2 - 52, item->title, color);
        label(c, body, w / 2 + 16, top + 18, w / 2 - 116, item->artist, muted);
        stamp(length, item->length);
        label(c, small, w - 86, top + 18, 68, item->length ? length : "--:--", muted);
        if (v->drag >= 0 && v->target == row)
        {
            gui_fill(c, 14, top + (row > v->drag ? ROW - 2 : 0), w - 28, 2, OK_THEME_CINNABAR);
        }
    }
    gui_frame(c, 14, v->top, w - 28, v->rows * ROW, 1, OK_THEME_AGED_LINE);
    const char* hint = t ? gui_text(
                               "Space  Play / pause     Left / Right  Seek     Ctrl+O  Add",
                               "空格  播放或暂停     左右键  快进快退     Ctrl+O  添加"
                           )
                         : gui_text(
                               "Enter a file or folder path above, then choose Add.",
                               "在上方输入文件或文件夹路径，然后点击添加。"
                           );
    gui_chrome_status(v->chrome, c, w, h, v->message ? v->message : hint);
    gui_chrome_draw(v->chrome, c, w, h, t ? t->title : "");
}

static void seek(music* v, uint64_t pos)
{
    queue* q = &v->list;
    if (!q->count)
    {
        return;
    }
    uint64_t length = q->tracks[q->current].length;
    if (!length)
    {
        return;
    }
    q->position = pos < length ? pos : length - 1;
    if (!v->seek)
    {
        touch(v, RESTART);
    }
}

void music_key(music* v, const gui_key* k)
{
    if (!k->pressed)
    {
        return;
    }
    int fresh = k->pressed == 1;
    if (k->code == 163 || k->code == 164 || k->code == 165 || k->code == 166 || k->code == 200 || k->code == 201)
    {
        if (fresh)
        {
            if (k->code == 166)
            {
                v->playing = 0;
                seek(v, 0);
                v->changed = 1;
            }
            else if ((k->code != 200 || !v->playing) && (k->code != 201 || v->playing))
            {
                command(v, k->code == 163 ? NEXT : k->code == 165 ? PREV : PLAY);
            }
        }
        return;
    }
    if ((k->mods & GUI_MOD_CTRL) && fresh)
    {
        if (k->code == 16)
        {
            v->quit = 1;
            return;
        }
        if (k->code == 24)
        {
            gui_focus(&v->ui, v->ui.widgets);
            return;
        }
    }
    if (k->sym == GUI_KEY_ESCAPE)
    {
        gui_focus(&v->ui, v->ui.widgets + PLAY);
        return;
    }
    if (v->ui.focus == PATH_FIELD || k->sym == GUI_KEY_TAB)
    {
        gui_ui_key(&v->ui, k);
        return;
    }
    if (k->sym == GUI_KEY_LEFT || k->sym == GUI_KEY_RIGHT)
    {
        uint64_t pos = v->list.position;
        seek(v, k->sym == GUI_KEY_RIGHT ? pos + 5000 : pos > 5000 ? pos - 5000 : 0);
    }
    else if ((k->sym == GUI_KEY_UP || k->sym == GUI_KEY_DOWN) && v->list.count)
    {
        v->selected = bound(v->selected + (k->sym == GUI_KEY_UP ? -1 : 1), v->list.count - 1);
        reveal(v);
        gui_focus(&v->ui, NULL);
    }
    else if (k->code == 12 || k->code == 13)
    {
        command(v, k->code == 13 ? LOUDER : QUIETER);
    }
    else if (fresh)
    {
        if (k->sym == GUI_KEY_ENTER && v->ui.focus < 0 && v->list.count)
        {
            music_select(v, v->selected, 1);
        }
        else if (k->sym == GUI_KEY_DELETE)
        {
            command(v, REMOVE);
        }
        else if (k->sym == GUI_KEY_PAGE_UP)
        {
            command(v, PREV);
        }
        else if (k->sym == GUI_KEY_PAGE_DOWN)
        {
            command(v, NEXT);
        }
        else if (k->code == 57)
        {
            command(v, PLAY);
        }
        else if (k->code == 19)
        {
            command(v, REPEAT);
        }
        else if (k->code == 31)
        {
            command(v, SHUFFLE);
        }
        else
        {
            gui_ui_key(&v->ui, k);
        }
    }
}

void music_motion(music* v, int x, int y)
{
    if (v->drag >= 0)
    {
        int row = y < v->top ? 0 : y >= v->top + v->rows * ROW ? v->rows - 1 : (y - v->top) / ROW;
        v->target = bound(row + v->scroll, v->list.count - 1);
    }
    else if (v->seek && v->list.count && v->width > BAR + 36)
    {
        int span = v->width - BAR - 36;
        seek(v, v->list.tracks[v->list.current].length * (x < BAR ? 0 : bound(x - BAR, span)) / span);
    }
    else
    {
        gui_ui_pointer_motion(&v->ui, x, y);
    }
}

void music_cancel(music* v)
{
    v->drag = -1;
    v->seek = 0;
    gui_ui_pointer_cancel(&v->ui);
}

void music_button(music* v, int x, int y, unsigned button, int pressed)
{
    if (button != 0x110)
    {
        return;
    }
    if (pressed && gui_chrome_hit(v->width, x, y) == GUI_CHROME_CLOSE)
    {
        v->quit = 1;
        return;
    }
    if (pressed && y >= v->top && y < v->top + v->rows * ROW && x >= 14 && x < v->width - 14)
    {
        int row = v->scroll + (y - v->top) / ROW;
        if (row < v->list.count)
        {
            gui_focus(&v->ui, NULL);
            v->selected = row;
            if (pressed >= 2)
            {
                music_select(v, row, 1);
            }
            else
            {
                v->target = v->drag = row;
            }
        }
    }
    else if (pressed && v->list.count && y >= SEEK_Y - 10 && y <= SEEK_Y + 10 && x >= BAR && x < v->width - 24)
    {
        v->seek = 1;
        music_motion(v, x, y);
    }
    else if (!pressed && (v->drag >= 0 || v->seek))
    {
        music_motion(v, x, y);
        if (v->drag >= 0 && v->target != v->drag)
        {
            music_move(&v->list, v->drag, v->target);
            v->selected = v->target;
            touch(v, EDIT);
        }
        if (v->seek)
        {
            /* Only the release moves the sound. */
            touch(v, RESTART);
        }
        music_cancel(v);
    }
    else
    {
        gui_ui_pointer_button(&v->ui, x, y, button, pressed);
    }
}

void music_wheel(music* v, int steps)
{
    int max = v->list.count - v->rows;
    v->scroll = bound(v->scroll + (steps > 0 ? 3 : -3), max > 0 ? max : 0);
}
