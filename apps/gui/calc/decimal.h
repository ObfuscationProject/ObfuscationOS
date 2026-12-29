#ifndef CALC_DECIMAL_H
#define CALC_DECIMAL_H

enum
{
    DEC_DIGITS = 40,
    DEC_RESULT = 34,
    DEC_SPACE = 64
};

/* sign * d.ddd... * 10^exponent. Zero has sign 0. */
typedef struct
{
    int sign, exponent;
    unsigned char digit[DEC_DIGITS];
} decimal;

int dec_read(decimal* out, const char** cursor);
int dec_binary(decimal* left, char op, const decimal* right);
int dec_round(decimal* value);
void dec_print(const decimal* value, char out[DEC_SPACE]);

#endif
