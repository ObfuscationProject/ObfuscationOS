#include "../../lib/audio/protocol.h"

#include <errno.h>

#include <stdio.h>
#include <string.h>

static uint32_t word(const unsigned char* p)
{
    return p[0] + 256u * p[1];
}

static uint32_t dword(const unsigned char* p)
{
    return word(p) + (word(p + 2) << 16);
}

static int skip(FILE* file, uint32_t bytes)
{
    unsigned char buf[512];
    while (bytes)
    {
        unsigned n = bytes > sizeof buf ? sizeof buf : bytes;
        if (fread(buf, 1, n, file) != n)
        {
            return -1;
        }
        bytes -= n;
    }
    return 0;
}

static int play(FILE* file)
{
    unsigned char h[16];
    if (fread(h, 1, 12, file) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4) || dword(h + 4) < 4)
    {
        return -1;
    }
    uint32_t left = dword(h + 4) - 4;
    unsigned channels = 0, rate = 0;
    while (left >= 8 && fread(h, 1, 8, file) == 8)
    {
        uint32_t n = dword(h + 4);
        left -= 8;
        if (n > left || (n == left && (n & 1)))
        {
            return -1;
        }
        left -= n + (n & 1);
        if (!memcmp(h, "fmt ", 4))
        {
            if (channels || n < 16 || fread(h, 1, 16, file) != 16)
            {
                return -1;
            }
            channels = word(h + 2);
            rate = dword(h + 4);
            if (word(h) != 1 || (channels != 1 && channels != 2) || rate < 8000 || rate > 192000 || word(h + 14) != 16
                || word(h + 12) != 2 * channels || dword(h + 8) != 2 * rate * channels)
            {
                return -1;
            }
            n -= 16;
        }
        else if (!memcmp(h, "data", 4))
        {
            if (!channels || !n || n % (2 * channels))
            {
                return -1;
            }
            struct audio_stream* stream = audio_open("wavplay", rate, channels);
            if (!stream)
            {
                return -1;
            }
            while (n)
            {
                unsigned char data[2048];
                int16_t samples[1024];
                unsigned count = n > sizeof data ? sizeof data : n;
                if (fread(data, 1, count, file) != count)
                {
                    audio_drop(stream);
                    errno = EINVAL;
                    return -1;
                }
                for (unsigned i = 0; i < count / 2; i++)
                {
                    samples[i] = (int16_t)audio_sample(data + 2 * i);
                }
                if (audio_write(stream, samples, count / (2 * channels)))
                {
                    audio_drop(stream);
                    return -1;
                }
                n -= count;
            }
            return audio_drain(stream);
        }
        if (skip(file, n + (n & 1)))
        {
            return -1;
        }
    }
    return -1;
}

/* A reproducible stereo fixture for the desktop WAV capture check. */
static int example(FILE* file)
{
    unsigned char h[44] = "RIFF\0\0\0\0WAVEfmt \020\0\0\0\1\0\2\0\104\254\0\0\020\261\2\0\4\0\020\0data";
    unsigned frames = 17640;
    for (unsigned i = 0; i < 4; i++)
    {
        h[4 + i] = (unsigned char)((36 + frames * 4) >> (8 * i));
        h[40 + i] = (unsigned char)((frames * 4) >> (8 * i));
    }
    if (fwrite(h, 1, sizeof h, file) != sizeof h)
    {
        return -1;
    }
    for (unsigned i = 0; i < frames; i++)
    {
        int phase = (int)(i % 100);
        int pulse = (int)(i % 126);
        audio_encode(h, ((phase < 50 ? phase : 100 - phase) - 25) * (300 + (int)(i / 882)));
        audio_encode(h + 2, ((pulse < 63 ? pulse : 126 - pulse) - 32) * (220 - (int)(i / 882)));
        if (fwrite(h, 1, 4, file) != 4)
        {
            return -1;
        }
    }
    return 0;
}

int main(int argc, char** argv)
{
    int make = argc == 3 && !strcmp(argv[1], "--example");
    if (!make && argc != 2)
    {
        fputs("usage: wavplay [--example] FILE.wav\n", stderr);
        return 2;
    }
    FILE* f = fopen(argv[argc - 1], make ? "wbx" : "rb");
    if (!f)
    {
        perror("wavplay");
        return 1;
    }
    errno = EINVAL;
    int result = make ? example(f) : play(f);
    if (fclose(f) || result)
    {
        perror("wavplay");
        return 1;
    }
    return 0;
}
