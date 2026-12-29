#ifndef OK_EDITOR_SYNTAX_H
#define OK_EDITOR_SYNTAX_H

#include <stddef.h>
#include <stdint.h>

enum language
{
    PLAIN,
    C_SOURCE,
    CPP,
    PYTHON,
    SHELL,
    LUA,
    JSON_DATA,
    MARKDOWN,
    INI
};

enum token
{
    NORMAL,
    KEYWORD,
    STRING_LITERAL,
    NUMBER,
    COMMENT,
    HEADING,
    PROPERTY
};

typedef struct syntax
{
    enum language language;
    uint8_t* tags;
    size_t capacity;
    size_t next, through; /* First unfinished token and end of the changed range. */
    size_t scanned, lines;
} syntax;

enum language syntax_language(const char* path);
void syntax_reset(syntax* code, const char* path, const char* text, size_t length);
void syntax_change(syntax* code, const char* text, size_t length, size_t at, size_t removed, size_t inserted);
void syntax_step(syntax* code, const char* text, size_t length);
enum token syntax_at(const syntax* code, size_t at);
const char* syntax_comment(enum language language);
size_t syntax_match(const syntax* code, const char* text, size_t length, size_t* at);

#endif
