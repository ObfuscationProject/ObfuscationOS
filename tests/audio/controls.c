#define _GNU_SOURCE
#include "../../apps/audiod/mixer.h"
#undef AUDIO_GRANT
#define AUDIO_GRANT "desktop.grant"
#define main desktop_main
#include "../../apps/gui/desktop/main.c"
#undef main
#include "../../apps/gui/settings/prefs.h"

#include <assert.h>
#include <string.h>

static struct mixer mixer;
static int offline;
static unsigned sound_requests;

int gui_text_width(gui_fontset* fonts, const char* text, size_t length)
{
    return (int)length * 8;
}

int gui_fontset_line_height(const gui_fontset* fonts)
{
    return 16;
}

int gui_fontset_ascent(const gui_fontset* fonts)
{
    return 12;
}

size_t gui_text_offset_at(gui_fontset* fonts, const char* text, size_t length, int x)
{
    return 0;
}

int gui_text_caret_x(gui_fontset* fonts, const char* text, size_t length, size_t offset)
{
    return 0;
}

static int control(enum audio_action op, const char* name, int value, struct audio_state* state)
{
    ++sound_requests;
    struct audio_request r = {.action = op, .value = value};
    if (offline)
    {
        return -1;
    }
    if (name)
    {
        strcpy(r.program, name);
    }
    assert(!mix_action(&mixer, &r));
    mix_state(&mixer, state);
    return 0;
}

static void click(prefs_app* app, gui_widget* button)
{
    assert(button->visible && !button->disabled);
    int x = button->x + 5, y = button->y + 5;
    gui_ui_pointer_button(&app->ui, x, y, 0x110, 1);
    gui_ui_pointer_button(&app->ui, x, y, 0x110, 0);
}

int main(void)
{
    assert(!setenv(AUDIO_CHANNEL, "7", 1));
    assert(!sound_granted());
    int grant = open(AUDIO_GRANT, O_CREAT | O_EXCL | O_WRONLY, 0400);
    assert(grant >= 0 && !close(grant) && sound_granted());
    assert(!unlink(AUDIO_GRANT) && !sound_granted());

    static dk_panel panel = {.width = 800, .im = "EN", .net = 1, .sound = 1, .volume = 65, .muted = 1};
    dk_fonts fonts = {0};
    int task;
    struct dk_layout layout = dk_panel_layout(&panel, &fonts);
    assert(dk_layout_hit(layout, layout.sound_x - 1, 10, &task) == DK_HIT_IM);
    assert(dk_layout_hit(layout, layout.sound_x, 10, &task) == DK_HIT_SOUND);
    assert(dk_layout_hit(layout, layout.net_x, 10, &task) == DK_HIT_NET);
    assert(dk_volume_hit(18, 55) == 0 && dk_volume_hit(118, 55) == 50 && dk_volume_hit(218, 55) == 100);
    assert(dk_volume_hit(145, 25) == -2 && dk_volume_hit(32, 25) == -1);
    static dk_panel restored;
    char description[512];
    dk_panel_describe(&panel, description, sizeof description);
    assert(!dk_panel_restore(&restored, description) && restored.sound && restored.volume == 65 && restored.muted);

    static prefs_app app;
    prefs_io io = {.sound = control};
    mix_init(&mixer, NULL);
    struct source *a = mix_open(&mixer, "a"), *b = mix_open(&mixer, "b");
    assert(!prefs_init(&app, NULL, NULL, &io, 440, 420));
    click(&app, app.sound);
    assert(app.sound_page && !app.display->visible && app.outputs->item_count == 3);
    click(&app, app.quieter);
    assert(mixer.prefs.master.volume == 95);
    app.outputs->selected = 2;
    click(&app, app.quieter);
    click(&app, app.mute);
    assert(b->level->muted && b->level->volume == 95 && !a->level->muted && a->level->volume == 100);
    mix_close(a);
    prefs_refresh_sound(&app);
    assert(app.outputs->selected == 1);
    mix_close(b);
    prefs_refresh_sound(&app);
    assert(app.outputs->selected == -1);
    assert(mix_open(&mixer, "c"));
    prefs_refresh_sound(&app);
    unsigned before = sound_requests;
    click(&app, app.louder);
    click(&app, app.mute);
    click(&app, app.quieter);
    assert(sound_requests == before);
    assert(app.outputs->selected == -1 && mixer.prefs.master.volume == 95 && !mixer.prefs.master.muted);
    app.outputs->selected = 0;
    click(&app, app.quieter);
    assert(mixer.prefs.master.volume == 90);
    click(&app, app.notices);
    assert(!mixer.prefs.notices);
    click(&app, app.test);
    assert(mix_ready(&mixer));
    offline = 1;
    prefs_refresh_sound(&app);
    assert(!app.available && app.test->disabled && app.mute->disabled && !app.outputs->item_count);
    offline = 0;
    prefs_refresh_sound(&app);
    assert(app.available && !app.test->disabled);
    click(&app, app.sound_back);
    assert(!app.sound_page && app.sound->visible && app.password->visible && !app.outputs->visible);
    prefs_free(&app);
    return 0;
}
