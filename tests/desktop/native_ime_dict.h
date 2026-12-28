/* Two one-character words, enough to exercise cuts, choices and learning. */
#ifndef TEST_NATIVE_IME_DICT_H
#define TEST_NATIVE_IME_DICT_H
#include "ime_native.h"

static const uint8_t names[][6] = {"hao", "ni"};
static const uint8_t codes[] = {0x60, 0x4f, 0x7d, 0x59};
static const uint8_t words[] = {1, 0, 0, 10, 0, 0x20, 0, 10};
static const ime_dict dictionary =
    {.syllables = 2, .characters = 2, .names = names[0], .codes = codes, .groups = {[1] = {2, words}}};
#endif
