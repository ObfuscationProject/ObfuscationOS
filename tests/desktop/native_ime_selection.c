/* Exercise the actual callbacks without a display or font data. */
#include <stdlib.h>
static int allocations = -1;

static void* history_allocation(size_t n)
{
    if (allocations == 0)
    {
        return NULL;
    }
    if (allocations > 0)
    {
        --allocations;
    }
    return malloc(n);
}

#define malloc history_allocation
#include "../../apps/gui/editor/editor.c"
#undef malloc

#include <assert.h>

size_t gui_text_step(gui_fontset* fonts, const char* text, size_t length, size_t caret, size_t anchor, int step)
{
    (void)fonts, (void)text, (void)length, (void)caret, (void)anchor, (void)step;
    abort();
}

int gui_fontset_line_height(const gui_fontset* fonts)
{
    (void)fonts;
    return 16;
}

const char* gui_text(const char* en, const char* zh)
{
    (void)zh;
    return en;
}

size_t gui_text_offset_at(gui_fontset* fonts, const char* text, size_t length, int x)
{
    (void)fonts, (void)text, (void)length, (void)x;
    abort(); /* no pointer here */
}

void gui_document_close(gui_document* doc)
{
    assert(!doc);
}

int gui_text_width(gui_fontset* fonts, const char* text, size_t length)
{
    (void)fonts, (void)text;
    return (int)length;
}

int gui_fontset_advance(gui_fontset* fonts, uint32_t codepoint)
{
    (void)fonts, (void)codepoint;
    abort(); /* Wrap is off. */
}

static unsigned measures;

int gui_text_caret_x(gui_fontset* fonts, const char* text, size_t length, size_t offset)
{
    (void)fonts;
    assert(text && offset <= length);
    ++measures;
    return (int)offset;
}

int main(void)
{
    gui_ui ui;
    gui_ui_init(&ui, NULL);
    char full[GUI_ENTRY_LIMIT + 1];
    memset(full, 'a', GUI_ENTRY_LIMIT);
    full[GUI_ENTRY_LIMIT] = 0;
    gui_widget* w = gui_entry(&ui, 0, 0, 20, 20, full, NULL, NULL);
    gui_focus(&ui, w);
    w->caret = w->marked = 1;
    w->mark = 0;
    gui_text_edit start = {.commit = "", .preedit = "ni", .preedit_length = 2};
    gui_text_edit cancel = {.commit = "", .preedit = ""};
    gui_text_edit commit = {.commit = "你", .commit_length = 3, .preedit = ""};
    assert(gui_ui_text_edit(&ui, &start) && w->marked && !strcmp(w->text, full));
    assert(gui_ui_text_edit(&ui, &cancel) && w->marked && !strcmp(w->text, full));
    assert(!gui_ui_text_edit(&ui, &commit) && w->marked && !strcmp(w->text, full));
    w->caret = 3;
    assert(gui_ui_text_reserve(&ui, &commit) && !strcmp(w->text, full));
    commit.prepared = 1;
    w->caret = 4;
    assert(!gui_ui_text_edit(&ui, &commit) && !strcmp(w->text, full));
    w->caret = 3;
    assert(gui_ui_text_reserve(&ui, &commit));
    assert(gui_ui_text_edit(&ui, &commit) && w->length == GUI_ENTRY_LIMIT && !memcmp(w->text, "你a", 4));
    gui_ui_free(&ui);

    editor ed = {0};
    gui_ui_init(&ed.ui, NULL);
    ed.status = &ed.ui.widgets[1];
    ed.text = &ed.ui.widgets[0];
    ed.text->kind = GUI_SCROLL;
    ed.text->user = &ed;
    ed.text->content_text_edit = text_edit;
    ed.text->ui = &ed.ui;
    ed.ui.count = 2;
    gui_focus(&ed.ui, ed.text);
    ed.changes = calloc(EDITOR_MAX_CHANGES, sizeof(*ed.changes));
    ed.capacity = EDITOR_MAX_DOCUMENT + 1;
    ed.length = EDITOR_MAX_DOCUMENT;
    ed.data = malloc(ed.capacity);
    memset(ed.data, 'x', ed.length);
    ed.data[ed.length] = 0;
    gui_text_state state = {0};
    text_state(ed.text, &state, &ed);
    text_state(ed.text, &state, &ed);
    assert(measures == 1);
    ed.mark = ed.marked = 1;
    assert(gui_ui_text_edit(&ed.ui, &start) && ed.marked && !ed.dirty && !ed.change_count);
    assert(gui_ui_text_edit(&ed.ui, &cancel) && ed.length == EDITOR_MAX_DOCUMENT && ed.marked);
    assert(!gui_ui_text_edit(&ed.ui, &commit) && !ed.change_count && ed.marked);
    commit.prepared = 0;
    gui_ui_text_edit(&ed.ui, &commit);
    assert(!ed.change_count && ed.marked && !strcmp(ed.refused, "Document too large"));
    ed.mark = 3;
    commit.prepared = 1;
    allocations = 1;
    assert(!gui_ui_text_reserve(&ed.ui, &commit) && ed.marked && !ed.change_count && !ed.dirty);
    allocations = -1;
    assert(gui_ui_text_reserve(&ed.ui, &commit) && !ed.change_count);
    ed.mark = 4;
    assert(!gui_ui_text_edit(&ed.ui, &commit) && !ed.change_count && !ed.reserved.removed);
    ed.mark = 3;
    assert(gui_ui_text_reserve(&ed.ui, &commit));
    allocations = 0;
    assert(gui_ui_text_edit(&ed.ui, &commit) && ed.change_count == 1 && !memcmp(ed.data, "你x", 4));
    assert(!strcmp(ed.changes[0].removed, "xxx") && !strcmp(ed.changes[0].inserted, "你"));
    ed.caret = 0;
    text_state(ed.text, &state, &ed);
    assert(measures == 2);
    editor_free(&ed);
    puts("native IME selection passed");
}
