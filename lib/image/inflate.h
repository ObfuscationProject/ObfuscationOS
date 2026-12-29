#ifndef OK_IMAGE_INFLATE_H
#define OK_IMAGE_INFLATE_H
#include "internal.h"

typedef struct codes
{
    unsigned count[16];
    unsigned short values[288];
} codes;

typedef struct inflater
{
    const byte *p, *end;
    unsigned left, bits, nbits;
    codes literal, distance;
    byte history[32768];
    unsigned total, run, back, final, stored, a, b;
    int failed, raw;
} inflater;

int inflate_start(inflater* z, const byte* first, const byte* end);
int inflate_raw(inflater* z, const byte* first, size_t length);
int inflate_byte(inflater* z);
int inflate_end(inflater* z);
#endif
