#ifndef OK_AUDIO_STORE_H
#define OK_AUDIO_STORE_H
#include "mixer.h"

#include <pthread.h>

#include <stdatomic.h>

struct store
{
    char path[80];
    struct preferences snapshot;
    pthread_t worker;
    atomic_int done;
    int running, failed, dirty;
    uint64_t due;
};

void store_open(struct store* store, struct mixer* m, uint32_t uid);
void store_update(struct store* store, const struct mixer* m, uint64_t now, int closing);
#endif
