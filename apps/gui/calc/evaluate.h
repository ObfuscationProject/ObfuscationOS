#ifndef CALC_EVALUATE_H
#define CALC_EVALUATE_H

#include "decimal.h"

#include <stdint.h>

enum
{
    CALC_SPACE = 96
};

typedef union
{
    decimal number;
    uint64_t word;
} calc_value;

typedef enum
{
    CALC_OK,
    CALC_INCOMPLETE,
    CALC_SYNTAX,
    CALC_NUMBER,
    CALC_ZERO,
    CALC_DOMAIN,
    CALC_RANGE,
    CALC_SHIFT,
    CALC_DEPTH,
    CALC_NO_ANS,
    CALC_LENGTH,
    CALC_PASTE,
    CALC_COPY,
    CALC_EMPTY
} calc_error;

uint32_t calc_ascii(uint32_t c);
calc_error calc_evaluate(const char* text, int base, int degrees, const calc_value* ans, calc_value* out);
void calc_format(calc_value value, int base, int group, char out[CALC_SPACE]);

#endif
