#ifndef GAMES_HISTORY_H
#define GAMES_HISTORY_H
#include <stdbool.h>
#include <string.h>

enum
{
    DEPTH = 256
};

typedef struct
{
    unsigned next, used;
} history;

static inline void remember(history* h, void* buffer, const void* state, size_t size)
{
    memcpy((char*)buffer + h->next * size, state, size);
    h->next = (h->next + 1) % DEPTH;
    if (h->used < DEPTH)
    {
        h->used++;
    }
}

static inline bool restore(history* h, const void* buffer, void* state, size_t size)
{
    if (!h->used)
    {
        return false;
    }
    h->used--;
    h->next = (h->next + DEPTH - 1) % DEPTH;
    memcpy(state, (const char*)buffer + h->next * size, size);
    return true;
}
#endif
