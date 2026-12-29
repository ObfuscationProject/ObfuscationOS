#ifndef OK_MIXER_H
#define OK_MIXER_H

#include "../../lib/audio/protocol.h"

enum
{
    MIX_QUEUE = 4,
    MIX_PROFILES = 32,
    MIX_RAMP = 240
};

struct preferences
{
    struct audio_level master, programs[MIX_PROFILES];
    uint8_t notices;
};

struct gain
{
    int start, target;
};

struct source
{
    struct audio_level* level;
    struct gain gain;
    unsigned head, count;
    uint64_t through;
    unsigned char pcm[MIX_QUEUE][AUDIO_BYTES];
};

struct mixer
{
    struct preferences prefs;
    struct gain master;
    struct source sources[AUDIO_STREAMS];
    unsigned tone;
};

void mix_init(struct mixer* m, const struct preferences* prefs);
int mix_valid(const struct preferences* prefs);
struct source* mix_open(struct mixer* m, const char* program);
void mix_close(struct source* s);
void mix_push(struct source* s, const unsigned char* data, unsigned bytes);
int mix_action(struct mixer* m, const struct audio_request* request);
void mix_state(const struct mixer* m, struct audio_state* state);
int mix_ready(const struct mixer* m);
void mix_render(const struct mixer* m, unsigned char* out);
void mix_commit(struct mixer* m, uint64_t through);
#endif
