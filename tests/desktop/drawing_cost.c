/* The same warm user-space operations in the hosted and static musl builds.
 * Keep setup, validation and output outside the instruction counter gates. */
#include "../../apps/gui/terminal/view.h"
#include "desktop.h"
#include "editor.h"
#include "files.h"
#include "tasks.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void scene_cost(int clock_x, int clock_width);
static gui_rect clock_damage;
static volatile int measuring;

__attribute__((noinline)) void cost_begin(void)
{
    measuring = 1;
}

__attribute__((noinline)) void cost_end(void)
{
    measuring = 0;
}

#define MEASURE(name, operation)                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        puts(name);                                                                                                    \
        cost_begin();                                                                                                  \
        operation;                                                                                                     \
        cost_end();                                                                                                    \
    } while (0)

enum
{
    width = 720,
    height = 480
};

static uint32_t pixels[1024 * 768];
static gui_canvas canvas;
static gui_key down;
static gui_chrome chrome;
static gui_fontset* fonts;

static void frame(void)
{
    printf("pixels %08x\n", gui_canvas_digest(&canvas));
}

static void toolkit(void)
{
    static gui_ui ui;
    gui_ui_init(&ui, fonts);
    gui_widget* list = gui_list(&ui, 0, 0, width, height, NULL, NULL);
    assert(list);
    for (int i = 0; i < 80; i++)
    {
        char label[64];
        snprintf(label, sizeof(label), "Report %02d — 文档", i);
        assert(!gui_list_add(list, label));
    }
    gui_focus(&ui, list);
    gui_ui_draw(&ui, &canvas);
    MEASURE("list frame", gui_ui_draw(&ui, &canvas));
    MEASURE("list key", gui_ui_key(&ui, &down));
    MEASURE("list wheel", gui_ui_wheel(&ui, 100, 100, 1));
    assert(list->selected == 1 && list->top > 0);
    MEASURE("list scroll paint", gui_ui_draw(&ui, &canvas));
    frame();
    gui_ui_free(&ui);
}

static void panel(void)
{
    static dk_panel bar = {.width = 1024};
    dk_fonts face;
    assert(!dk_fonts_open(&face, chrome.data));
    for (int i = 0; i < 18; i++)
    {
        char title[64];
        snprintf(title, sizeof(title), "Document %d.txt", i);
        assert(dk_panel_task(&bar, i + 1, 0, "wledit", title) > 0);
    }
    gui_canvas_init(&canvas, pixels, bar.width, OK_THEME_PANEL_HEIGHT, bar.width);
    dk_panel_draw(&bar, &face, NULL, 0, &canvas);
    MEASURE("panel frame", dk_panel_draw(&bar, &face, NULL, 0, &canvas));
    dk_menu menu = {.count = 18};
    MEASURE("launcher key", dk_menu_key(&menu, &down));
    MEASURE("panel wheel", dk_panel_scroll(&bar, &face, 1));
    assert(menu.selected > 0 && bar.first > 0);
    MEASURE("panel scroll paint", dk_panel_draw(&bar, &face, NULL, 0, &canvas));
    frame();
    struct tm now = {.tm_min = 1};
    MEASURE("clock change", clock_damage = dk_panel_clock(&bar, &face, &now));
    canvas.bounds = clock_damage;
    gui_canvas_unclip(&canvas);
    MEASURE("clock paint", dk_panel_draw(&bar, &face, NULL, 0, &canvas));
    frame();
    dk_fonts_close(&face);
}

static int directory(void* context, const char* path, files_entry** entries, size_t* count)
{
    *count = 5000;
    *entries = calloc(*count, sizeof(files_entry));
    assert(*entries);
    for (int i = 0; i < 5000; i++)
    {
        snprintf((*entries)[i].name, FILES_NAME_MAX, "report-%04d.txt", i);
        (*entries)[i].size = 1024 + i;
    }
    return 0;
}

static void files(void)
{
    static files_app app;
    files_io io = {.list = directory};
    assert(!files_init(&app, fonts, &chrome, &io, width, height));
    files_chdir(&app, "/reports");
    assert(app.count == 5000);
    gui_focus(&app.ui, app.list);
    files_draw(&app, &canvas);
    MEASURE("files frame", files_draw(&app, &canvas));
    MEASURE("files key", files_key(&app, &down));
    MEASURE("files wheel", files_wheel(&app, app.list->x + 10, app.list->y + 10, 1));
    assert(app.list->selected == 1 && app.list->top > 0);
    MEASURE("files scroll paint", files_draw(&app, &canvas));
    frame();
    files_wheel(&app, app.list->x + 10, app.list->y + 10, -1);
    app.ui.dirty = 0;
    MEASURE("files clamped wheel", files_wheel(&app, app.list->x + 10, app.list->y + 10, -1));
    files_free(&app);
}

static int document(void* context, const char* path, char** data, size_t* length)
{
    *length = 10u << 20;
    *data = malloc(*length + 1);
    assert(*data);
    for (size_t i = 0; i < *length; i += 64)
    {
        memset(*data + i, 'a' + (i / 64) % 26, 63);
        (*data)[i + 63] = '\n';
    }
    (*data)[*length] = 0;
    return 0;
}

static void edit(void)
{
    static editor ed;
    editor_io io = {.load = document};
    assert(!editor_init(&ed, fonts, &chrome, &io, width, height));
    editor_open(&ed, "/document.txt");
    assert(ed.length == (10u << 20));
    editor_draw(&ed, &canvas);
    MEASURE("editor frame", editor_draw(&ed, &canvas));
    gui_damage damage = {0};
    MEASURE("editor key", editor_key_damage(&ed, &down, &damage));
    assert(damage.count && ed.caret == 64);
    puts("editor key paint");
    cost_begin();
    for (int i = 0; i < damage.count; i++)
    {
        gui_canvas part = canvas;
        part.bounds = damage.rects[i];
        gui_canvas_unclip(&part);
        editor_draw(&ed, &part);
    }
    cost_end();
    frame();
    MEASURE("editor wheel", editor_wheel(&ed, ed.text->x + 10, ed.text->y + 10, 1));
    assert(ed.text->offset > 0);
    MEASURE("editor scroll paint", editor_draw(&ed, &canvas));
    frame();
    editor_free(&ed);
}

static void paint_tasks(tasks_app* app, const gui_damage* changes)
{
    for (int i = 0; i < changes->count; i++)
    {
        gui_canvas part = canvas;
        part.bounds = changes->rects[i];
        gui_canvas_unclip(&part);
        tasks_draw(app, &part);
    }
}

static void tasks(void)
{
    static tasks_app app;
    static tasks_snapshot sample =
        {.uptime = 10000, .all = 10000, .total_kb = 524288, .free_kb = 120000, .count = TASKS_MAX};
    tasks_io io = {0};
    assert(!tasks_init(&app, fonts, &chrome, &io, width, height));
    for (int i = 0; i < sample.count; i++)
    {
        tasks_row* row = &sample.rows[i];
        row->pid = i + 1;
        row->state = 'S';
        row->resident_kb = 4096 + i;
        strcpy(row->user, "user");
        snprintf(row->name, sizeof(row->name), "worker-%03d", i);
    }
    tasks_apply(&app, &sample, NULL);
    gui_focus(&app.ui, app.list);
    tasks_draw(&app, &canvas);
    MEASURE("tasks frame", tasks_draw(&app, &canvas));
    MEASURE("tasks key", tasks_key(&app, &down));
    MEASURE("tasks wheel", tasks_wheel(&app, app.list->x + 10, app.list->y + 10, 1));
    assert(app.list->offset > 0 && app.selected);
    MEASURE("tasks scroll paint", tasks_draw(&app, &canvas));
    frame();
    gui_damage changes = {0};
    sample.uptime += 200;
    sample.all += 200;
    MEASURE("tasks sample", tasks_apply(&app, &sample, &changes));
    assert(changes.count);
    puts("tasks sample paint");
    cost_begin();
    paint_tasks(&app, &changes);
    cost_end();
    frame();
    /* Simulate one focused minute at the default interval. History and
     * graph damage evolve even when the process list does not. */
    puts("tasks minute");
    cost_begin();
    for (int i = 0; i < 30; ++i)
    {
        sample.uptime += 200;
        sample.all += 200;
        changes.count = 0;
        tasks_apply(&app, &sample, &changes);
        paint_tasks(&app, &changes);
    }
    cost_end();
    frame();
    tasks_free(&app);
}

static void terminal(void)
{
    static vt grid;
    term_view view;
    term_cache cache = {0};
    term_select selection = {0};
    char bytes[16];
    gui_fontset* mono = gui_font_data_open(chrome.data, GUI_FACE_MONO, 14);
    assert(mono && !vt_init(&grid, 80, 24));
    term_view_init(&view, &chrome, mono, 80, 24);
    view.cache = &cache;
    assert(view.width * view.height <= 1024 * 768);
    gui_canvas_init(&canvas, pixels, view.width, view.height, view.width);
    static char output[65536];
    for (int i = 0; i < 1024; i++)
    {
        memset(output + i * 64, 'A' + i % 26, 62);
        memcpy(output + i * 64 + 62, "\r\n", 2);
    }
    vt_write(&grid, (const uint8_t*)output, 4096);
    term_view_draw(&view, &grid, 0, &selection, &canvas, NULL);
    term_picture previous = {.cells = calloc(80 * 24, sizeof(vt_cell))};
    assert(previous.cells);
    gui_damage damage = {0};
    term_view_damage(&view, &grid, 0, &selection, &previous, &damage);
    damage.count = 0;
    MEASURE("terminal output", vt_write(&grid, (const uint8_t*)output, sizeof(output)));
    MEASURE("terminal damage", term_view_damage(&view, &grid, 0, &selection, &previous, &damage));
    MEASURE("terminal frame", term_view_draw(&view, &grid, 0, &selection, &canvas, NULL));
    MEASURE("terminal key", vt_key_bytes(&down, grid.app_cursor, bytes));
    damage.count = 0;
    MEASURE("terminal wheel", term_view_damage(&view, &grid, 3, &selection, &previous, &damage));
    assert(damage.count);
    MEASURE("terminal scroll paint", term_view_draw(&view, &grid, 3, &selection, &canvas, NULL));
    frame();
    free(previous.cells);
    term_cache_free(&cache);
    vt_free(&grid);
    gui_fontset_close(mono);
}

int main(int argc, char** argv)
{
    setbuf(stdout, NULL);
    gui_key_translate(108, 0, 1, &down);
    fonts = gui_chrome_open_app(&chrome, argc > 1 ? argv[1] : GUI_FONT_DIR, "Cost", GUI_FACE_UI, 14);
    assert(fonts);
    MEASURE("empty", (void)0);
    panel();
    gui_canvas_init(&canvas, pixels, width, height, width);
    toolkit();
    files();
    tasks();
    edit();
    terminal();
    scene_cost(clock_damage.x, clock_damage.width);
    gui_chrome_close(&chrome);
    puts("cost complete");
    return 0;
}
