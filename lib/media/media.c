#include "internal.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

int fetch(media* m, uint64_t pos, void* dst, size_t size)
{
    if (pos > m->size || size > m->size - pos)
    {
        return 0;
    }
    byte* p = dst;
    while (size)
    {
        if (pos < m->base || pos >= m->base + m->loaded)
        {
            size_t k = m->size - pos < sizeof m->cache ? (size_t)(m->size - pos) : sizeof m->cache;
            ssize_t n = pread(m->fd, m->cache, k, (off_t)pos);
            if (n < 0 && errno == EINTR)
            {
                continue;
            }
            if (n <= 0)
            {
                return 0;
            }
            m->base = pos;
            m->loaded = n;
        }
        unsigned offset = (unsigned)(pos - m->base);
        size_t n = m->loaded - offset;
        if (n > size)
        {
            n = size;
        }
        memcpy(p, m->cache + offset, n);
        pos += n;
        p += n;
        size -= n;
    }
    return 1;
}

static media* open_file(const char* path, int audio_only)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
    {
        return NULL;
    }
    media* m = calloc(1, sizeof *m);
    if (!m)
    {
        close(fd);
        return NULL;
    }
    m->fd = fd;
    m->audio_only = audio_only;
    struct stat st;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && (uint64_t)st.st_size <= (UINT64_C(64) << 30))
    {
        m->size = st.st_size;
        m->info.type = media_probe(fd);
        int ok = 0;
        switch (m->info.type)
        {
            case MEDIA_WAVE:
                ok = wave_open(m);
                break;
            case MEDIA_FLAC:
                ok = read_tags(m) && flac_open(m);
                break;
            case MEDIA_MP3:
                ok = read_tags(m) && mp_open(m);
                break;
            case MEDIA_VORBIS:
                ok = vorbis_open(m);
                break;
            default:
                break;
        }
        if (ok && m->info.rate && m->info.rate <= MEDIA_RATE_MAX)
        {
            return m;
        }
    }
    media_close(m);
    return NULL;
}

media* media_open(const char* path)
{
    return open_file(path, 0);
}

media* media_open_audio(const char* path)
{
    return open_file(path, 1);
}

const media_info* media_get(const media* m)
{
    return &m->info;
}

unsigned media_errors(const media* m)
{
    return m->errors;
}

void media_close(media* m)
{
    if (m)
    {
        free(m->state);
        free(m->converter);
        image_free(&m->info.cover);
        close(m->fd);
        free(m);
    }
}

int media_seek(media* m, uint64_t frame)
{
    if ((m->info.frames && frame > m->info.frames) || frame > (UINT64_C(1) << 40))
    {
        return -1;
    }
    m->used = m->count = 0;
    m->done = frame;
    m->skip = m->restart(m, frame);
    resample_reset(m);
    return 0;
}

size_t media_read(media* m, int16_t* stereo, size_t frames)
{
    size_t sent = 0;
    if (!stereo || frames > SIZE_MAX / 4)
    {
        return 0;
    }
    if (m->info.frames && frames > m->info.frames - m->done)
    {
        frames = m->info.frames - m->done;
    }
    while (sent < frames)
    {
        if (m->used == m->count)
        {
            m->used = 0;
            int n = m->decode(m);
            m->count = n > 0 ? (unsigned)n : 0;
            if (!m->count)
            {
                break;
            }
        }
        unsigned n = m->count - m->used;
        if (m->skip)
        {
            if (n > m->skip)
            {
                n = m->skip;
            }
            m->skip -= n;
        }
        else
        {
            if (n > frames - sent)
            {
                n = frames - sent;
            }
            memcpy(stereo + 2 * sent, m->pcm + 2 * m->used, n * 4);
            sent += n;
            m->done += n;
        }
        m->used += n;
    }
    return sent;
}
