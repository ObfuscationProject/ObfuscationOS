/*
 * The pinyin engine: keys in, preedit, candidates and committed text out.
 * Pure (no Wayland, files or clock), so the unit tests and the reference
 * renderer run the guest's engine. Everything is integer arithmetic with total
 * orders, so every profile ranks alike.
 *
 * The letters typed are cut into syllables in every possible way (letters
 * that end a syllable early, `xian`, or late, `xi'an`; an apostrophe forces a
 * cut), including initials alone (`zhg`) and an unfinished last syllable.
 * Candidates are the dictionary's and the user's words from the start of the
 * input, the longest first and then the most frequent, and the best sentence:
 * the cheapest sequence of words over the whole input.
 */
#ifndef OK_IME_ENGINE_H
#define OK_IME_ENGINE_H

#include "dict.h"
#include "gui.h"
#include "learn.h"

#define IME_INPUT 48 /* letters and apostrophes */
#define IME_PAGE 7   /* candidates shown, chosen with 1 to 7 */
#define IME_CANDIDATES 512
#define IME_TEXT (3 * IME_INPUT + 1)
#define IME_COMMIT 512 /* the longest text one key commits, with its NUL */

typedef struct ime_word
{
    uint16_t syllables[IME_WORD], codes[IME_WORD];
    uint8_t cuts[IME_WORD]; /* where each syllable ends in the input */
    uint8_t length, start, end;
    uint32_t cost;
} ime_word;

typedef struct ime_engine
{
    const ime_dict* dict;
    ime_learn* learn;
    int chinese, initials, fuzzy, no_learning, full_width, ascii_marks;
    int latin; /* a capital starts a literal word until the next delimiter */
    char input[IME_INPUT + 1];
    int length;
    ime_word chosen[IME_INPUT]; /* words picked for the front of the input */
    int chosen_count;
    ime_word sentence[IME_INPUT]; /* the best cut of the rest */
    int sentence_count;
    int sentence_at;      /* its place among the candidates, -1: it is one word */
    ime_word* candidates; /* IME_CANDIDATES */
    int count, selected;
    /* what a key says about the next one */
    int shift_alone, quote_open, double_quote_open, digit_before;
    struct ime_work* work;
} ime_engine;

int ime_engine_init(ime_engine* engine, const ime_dict* dict, ime_learn* learn);
void ime_engine_free(ime_engine* engine);
/* 1: the key is the engine's; 0: the application gets it, after `commit`,
 * which holds the text the key commits ("" for none) either way. */
int ime_engine_key(ime_engine* engine, const gui_key* key, char commit[IME_COMMIT]);
/* Switches Chinese and English; letters being composed are committed as typed. */
void ime_engine_toggle(ime_engine* engine, char commit[IME_COMMIT]);
/* Drops the composition: another field has the focus. */
void ime_engine_reset(ime_engine* engine);
/* Commits candidate `index` of the list (a click), or continues with the rest. */
void ime_engine_choose(ime_engine* engine, int index, char commit[IME_COMMIT]);
void ime_engine_turn(ime_engine* engine, int step);
/* Append the spelling to the current commit and end composition. */
void ime_engine_commit_letters(ime_engine* engine, char* commit);

int ime_engine_composing(const ime_engine* engine);
/* The words chosen so far, then the rest of the letters cut into syllables. */
size_t ime_engine_preedit(const ime_engine* engine, char* out, size_t capacity);
int ime_engine_candidates(const ime_engine* engine); /* how many, with the sentence */
#define IME_STATUS 64
void ime_engine_status(const ime_engine* engine, char out[IME_STATUS]);
size_t ime_engine_candidate(const ime_engine* engine, int index, char out[IME_TEXT]);

#endif
