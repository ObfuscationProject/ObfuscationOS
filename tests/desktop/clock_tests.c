#include "../../apps/gui/calendar.h"
#include "clock.h"

#include <assert.h>
#include <stdio.h>

static int rings[2];

static void ring(void* user, int alarm, clock_item item)
{
    assert(item.id);
    rings[alarm]++;
}

static void schedule(void)
{
    clock_schedule s = {0};
    clock_request request;
    const char* bad[] = {
        "OKCLOCK1 T 0\n",
        "OKCLOCK1 A 1440\n",
        "OKCLOCK1 T 360000\n",
        "OKCLOCK1 G 1\n",
        "OKCLOCK1 X 18446744073709551616\n",
        "OKCLOCK1 T 1\nmore",
        "OKCLOCK1 A -1\n"
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); i++)
    {
        assert(!clock_parse(bad[i], strlen(bad[i]), &request));
    }
    assert(clock_deadline(&s, UINT64_MAX) == UINT64_MAX);
    assert(clock_parse("OKCLOCK1 T 2\n", 13, &request));
    assert(clock_change(&s, request, 42));
    assert(clock_deadline(&s, 10000) == 2042);
    assert(clock_deadline(&s, 1000) == 1000);
    struct tm local = {.tm_year = 126, .tm_hour = 1, .tm_min = 59};
    clock_check(&s, &local, 0, 100, ring, NULL);
    assert(clock_change(&s, (clock_request){'A', 150}, 100));
    assert(!clock_change(&s, (clock_request){'A', 150}, 100));
    local.tm_hour = 3;
    local.tm_min = 0;
    clock_check(&s, &local, 0, 2041, ring, NULL);
    assert(!rings[0] && rings[1] == 1);
    local.tm_hour = 2;
    local.tm_min = 30;
    clock_check(&s, &local, 0, 2042, ring, NULL);
    clock_check(&s, &local, 0, 3000, ring, NULL);
    assert(rings[0] == 1 && rings[1] == 1);
    assert(clock_deadline(&s, UINT64_MAX) == UINT64_MAX);
    local.tm_yday++;
    local.tm_hour = 10;
    clock_check(&s, &local, 1, 4000, ring, NULL);
    assert(rings[1] == 1);
    local.tm_hour = 2;
    clock_check(&s, &local, 1, 5000, ring, NULL);
    assert(rings[1] == 2);
    for (int i = 0; i < CLOCK_ROWS; i++)
    {
        assert(clock_change(&s, request, 5000));
    }
    assert(!clock_change(&s, request, 5000));
    assert(!clock_change(&s, (clock_request){'X', 1}, 5000));
    assert(clock_change(&s, (clock_request){'X', 3}, 5000));
    clock_check(&s, NULL, 0, 7000, ring, NULL);
    assert(rings[0] == CLOCK_ROWS && !s.view.timers[0].id);
    assert(clock_change(&s, (clock_request){'X', 2}, 7000));
    assert(clock_deadline(&s, 98765) == 98765);
}

static void click(clock_app* c, gui_widget* w)
{
    assert(w->visible && !w->disabled);
    int x = w->x + 10, y = w->y + 10;
    gui_ui_pointer_button(&c->ui, x, y, 0x110, 1);
    gui_ui_pointer_button(&c->ui, x, y, 0x110, 0);
}

static void window(const char* dir, int zh)
{
    static clock_app c;
    gui_names_configure(GUI_NAMES_PLAIN, zh ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
    gui_chrome chrome = {0};
    gui_fontset* fonts = gui_chrome_open_app(&chrome, dir, gui_text("Clock", "时钟"), GUI_FACE_UI, 14);
    assert(fonts && !clock_init(&c, fonts, &chrome, 600, GUI_CONTENT_Y + 400));
    assert(!setenv("TZ", "UTC0", 1));
    clock_update(&c, 1709164800, 1000);
    assert(c.local.tm_mday == 29 && c.local.tm_mon == 1 && calendar_start(&c.month, zh) == 4 - zh);
    assert(!strcmp(calendar_heading(0, zh), zh ? "一" : "Su"));
    click(&c, c.next);
    assert(c.month.tm_mon == 2 && c.month.tm_wday == 5);
    click(&c, c.today);
    assert(c.following && c.month.tm_mon == 1);
    clock_key(&c, &(gui_key){.code = 3, .pressed = 1, .mods = GUI_MOD_CTRL});
    assert(c.page == ALARMS && c.request.op == 'G');
    clock_receive(&c, &(clock_snapshot){0});
    assert(!clock_wait(&c));
    gui_set_text(c.field[0], "24:00");
    click(&c, c.add);
    assert(!c.request.op && c.message);
    gui_set_text(c.field[0], "07:35");
    click(&c, c.add);
    assert(c.request.op == 'A' && c.request.value == 455);
    clock_receive(&c, &(clock_snapshot){.alarms = {{32, 455}}});
    click(&c, c.remove[0]);
    assert(c.request.op == 'X' && c.request.value == 32);
    clock_page(&c, TIMERS);
    clock_receive(&c, &(clock_snapshot){0});
    gui_set_text(c.field[1], "00:00:00");
    click(&c, c.add);
    assert(!c.request.op);
    gui_set_text(c.field[1], "01:02:03");
    click(&c, c.add);
    assert(c.request.op == 'T' && c.request.value == 3723);
    clock_receive(&c, &(clock_snapshot){.timers = {{33, 3222}}});
    assert(clock_wait(&c) == 222);
    clock_update(&c, 1, 3222);
    assert(!clock_wait(&c) && !c.remove[0]->visible);
    clock_page(&c, STOPWATCH);
    click(&c, c.start);
    assert(clock_wait(&c) == 100);
    clock_update(&c, 1800000000, 4444);
    click(&c, c.lap);
    click(&c, c.start);
    assert(!clock_wait(&c) && c.elapsed == 1222 && c.laps[0] == 1222);
    clock_update(&c, 0, 10000);
    click(&c, c.start);
    clock_update(&c, 1, 10050);
    click(&c, c.start);
    assert(c.elapsed == 1272);
    click(&c, c.reset);
    assert(!c.elapsed && !c.lap_count);
    clock_page(&c, WORLD);
    clock_update(&c, 1782864000, 12000);
    assert(c.world_valid && c.cities[1].tm_hour == 8 && c.cities[3].tm_hour == 1);
    assert(!strcmp(getenv("TZ"), "UTC0"));
    unsetenv("TZ");
    clock_update(&c, 1767225600, 16000);
    assert(!getenv("TZ") && c.cities[3].tm_hour == 0);
    click(&c, c.next);
    assert(c.first_city == WORLD_ROWS);
    static uint32_t pixels[600 * 480];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, c.width, c.height, c.width);
    uint32_t previous = 0;
    for (int page = 0; page < CLOCK_PAGES; page++)
    {
        clock_page(&c, page);
        clock_draw(&c, &canvas);
        uint32_t digest = gui_canvas_digest(&canvas);
        assert(digest != previous);
        previous = digest;
    }
    gui_ui_free(&c.ui);
    gui_chrome_close(&chrome);
}

/* A stopped watch gives a stable picture even if the guest clock moves. */
static void reference(const char* dir)
{
    static clock_app c;
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    gui_chrome chrome = {0};
    gui_fontset* fonts = gui_chrome_open_app(&chrome, dir, "Clock", GUI_FACE_UI, OK_THEME_FONT_UI);
    assert(fonts && !clock_init(&c, fonts, &chrome, 600, GUI_CONTENT_Y + 400));
    chrome.focused = 1;
    clock_page(&c, STOPWATCH);
    static uint32_t pixels[600 * 480];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, c.width, c.height, c.width);
    clock_draw(&c, &canvas);
    printf("P6\n%d %d\n255\n", c.width, c.height);
    for (int i = 0; i < c.width * c.height; i++)
    {
        putchar((pixels[i] >> 16) & 255);
        putchar((pixels[i] >> 8) & 255);
        putchar(pixels[i] & 255);
    }
    gui_ui_free(&c.ui);
    gui_chrome_close(&chrome);
}

int main(int argc, char** argv)
{
    if (argc == 3 && !strcmp(argv[2], "--stopwatch"))
    {
        reference(argv[1]);
        return ferror(stdout);
    }
    assert(argc == 2);
    schedule();
    window(argv[1], 0);
    window(argv[1], 1);
    puts("PASS clock schedule, controls and bilingual pages");
    return 0;
}
