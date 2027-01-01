#include "shot.h"

#include <stdio.h>
#include <string.h>

static void choose(gui_widget* widget, int index, void* user)
{
    (void)index;
    struct shot_view* view = user;
    view->action = widget;
}

int shot_init(struct shot_view* v, gui_chrome* chrome)
{
    v->chrome = chrome;
    gui_ui_init(&v->ui, chrome->content);
    v->ui.bold = chrome->title;
    v->mode = gui_segmented(&v->ui, 0, 0, 1, 36, NULL, NULL);
    v->delay = gui_segmented(&v->ui, 0, 0, 1, 36, NULL, NULL);
    v->copy = gui_button(&v->ui, 0, 0, 1, 36, gui_text("Copy PNG", "复制 PNG"), choose, v);
    v->secondary = gui_button(&v->ui, 0, 0, 1, 36, "", choose, v);
    v->primary = gui_button(&v->ui, 0, 0, 1, 36, "", choose, v);
    if (!v->mode || !v->delay || !v->primary || !v->secondary || !v->copy
        || gui_list_add(v->mode, gui_text("Whole screen", "整个屏幕"))
        || gui_list_add(v->mode, gui_text("Active window", "活动窗口"))
        || gui_list_add(v->mode, gui_text("Rectangle", "矩形区域")) || gui_list_add(v->delay, gui_text("Now", "立即"))
        || gui_list_add(v->delay, gui_text("In 3 seconds", "3 秒后")))
    {
        return -1;
    }
    v->primary->primary = 1;
    shot_page(v, CHOOSE);
    return 0;
}

void shot_page(struct shot_view* v, enum shot_page page)
{
    shot_cancel(v);
    v->action = NULL;
    v->page = page;
    v->mode->visible = v->delay->visible = page == CHOOSE;
    v->primary->visible = page != WRITING;
    v->secondary->visible = page != WRITING && page != UNAVAILABLE;
    v->copy->visible = page == SAVED && !v->copied && v->image.length <= GUI_PASTE_LIMIT;
    const char* primary = gui_text("Close", "关闭");
    switch (page)
    {
        case CHOOSE:
            primary = gui_text("Capture", "截图");
            break;
        case SELECT_AREA:
            primary = gui_text("Save", "保存");
            break;
        case FAILED:
            primary = gui_text("Retry", "重试");
            break;
        case SAVED:
            primary = gui_text("Show in Files", "在文件中显示");
            break;
        case DISCARD:
            primary = gui_text("Keep working", "继续编辑");
            break;
        default:
            break;
    }
    gui_set_text(v->primary, primary);
    gui_set_text(
        v->secondary,
        page == DISCARD ? gui_text("Discard", "丢弃")
        : page == SAVED ? gui_text("Close", "关闭")
                        : gui_text("Cancel", "取消")
    );
    gui_focus(&v->ui, page == CHOOSE ? v->mode : page == WRITING ? NULL : v->primary);
}

static int clamp(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static void preview(struct shot_view* v, gui_canvas* c, int bottom)
{
    int width = c->width - 32, height = bottom - GUI_CONTENT_Y - 24;
    int w = v->image.width, h = v->image.height;
    v->preview = (gui_rect){0};
    if (width < 1 || height < 1)
    {
        return;
    }
    if (width * h > height * w)
    {
        width = clamp(height * w / h, 1, width);
    }
    else
    {
        height = clamp(width * h / w, 1, height);
    }
    int left = (c->width - width) / 2, top = (GUI_CONTENT_Y + bottom - height) / 2;
    v->preview = (gui_rect){left, top, width, height};
    gui_rect r = v->image.area;
    for (int y = 0; y < height; ++y)
    {
        int sy = y * h / height;
        for (int x = 0; x < width; ++x)
        {
            int sx = x * w / width;
            uint32_t colour = v->image.pixels[sy * w + sx];
            if (sx < r.x || sx >= r.x + r.width || sy < r.y || sy >= r.y + r.height)
            {
                colour = (colour & 0x00fefefeu) >> 1;
            }
            gui_fill(c, left + x, top + y, 1, 1, colour);
        }
    }
    int x = r.x * width / w, y = r.y * height / h;
    gui_frame(
        c,
        left + x,
        top + y,
        ((r.x + r.width) * width + w - 1) / w - x,
        ((r.y + r.height) * height + h - 1) / h - y,
        2,
        OK_THEME_GAMBOGE
    );
}

static void place(gui_widget* widget, int x, int y, int width)
{
    widget->x = x;
    widget->y = y;
    widget->width = width > 0 ? width : 1;
}

void shot_draw(void* user, gui_canvas* c)
{
    struct shot_view* v = user;
    int w = v->width = c->width, h = c->height;
    int bottom = h - OK_THEME_STATUS_HEIGHT - 56;
    int third = (w - 48) / 3;
    gui_fill(c, 0, 0, w, h, OK_THEME_PAPER);
    place(v->primary, w - 16 - third, bottom, third);
    place(v->secondary, w - 24 - 2 * third, bottom, third);
    place(v->copy, 16, bottom, third);
    const char* message = "";
    const char* status = gui_text("Esc to cancel", "按 Esc 取消");
    char detail[160];
    switch (v->page)
    {
        case CHOOSE:
            message = gui_text("Save a PNG in Pictures", "将 PNG 保存到 Pictures 文件夹");
            place(v->mode, 16, GUI_CONTENT_Y + 56, w - 32);
            place(v->delay, 16, GUI_CONTENT_Y + 104, w - 32);
            status = gui_text("Print • Alt+Print • Shift+Print", "Print 全屏 • Alt+Print 窗口 • Shift+Print 区域");
            break;
        case SELECT_AREA:
        {
            preview(v, c, bottom);
            gui_rect r = v->image.area;
            snprintf(detail, sizeof(detail), "%d × %d", r.width, r.height);
            gui_draw_text(c, v->chrome->content, 16, bottom + 23, detail, strlen(detail), OK_THEME_TEXT);
            status = gui_text(
                "Drag or move with arrows • Shift resizes • Ctrl steps by 10",
                "拖动或用方向键移动 • Shift 调整大小 • Ctrl 每次 10 像素"
            );
            break;
        }
        case WRITING:
            message = gui_text("Saving…", "正在保存…");
            status = v->closing ? gui_text(
                                      "Waiting for disk. Esc stays, Ctrl+Shift+Q forces quit",
                                      "正在等待磁盘。Esc 取消退出，Ctrl+Shift+Q 强制退出"
                                  )
                                : "";
            break;
        case SAVED:
            message = v->image.name;
            status = v->copied ? gui_text("Saved in Pictures and copied", "已保存到 Pictures 并复制")
                     : v->image.length > GUI_PASTE_LIMIT
                         ? gui_text("Saved • Too big for the clipboard", "已保存 • 图片超出剪贴板容量")
                         : gui_text("Saved in Pictures", "已保存到 Pictures");
            break;
        case FAILED:
            message = gui_text("Cannot save. Check free space and retry.", "无法保存。请检查空间后重试。");
            status = gui_text("Keep this window open to retry.", "请保留此窗口，以便重试。");
            break;
        case UNAVAILABLE:
            message = gui_text("No picture available", "无法获取截图");
            status = v->expired ? gui_text("The request expired. Open Screenshot again.", "请求已过期，请重新打开截图")
                                : gui_text("Choose Desktop > Screenshot.", "请在桌面菜单中打开“截图”。");
            break;
        case DISCARD:
            message = gui_text("Discard the unsaved picture?", "丢弃未保存的图片？");
            break;
    }
    if (*message)
    {
        int y = GUI_CONTENT_Y + 12;
        gui_icon_draw(c, gui_icon_find("screenshot"), 16, y, 32, OK_THEME_INK, OK_THEME_CINNABAR);
        gui_draw_text(c, v->chrome->title, 60, y + 22, message, strlen(message), OK_THEME_TEXT);
    }
    gui_ui_draw(&v->ui, c);
    gui_chrome_status(v->chrome, c, w, h, status);
    gui_chrome_draw(v->chrome, c, w, h, NULL);
}

void shot_key(void* user, const gui_key* key)
{
    struct shot_view* v = user;
    if (!key->pressed || v->dragging)
    {
        return;
    }
    if (v->page == DISCARD)
    {
        gui_widget* answers[] = {v->primary, v->secondary};
        gui_answer_key(&v->ui, key, answers, 2);
        return;
    }
    if (v->page == SELECT_AREA)
    {
        int step = key->mods & GUI_MOD_CTRL ? 10 : 1;
        int dx = key->sym == GUI_KEY_LEFT ? -step : key->sym == GUI_KEY_RIGHT ? step : 0;
        int dy = key->sym == GUI_KEY_UP ? -step : key->sym == GUI_KEY_DOWN ? step : 0;
        gui_rect* r = &v->image.area;
        if (key->mods & GUI_MOD_SHIFT)
        {
            r->width = clamp(r->width + dx, 1, v->image.width - r->x);
            r->height = clamp(r->height + dy, 1, v->image.height - r->y);
        }
        else
        {
            r->x = clamp(r->x + dx, 0, v->image.width - r->width);
            r->y = clamp(r->y + dy, 0, v->image.height - r->height);
        }
    }
    if (v->page == CHOOSE && key->sym == GUI_KEY_ENTER && key->pressed == 1 && gui_focused(&v->ui) != v->secondary)
    {
        v->action = v->primary;
        return;
    }
    gui_ui_key(&v->ui, key);
}

static int coordinate(int pos, int size, int pixels)
{
    return size <= 1 ? 0 : clamp(pos, 0, size - 1) * (pixels - 1) / (size - 1);
}

void shot_motion(void* user, int x, int y)
{
    struct shot_view* v = user;
    if (!v->dragging)
    {
        return;
    }
    gui_rect p = v->preview;
    int end_x = coordinate(x - p.x, p.width, v->image.width);
    int end_y = coordinate(y - p.y, p.height, v->image.height);
    int left = end_x < v->anchor_x ? end_x : v->anchor_x;
    int top = end_y < v->anchor_y ? end_y : v->anchor_y;
    v->image.area = (gui_rect){left, top, end_x + v->anchor_x - 2 * left + 1, end_y + v->anchor_y - 2 * top + 1};
}

void shot_button(void* user, int x, int y, unsigned button, int pressed)
{
    struct shot_view* v = user;
    gui_rect p = v->preview;
    if (button == 0x110 && v->page == SELECT_AREA)
    {
        if (pressed && x >= p.x && y >= p.y && x < p.x + p.width && y < p.y + p.height)
        {
            v->before = v->image.area;
            v->anchor_x = coordinate(x - p.x, p.width, v->image.width);
            v->anchor_y = coordinate(y - p.y, p.height, v->image.height);
            v->dragging = 1;
            gui_focus(&v->ui, v->primary);
        }
        if (v->dragging)
        {
            shot_motion(v, x, y);
            v->dragging = !!pressed;
            return;
        }
    }
    gui_ui_pointer_button(&v->ui, x, y, button, pressed);
}

void shot_cancel(void* user)
{
    struct shot_view* v = user;
    if (v->dragging)
    {
        v->image.area = v->before;
        v->dragging = 0;
    }
    gui_ui_pointer_cancel(&v->ui);
}
