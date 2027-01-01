#include "calc.h"

#include "controls.h"

#include <errno.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const int bases[] = {0, 2, 8, 10, 16};
static const char* const modes[] = {"Math", "BIN", "OCT", "DEC", "HEX"};
static const char* const basic[] = {"7", "8", "9", "/", "Back", "4", "5", "6", "*", "Clear", "1", "2", "3",
                                    "-", "(", "0", ".", "Ans",  "+", ")", "^", "%", "pi",    "e", "="};
static const char* const science[] = {"sin",   "cos", "tan", "sqrt", "Back", "asin", "acos", "atan", "^",
                                      "Clear", "ln",  "log", "%",    "/",    "(",    "pi",   "e",    "Ans",
                                      "*",     ")",   "1",   "2",    "-",    "+",    "="};
static const char* const bits[] = {"A",   "B", "C", "<<", "Back", "D", "E", "F", ">>", "Clear", "and", "or", "xor",
                                   "not", "(", "0", "1",  "Ans",  "%", ")", "+", "-",  "*",     "/",   "="};

static const char* const messages[][2] = {
    [CALC_OK] = {"", ""},
    [CALC_INCOMPLETE] = {"Incomplete expression", "表达式不完整"},
    [CALC_SYNTAX] = {"Check the expression", "请检查表达式"},
    [CALC_NUMBER] = {"Invalid number or too many digits", "数字无效或位数过多"},
    [CALC_ZERO] = {"Division by zero", "不能除以零"},
    [CALC_DOMAIN] = {"Undefined for this input", "此输入没有定义"},
    [CALC_RANGE] = {"Number out of range", "超出计算范围"},
    [CALC_SHIFT] = {"Shift must be 0 to 63", "移位数必须在 0 到 63 之间"},
    [CALC_DEPTH] = {"Expression nested too deeply", "表达式嵌套过深"},
    [CALC_NO_ANS] = {"No previous result in this mode", "此模式还没有结果"},
    [CALC_LENGTH] = {"Expression too long", "表达式过长"},
    [CALC_PASTE] = {"Cannot paste this text", "无法粘贴此文本"},
    [CALC_COPY] = {"Cannot copy result", "无法复制结果"},
    [CALC_EMPTY] = {"Evaluate an expression first", "请先计算"}
};

static const char* token(calculator* c, int index)
{
    if (c->extra)
    {
        return c->base ? bits[index] : science[index];
    }
    if (c->base)
    {
        switch (index)
        {
            case 16:
                return "not";
            case 20:
                return "and";
            case 22:
                return "or";
            case 23:
                return "xor";
        }
    }
    return basic[index];
}

static void layout_keys(calculator* c)
{
    gui_set_text(
        c->more,
        c->extra  ? (c->zh ? "数字" : "Digits")
        : c->base ? (c->zh ? "位运算" : "Bits")
                  : (c->zh ? "函数" : "Fn")
    );
    gui_set_text(c->angle, c->base ? "U64" : c->degrees ? (c->zh ? "角度" : "DEG") : (c->zh ? "弧度" : "RAD"));
    c->angle->disabled = !!c->base;
    for (int i = 0; i < CALC_KEYS; ++i)
    {
        gui_widget* w = c->keys[i];
        const char* s = token(c, i);
        w->disabled = c->base && !s[1]
                      && ((*s >= '0' && *s <= '9' && *s - '0' >= c->base) || (*s >= 'A' && *s <= 'F' && c->base != 16));
        w->primary = *s == '=';
        gui_set_text(w, c->zh && i == 4 ? "退格" : c->zh && i == 9 ? "清空" : s);
    }
}

static void dismiss(calculator* c)
{
    if (c->warning)
    {
        c->warning = 0;
        gui_set_text(c->copy, c->zh ? "复制" : "Copy");
        gui_set_text(c->paste, c->zh ? "粘贴" : "Paste");
    }
}

static void show(calculator* c, calc_value value)
{
    c->result = value;
    calc_format(value, c->base, 0, c->plain);
    calc_format(value, c->base, 1, c->display);
    c->entry->marked = 0;
    c->entry->caret = c->entry->length;
    c->solved = 1;
    c->dirty = 0;
    c->error = CALC_OK;
    dismiss(c);
    c->ui.dirty = 1;
}

static void edited(calculator* c)
{
    dismiss(c);
    c->solved = 0;
    c->recalled = -1;
    c->dirty = !!c->entry->length;
    c->error = CALC_OK;
    c->plain[0] = c->display[0] = 0;
    c->ui.dirty = 1;
}

static void replace(calculator* c, const char* text)
{
    gui_set_text(c->entry, text);
    c->entry->caret = c->entry->length;
    edited(c);
}

static void evaluate(calculator* c)
{
    int mode = !!c->base;
    calc_value value;
    calc_error error =
        calc_evaluate(c->entry->text, c->base, c->degrees, c->have[mode] ? &c->answer[mode] : NULL, &value);
    edited(c);
    if (error)
    {
        c->error = error;
        return;
    }
    c->answer[mode] = value;
    c->have[mode] = 1;
    show(c, value);
    if (c->count < CALC_HISTORY)
    {
        ++c->count;
    }
    memmove(c->history + 1, c->history, (c->count - 1) * sizeof(calc_record));
    calc_record* row = c->history;
    strcpy(row->line, c->entry->text);
    row->value = value;
    row->mode = c->mode->selected;
    row->degrees = c->degrees;
    gui_list_clear(c->list);
    for (int i = 0; i < c->count; ++i)
    {
        row = &c->history[i];
        char line[GUI_ENTRY_LIMIT + CALC_SPACE + 16], number[CALC_SPACE];
        calc_format(row->value, bases[row->mode], 1, number);
        snprintf(
            line,
            sizeof(line),
            "%s  %.*s = %s",
            row->mode      ? modes[row->mode]
            : row->degrees ? "DEG"
                           : "RAD",
            GUI_ENTRY_LIMIT,
            row->line,
            number
        );
        size_t length = strlen(line);
        int space = c->list->width - 16;
        if (gui_text_width(c->ui.fonts, line, length) > space)
        {
            int width = space - gui_text_width(c->ui.fonts, "…", strlen("…")) - 8;
            size_t end = gui_text_offset_at(c->ui.fonts, line, length, width);
            strcpy(line + end, "…");
        }
        if (gui_list_add(c->list, line))
        {
            break;
        }
    }
    c->list->selected = c->list->top = 0;
}

static void recall(calculator* c, int index)
{
    if (index < 0 || index >= c->list->item_count)
    {
        return;
    }
    calc_record* row = &c->history[index];
    c->mode->selected = row->mode;
    c->base = bases[row->mode];
    c->degrees = row->degrees;
    c->extra = 0;
    layout_keys(c);
    replace(c, row->line);
    show(c, row->value);
    c->recalled = c->list->selected = index;
    int visible = kit_visible_rows(c->list);
    if (index < c->list->top || index >= c->list->top + visible)
    {
        c->list->top = index < c->list->top ? index : index - visible + 1;
    }
    gui_focus(&c->ui, c->entry);
}

static void copy(calculator* c)
{
    gui_clipboard* clip = &c->ui.clipboard;
    c->error = !c->plain[0]                                                           ? CALC_EMPTY
               : !clip->copy || clip->copy(clip->context, c->plain, strlen(c->plain)) ? CALC_COPY
                                                                                      : CALC_OK;
    c->ui.dirty = 1;
}

void calc_text(void* state, const gui_text_edit* edit)
{
    calculator* c = state;
    gui_widget* entry = c->entry;
    size_t previous = entry->length;
    int restart = c->solved && !entry->marked && !edit->before && !edit->after;
    unsigned before = c->ui.revision;
    if (!gui_ui_text_edit(&c->ui, edit))
    {
        c->error = CALC_PASTE;
        c->ui.dirty = 1;
    }
    else if (before != c->ui.revision)
    {
        /* A prepared IME commit has to land at its reserved caret first. */
        if (restart && entry->length > previous)
        {
            size_t added = entry->length - previous;
            uint32_t ch;
            gui_utf8_next(entry->text + previous, added, &ch);
            ch = calc_ascii(ch);
            size_t prefix = ch < 128 && strchr("+-*/%^&|<> ", ch) ? strlen(c->plain) + 2 : 0;
            if (prefix + added > GUI_ENTRY_LIMIT)
            {
                entry->text[previous] = 0;
                entry->caret = entry->length = previous;
                c->error = CALC_LENGTH;
                return;
            }
            memmove(entry->text + prefix, entry->text + previous, added + 1);
            if (prefix)
            {
                entry->text[0] = '(';
                memcpy(entry->text + 1, c->plain, prefix - 2);
                entry->text[prefix - 1] = ')';
            }
            entry->caret = entry->length = prefix + added;
        }
        edited(c);
    }
}

void calc_paste_failed(void* state, int error)
{
    calculator* c = state;
    c->ui.paste_target = -1;
    c->error = error == EFBIG ? CALC_LENGTH : CALC_PASTE;
    c->ui.dirty = 1;
}

/* Never let a clipped prefix become the expression. */
void calc_paste(void* state, const char* text, size_t length)
{
    calculator* c = state;
    c->ui.paste_target = -1;
    if (gui_focused(&c->ui) != c->entry || !length)
    {
        calc_paste_failed(c, EINVAL);
        return;
    }
    for (size_t i = 0; i < length;)
    {
        uint32_t ch;
        i += gui_utf8_next(text + i, length - i, &ch);
        if ((ch < 32 && ch != '\n' && ch != '\r' && ch != '\t') || (ch >= 127 && ch < 160))
        {
            calc_paste_failed(c, EINVAL);
            return;
        }
    }
    size_t from, to;
    gui_entry_selection(c->entry, &from, &to);
    if (c->solved)
    {
        from = 0;
        to = c->entry->length;
    }
    if (length > GUI_ENTRY_LIMIT - (c->entry->length - (to - from)))
    {
        calc_paste_failed(c, EFBIG);
        return;
    }
    if (c->solved)
    {
        c->entry->marked = 1;
        c->entry->mark = 0;
        c->entry->caret = to;
    }
    gui_text_edit edit = {.commit = text, .commit_length = length, .preedit = ""};
    calc_text(c, &edit);
}

static void insert(calculator* c, const char* text)
{
    if (c->solved)
    {
        char number[CALC_SPACE + 4] = "";
        if (strchr("+-*/%^&|<> ", *text))
        {
            snprintf(number, sizeof(number), "(%s)", c->plain);
        }
        replace(c, number);
    }
    calc_paste(c, text, strlen(text));
}

static void action(gui_widget* w, int index, void* user)
{
    calculator* c = user;
    if (c->warning && (w == c->copy || w == c->paste))
    {
        if (w == c->copy)
        {
            dismiss(c);
            gui_focus(&c->ui, c->entry);
        }
        else if (c->shown == c->warning)
        {
            c->quit = 1;
        }
        return;
    }
    gui_focus(&c->ui, c->entry);
    dismiss(c);
    if (w == c->entry)
    {
        evaluate(c);
    }
    else if (w == c->mode)
    {
        int old = c->base;
        c->base = bases[index];
        c->extra = 0;
        if (c->solved && old && c->base)
        {
            calc_format(c->result, c->base, 0, c->plain);
            replace(c, c->plain);
            show(c, c->result);
        }
        else if (c->solved)
        {
            replace(c, "");
        }
        else
        {
            edited(c);
        }
        layout_keys(c);
        gui_focus(&c->ui, c->mode);
    }
    else if (w == c->angle || w == c->more)
    {
        if (w == c->angle)
        {
            c->degrees = !c->degrees;
            edited(c);
        }
        else
        {
            c->extra = !c->extra;
        }
        layout_keys(c);
    }
    else if (w == c->copy)
    {
        copy(c);
    }
    else if (w == c->paste)
    {
        gui_key key;
        gui_key_translate(47, GUI_MOD_CTRL, 1, &key);
        gui_ui_key(&c->ui, &key);
    }
    else if (w == c->list)
    {
        recall(c, index);
    }
    else
    {
        int i = (int)(w - c->keys[0]);
        const char* s = token(c, i);
        if (i == 4)
        {
            gui_key back;
            gui_key_translate(14, 0, 1, &back);
            calc_key(c, &back);
        }
        else if (i == 9)
        {
            replace(c, "");
        }
        else if (*s == '=')
        {
            evaluate(c);
        }
        else if (c->extra && !c->base && (i < 4 || (i >= 5 && i <= 7) || i == 10 || i == 11))
        {
            char function[12];
            snprintf(function, sizeof(function), "%s(", s);
            insert(c, function);
            c->extra = 0;
            layout_keys(c);
        }
        else if (c->base && strlen(s) > 1 && strcmp(s, "Ans") && strcmp(s, "not"))
        {
            char op[12];
            snprintf(op, sizeof(op), " %s ", s);
            insert(c, op);
        }
        else
        {
            insert(c, s);
        }
    }
}

void calc_close(void* state)
{
    calculator* c = state;
    if (!c->dirty)
    {
        c->quit = 1;
    }
    else if (!c->warning)
    {
        c->warning = ++c->serial;
        gui_focus(&c->ui, c->copy);
        gui_ui_pointer_cancel(&c->ui);
        gui_set_text(c->copy, c->zh ? "保留" : "Keep");
        gui_set_text(c->paste, c->zh ? "放弃" : "Discard");
        c->ui.dirty = 1;
    }
}

void calc_key(void* state, const gui_key* key)
{
    calculator* c = state;
    if (c->warning && key->pressed && !(key->sym == GUI_KEY_CHAR && key->code == 16 && (key->mods & GUI_MOD_CTRL)))
    {
        if (key->sym == GUI_KEY_ESCAPE && key->pressed == 1)
        {
            dismiss(c);
            gui_focus(&c->ui, c->entry);
        }
        else
        {
            gui_widget* answers[] = {c->copy, c->paste};
            gui_answer_key(&c->ui, key, answers, 2);
        }
        return;
    }
    if (key->pressed && key->sym == GUI_KEY_NONE && !(key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT))
        && ((key->code >= 71 && key->code <= 83) || key->code == 98))
    {
        char text[] = {key->code == 98 ? '/' : "789-456+1230."[key->code - 71], 0};
        gui_focus(&c->ui, c->entry);
        insert(c, text);
        return;
    }
    if (!key->pressed || key->sym == GUI_KEY_MODIFIER || key->sym == GUI_KEY_NONE)
    {
        return;
    }
    if (key->pressed == 1 && (key->mods & GUI_MOD_CTRL) && key->code == 16)
    {
        if (c->warning && c->shown == c->warning)
        {
            c->quit = 1;
        }
        else
        {
            calc_close(c);
        }
        return;
    }
    if (key->sym != GUI_KEY_TAB && key->sym != GUI_KEY_ENTER)
    {
        dismiss(c);
    }
    c->ui.dirty = 1;
    if (key->sym == GUI_KEY_ESCAPE)
    {
        gui_focus(&c->ui, c->entry);
        return;
    }
    if (key->pressed != 1 && (key->sym >= GUI_KEY_F1 || (key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT))))
    {
        return;
    }
    if (key->sym == GUI_KEY_F2)
    {
        action(c->more, 0, c);
        return;
    }
    if (key->sym == GUI_KEY_F3 && !c->base)
    {
        action(c->angle, 0, c);
        return;
    }
    if (key->sym == GUI_KEY_F4)
    {
        int next = (c->mode->selected + 1) % 5;
        c->mode->selected = next;
        action(c->mode, next, c);
        gui_focus(&c->ui, c->entry);
        return;
    }
    if (gui_edit_command(key) == GUI_EDIT_PASTE)
    {
        gui_focus(&c->ui, c->entry);
    }
    if (gui_edit_command(key) == GUI_EDIT_COPY && c->plain[0] && !c->entry->marked)
    {
        copy(c);
        return;
    }
    if (gui_focused(&c->ui) == c->entry && (key->sym == GUI_KEY_UP || key->sym == GUI_KEY_DOWN))
    {
        recall(c, c->recalled + (key->sym == GUI_KEY_UP ? 1 : -1));
        return;
    }
    if (key->sym == GUI_KEY_CHAR && !(key->mods & (GUI_MOD_ALT | GUI_MOD_CTRL))
        && (key->utf8[0] != ' ' || gui_focused(&c->ui) == c->entry))
    {
        gui_focus(&c->ui, c->entry);
        if (key->utf8[0] == '=')
        {
            if (key->pressed == 1)
            {
                evaluate(c);
            }
        }
        else
        {
            insert(c, key->utf8);
        }
        return;
    }
    if (gui_focused(&c->ui) == c->entry
        && (key->sym == GUI_KEY_LEFT || key->sym == GUI_KEY_RIGHT || key->sym == GUI_KEY_HOME
            || key->sym == GUI_KEY_END))
    {
        c->solved = 0;
    }
    if (gui_focused(&c->ui) == c->entry
        && (key->sym == GUI_KEY_BACKSPACE || key->sym == GUI_KEY_DELETE || gui_edit_command(key) == GUI_EDIT_CUT
            || gui_edit_command(key) == GUI_EDIT_ALL))
    {
        c->solved = 0;
    }
    unsigned before = c->ui.revision;
    if (gui_ui_key(&c->ui, key) < 0)
    {
        c->error = CALC_COPY;
    }
    if (before != c->ui.revision && !c->solved)
    {
        edited(c);
    }
}

void calc_button(void* state, int x, int y, unsigned button, int pressed)
{
    calculator* c = state;
    if (button == 0x110u && pressed && gui_chrome_hit(c->width, x, y) == GUI_CHROME_CLOSE)
    {
        calc_close(c);
        return;
    }
    gui_ui_pointer_button(&c->ui, x, y, button, pressed);
    if (button == 0x110u && pressed)
    {
        gui_widget* w = gui_focused(&c->ui);
        if (w == c->entry && c->ui.drag >= 0)
        {
            c->solved = 0;
        }
        if (w == c->list)
        {
            recall(c, kit_row_at(w, x, y));
        }
    }
}

void calc_motion(void* state, int x, int y)
{
    calculator* c = state;
    gui_ui_pointer_motion(&c->ui, x, y);
}

void calc_wheel(void* state, int x, int y, int steps)
{
    calculator* c = state;
    gui_ui_wheel(&c->ui, x, y, steps);
}

int calc_init(calculator* c, gui_fontset* fonts, gui_chrome* chrome, int width, int height)
{
    *c = (calculator){
        .width = width,
        .height = height,
        .chrome = chrome,
        .zh = gui_names_locale() == GUI_LOCALE_ZH,
        .recalled = -1
    };
    if (width < 480 || height < GUI_CONTENT_Y + 360 || width > 4096 || height > 4096)
    {
        return -1;
    }
    gui_ui* ui = &c->ui;
    gui_ui_init(ui, fonts);
    ui->bold = chrome->title;
    int top = GUI_CONTENT_Y + 10, pad = width * 2 / 3, right = width - pad - 22;
    int bottom = height - OK_THEME_STATUS_HEIGHT - 12;
    c->entry = kit_control(ui, AK_FIELD, (ak_rect){12, top, width - 24, 32}, "", action, c);
    c->mode = kit_control(ui, AK_TABS, (ak_rect){12, top + 88, pad - 12, 32}, "", action, c);
    ak_rect tools = {pad + 10, top + 88, right, 32}, left_cell, right_cell;
    if (ak_cell(tools, 2, 1, 8, 0, 0, &left_cell) || ak_cell(tools, 2, 1, 8, 1, 0, &right_cell))
    {
        return -1;
    }
    c->more = kit_control(ui, AK_BUTTON, left_cell, "", action, c);
    c->angle = kit_control(ui, AK_BUTTON, right_cell, "", action, c);
    left_cell.y = right_cell.y = bottom - 32;
    c->copy = kit_control(ui, AK_BUTTON, left_cell, c->zh ? "复制" : "Copy", action, c);
    c->paste = kit_control(ui, AK_BUTTON, right_cell, c->zh ? "粘贴" : "Paste", action, c);
    c->list = kit_control(ui, AK_LIST, (ak_rect){pad + 10, top + 155, right, bottom - top - 197}, "", action, c);
    if (!c->entry || !c->mode || !c->more || !c->angle || !c->copy || !c->paste || !c->list)
    {
        return -1;
    }
    c->list->empty_text = gui_text("Try 2+3 then Enter", "输入 2+3 按回车");
    /* Loading a complete history line must never keep part of the old expression. */
    char* buffer = realloc(c->entry->text, GUI_ENTRY_LIMIT + 1);
    if (!buffer)
    {
        return -1;
    }
    c->entry->text = buffer;
    c->entry->capacity = GUI_ENTRY_LIMIT + 1;
    for (int i = 0; i < 5; ++i)
    {
        if (gui_list_add(c->mode, !i && c->zh ? "数学" : modes[i]))
        {
            return -1;
        }
    }
    int y = top + 132;
    for (int i = 0; i < CALC_KEYS; ++i)
    {
        ak_rect cell;
        if (ak_cell((ak_rect){12, y, pad - 12, bottom - y}, 5, 5, 8, i, 0, &cell))
        {
            return -1;
        }
        c->keys[i] = kit_control(ui, AK_BUTTON, cell, "", action, c);
        if (!c->keys[i])
        {
            return -1;
        }
    }
    layout_keys(c);
    gui_focus(ui, c->entry);
    return 0;
}

void calc_draw(void* state, gui_canvas* canvas)
{
    calculator* c = state;
    kit_background(&c->ui, canvas, c->width, c->height);
    gui_ui_draw(&c->ui, canvas);
    int y = c->entry->y + 36;
    gui_box(canvas, 12, y, c->width - 24, 44, OK_THEME_RADIUS_CONTROL, OK_THEME_DAI, OK_THEME_INK, 1);
    const char* result = c->error ? messages[c->error][c->zh] : c->display;
    gui_fontset* fonts = c->ui.fonts;
    int pixels = gui_text_width(fonts, result, strlen(result));
    if (pixels > c->width - 44)
    {
        size_t first = strlen(result) / 2;
        int head = gui_text_width(fonts, result, first);
        gui_draw_text(canvas, fonts, c->width - 22 - head, y + 17, result, first, OK_THEME_PAPER_HI);
        result += first;
        pixels = gui_text_width(fonts, result, strlen(result));
        y += 10;
    }
    gui_draw_text(
        canvas,
        fonts,
        c->width - 22 - pixels,
        y + 27,
        result,
        strlen(result),
        c->error ? OK_THEME_GAMBOGE : OK_THEME_PAPER_HI
    );
    const char* label = c->zh ? "历史记录" : "History";
    gui_draw_text(canvas, fonts, c->list->x, c->list->y - 8, label, strlen(label), OK_THEME_TEXT);
    const char* status = c->warning ? (c->zh ? "放弃未计算的表达式？Ctrl+Q 放弃，Esc 取消"
                                             : "Discard the expression? Ctrl+Q discards, Esc cancels.")
                         : c->base  ? (c->zh ? "无符号 64 位    F2 位运算    F4 进制"
                                             : "Unsigned 64-bit    F2 Bits    F4 Base    Up/Down History")
                                    : (c->zh ? "F2 函数    F3 角度或弧度    F4 进制    上下键查看历史记录"
                                             : "F2 Functions    F3 DEG/RAD    F4 Base    Up/Down History");
    kit_frame(c->chrome, canvas, c->width, c->height, status);
}
