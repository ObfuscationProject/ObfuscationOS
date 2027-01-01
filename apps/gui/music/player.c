#define _GNU_SOURCE
#include "../../../lib/audio/audio.h"
#include "music.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

#include <stdlib.h>
#include <string.h>

/*
 * One thread decodes ahead into a ring of 20 ms packets, the other hands
 * them to the mixer. The ring holds 2 s, of which 0.5 s must be ready
 * before the first packet plays. A paused player holds no stream and both
 * threads sleep.
 */
enum
{
    PERIOD = 960,
    PERIODS = 100,
    PREFILL = 25,
    HISTORY = 4 /* What the mixer queues for one stream and loses on a pause. */
};

typedef struct packet
{
    int16_t samples[PERIOD * 2];
    unsigned length;
    int track;
    uint64_t position;
} packet;

struct player
{
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    pthread_t producer, sink;
    int pipe[2];
    /* A new generation empties the ring, a new plan only moves the decoder. */
    unsigned generation, plan;
    unsigned head, used, past;
    int playing, stop, writing, ended, finished, skipped, error;
    int repeat, volume, count, current, decoding;
    uint64_t position, from;
    char paths[MUSIC_LIMIT][MUSIC_PATH];
    packet ring[PERIODS];
};

static void notify(player* p)
{
    while (write(p->pipe[1], "!", 1) < 0 && errno == EINTR)
    {
    }
}

static void advance(player* p)
{
    p->decoding++;
    if (p->decoding >= p->count)
    {
        p->decoding = 0;
        p->ended = !p->repeat;
    }
}

static void* produce(void* data)
{
    player* p = data;
    media* source = NULL;
    unsigned plan = 0;
    int silent = 0;
    uint64_t start = 0, frames = 0;
    pthread_mutex_lock(&p->mutex);
    while (!p->stop)
    {
        if (!p->playing || p->used >= PERIODS - HISTORY || p->ended)
        {
            pthread_cond_wait(&p->changed, &p->mutex);
            continue;
        }
        int moved = plan != p->plan;
        if (moved)
        {
            plan = p->plan;
            start = p->from;
            frames = 0;
            silent = 0;
        }
        char path[MUSIC_PATH];
        strcpy(path, p->paths[p->decoding]);
        pthread_mutex_unlock(&p->mutex);
        if (moved)
        {
            media_close(source);
            source = NULL;
        }
        if (!source)
        {
            source = media_open_audio(path);
            if (source && start && media_seek(source, start * media_get(source)->rate / 1000))
            {
                start = 0;
            }
        }
        packet block = {0};
        if (source)
        {
            block.length = media_play(source, block.samples, PERIOD);
        }
        frames += block.length;
        block.position = start + frames * 1000 / MEDIA_RATE;
        int end = block.length < PERIOD, unreadable = !source || (!frames && !start);
        if (end)
        {
            media_close(source);
            source = NULL;
        }
        pthread_mutex_lock(&p->mutex);
        if (p->plan != plan)
        {
            continue;
        }
        if (block.length)
        {
            block.track = p->decoding;
            p->ring[(p->head + p->used) % PERIODS] = block;
            p->used++;
        }
        if (end)
        {
            /* An unreadable track is passed over, a queue of them ends. */
            silent = frames ? 0 : silent + 1;
            frames = start = 0;
            advance(p);
            if (unreadable)
            {
                p->skipped = 1;
                notify(p);
            }
            if (silent >= p->count)
            {
                p->ended = 1;
                p->error = EINVAL;
            }
        }
        pthread_cond_broadcast(&p->changed);
    }
    pthread_mutex_unlock(&p->mutex);
    media_close(source);
    return NULL;
}

/* Puts back what the mixer drops with the stream, so that a pause skips nothing. */
static void rewind_history(player* p)
{
    p->head = (p->head + PERIODS - p->past) % PERIODS;
    p->used += p->past;
    if (p->past)
    {
        const packet* first = &p->ring[p->head];
        p->current = first->track;
        p->position = first->position;
    }
    p->past = 0;
}

static void* consume(void* data)
{
    player* p = data;
    struct audio_stream* stream = NULL;
    unsigned generation = 0;
    pthread_mutex_lock(&p->mutex);
    while (!p->stop)
    {
        if (stream && (!p->playing || generation != p->generation))
        {
            if (generation == p->generation)
            {
                rewind_history(p);
            }
            pthread_mutex_unlock(&p->mutex);
            audio_drop(stream);
            stream = NULL;
            pthread_mutex_lock(&p->mutex);
            continue;
        }
        if (!p->playing || (!p->ended && p->used < (stream ? 1 : PREFILL)))
        {
            pthread_cond_wait(&p->changed, &p->mutex);
            continue;
        }
        generation = p->generation;
        if (!p->used)
        {
            pthread_mutex_unlock(&p->mutex);
            int error = stream && audio_drain(stream);
            stream = NULL;
            pthread_mutex_lock(&p->mutex);
            /* The queue may have grown meanwhile. */
            if (generation == p->generation && p->ended && !p->used)
            {
                p->error = error ? ENODEV : p->error;
                p->playing = 0;
                p->finished = 1;
                p->past = 0;
                if (!p->error)
                {
                    p->current = 0;
                    p->position = 0;
                }
                notify(p);
            }
            continue;
        }
        packet block = p->ring[p->head];
        int volume = p->volume;
        p->writing = 1;
        pthread_mutex_unlock(&p->mutex);
        if (!stream)
        {
            stream = audio_open("wlmusic", MEDIA_RATE, 2);
        }
        for (unsigned j = 0; j < block.length * 2; j++)
        {
            block.samples[j] = (int16_t)(block.samples[j] * volume / 100);
        }
        int failure = !stream || audio_write(stream, block.samples, block.length);
        pthread_mutex_lock(&p->mutex);
        p->writing = 0;
        if (generation != p->generation)
        {
            continue;
        }
        if (failure)
        {
            p->error = ENODEV;
            p->playing = 0;
            p->past = 0;
            notify(p);
            continue;
        }
        int track = p->ring[p->head].track;
        int refresh = p->current != track || p->position / 1000 != block.position / 1000;
        p->head = (p->head + 1) % PERIODS;
        p->used--;
        p->past += p->past < HISTORY;
        p->current = track;
        p->position = block.position;
        if (refresh)
        {
            notify(p);
        }
        pthread_cond_broadcast(&p->changed);
    }
    pthread_mutex_unlock(&p->mutex);
    audio_drop(stream);
    return NULL;
}

static void release(player* p)
{
    close(p->pipe[0]);
    close(p->pipe[1]);
    pthread_cond_destroy(&p->changed);
    pthread_mutex_destroy(&p->mutex);
    free(p);
}

player* player_start(int* fd)
{
    player* p = calloc(1, sizeof *p);
    if (!p || pipe2(p->pipe, O_CLOEXEC | O_NONBLOCK))
    {
        free(p);
        return NULL;
    }
    /* Neither takes a resource with default attributes. */
    pthread_mutex_init(&p->mutex, NULL);
    pthread_cond_init(&p->changed, NULL);
    if (pthread_create(&p->producer, NULL, produce, p))
    {
        release(p);
        return NULL;
    }
    if (pthread_create(&p->sink, NULL, consume, p))
    {
        pthread_mutex_lock(&p->mutex);
        p->stop = 1;
        pthread_cond_broadcast(&p->changed);
        pthread_mutex_unlock(&p->mutex);
        pthread_join(p->producer, NULL);
        release(p);
        return NULL;
    }
    *fd = p->pipe[0];
    return p;
}

void player_stop(player* p)
{
    pthread_mutex_lock(&p->mutex);
    p->stop = 1;
    pthread_cond_broadcast(&p->changed);
    pthread_mutex_unlock(&p->mutex);
    pthread_join(p->producer, NULL);
    pthread_join(p->sink, NULL);
    release(p);
}

static void copy_queue(player* p, const queue* q)
{
    p->count = q->count;
    p->repeat = q->repeat;
    for (int i = 0; i < q->count; i++)
    {
        strcpy(p->paths[i], q->tracks[i].path);
    }
}

/* Takes a changed queue without a gap in the track that plays. Zero asks for a new start. */
static int edit(player* p, const queue* q)
{
    int current = p->writing ? p->ring[p->head].track : p->current;
    if (!p->playing || p->finished || p->error || current >= p->count || q->current >= q->count
        || strcmp(p->paths[current], q->tracks[q->current].path))
    {
        return 0;
    }
    unsigned kept = 0;
    for (; kept < p->used && p->ring[(p->head + kept) % PERIODS].track == current; kept++)
    {
        p->ring[(p->head + kept) % PERIODS].track = q->current;
    }
    int inside = !p->ended && p->decoding == current && kept == p->used;
    p->used = kept;
    p->past = 0;
    p->ended = 0;
    copy_queue(p, q);
    p->current = p->decoding = q->current;
    if (!inside)
    {
        /* The decoder was past this track: what follows it now is another one. */
        advance(p);
        p->from = 0;
        p->plan++;
    }
    return 1;
}

void player_update(player* p, const queue* q, int play, enum change change)
{
    pthread_mutex_lock(&p->mutex);
    if (change == RESTART || (change == EDIT && !edit(p, q)) || (play && (p->finished || p->error)))
    {
        p->generation++;
        p->plan++;
        p->used = p->head = p->past = 0;
        p->ended = p->finished = p->skipped = p->error = 0;
        copy_queue(p, q);
        p->current = p->decoding = q->current;
        p->position = p->from = q->position;
    }
    p->playing = play && p->count;
    p->volume = q->volume;
    pthread_cond_broadcast(&p->changed);
    pthread_mutex_unlock(&p->mutex);
}

int player_progress(player* p, queue* q, int* playing)
{
    char buffer[128];
    while (read(p->pipe[0], buffer, sizeof buffer) > 0)
    {
    }
    pthread_mutex_lock(&p->mutex);
    if (q && p->current < q->count)
    {
        q->current = p->current;
        q->position = p->position;
    }
    *playing = p->playing;
    int error = p->error ? p->error : p->skipped ? EINVAL : 0;
    p->skipped = 0;
    pthread_mutex_unlock(&p->mutex);
    return error;
}
