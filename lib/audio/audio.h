#ifndef OK_AUDIO_CLIENT_H
#define OK_AUDIO_CLIENT_H

#include <stddef.h>
#include <stdint.h>

#define AUDIO_PROGRAM 32
#define AUDIO_STREAMS 8

struct audio_level
{
    char name[AUDIO_PROGRAM];
    uint8_t volume, muted;
};

struct audio_state
{
    struct audio_level master, programs[AUDIO_STREAMS];
    uint8_t notices, count;
    uint32_t missed;
};

enum audio_action
{
    AUDIO_GET = 1,
    AUDIO_VOLUME,
    AUDIO_STEP,
    AUDIO_MUTE,
    AUDIO_NOTICES,
    AUDIO_TEST,
    AUDIO_NOTICE
};

#ifdef __cplusplus
extern "C"
{
#endif

    /* NULL program selects master. Mute and notices toggle with value -1. */
    int audio_control(enum audio_action action, const char* program, int value, struct audio_state* state);
    int audio_key(unsigned code, int pressed);

    struct audio_stream;
    /* Signed native int16 samples, one or two interleaved channels, 8 to 192 kHz. */
    struct audio_stream* audio_open(const char* program, unsigned rate, unsigned channels);
    int audio_write(struct audio_stream* stream, const int16_t* pcm, size_t frames);
    /* Both calls free the handle. Drain waits for device completions. */
    int audio_drain(struct audio_stream* stream);
    void audio_drop(struct audio_stream* stream);

#ifdef __cplusplus
}
#endif
#endif
