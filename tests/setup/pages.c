#include "apps/gui/greeter/greeter.h"
#include "apps/gui/installer/setup.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void key(struct setup* a, int sym)
{
    setup_key(a, &(gui_key){.sym = sym, .pressed = 1});
}

static void reply(struct setup* a, int event)
{
    a->request.kind = 0;
    setup_reply(a, &(struct setup_reply){.event = event});
}

static void pages(void)
{
    struct setup a;
    setup_init(&a, 0, NULL);
    struct setup_reply rows[6];
    a.rows = rows;
    key(&a, GUI_KEY_DOWN);
    key(&a, GUI_KEY_F2);
    assert(a.prefs.large && a.prefs.language);
    key(&a, GUI_KEY_ENTER);
    key(&a, GUI_KEY_DOWN);
    assert(a.page == KEYBOARD && a.prefs.keyboard);
    key(&a, GUI_KEY_ENTER);
    assert(a.page == ZONE);
    setup_key(&a, &(gui_key){.sym = GUI_KEY_CHAR, .pressed = 1, .utf8 = "S"});
    assert(a.prefs.zone > 3);
    key(&a, GUI_KEY_ENTER);
    assert(a.request.kind == SETUP_LIVE_ZONE && a.request.zone == a.prefs.zone);
    reply(&a, SAVED);
    assert(a.page == SCAN && a.request.kind == SETUP_LIST);
    for (int i = 0; i < 6; ++i)
    {
        struct setup_reply row =
            {.event = TARGET, .value = i, .state = i == 5 ? AVAILABLE : BUSY, .target = "vdb-2", .ticket = {7}};
        if (i == 2)
        {
            strcpy(row.target, "usb");
        }
        setup_reply(&a, &row);
    }
    reply(&a, LISTED);
    assert(a.page == DISKS && a.selected == 5 && a.top == 2);
    a.focus = CHOICE + 2;
    key(&a, GUI_KEY_DOWN);
    assert(a.selected == 3 && a.focus == CHOICE + 3);
    key(&a, GUI_KEY_HOME);
    assert(!a.selected && !a.top && a.focus == CHOICE);
    key(&a, GUI_KEY_PAGE_DOWN);
    assert(a.selected == VISIBLE && a.focus == CHOICE + VISIBLE);
    key(&a, GUI_KEY_PAGE_UP);
    assert(!a.selected);
    setup_key(&a, &(gui_key){.sym = GUI_KEY_CHAR, .pressed = 1, .utf8 = "U"});
    assert(a.selected == 2);
    key(&a, GUI_KEY_END);
    assert(a.selected == 5 && a.top == 2);
    key(&a, GUI_KEY_UP);
    key(&a, GUI_KEY_ENTER);
    assert(a.page == DISKS);
    key(&a, GUI_KEY_DOWN);
    key(&a, GUI_KEY_ENTER);
    assert(a.page == REVIEW && a.focus == FIELD && !setup_matches(&a));
    a.focus = BACK;
    key(&a, GUI_KEY_MODIFIER);
    setup_key(&a, &(gui_key){.sym = GUI_KEY_ENTER, .pressed = 2});
    assert(a.focus == BACK && a.page == REVIEW);
    strcpy(a.typed, "vdb-1");
    a.focus = FIELD;
    key(&a, GUI_KEY_ENTER);
    assert(!a.request.kind && !a.error && a.focus == FIELD);
    setup_action(&a, NEXT);
    assert(!a.request.kind);
    key(&a, GUI_KEY_ESCAPE);
    key(&a, GUI_KEY_ENTER);
    assert(!a.typed[0]);
    for (const char* c = "vdb-2"; *c; ++c)
    {
        setup_key(&a, &(gui_key){.sym = GUI_KEY_CHAR, .pressed = 1, .utf8 = {*c}});
    }
    key(&a, GUI_KEY_ENTER);
    assert(a.request.kind == SETUP_INSTALL && a.request.row == 5 && a.request.ticket[0] == 7);
    key(&a, GUI_KEY_ESCAPE);
    assert(a.page == PROGRESS);
    setup_reply(&a, &(struct setup_reply){.event = WRITING, .value = 24});
    assert(a.percent == 24 && a.lines == 3);
    key(&a, GUI_KEY_F3);
    assert(a.show_log);
    reply(&a, VERIFY_FAILED);
    assert(a.page == FAILED && a.lines == 4 && !a.show_log);
    setup_action(&a, SAVE);
    assert(setup_open(&a) && a.saved == 2);
    setup_action(&a, SAVE);
    assert(setup_open(&a) && a.saved == -1);
    key(&a, GUI_KEY_ENTER);
    assert(a.page == SCAN && !a.lines && !a.stage && !a.percent);
    reply(&a, LISTED);
    assert(a.page == FAILED && a.error == LISTED && a.lines == 1);
    assert(strstr(a.log[0], "重新扫描"));
    a.prefs.language = 0;
    assert(strstr(setup_event_text(&a, LISTED), "scan again"));
    a.page = PROGRESS;
    reply(&a, COMPLETE);
    assert(a.page == DONE);
    key(&a, GUI_KEY_F3);
    key(&a, GUI_KEY_ESCAPE);
    assert(!a.show_log && a.focus == NEXT);
    key(&a, GUI_KEY_ENTER);
    assert(a.request.kind == SETUP_REBOOT);

    setup_init(&a, 1, "# setup 100000\n");
    assert(a.page == KEYBOARD && a.focus == FIELD);
    setup_init(&a, 1, "# setup 412321\n");
    assert(a.page == LANGUAGE && !a.prefs.step);
    for (int i = 0; i < 4; ++i)
    {
        key(&a, GUI_KEY_ENTER);
        assert(a.request.kind == SETUP_PREFS && a.request.step == i + 1);
        reply(&a, SAVED);
    }
    assert(a.page == ACCOUNT && !a.submitted);
    setup_init(&a, 1, "# setup 411321\nlocale = zh\n");
    assert(a.page == ACCOUNT && a.prefs.language && a.prefs.zone == 3 && a.prefs.look == 2 && a.prefs.large);
    a.page = NETWORK;
    a.network = 1;
    key(&a, GUI_KEY_ENTER);
    assert(a.request.network && a.request.step == ACCOUNT);
    reply(&a, SAVE_FAILED);
    assert(a.error && !a.submitted && a.page == NETWORK);
    setup_action(&a, SKIP);
    assert(!a.request.network);
    reply(&a, SAVED);
    assert(a.submitted && a.page == ACCOUNT);
    gui_key k;
    setenv("OK_KEYBOARD", "us", 1);
    gui_key_translate(3, GUI_MOD_SHIFT, 1, &k);
    assert(k.utf8[0] == '@');
    setenv("OK_KEYBOARD", "gb", 1);
    gui_key_translate(3, GUI_MOD_SHIFT, 1, &k);
    assert(k.utf8[0] == '"');
    gui_key_translate(40, GUI_MOD_SHIFT, 1, &k);
    assert(k.utf8[0] == '@');
}

#ifdef SETUP_NO_FONTS
int main(void)
{
    pages();
    return 0;
}
#else
static uint32_t pixels[768][1024];

static void picture(const struct setup* a, const char* directory, const char* name)
{
    char path[1024];
    int n = snprintf(
        path,
        sizeof(path),
        "%s/%s-%s-%d.ppm",
        directory,
        name,
        a->prefs.language ? "zh" : "en",
        a->prefs.large ? 20 : 16
    );
    assert(n > 0 && n < (int)sizeof(path));
    FILE* f = fopen(path, "wb");
    assert(f);
    fprintf(f, "P6\n1024 768\n255\n");
    for (int y = 0; y < 768; ++y)
    {
        unsigned char line[1024 * 3];
        for (int x = 0; x < 1024; ++x)
        {
            for (int i = 0; i < 3; ++i)
            {
                line[3 * x + i] = pixels[y][x] >> (16 - 8 * i);
            }
        }
        assert(fwrite(line, 1, sizeof(line), f) == sizeof(line));
    }
    assert(!fclose(f));
}

int main(int argc, char** argv)
{
    pages();
    if (argc == 1)
    {
        return 0;
    }
    struct setup a;
    setup_init(&a, 0, NULL);
    gui_font_data* fonts = gui_font_data_load(argv[1]);
    assert(fonts && setup_fonts(&a, fonts));
    gui_canvas canvas;
    gui_canvas_init(&canvas, &pixels[0][0], 1024, 768, 1024);
    a.count = 4;
    a.rows = calloc(a.count, sizeof(*a.rows));
    a.rows[0] = (struct setup_reply){
        .target = "vda",
        .model = "Virtio Block",
        .sectors = 262144,
        .content = CONTENT_LIVE,
        .state = BUSY
    };
    a.rows[1] =
        (struct setup_reply){.target = "nvme0n1", .model = "Example SSD", .sectors = 8388608, .content = CONTENT_TABLE};
    a.rows[2] = (struct setup_reply){
        .target = "nvme0n1-1",
        .part = 1,
        .model = "Example SSD",
        .sectors = 4194304,
        .content = CONTENT_SYSTEM,
        .state = OCCUPIED
    };
    a.rows[3] = (struct setup_reply){
        .target = "nvme0n1-2",
        .part = 2,
        .model = "Example SSD",
        .sectors = 4190208,
        .content = CONTENT_EMPTY
    };
    a.network = 1;
    a.stage = VERIFYING;
    a.percent = 73;
    static const char* const names[] = {
        "language",
        "keyboard",
        "zone",
        "look",
        "account",
        "network",
        "scan",
        "disks",
        "review",
        "progress",
        "done",
        "error",
        "log"
    };
    for (int lang = 0; lang < 2; lang++)
    {
        for (int big = 0; big < 2; big++)
        {
            a.selected = 3;
            a.prefs.language = lang;
            a.prefs.large = big;
            gui_wallpaper_draw(&canvas, 0, fonts);
            for (int page = 0; page <= FAILED + 1; page++)
            {
                if (page == ACCOUNT)
                {
                    gui_names_configure(GUI_NAMES_PLAIN, lang ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
                    gr_app form;
                    assert(!gr_init(&form, fonts, 1024, 768, 0));
                    form.first_start = 1;
                    gr_begin(&form, 0, 0, NULL, NULL);
                    assert(!gr_size(&form, big));
                    gr_call call;
                    assert(gr_take(&form, &call) && call.request == SC_USERS);
                    gr_reply(&form, &(struct sc_reply){.kind = SC_END});
                    assert(form.mode == GR_ENROLL && form.card_y + form.card_height <= 768);
                    struct tm time =
                        {.tm_year = 126, .tm_mon = 1, .tm_mday = 5, .tm_wday = 4, .tm_hour = 9, .tm_min = 15};
                    gr_tick(&form, &time, 0);
                    gr_draw(&form, &canvas);
                    if (argc == 3)
                    {
                        picture(&a, argv[2], names[page]);
                    }
                    gr_begin(&form, 0, 0, NULL, NULL);
                    assert(gr_take(&form, &call));
                    gr_reply(&form, &(struct sc_reply){.kind = SC_USER, .text = "root"});
                    gr_reply(&form, &(struct sc_reply){.kind = SC_END});
                    assert(form.mode == GR_ENROLL);
                    gr_free(&form);
                    gui_wallpaper_draw(&canvas, 0, fonts);
                    continue;
                }
                a.show_log = page > FAILED;
                a.page = a.show_log ? DONE : page;
                a.first = page >= ZONE && page <= NETWORK;
                a.error = page == FAILED ? WRITE_FAILED : 0;
                a.focus = page == KEYBOARD || page == REVIEW ? FIELD : NEXT;
                a.lines = 4;
                for (unsigned i = 0; i < a.lines; ++i)
                {
                    strcpy(a.log[i], setup_event_text(&a, CHECKING + i));
                }
                setup_draw(&a, &canvas, 100, 110);
                if (a.clipped)
                {
                    fprintf(stderr, "clipped %s %d %d\n", names[page], lang, big);
                }
                assert(!a.clipped);
                for (int i = 0; i < a.total; ++i)
                {
                    gui_rect r = a.controls[i].area;
                    assert(r.x >= 100 && r.y >= 110 && r.x + r.width <= 100 + WIDTH && r.y + r.height <= 110 + HEIGHT);
                }
                if (argc == 3)
                {
                    picture(&a, argv[2], names[page]);
                }
                if (page == DONE)
                {
                    a.rows[3].logical = 4096;
                    setup_draw(&a, &canvas, 100, 110);
                    assert(!a.clipped);
                    if (argc == 3)
                    {
                        picture(&a, argv[2], "done-4k");
                    }
                    a.rows[3].logical = 512;
                }
                if (page == REVIEW)
                {
                    for (int i = 0; i < a.total; i++)
                    {
                        assert(a.controls[i].action != NEXT);
                        key(&a, GUI_KEY_TAB);
                        assert(a.focus != NEXT);
                    }
                    setup_click(&a, 720, 606);
                    assert(!a.request.kind && a.focus == FIELD);
                    strcpy(a.typed, a.rows[a.selected].target);
                    setup_draw(&a, &canvas, 100, 110);
                    assert(!a.clipped && setup_matches(&a) && a.controls[a.total - 1].action == NEXT);
                    if (argc == 3)
                    {
                        picture(&a, argv[2], "confirmed");
                    }
                    a.focus = NEXT;
                    key(&a, GUI_KEY_BACKSPACE);
                    assert(!setup_matches(&a) && a.focus == FIELD);
                    key(&a, GUI_KEY_ENTER);
                    assert(!a.request.kind);
                    a.typed[0] = 0;
                    a.rows[3].content = CONTENT_GAP;
                    setup_draw(&a, &canvas, 100, 110);
                    assert(!a.clipped);
                    if (argc == 3)
                    {
                        picture(&a, argv[2], "free-space");
                    }
                    a.rows[3].content = CONTENT_EMPTY;
                }
            }
            a.page = DISKS;
            a.show_log = 0;
            a.selected = 2;
            memset(a.rows[2].model, 'W', 40);
            setup_draw(&a, &canvas, 100, 110);
            assert(!a.clipped);
            strcpy(a.rows[2].model, "Example SSD");
            a.focus = BACK;
            key(&a, GUI_KEY_TAB);
            assert(a.focus == RESCAN);
            setup_key(&a, &(gui_key){.sym = GUI_KEY_TAB, .pressed = 1, .mods = GUI_MOD_SHIFT});
            assert(a.focus == BACK);
            a.focus = NEXT;
        }
    }
    setup_free(&a);
    gui_font_data_free(fonts);
    return 0;
}
#endif
