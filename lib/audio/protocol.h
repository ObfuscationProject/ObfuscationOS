#ifndef OK_AUDIO_PROTOCOL_H
#define OK_AUDIO_PROTOCOL_H
#include "audio.h"

#define AUDIO_UID 73
#define AUDIO_DIRECTORY "/run/audio"
#define AUDIO_SOCKET AUDIO_DIRECTORY "/playback"
#define AUDIO_GRANT "/run/audio.grant"
#define AUDIO_STORE "/var/audio"
#define AUDIO_CHANNEL "OK_AUDIO_FD"
#define AUDIO_VERSION 1

enum
{
    AUDIO_WATCH = 8,
    AUDIO_OPEN = 16,
    AUDIO_DATA,
    AUDIO_DRAIN,
    AUDIO_FRAMES = 960,
    AUDIO_BYTES = 3840
};

/* A snapshot and a one-shot watch on the same connection. Close and
 * subscribe again on readability or hangup (master changed or service lost). */
int audio_watch(struct audio_state* state);

struct audio_grant
{
    uint64_t session;
    uint32_t uid;
    unsigned char token[16];
    uint32_t reserved;
};

/* Native order on one machine. One outstanding request per connection. */
struct audio_request
{
    uint32_t version, action, serial, bytes;
    int32_t value;
    unsigned char token[16];
    char program[AUDIO_PROGRAM];
};

struct audio_reply
{
    uint32_t version, serial, error;
    struct audio_state state;
};

static inline int audio_sample(const unsigned char* p)
{
    int v = p[0] + 256 * p[1];
    return v >= 32768 ? v - 65536 : v;
}

static inline void audio_encode(unsigned char* p, int v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)((uint16_t)v >> 8);
}
#endif
