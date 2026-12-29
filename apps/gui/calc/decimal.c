#include "decimal.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

enum
{
    WORK = DEC_DIGITS * 2 + 4
};

static int in_range(const decimal* a)
{
    return a->exponent >= -999 && a->exponent <= 999;
}

/* Keep the first discarded digit and whether any later digit was nonzero. */
static int rounded(decimal* a, int count, int guard, int sticky)
{
    if (guard > 5 || (guard == 5 && (sticky || a->digit[count - 1] % 2)))
    {
        int i = count;
        while (i && ++a->digit[--i] == 10)
        {
            a->digit[i] = 0;
        }
        if (!a->digit[0])
        {
            a->digit[0] = 1;
            ++a->exponent;
        }
    }
    return in_range(a);
}

int dec_round(decimal* a)
{
    int sticky = 0;
    for (int i = DEC_RESULT + 1; i < DEC_DIGITS; ++i)
    {
        sticky |= a->digit[i];
    }
    int guard = a->digit[DEC_RESULT];
    memset(a->digit + DEC_RESULT, 0, DEC_DIGITS - DEC_RESULT);
    return rounded(a, DEC_RESULT, guard, sticky);
}

int dec_read(decimal* out, const char** cursor)
{
    decimal a = {0};
    const char* p = *cursor;
    int point = 0, digits = 0, first = -1, before = 0;
    while (isdigit((unsigned char)*p) || (*p == '.' && !point))
    {
        if (*p == '.')
        {
            point = 1;
            ++p;
            continue;
        }
        int digit = *p++ - '0';
        before += !point;
        if (first < 0 && digit)
        {
            first = digits;
        }
        if (first >= 0)
        {
            if (digits - first < DEC_DIGITS)
            {
                a.digit[digits - first] = digit;
            }
            else if (digit)
            {
                return 0;
            }
        }
        ++digits;
    }
    if (!digits)
    {
        return 0;
    }
    int power = 0;
    if (*p == 'e' || *p == 'E')
    {
        ++p;
        int negative = *p == '-';
        if (negative || *p == '+')
        {
            ++p;
        }
        if (!isdigit((unsigned char)*p))
        {
            return 0;
        }
        while (isdigit((unsigned char)*p))
        {
            if (power > 10000)
            {
                return 0;
            }
            power = power * 10 + (*p++ - '0');
        }
        if (negative)
        {
            power = -power;
        }
    }
    if (first >= 0)
    {
        a.sign = 1;
        a.exponent = before - first - 1 + power;
    }
    *cursor = p;
    *out = a;
    return in_range(out);
}

void dec_print(const decimal* a, char out[DEC_SPACE])
{
    char* p = out;
    if (a->sign < 0)
    {
        *p++ = '-';
    }
    int end = DEC_DIGITS - 1;
    while (end && !a->digit[end])
    {
        --end;
    }
    int scientific = a->exponent < -6 || a->exponent >= DEC_DIGITS;
    int point = scientific ? 0 : a->exponent;
    for (int i = point < 0 ? point : 0; i <= end || i <= point; ++i)
    {
        if (i == point + 1)
        {
            *p++ = '.';
        }
        *p++ = i < 0 ? '0' : '0' + a->digit[i];
    }
    *p = 0;
    if (scientific)
    {
        snprintf(p, DEC_SPACE - (p - out), "e%d", a->exponent);
    }
}

static int normalize(decimal* a, int sign, int power, int work[WORK])
{
    for (int i = WORK - 1; i > 0; --i)
    {
        int carry = work[i] < 0 ? -1 : work[i] / 10;
        work[i - 1] += carry;
        work[i] -= 10 * carry;
    }
    int first = 0;
    while (first < WORK && !work[first])
    {
        ++first;
    }
    *a = (decimal){0};
    if (first == WORK)
    {
        return 1;
    }
    a->sign = sign;
    a->exponent = power - first;
    int guard = 0, sticky = 0;
    for (int i = first; i < WORK; ++i)
    {
        if (i - first < DEC_DIGITS)
        {
            a->digit[i - first] = work[i];
        }
        else if (i - first == DEC_DIGITS)
        {
            guard = work[i];
        }
        else
        {
            sticky |= work[i];
        }
    }
    return rounded(a, DEC_DIGITS, guard, sticky);
}

/* For remainder stop at the units of the quotient, even for a very large quotient. */
static int divide(decimal* a, const decimal* b, int remainder_only)
{
    int power = a->exponent - b->exponent;
    if (remainder_only && power < 0)
    {
        return 1;
    }
    unsigned char rem[DEC_DIGITS + 1] = {0};
    memcpy(rem + 1, a->digit, DEC_DIGITS);
    int work[WORK] = {0};
    int last = remainder_only ? power : DEC_DIGITS + 1;
    for (int i = 0;; ++i)
    {
        int digit = 0;
        while (rem[0] || memcmp(rem + 1, b->digit, DEC_DIGITS) >= 0)
        {
            int borrow = 0;
            for (int j = DEC_DIGITS; j; --j)
            {
                int d = rem[j] - b->digit[j - 1] - borrow;
                borrow = d < 0;
                rem[j] = d + 10 * borrow;
            }
            rem[0] -= borrow;
            ++digit;
        }
        if (!remainder_only)
        {
            work[i] = digit;
        }
        if (i == last)
        {
            break;
        }
        memmove(rem, rem + 1, DEC_DIGITS);
        rem[DEC_DIGITS] = 0;
    }
    for (int i = 0; i < DEC_DIGITS; ++i)
    {
        if (remainder_only)
        {
            work[i] = rem[i + 1];
        }
        else
        {
            work[WORK - 1] |= rem[i + 1] != 0;
        }
    }
    return remainder_only ? normalize(a, a->sign, b->exponent, work) : normalize(a, a->sign * b->sign, power, work);
}

int dec_binary(decimal* a, char op, const decimal* b)
{
    if (op == '/' || op == '%')
    {
        return b->sign && (!a->sign || divide(a, b, op == '%'));
    }
    int work[WORK] = {0};
    if (op == '*')
    {
        for (int i = 0; i < DEC_DIGITS; ++i)
        {
            for (int j = 0; j < DEC_DIGITS; ++j)
            {
                work[i + j + 1] += a->digit[i] * b->digit[j];
            }
        }
        return normalize(a, a->sign * b->sign, a->exponent + b->exponent + 1, work);
    }
    decimal small = *b;
    if (op == '-')
    {
        small.sign = -small.sign;
    }
    if (!a->sign
        || (small.sign
            && (a->exponent < small.exponent
                || (a->exponent == small.exponent && memcmp(a->digit, small.digit, DEC_DIGITS) < 0))))
    {
        decimal swap = *a;
        *a = small;
        small = swap;
    }
    int offset = a->exponent - small.exponent;
    if (!small.sign || offset > DEC_DIGITS + 1)
    {
        return 1;
    }
    for (int i = 0; i < DEC_DIGITS; ++i)
    {
        work[i + 1] += a->digit[i];
        work[i + 1 + offset] += a->sign * small.sign * small.digit[i];
    }
    return normalize(a, a->sign, a->exponent + 1, work);
}
