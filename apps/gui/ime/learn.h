/*
 * What the user chose: words with their readings, how often and when last.
 * Kept in memory here; main.c reads and durably replaces the file. Pure.
 *
 * The file is text: "OKPY1 entries=N", one "COUNT USED SYLLABLE... WORD" per
 * line, oldest first, and "crc=XXXXXXXX", the CRC-32 of everything before it.
 */
#ifndef OK_IME_LEARN_H
#define OK_IME_LEARN_H

#include "dict.h"

#define IME_LEARNED 4096 /* entries; the least recently used goes first */
#define IME_LEARNED_FILE (512u * 1024u)
#define IME_UNKNOWN_COST 120u /* of a phrase the dictionary does not have */

typedef struct ime_learned
{
    uint16_t syllables[IME_WORD], codes[IME_WORD];
    uint8_t length;
    uint8_t cost; /* the dictionary's, before learning */
    uint32_t count, used;
} ime_learned;

typedef struct ime_learn
{
    ime_learned* entries;
    ime_learned* scratch; /* optional trial storage, copied on first mutation */
    int count;
    uint32_t clock;
    int changed; /* since the last ime_learn_format */
} ime_learn;

int ime_learn_init(ime_learn* learn);
void ime_learn_clear(ime_learn* learn);
void ime_learn_free(ime_learn* learn);
void ime_learn_use(
    ime_learn* learn,
    const ime_dict* dict,
    const uint16_t* syllables,
    const uint16_t* codes,
    int length
);
/* An entry's cost now: each doubling of its count is worth three bits. */
unsigned ime_learn_cost(const ime_learned* entry);
/* Replaces the entries by a file's: 0, or -1 and no entries when it is
 * damaged. Words the dictionary no longer spells are left out. */
int ime_learn_parse(ime_learn* learn, const ime_dict* dict, const char* data, size_t size);
/* The file's bytes, malloc'd. */
char* ime_learn_format(ime_learn* learn, const ime_dict* dict, size_t* size);

#endif
