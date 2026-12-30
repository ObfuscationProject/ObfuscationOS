#include "evaluate.h"

#include "gui.h"

#include <errno.h>

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct parser
{
    const char* at;
    int base, degrees;
    const calc_value* ans;
    calc_error error;
};

static const char pi[] = "3.14159265358979323846264338327950288420";
static const decimal one = {.sign = 1, .digit = {1}};

static decimal constant(const char* text)
{
    decimal value;
    dec_read(&value, &text);
    return value;
}

static double real(struct parser* p, const decimal* a)
{
    char text[DEC_SPACE];
    dec_print(a, text);
    errno = 0;
    double x = strtod(text, NULL);
    if (errno || !isfinite(x))
    {
        p->error = CALC_RANGE;
    }
    return x;
}

static void approximate(struct parser* p, decimal* a, double x)
{
    if (!isfinite(x) || (x && fabs(x) < 1e-307))
    {
        p->error = CALC_RANGE;
        return;
    }
    char buf[DEC_SPACE];
    snprintf(buf, sizeof(buf), "%.15g", fabs(x));
    *a = constant(buf);
    if (x < 0)
    {
        a->sign = -a->sign;
    }
}

static int integral(const decimal* a)
{
    for (int i = a->exponent + 1; i < DEC_DIGITS; ++i)
    {
        if (i < 0 || a->digit[i])
        {
            return 0;
        }
    }
    return 1;
}

static void power(struct parser* p, decimal* a, const decimal* b)
{
    if (!a->sign && b->sign <= 0)
    {
        p->error = b->sign ? CALC_ZERO : CALC_DOMAIN;
        return;
    }
    if (integral(b))
    {
        if (b->exponent > 8)
        {
            p->error = CALC_RANGE;
            return;
        }
        int n = 0;
        for (int i = 0; i <= b->exponent; ++i)
        {
            n = n * 10 + b->digit[i];
        }
        decimal factor = *a;
        *a = one;
        while (n)
        {
            if ((n % 2 && !dec_binary(a, '*', &factor)) || (n > 1 && !dec_binary(&factor, '*', &factor)))
            {
                p->error = CALC_RANGE;
                return;
            }
            n /= 2;
        }
        if (b->sign < 0)
        {
            decimal divisor = *a;
            *a = one;
            if (!dec_binary(a, '/', &divisor))
            {
                p->error = CALC_RANGE;
            }
        }
        return;
    }
    if (a->sign < 0)
    {
        p->error = CALC_DOMAIN;
        return;
    }
    double x = real(p, a), y = real(p, b);
    if (!p->error)
    {
        double z = pow(x, y);
        if (!z && x)
        {
            p->error = CALC_RANGE;
            return;
        }
        approximate(p, a, z);
    }
}

static void trig(struct parser* p, const char* name, decimal* a, double radian)
{
    if (!p->degrees && a->exponent > 12)
    {
        p->error = CALC_RANGE;
        return;
    }
    /* Reduce to the nearest quarter turn before converting small differences to double. */
    decimal quarter = constant(p->degrees ? "90" : pi);
    decimal two = constant("2");
    if (!p->degrees)
    {
        dec_binary(&quarter, '/', &two);
    }
    decimal circle = constant("4");
    dec_binary(&circle, '*', &quarter);
    if (!dec_binary(a, '%', &circle))
    {
        p->error = CALC_RANGE;
        return;
    }
    int sign = a->sign < 0 ? -1 : 1;
    a->sign *= sign;
    decimal half = quarter;
    dec_binary(&half, '/', &two);
    int turns = 0;
    while (a->sign > 0
           && (a->exponent > half.exponent
               || (a->exponent == half.exponent && memcmp(a->digit, half.digit, DEC_DIGITS) > 0)))
    {
        dec_binary(a, '-', &quarter);
        ++turns;
    }
    double x = real(p, a);
    if (p->error)
    {
        return;
    }
    if (p->degrees)
    {
        x *= radian;
    }
    if (!strcmp(name, "tan"))
    {
        if (turns % 2 && fabs(x) < 1e-15)
        {
            p->error = CALC_DOMAIN;
            return;
        }
        approximate(p, a, sign * (turns % 2 ? -1 / tan(x) : tan(x)));
        return;
    }
    if (!strcmp(name, "cos"))
    {
        ++turns;
        sign = 1;
    }
    approximate(p, a, (turns & 2 ? -sign : sign) * (turns % 2 ? cos(x) : sin(x)));
}

/* Two Newton steps take the double's 15 digits past the 40 of a decimal. */
static void root(struct parser* p, decimal* a)
{
    if (a->sign < 0)
    {
        p->error = CALC_DOMAIN;
        return;
    }
    /* Keep the double seed near one, even at the decimal exponent limits. */
    int scale = a->exponent / 2;
    a->exponent -= 2 * scale;
    const decimal square = *a, half = constant("0.5");
    approximate(p, a, sqrt(real(p, a)));
    for (int step = 0; step < 2 && a->sign && !p->error; ++step)
    {
        decimal other = square;
        if (!dec_binary(&other, '/', a) || !dec_binary(a, '+', &other) || !dec_binary(a, '*', &half))
        {
            p->error = CALC_RANGE;
        }
    }
    a->exponent += scale;
}

static void function(struct parser* p, const char* name, decimal* a)
{
    static const char* const names[] = {"sqrt", "sin", "cos", "tan", "asin", "acos", "atan", "ln", "log"};
    size_t known = 0;
    while (known < sizeof(names) / sizeof(names[0]) && strcmp(name, names[known]))
    {
        ++known;
    }
    if (known == sizeof(names) / sizeof(names[0]))
    {
        p->error = CALC_SYNTAX;
        return;
    }
    double radian = acos(-1.0) / 180;
    if (!strcmp(name, "sin") || !strcmp(name, "cos") || !strcmp(name, "tan"))
    {
        trig(p, name, a, radian);
        return;
    }
    if (!strcmp(name, "sqrt"))
    {
        root(p, a);
        return;
    }
    double x = real(p, a);
    if (p->error)
    {
        return;
    }
    double result;
    if ((!strcmp(name, "ln") || !strcmp(name, "log")) && x > 0)
    {
        if (x >= 0.5 && x <= 1.5)
        {
            decimal delta = *a;
            dec_binary(&delta, '-', &one);
            result = log1p(real(p, &delta));
            if (!strcmp(name, "log"))
            {
                result /= log(10.0);
            }
        }
        else
        {
            result = !strcmp(name, "ln") ? log(x) : log10(x);
        }
    }
    else if (
        !strcmp(name, "atan")
        || ((!strcmp(name, "asin") || !strcmp(name, "acos"))
            && (a->exponent < 0 || (a->exponent == 0 && memcmp(a->digit, one.digit, DEC_DIGITS) <= 0)))
    )
    {
        if (!strcmp(name, "acos") && x > 0.5)
        {
            decimal delta = one;
            dec_binary(&delta, '-', a);
            result = 2 * asin(sqrt(real(p, &delta) / 2));
        }
        else if (!strcmp(name, "asin") && fabs(x) > 0.5)
        {
            /* Near 1 a double has lost the distance to 1, which decides the angle. */
            decimal delta = one, size = *a;
            size.sign = 1;
            dec_binary(&delta, '-', &size);
            result = copysign(acos(0.0) - 2 * asin(sqrt(real(p, &delta) / 2)), x);
        }
        else
        {
            result = !strcmp(name, "atan") ? atan(x) : !strcmp(name, "asin") ? asin(x) : acos(x);
        }
        if (p->degrees)
        {
            result /= radian;
        }
    }
    else
    {
        p->error = CALC_DOMAIN;
        return;
    }
    approximate(p, a, result);
}

static void skip(struct parser* p)
{
    while (isspace((unsigned char)*p->at))
    {
        ++p->at;
    }
}

static int take(struct parser* p, const char* word)
{
    size_t length = strlen(word);
    if (strncmp(p->at, word, length))
    {
        return 0;
    }
    p->at += length;
    return 1;
}

static uint64_t integer(struct parser* p)
{
    int base = p->base;
    if (take(p, "0x"))
    {
        base = 16;
    }
    else if (take(p, "0o"))
    {
        base = 8;
    }
    else if (base != 16 && take(p, "0b"))
    {
        base = 2;
    }
    const char* start = p->at;
    uint64_t n = 0;
    while (isxdigit((unsigned char)*p->at))
    {
        int ch = *p->at++;
        int digit = ch <= '9' ? ch - '0' : ch - 'a' + 10;
        if (digit >= base || n > (UINT64_MAX - digit) / base)
        {
            p->error = CALC_NUMBER;
            return 0;
        }
        n = n * base + digit;
    }
    if (start == p->at)
    {
        p->error = *p->at ? CALC_NUMBER : CALC_INCOMPLETE;
    }
    return n;
}

static calc_value expression(struct parser* p, int minimum, int depth);

static calc_value atom(struct parser* p, int depth)
{
    calc_value v = {0};
    skip(p);
    if (!*p->at)
    {
        p->error = CALC_INCOMPLETE;
    }
    else if (*p->at == '+' || *p->at == '-' || (p->base && (*p->at == '~' || !strncmp(p->at, "not", 3))))
    {
        char op = *p->at;
        p->at += op == 'n' ? 3 : 1;
        v = expression(p, 7, depth + 1);
        if (op == '-' && !p->base)
        {
            v.number.sign = -v.number.sign;
        }
        else if (op != '+')
        {
            v.word = op == '-' ? -v.word : ~v.word;
        }
    }
    else if (take(p, "ans"))
    {
        if (!p->ans)
        {
            p->error = CALC_NO_ANS;
        }
        else
        {
            v = *p->ans;
        }
    }
    else if (*p->at == '(' || (!p->base && isalpha((unsigned char)*p->at)))
    {
        char name[8] = {0};
        size_t n = 0;
        while (isalpha((unsigned char)*p->at) && n + 1 < sizeof(name))
        {
            name[n++] = *p->at++;
        }
        if (!strcmp(name, "pi") || !strcmp(name, "e"))
        {
            v.number = constant(name[0] == 'p' ? pi : "2.718281828459045235360287471352662497757");
            return v;
        }
        skip(p);
        if (!take(p, "("))
        {
            p->error = *p->at ? CALC_SYNTAX : CALC_INCOMPLETE;
            return v;
        }
        v = expression(p, 1, depth + 1);
        skip(p);
        if (!p->error && !take(p, ")"))
        {
            p->error = *p->at ? CALC_SYNTAX : CALC_INCOMPLETE;
        }
        if (!p->error && n)
        {
            function(p, name, &v.number);
        }
    }
    else if (p->base)
    {
        v.word = integer(p);
    }
    else if (!dec_read(&v.number, &p->at))
    {
        p->error = CALC_NUMBER;
    }
    return v;
}

static uint64_t combine(struct parser* p, uint64_t x, char op, uint64_t y)
{
    if ((op == '<' || op == '>') && y >= 64)
    {
        p->error = CALC_SHIFT;
        return 0;
    }
    switch (op)
    {
        case '|':
            return x | y;
        case '&':
            return x & y;
        case '^':
            return x ^ y;
        case '<':
            return x << y;
        case '>':
            return x >> y;
        case '+':
            return x + y;
        case '-':
            return x - y;
        case '*':
            return x * y;
        case '/':
            return x / y;
        default:
            return x % y;
    }
}

static calc_value expression(struct parser* p, int minimum, int depth)
{
    static const struct
    {
        const char* token;
        char op;
        int priority;
    } operators[] = {
        {"|", '|', 1},
        {"or", '|', 1},
        {"xor", '^', 2},
        {"&", '&', 3},
        {"and", '&', 3},
        {"<<", '<', 4},
        {">>", '>', 4},
        {"+", '+', 5},
        {"-", '-', 5},
        {"*", '*', 6},
        {"/", '/', 6},
        {"%", '%', 6},
        {"^", '^', 8}
    };

    if (depth > 64)
    {
        p->error = CALC_DEPTH;
        return (calc_value){0};
    }
    calc_value left = atom(p, depth);
    while (!p->error)
    {
        skip(p);
        char op = 0;
        int priority = 0;
        for (size_t i = 0; i < sizeof(operators) / sizeof(*operators); ++i)
        {
            int rank = operators[i].priority;
            if (rank < 5 && !p->base)
            {
                continue;
            }
            if (rank == 8 && p->base)
            {
                rank = 2;
            }
            if (rank >= minimum && take(p, operators[i].token))
            {
                op = operators[i].op;
                priority = rank;
                break;
            }
        }
        if (!op)
        {
            break;
        }
        calc_value right = expression(p, priority + (priority != 8), depth + 1);
        if (p->error)
        {
            break;
        }
        if ((op == '/' || op == '%') && !(p->base ? right.word : right.number.sign != 0))
        {
            p->error = CALC_ZERO;
        }
        else if (p->base)
        {
            left.word = combine(p, left.word, op, right.word);
        }
        else if (op == '^')
        {
            power(p, &left.number, &right.number);
        }
        else if (!dec_binary(&left.number, op, &right.number))
        {
            p->error = CALC_RANGE;
        }
    }
    return left;
}

uint32_t calc_ascii(uint32_t c)
{
    if (c >= 0xff01 && c <= 0xff5e)
    {
        c -= 0xfee0;
    }
    if (c == 0x2212)
    {
        c = '-';
    }
    if (c == 0xd7)
    {
        c = '*';
    }
    if (c == 0xf7)
    {
        c = '/';
    }
    if (c == 0x3000)
    {
        c = ' ';
    }
    return c;
}

calc_error calc_evaluate(const char* text, int base, int degrees, const calc_value* ans, calc_value* out)
{
    char line[GUI_ENTRY_LIMIT + 1];
    size_t length = strlen(text), used = 0;
    if (length > GUI_ENTRY_LIMIT)
    {
        return CALC_LENGTH;
    }
    while (length)
    {
        uint32_t c;
        size_t n = gui_utf8_next(text, length, &c);
        text += n;
        length -= n;
        c = calc_ascii(c);
        if (c > 127 || !n)
        {
            return CALC_SYNTAX;
        }
        line[used++] = tolower((int)c);
    }
    line[used] = 0;
    struct parser p = {.at = line, .base = base, .degrees = degrees, .ans = ans};
    calc_value result = expression(&p, 1, 0);
    if (p.error)
    {
        return p.error;
    }
    if (*p.at)
    {
        return CALC_SYNTAX;
    }
    if (!base && !dec_round(&result.number))
    {
        return CALC_RANGE;
    }
    *out = result;
    return CALC_OK;
}

void calc_format(calc_value value, int base, int group, char out[CALC_SPACE])
{
    char digits[CALC_SPACE];
    if (!base)
    {
        dec_print(&value.number, digits);
    }
    else
    {
        char reverse[64];
        int n = 0;
        do
        {
            reverse[n++] = "0123456789ABCDEF"[value.word % base];
            value.word /= base;
        } while (value.word);
        for (int i = 0; i < n; ++i)
        {
            digits[i] = reverse[n - 1 - i];
        }
        digits[n] = 0;
    }
    int end = strcspn(digits, ".e");
    for (int i = 0; digits[i]; ++i)
    {
        if (group && (!base || base == 10) && i > (digits[0] == '-') && i < end && (end - i) % 3 == 0)
        {
            *out++ = ',';
        }
        *out++ = digits[i];
    }
    *out = 0;
}
