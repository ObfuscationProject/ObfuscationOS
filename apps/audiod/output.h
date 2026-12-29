#ifndef OK_AUDIO_OUTPUT_H
#define OK_AUDIO_OUTPUT_H

#include <ok/uapi/audio.h>
#include "mixer.h"

struct output
{
    int fd;
    struct ok_audio_lease lease;
    uint64_t submitted, completed, discarded;
    uint32_t missed, silent;
    int running, filling;
};

int output_open(struct output* out, int fd, uint64_t session);
int output_active(int fd, uint64_t* session);
int output_step(struct output* out, struct mixer* mix);
#endif
