#include "store.h"

#include <fcntl.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

void store_open(struct store* s, struct mixer* m, uint32_t uid)
{
    if (s->failed && s->uid == uid)
    {
        /* Keep only the outgoing preferences, never the streams. */
        mix_init(m, &s->snapshot);
        s->dirty = 1;
        s->due = 0;
        return;
    }
    memset(s, 0, sizeof *s);
    atomic_init(&s->done, 0);
    s->uid = uid;
    snprintf(s->path, sizeof s->path, AUDIO_STORE "/%u.v1", (unsigned)uid);
    int fd = open(s->path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    struct preferences p;
    char extra;
    int valid = fd >= 0 && read(fd, &p, sizeof p) == sizeof p && read(fd, &extra, 1) == 0;
    if (fd >= 0)
    {
        close(fd);
    }
    mix_init(m, valid ? &p : NULL);
}

static void* save(void* context)
{
    struct store* s = context;
    char temp[96];
    snprintf(temp, sizeof temp, "%s.new", s->path);
    /* One writer in a private service directory, including across switches. */
    int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    s->failed = 1;
    if (fd >= 0)
    {
        int ok = write(fd, &s->snapshot, sizeof s->snapshot) == sizeof s->snapshot && !fsync(fd);
        if (!close(fd) && ok && !rename(temp, s->path))
        {
            int dir = open(AUDIO_STORE, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
            if (dir >= 0)
            {
                s->failed = fsync(dir) != 0;
                close(dir);
            }
        }
    }
    atomic_store_explicit(&s->done, 1, memory_order_release);
    return NULL;
}

void store_update(struct store* s, const struct mixer* m, uint64_t now, int closing)
{
    if (s->running && (closing || atomic_load_explicit(&s->done, memory_order_acquire)))
    {
        pthread_join(s->worker, NULL);
        s->running = 0;
        if (s->failed)
        {
            s->dirty = 1;
            s->due = now + 5000;
        }
    }
    if (s->running && now >= s->due)
    {
        s->due = now + 500;
    }
    if (!s->dirty || s->running || (!closing && now < s->due))
    {
        return;
    }
    s->snapshot = m->prefs;
    if (closing)
    {
        save(s);
        s->dirty = s->failed;
        return;
    }
    atomic_store_explicit(&s->done, 0, memory_order_relaxed);
    if (pthread_create(&s->worker, NULL, save, s))
    {
        s->due = now + 5000;
        return;
    }
    s->running = 1;
    s->due = now + 500;
    s->dirty = 0;
}
