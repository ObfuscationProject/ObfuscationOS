/*
 * Music's queue, window and player. The mixer is a model behind the linker's
 * --wrap: it takes packets as the test allows and, like audiod, loses the
 * last four of a stream that is dropped.
 */
#include "../../apps/gui/music/music.h"
#include "../../lib/audio/audio.h"

#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    PACKET = 960,
    KEPT = 4,
    MAX = 1 << 20
};

struct audio_stream
{
    unsigned start;
};

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static int16_t heard[2 * MAX];
static unsigned used, allowed, streams, opened, broken;

struct audio_stream* __wrap_audio_open(const char* program, unsigned rate, unsigned channels)
{
    assert(!strcmp(program, "wlmusic") && rate == MEDIA_RATE && channels == 2);
    pthread_mutex_lock(&mutex);
    struct audio_stream* s = broken ? NULL : malloc(sizeof *s);
    if (s)
    {
        s->start = used;
        streams++;
        opened++;
        assert(streams == 1);
    }
    pthread_mutex_unlock(&mutex);
    return s;
}

int __wrap_audio_write(struct audio_stream* s, const int16_t* pcm, size_t frames)
{
    assert(s && frames && frames <= PACKET);
    pthread_mutex_lock(&mutex);
    while (used >= allowed)
    {
        pthread_cond_wait(&changed, &mutex);
    }
    assert(used + frames <= MAX);
    memcpy(heard + 2 * used, pcm, frames * 4);
    used += frames;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&mutex);
    return 0;
}

void __wrap_audio_drop(struct audio_stream* s)
{
    if (!s)
    {
        return;
    }
    pthread_mutex_lock(&mutex);
    unsigned lost = used - s->start < KEPT * PACKET ? used - s->start : KEPT * PACKET;
    used -= lost;
    streams--;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&mutex);
    free(s);
}

int __wrap_audio_drain(struct audio_stream* s)
{
    pthread_mutex_lock(&mutex);
    streams--;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&mutex);
    free(s);
    return 0;
}

/* Lets the mixer take packets up to this many frames in all and waits for them. */
static void run_to(unsigned frames)
{
    pthread_mutex_lock(&mutex);
    allowed = frames;
    pthread_cond_broadcast(&changed);
    while (used < frames)
    {
        pthread_cond_wait(&changed, &mutex);
    }
    pthread_mutex_unlock(&mutex);
}

static void unlimited(void)
{
    pthread_mutex_lock(&mutex);
    allowed = MAX;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&mutex);
}

static void silent(void)
{
    pthread_mutex_lock(&mutex);
    while (streams)
    {
        pthread_cond_wait(&changed, &mutex);
    }
    pthread_mutex_unlock(&mutex);
}

static void rest(void)
{
    nanosleep(&(struct timespec){.tv_nsec = 2000000}, NULL);
}

static void finished(player* p, queue* q, int expected)
{
    int playing = 1, error = 0;
    while (playing)
    {
        rest();
        int now = player_progress(p, q, &playing);
        error = now ? now : error;
    }
    assert(error == expected);
}

static int16_t value(unsigned track, unsigned i)
{
    return (int16_t)(track * 10000 + i % 9973);
}

static void put(unsigned char* p, unsigned v, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
    {
        p[i] = (unsigned char)(v >> (8 * i));
    }
}

static void sound(const char* path, unsigned track, unsigned frames)
{
    unsigned char head[44] = "RIFF    WAVEfmt ";
    put(head + 4, frames * 2 + 36, 4);
    put(head + 16, 16, 4);
    put(head + 20, 1, 2);
    put(head + 22, 1, 2);
    put(head + 24, MEDIA_RATE, 4);
    put(head + 28, MEDIA_RATE * 2, 4);
    put(head + 32, 2, 2);
    put(head + 34, 16, 2);
    memcpy(head + 36, "data", 4);
    put(head + 40, frames * 2, 4);
    FILE* f = fopen(path, "wb");
    assert(f && fwrite(head, 44, 1, f) == 1);
    for (unsigned i = 0; i < frames; i++)
    {
        unsigned char s[2];
        put(s, (uint16_t)value(track, i), 2);
        assert(fwrite(s, 2, 1, f) == 1);
    }
    assert(!fclose(f));
}

static unsigned expect(unsigned at, unsigned track, unsigned from, unsigned to)
{
    for (unsigned i = from; i < to; i++, at++)
    {
        if (heard[2 * at] != value(track, i) || heard[2 * at + 1] != value(track, i))
        {
            fprintf(stderr, "frame %u is %d, expected %d of track %u\n", at, heard[2 * at], value(track, i), track);
            abort();
        }
    }
    return at;
}

enum
{
    A = 150001,
    B = 70000,
    C = 50300
};

static music_import_job work;

static void fill(queue* q)
{
    work.restore = 0;
    strcpy(work.path, "songs");
    music_import(&work);
    assert(work.items.count == 3 && !work.full);
    music_clear(q);
    *q = work.items;
    memset(&work.items, 0, sizeof work.items);
    q->volume = 100;
    assert(!strcmp(q->tracks[0].title, "a.wav") && q->tracks[0].length == A * 1000ull / MEDIA_RATE);
}

static void playing(void)
{
    static queue q;
    int fd, on;
    player* p = player_start(&fd);
    assert(p);
    /* Three tracks without a gap, over one stream. */
    fill(&q);
    unlimited();
    player_update(p, &q, 1, RESTART);
    finished(p, &q, 0);
    silent();
    assert(used == A + B + C && opened == 1 && !q.current && !q.position);
    expect(expect(expect(0, 0, 0, A), 1, 0, B), 2, 0, C);
    /* A pause keeps the place, and the stream is gone meanwhile. */
    used = allowed = 0;
    player_update(p, &q, 1, KEEP);
    run_to(20 * PACKET);
    player_update(p, &q, 0, KEEP);
    unlimited();
    silent();
    unsigned before = used;
    rest();
    assert(used == before);
    player_progress(p, &q, &on);
    assert(!on && !q.current);
    /* An edit while it plays: the decoder is in the next track already. */
    allowed = 0;
    player_update(p, &q, 1, KEEP);
    run_to(A - 10 * PACKET);
    rest();
    music_move(&q, 1, 2);
    player_update(p, &q, 1, EDIT);
    unlimited();
    finished(p, &q, 0);
    silent();
    assert(used == A + B + C && opened == 3);
    expect(expect(expect(0, 0, 0, A), 2, 0, C), 1, 0, B);
    /* A seek starts at the frame, a changed order around the track keeps it. */
    used = allowed = 0;
    q.current = 0;
    q.position = 1000;
    player_update(p, &q, 1, RESTART);
    run_to(10 * PACKET);
    music_move(&q, 0, 2);
    assert(q.current == 2);
    player_update(p, &q, 1, EDIT);
    unlimited();
    finished(p, &q, 0);
    silent();
    assert(used == A - MEDIA_RATE && opened == 4);
    expect(0, 0, MEDIA_RATE, A);
    /* A track that is gone is passed over with a report; volume scales. */
    used = 0;
    q.current = 0;
    q.position = 0;
    q.volume = 50;
    strcpy(q.tracks[1].path, "/nowhere");
    player_update(p, &q, 1, RESTART);
    finished(p, &q, EINVAL);
    silent();
    assert(used == C + A && heard[2 * 77] == value(2, 77) / 2 && heard[2 * C + 200] == value(0, 100) / 2);
    /* Only such tracks: an end, not a loop. */
    used = 0;
    q.repeat = 1;
    strcpy(q.tracks[0].path, "/nowhere");
    strcpy(q.tracks[2].path, "/nowhere");
    player_update(p, &q, 1, RESTART);
    finished(p, &q, EINVAL);
    assert(!used);
    /* Without a mixer. */
    broken = 1;
    fill(&q);
    player_update(p, &q, 1, RESTART);
    finished(p, &q, ENODEV);
    broken = 0;
    /* Repeat goes round until it is stopped. */
    q.repeat = 1;
    q.current = 2;
    player_update(p, &q, 1, RESTART);
    run_to(2 * (A + B + C));
    player_update(p, &q, 0, KEEP);
    unlimited();
    player_stop(p);
    silent();
    expect(expect(expect(0, 2, 0, C), 0, 0, A), 1, 0, B);
    music_clear(&q);
}

static void queues(void)
{
    static queue q;
    fill(&q);
    q.current = 1;
    music_move(&q, 0, 2);
    assert(!q.current && !strcmp(q.tracks[2].title, "a.wav"));
    music_move(&q, 0, 1);
    assert(q.current == 1);
    music_move(&q, 5, 0);
    for (unsigned seed = 0; seed < 50; seed++)
    {
        char playing_title[MEDIA_TEXT];
        strcpy(playing_title, q.tracks[q.current].title);
        music_shuffle(&q, seed);
        int sum = 0;
        for (int i = 0; i < 3; i++)
        {
            sum += 1 << (q.tracks[i].title[0] - 'a');
        }
        assert(!q.current && !strcmp(q.tracks[0].title, playing_title) && sum == 7);
    }
    /* Saved below directories that do not exist yet, and back. */
    q.current = 2;
    q.position = 1234;
    q.volume = 35;
    q.repeat = 1;
    assert(!music_save(&q, "home/config/music-queue") && !music_save(&q, "home/config/music-queue"));
    struct stat st;
    assert(!stat("home/config/music-queue", &st) && (st.st_mode & 0777) == 0600);
    work.restore = 1;
    strcpy(work.path, "home/config/music-queue");
    music_import(&work);
    queue* r = &work.items;
    assert(r->count == 3 && r->current == 2 && r->position == 1234 && r->volume == 35 && r->repeat == 1);
    for (int i = 0; i < 3; i++)
    {
        assert(!strcmp(r->tracks[i].path, q.tracks[i].path));
    }
    /* A track that is gone leaves the others and the place. */
    strcpy(q.tracks[0].path, "/nowhere");
    assert(!music_save(&q, "home/config/music-queue"));
    music_import(&work);
    assert(r->count == 2 && r->current == 1 && r->position == 1234);
    FILE* f = fopen("home/config/music-queue", "wb");
    assert(f && fputs("Music1 999 5 80 0\n/etc/passwd", f) >= 0 && !fclose(f));
    music_import(&work);
    assert(!r->count && !r->current && r->volume == 80);
    music_clear(r);
    music_clear(&q);
}

static void press(music* v, unsigned code, unsigned mods)
{
    gui_key k;
    gui_key_translate(code, mods, 1, &k);
    v->changed = 0;
    v->change = KEEP;
    music_key(v, &k);
}

static void window(const char* fonts)
{
    static gui_chrome chrome;
    static music v;
    static uint32_t pixels[608 * 440];
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, 608, 440, 608);
    assert(gui_chrome_open_app(&chrome, fonts, "Music", GUI_FACE_UI, 14) && !music_init(&v, &chrome, 608, 440));
    music_draw(&v, &canvas);
    press(&v, 57, 0);
    assert(!v.playing && !v.changed);
    fill(&v.list);
    music_draw(&v, &canvas);
    uint32_t digest = gui_canvas_digest(&canvas);
    press(&v, 57, 0);
    assert(v.playing && v.changed && v.change == KEEP);
    music_draw(&v, &canvas);
    assert(gui_canvas_digest(&canvas) != digest);
    press(&v, 106, 0);
    assert(v.list.position == A * 1000ull / MEDIA_RATE - 1 && v.change == RESTART);
    press(&v, 105, 0);
    assert(!v.list.position);
    /* The media keys: next, previous, play and pause, stop. */
    press(&v, 163, 0);
    assert(v.list.current == 1 && v.change == RESTART);
    press(&v, 165, 0);
    assert(!v.list.current);
    press(&v, 164, 0);
    assert(!v.playing);
    press(&v, 201, 0);
    assert(!v.playing);
    press(&v, 200, 0);
    assert(v.playing);
    press(&v, 166, 0);
    assert(!v.playing && !v.list.position);
    press(&v, 19, 0);
    assert(v.list.repeat && v.change == EDIT);
    press(&v, 12, 0);
    assert(v.list.volume == 95 && v.change == KEEP);
    /* Drag the first row to the last. */
    v.change = KEEP;
    music_button(&v, 100, v.top + 5, 0x110, 1);
    music_motion(&v, 100, v.top + 2 * 26 + 5);
    music_draw(&v, &canvas);
    music_button(&v, 100, v.top + 2 * 26 + 5, 0x110, 0);
    assert(!strcmp(v.list.tracks[2].title, "a.wav") && v.list.current == 2 && v.change == EDIT && v.drag < 0);
    /* The time line moves the sound on release only. */
    v.change = KEEP;
    int y = GUI_CONTENT_Y + 134;
    music_button(&v, 300, y, 0x110, 1);
    uint64_t middle = v.list.position;
    music_motion(&v, 400, y);
    assert(v.change == KEEP && middle && v.list.position > middle);
    music_button(&v, 400, y, 0x110, 0);
    assert(v.change == RESTART && !v.seek);
    /* A double click plays, Delete removes; the playing one restarts the next. */
    music_button(&v, 100, v.top + 5, 0x110, 2);
    music_button(&v, 100, v.top + 5, 0x110, 0);
    assert(!v.list.current && v.playing);
    press(&v, 108, 0);
    press(&v, 111, 0);
    assert(v.list.count == 2 && !v.list.current && v.change == EDIT);
    press(&v, 103, 0);
    press(&v, 111, 0);
    assert(v.list.count == 1 && v.change == RESTART);
    music_button(&v, 100, v.top + 4, 0x110, 1);
    press(&v, 111, 0);
    music_button(&v, 100, v.top + 60, 0x110, 0);
    assert(v.drag < 0 && !v.selected);
    assert(!v.list.count && !v.playing);
    music_draw(&v, &canvas);
    press(&v, 16, GUI_MOD_CTRL);
    assert(v.quit);
    music_clear(&v.list);
    gui_ui_free(&v.ui);
    gui_chrome_close(&chrome);
}

int main(int argc, char** argv)
{
    char directory[] = "music-XXXXXX";
    assert(
        argc == 2 && *argv[1] == '/' && mkdtemp(directory) && !chdir(directory) && !mkdir("songs", 0700)
        && !mkdir("home", 0700)
    );
    sound("songs/a.wav", 0, A);
    sound("songs/b.wav", 1, B);
    sound("songs/c.wav", 2, C);
    FILE* f = fopen("songs/notes.txt", "w");
    assert(f && fputs("no music\n", f) >= 0 && !fclose(f));
    queues();
    window(argv[1]);
    playing();
    puts("music: queue, window and player pass");
    return 0;
}
