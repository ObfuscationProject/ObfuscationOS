/* Every expectation comes from the small encoders in media_tests.py, on standard input. */
#include "../../lib/media/media.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    LIMIT = 16384
};

static int16_t output[2 * LIMIT], converted[2 * 8 * LIMIT];

/* A damaged file may fail to open. Reading, seeking and converting stay bounded. */
static void mutation(const char* path)
{
    media* m = media_open(path);
    if (!m)
    {
        return;
    }
    size_t n = media_read(m, output, 4096);
    assert(n <= 4096);
    if (!media_seek(m, n / 2))
    {
        assert(media_play(m, converted, 512) <= 512);
    }
    media_close(m);
}

static void compare(const char* file, const int16_t* got, unsigned count, unsigned tolerance, unsigned stereo)
{
    for (unsigned i = 0; i < count * 2; i += stereo ? 1 : 2)
    {
        int expected;
        assert(scanf("%d", &expected) == 1);
        if (expected != 65536 && (unsigned)abs(got[i] - expected) > tolerance)
        {
            fprintf(stderr, "%s: sample %u is %d, expected %d\n", file, i / 2, got[i], expected);
            abort();
        }
        assert(stereo || got[i] == got[i + 1]);
    }
}

static void check(const char* file)
{
    unsigned rate, count, tolerance, errors, tags, target;
    assert(scanf("%u%u%u%u%u%u", &rate, &count, &tolerance, &errors, &tags, &target) == 6);
    media* m = media_open(file);
    if (!m)
    {
        fprintf(stderr, "%s: cannot open\n", file);
        abort();
    }
    const media_info* info = media_get(m);
    assert(info->rate == rate && info->frames == count && count < LIMIT);
    if (!strcmp(file, "labels"))
    {
        assert(!strcmp(info->title, "曲目 AB") && !strcmp(info->artist, "artist"));
        assert(strlen(info->album) < MEDIA_TEXT && strlen(info->album) % 3 == 0 && *info->album);
    }
    if (!strncmp(file, "bad", 3))
    {
        assert(!*info->title && !info->cover.pixels);
    }
    if (tags & 1)
    {
        assert(!strcmp(info->title, "Tone") && !strcmp(info->artist, "Lab") && !strcmp(info->album, "Test"));
        assert(info->cover.pixels && info->cover.cols == 1 && info->cover.pixels[0] == 0xffff0000u);
    }
    unsigned used = 0;
    for (unsigned chunk = 1; used < count; chunk = chunk % 127 + 7)
    {
        unsigned n = media_read(m, output + 2 * used, chunk);
        if (!n || n > chunk || used + n > count)
        {
            fprintf(stderr, "%s: ended at %u of %u\n", file, used, count);
            abort();
        }
        used += n;
    }
    assert(!media_read(m, output, 1));
    if (media_errors(m) != errors)
    {
        fprintf(stderr, "%s: %u errors, expected %u\n", file, media_errors(m), errors);
        abort();
    }
    compare(file, output, count, tolerance, tags & 2);
    assert(media_seek(m, count + 1) < 0);
    const unsigned places[] = {count, count - 1, count / 2, count / 3, 0};
    for (unsigned i = 0; i < sizeof places / sizeof *places; i++)
    {
        assert(!media_seek(m, places[i]));
        unsigned n = media_read(m, converted, count);
        if (n != count - places[i] || memcmp(output + 2 * places[i], converted, 4 * n))
        {
            fprintf(stderr, "%s: seek to %u differs\n", file, places[i]);
            abort();
        }
    }
    unsigned length = ((uint64_t)count * MEDIA_RATE + rate - 1) / rate, n = 0;
    assert(length <= 8 * LIMIT && (!target || target == length) && !media_seek(m, 0));
    while (n < length)
    {
        unsigned got = media_play(m, converted + 2 * n, 13);
        assert(got && got <= 13);
        n += got;
    }
    assert(n == length && !media_play(m, converted, 1));
    int16_t* all = malloc(length * 4);
    assert(
        all && !media_seek(m, 0) && media_play(m, all, length) == length
        && !memcmp(converted + 2, all + 2, length * 4 - 4)
    );
    compare(file, all, target, 12, 0);
    media* audio = media_open_audio(file);
    assert(audio && !media_get(audio)->cover.pixels);
    assert(media_read(audio, converted, count) == count && !memcmp(output, converted, count * 4));
    media_close(audio);
    free(all);
    media_close(m);
}

int main(void)
{
    char file[64];
    unsigned valid = 0, mutated = 0;
    while (scanf("%63s", file) == 1)
    {
        if (file[0] == 'x')
        {
            mutation(file);
            mutated++;
        }
        else
        {
            check(file);
            valid++;
        }
    }
    printf("media: %u vectors, %u mutations\n", valid, mutated);
    assert(valid >= 30 && mutated >= 1000);
    return 0;
}
