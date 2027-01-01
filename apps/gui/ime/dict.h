/*
 * The pinyin dictionary (tools/desktop/pinyin_dict.py writes it and holds the
 * format): syllables, characters and, for each word length, records sorted by
 * their syllables. Read byte by byte in place, so one file serves every
 * profile. Pure: no files, no Wayland.
 */
#ifndef OK_IME_DICT_H
#define OK_IME_DICT_H

#include <stddef.h>
#include <stdint.h>

#define IME_CLASSES 129
#define IME_SYLLABLES 512
#define IME_WORD 8     /* the longest word, in characters */
#define IME_SYLLABLE 6 /* the longest syllable, in letters */

typedef struct ime_dict
{
    const uint8_t* data;
    uint32_t syllables, characters;
    const uint8_t *names, *codes;
    const uint8_t *tags[IME_WORD + 1], *matrix;

    struct
    {
        uint32_t count;
        const uint8_t* records;
    } groups[IME_WORD + 1];
} ime_dict;

/* Checks all of it (sizes, order, indexes, checksum) and keeps `data`:
 * 0, or -1 for anything but a whole dictionary. */
int ime_dict_open(ime_dict* dict, const void* data, size_t size);
/* The syllable spelled by letters, or -1 ("lue" and "nue" mean lve, nve). */
int ime_dict_syllable(const ime_dict* dict, const char* letters, size_t length);

/* Resolve a typed spelling and its prefix range together. */
enum
{
    IME_PREFIX = 1,
    IME_EXACT
};

int ime_dict_match(const ime_dict* dict, const char* letters, size_t length, uint16_t* low, uint16_t* high);
/* The syllables [*low, *high) that start with the letters; 0 when none. */
int ime_dict_prefix(const ime_dict* dict, const char* letters, size_t length, uint16_t* low, uint16_t* high);
/* Its spelling, NUL-terminated; returns the length. */
size_t ime_dict_name(const ime_dict* dict, unsigned syllable, char out[IME_SYLLABLE + 1]);
/* Whether the dictionary, and so the shipped font, has the character. */
int ime_dict_has(const ime_dict* dict, uint16_t code);

/* Record `index` of the words of `length` characters. */
unsigned ime_dict_syllable_at(const ime_dict* dict, int length, uint32_t index, int position);
uint16_t ime_dict_code_at(const ime_dict* dict, int length, uint32_t index, int position);
unsigned ime_dict_cost(const ime_dict* dict, int length, uint32_t index); /* 1/8 bits */
/* The first record of [low, high), all with the same syllables before
 * `position`, whose syllable there is at least `syllable`. */
uint32_t ime_dict_lower(const ime_dict* dict, int length, uint32_t low, uint32_t high, int position, unsigned syllable);

#endif
