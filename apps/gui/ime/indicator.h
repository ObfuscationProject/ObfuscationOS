/*
 * The panel's slot for the input method (OKPANEL1, docs/DESKTOP_CONTRACT.md):
 * the engine says which script the keys write, a click there asks for the
 * other one. The panel may come and go; the engine connects again.
 */
#ifndef OK_IME_INDICATOR_H
#define OK_IME_INDICATOR_H

#include <stddef.h>
#include <stdint.h>

typedef struct ime_indicator
{
    char path[108]; /* "": no panel */
    char line[96];
    size_t used;
    int fd;
    int label; /* the mode the panel knows, -1: none */
    uint64_t retry;
} ime_indicator;

/* The panel's socket in the user's runtime directory. */
void ime_indicator_open(ime_indicator* panel, const char* runtime);
void ime_indicator_close(ime_indicator* panel);
/* Connects when it is time and tells the mode when the panel does not know it. */
void ime_indicator_sync(ime_indicator* panel, int chinese, uint64_t now);
/* The descriptor is readable: how often the panel asked for the other script. */
int ime_indicator_read(ime_indicator* panel, uint64_t now);

#endif
