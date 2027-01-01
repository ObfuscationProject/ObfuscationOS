/* Each tag keeps the token and the state entering the next byte. */
#include "syntax.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Never restart halfway through an escape or a multi-byte delimiter. */
#define CONTINUES 8

enum state
{
    START,
    CODE,
    BLOCK,
    SINGLE,
    DOUBLE,
    TRIPLE_SINGLE,
    TRIPLE_DOUBLE,
    LUA_BLOCK,
    FENCE,
    REST,
    HEADER,
    INLINE,
    VALUE,
    LUA_STRING
};

enum language syntax_language(const char* path)
{
    static const struct
    {
        const char* ext;
        enum language language;
    } extensions[] = {
        {"c", C_SOURCE},
        {"h", C_SOURCE},
        {"cc", CPP},
        {"cpp", CPP},
        {"cxx", CPP},
        {"hpp", CPP},
        {"hh", CPP},
        {"hxx", CPP},
        {"py", PYTHON},
        {"sh", SHELL},
        {"bash", SHELL},
        {"zsh", SHELL},
        {"lua", LUA},
        {"json", JSON_DATA},
        {"md", MARKDOWN},
        {"markdown", MARKDOWN},
        {"ini", INI},
        {"cfg", INI},
        {"conf", INI}
    };

    const char* dot = strrchr(path, '.');
    if (dot)
    {
        for (size_t i = 0; i < sizeof(extensions) / sizeof(*extensions); ++i)
        {
            if (!strcasecmp(dot + 1, extensions[i].ext))
            {
                return extensions[i].language;
            }
        }
    }
    return PLAIN;
}

const char* syntax_comment(enum language language)
{
    switch (language)
    {
        case CPP:
        case C_SOURCE:
            return "//";
        case LUA:
            return "--";
        case INI:
            return ";";
        case MARKDOWN:
            return "<!--";
        case JSON_DATA:
            return NULL;
        default:
            return "#";
    }
}

static int digit(char c)
{
    return c >= '0' && c <= '9';
}

static int letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int keyword(enum language lang, const char* text, size_t n)
{
    static const char* words[] = {
        "",
        " auto break case char const continue default do double else enum extern float for goto if inline int long "
        "register restrict return short signed sizeof static struct switch typedef union unsigned void volatile while "
        "bool true false NULL ",
        " alignas alignof auto bool break case catch char class concept const consteval constexpr constinit continue "
        "co_await co_return co_yield decltype default delete do double "
        "else enum explicit extern false float for friend if inline int long namespace new noexcept nullptr operator "
        "override private protected public requires return short signed sizeof static struct switch template this "
        "throw true try typedef typename union unsigned using virtual void volatile while ",
        " and as assert async await break class continue def del elif else except False finally for from global if "
        "import in is lambda None nonlocal not or pass raise return True try while with yield ",
        " case do done elif else esac export fi for function if in local return then until while echo exit ",
        " and break do else elseif end false for function goto if in local nil not or repeat return then true until "
        "while ",
        " true false null ",
        "",
        " true false yes no on off "
    };
    if (n > 12)
    {
        return 0;
    }
    char word[15] = " ";
    memcpy(word + 1, text, n);
    word[n + 1] = ' ';
    word[n + 2] = 0;
    return strstr(words[lang], word) != NULL;
}

/* Stop at token boundaries so the next slice can use the preceding state. */
void syntax_step(syntax* s, const char* text, size_t length)
{
    s->scanned = s->lines = 0;
    if (!s->tags || s->next >= length)
    {
        return;
    }
    size_t start = s->next, changed = s->through;
    enum language lang = s->language;
    int c_family = lang == C_SOURCE || lang == CPP;
    int state = start ? s->tags[start - 1] >> 4 : START;
    s->lines = 1;
    size_t i = start;
    for (; i < length;)
    {
        char c = text[i], next = i + 1 < length ? text[i + 1] : 0;
        size_t n = 1;
        enum token tag = NORMAL;
        int old = state;
        if (c == '\n')
        {
            if (state != BLOCK && state != TRIPLE_SINGLE && state != TRIPLE_DOUBLE && state != FENCE
                && state != LUA_BLOCK && state != LUA_STRING
                && !(lang == SHELL && (state == SINGLE || state == DOUBLE)))
            {
                state = START;
            }
        }
        else if (state == REST || state == HEADER)
        {
            tag = state == REST ? COMMENT : HEADING;
        }
        else if (state == BLOCK || state == LUA_BLOCK || state == LUA_STRING)
        {
            tag = state == LUA_STRING ? STRING_LITERAL : COMMENT;
            if ((state == BLOCK && c == '*' && next == '/') || (state != BLOCK && c == ']' && next == ']'))
            {
                n = 2;
                state = CODE;
            }
        }
        else if (
            state == SINGLE || state == DOUBLE || state == INLINE || state == TRIPLE_SINGLE || state == TRIPLE_DOUBLE
        )
        {
            tag = STRING_LITERAL;
            char quote = state == INLINE ? 96 : state == SINGLE || state == TRIPLE_SINGLE ? 39 : '"';
            if (c == '\\' && next && next != '\n' && !(lang == SHELL && state == SINGLE))
            {
                n = 2;
            }
            else if (c == quote)
            {
                if (state != TRIPLE_SINGLE && state != TRIPLE_DOUBLE)
                {
                    state = CODE;
                }
                else if (next == c && i + 2 < length && text[i + 2] == c)
                {
                    n = 3;
                    state = CODE;
                }
            }
        }
        else if (lang == MARKDOWN)
        {
            if (c == 96 && next == c && i + 2 < length && text[i + 2] == c)
            {
                n = 3;
                state = state == FENCE ? CODE : FENCE;
                tag = HEADING;
            }
            else if (state == FENCE)
            {
                tag = STRING_LITERAL;
            }
            else if (state == START && c == '#')
            {
                state = HEADER;
                tag = HEADING;
            }
            else if (c == 96)
            {
                state = INLINE;
                tag = STRING_LITERAL;
            }
            else if (c == '*' || c == '[' || c == ']')
            {
                tag = KEYWORD;
            }
            else if (c != ' ' && c != '\t')
            {
                state = CODE;
            }
        }
        else if (c == ' ' || c == '\t')
        {
        }
        else if (
            (c_family && c == '/' && next == '*')
            || (lang == LUA && c == '-' && i + 4 <= length && !memcmp(text + i, "--[[", 4))
        )
        {
            state = c_family ? BLOCK : LUA_BLOCK;
            n = c_family ? 2 : 4;
            tag = COMMENT;
        }
        else if (
            (c_family && c == '/' && next == '/') || (lang == LUA && c == '-' && next == '-')
            || ((lang == PYTHON || lang == SHELL || lang == INI) && c == '#') || (lang == INI && c == ';')
        )
        {
            state = REST;
            tag = COMMENT;
        }
        else if ((c_family && c == '#' && state == START) || (lang == INI && c == '[' && state == START))
        {
            state = HEADER;
            tag = HEADING;
        }
        else if (lang == INI && state == START)
        {
            if (c == '=' || c == ':')
            {
                state = VALUE;
            }
            else
            {
                tag = PROPERTY;
            }
        }
        else if (c == '"' || (c == 39 && lang != JSON_DATA))
        {
            tag = STRING_LITERAL;
            state = c == 39 ? SINGLE : DOUBLE;
            if (lang == PYTHON && next == c && i + 2 < length && text[i + 2] == c)
            {
                state = c == 39 ? TRIPLE_SINGLE : TRIPLE_DOUBLE;
                n = 3;
            }
        }
        else if (lang == LUA && c == '[' && next == '[')
        {
            state = LUA_STRING;
            tag = STRING_LITERAL;
            n = 2;
        }
        else if (lang == SHELL && c == '$')
        {
            state = CODE;
            tag = PROPERTY;
            while (n < 256 && i + n < length && (letter(text[i + n]) || digit(text[i + n])))
            {
                ++n;
            }
        }
        else if (letter(c) || digit(c))
        {
            state = CODE;
            while (n < 256 && i + n < length
                   && (letter(text[i + n]) || digit(text[i + n]) || (digit(c) && text[i + n] == '.')))
            {
                ++n;
            }
            if (digit(c))
            {
                tag = NUMBER;
            }
            else if (keyword(lang, text + i, n))
            {
                tag = KEYWORD;
            }
        }
        else
        {
            state = CODE;
        }
        if (s->scanned + n > 65536)
        {
            break;
        }
        unsigned char value = (unsigned char)((state << 4) | tag);
        int stable = i >= changed && s->tags[i + n - 1] == value;
        if (n > 1)
        {
            memset(s->tags + i, n < 256 ? value | CONTINUES : value, n - 1);
        }
        s->tags[i + n - 1] = value;
        i += n;
        s->scanned += n;
        if (stable && (c == '\n' || (i > changed + 256 && old == state)))
        {
            i = length;
            break;
        }
        if (c == '\n' && i < length)
        {
            ++s->lines;
        }
    }
    s->next = i;
}

void syntax_change(syntax* s, const char* text, size_t length, size_t at, size_t removed, size_t inserted)
{
    s->lines = s->scanned = 0;
    if (s->language == PLAIN || !length)
    {
        s->next = s->through = 0;
        return;
    }
    if (length > s->capacity)
    {
        size_t capacity = length + 4096;
        uint8_t* tags = realloc(s->tags, capacity);
        if (!tags)
        {
            free(s->tags);
            *s = (syntax){0};
            return;
        }
        s->tags = tags;
        s->capacity = capacity;
    }
    if (length > at + inserted)
    {
        memmove(s->tags + at + inserted, s->tags + at + removed, length - at - inserted);
    }
    /* An edit can interrupt an earlier pass. Neither a matching newline
     * before the old frontier nor a later edit may hide unfinished text. */
    size_t through = at + inserted;
    if (s->next < length - inserted + removed)
    {
        size_t end = s->next > s->through ? s->next : s->through;
        if (end > at + removed)
        {
            through = end - removed + inserted;
        }
    }
    size_t start = at < s->next ? at : s->next;
    while (start && text[start - 1] != '\n' && at - start < 1024)
    {
        --start;
    }
    while (start && (s->tags[start - 1] & CONTINUES))
    {
        --start;
    }
    s->next = start;
    s->through = through;
    syntax_step(s, text, length);
}

void syntax_reset(syntax* s, const char* path, const char* text, size_t length)
{
    free(s->tags);
    *s = (syntax){.language = syntax_language(path)};
    syntax_change(s, text, length, 0, 0, length);
}

enum token syntax_at(const syntax* code, size_t at)
{
    return code->tags && at < code->next ? code->tags[at] & (CONTINUES - 1) : NORMAL;
}

size_t syntax_match(const syntax* code, const char* text, size_t length, size_t* at)
{
    const char* pairs = "()[]{}";
    const char* p = *at < length && text[*at] ? strchr(pairs, text[*at]) : NULL;
    if (!p && *at && text[*at - 1])
    {
        p = strchr(pairs, text[*at - 1]);
        if (p)
        {
            --*at;
        }
    }
    if (!p || (code->tags && *at >= code->next) || syntax_at(code, *at) == COMMENT
        || syntax_at(code, *at) == STRING_LITERAL)
    {
        return length;
    }
    int step = (p - pairs) % 2 ? -1 : 1;
    char stack[1024] = {p[step]};
    size_t depth = 1;
    size_t i = *at;
    for (size_t work = 0; work < 65536; ++work)
    {
        if ((step < 0 && !i) || (step > 0 && i + 1 >= length))
        {
            break;
        }
        i = step < 0 ? i - 1 : i + 1;
        if (code->tags && i >= code->next)
        {
            break;
        }
        if (syntax_at(code, i) == COMMENT || syntax_at(code, i) == STRING_LITERAL)
        {
            continue;
        }
        const char* bracket = text[i] ? strchr(pairs, text[i]) : NULL;
        if (!bracket)
        {
            continue;
        }
        if ((bracket - pairs) % 2 == (p - pairs) % 2)
        {
            if (depth == sizeof(stack))
            {
                break;
            }
            stack[depth++] = bracket[step];
        }
        else
        {
            if (stack[--depth] != *bracket)
            {
                break;
            }
            if (!depth)
            {
                return i;
            }
        }
    }
    return length;
}
