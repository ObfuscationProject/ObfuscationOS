#ifndef OK_MUSIC_H
#define OK_MUSIC_H
#include "../../../lib/media/media.h"
#include "gui.h"

enum
{
    MUSIC_LIMIT = 128,
    MUSIC_PATH = 1024,
    ART = 96
};

typedef struct track
{
    char path[MUSIC_PATH], title[MEDIA_TEXT], artist[MEDIA_TEXT], album[MEDIA_TEXT];
    uint64_t length;
    uint32_t* cover;
} track;

typedef struct queue
{
    track tracks[MUSIC_LIMIT];
    int count, current, volume, repeat;
    uint64_t position;
} queue;

typedef struct music_import_job
{
    queue items;
    char path[MUSIC_PATH];
    int restore, full;
} music_import_job;

void music_import(void* data);
int music_save(const queue* q, const char* path);
void music_clear(queue* q);
void music_move(queue* q, int from, int to);
void music_shuffle(queue* q, unsigned seed);

typedef struct player player;
player* player_start(int* fd);
void player_stop(player* p);

/* What the player must do about a changed view: an edited queue plays on. */
enum change
{
    KEEP,
    EDIT,
    RESTART
};

void player_update(player* p, const queue* q, int play, enum change change);
/* Without a queue it only empties the pipe. EINVAL reports a track that was passed over. */
int player_progress(player* p, queue* q, int* playing);

enum control
{
    PATH_FIELD,
    ADD,
    PREV,
    PLAY,
    NEXT,
    REPEAT,
    SHUFFLE,
    QUIETER,
    LOUDER,
    REMOVE,
    CONTROLS
};

typedef struct music
{
    gui_chrome* chrome;
    gui_ui ui;
    queue list;
    int width, height, top, rows, scroll, selected, drag, target, seek;
    int playing, quit, load, changed;
    enum change change;
    unsigned seed;
    const char* message;
} music;

int music_init(music* v, gui_chrome* chrome, int w, int h);
void music_draw(music* v, gui_canvas* canvas);
void music_key(music* v, const gui_key* k);
void music_button(music* v, int x, int y, unsigned button, int pressed);
void music_motion(music* v, int x, int y);
void music_cancel(music* v);
void music_wheel(music* v, int steps);
void music_select(music* v, int index, int play);
#endif
