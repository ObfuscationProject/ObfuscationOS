#include "session.h"
#include <errno.h>
#include <string.h>

/* okcrt has no strnlen. */
static size_t bounded_length(const char *text, size_t capacity)
{
    size_t n = 0;
    while (n < capacity && text[n]) ++n;
    return n;
}

static int number(const char *text, size_t size, uint64_t limit, uint64_t *value)
{
    uint64_t result = 0;
    if (!size || size > 10 || (size > 1 && text[0] == '0')) return -1;
    for (size_t i = 0; i < size; ++i) {
        if (text[i] < '0' || text[i] > '9') return -1;
        result = result * 10 + (uint64_t)(text[i] - '0');
    }
    if (result > limit) return -1;
    *value = result;
    return 0;
}

static int token(const char *text, size_t size, int error_code)
{
    if (!size) return 0;
    for (size_t i = 0; i < size; ++i) {
        char c = text[i];
        int ok = (c >= 'a' && c <= 'z') || c == '-' || (!error_code && ((c >= '0' && c <= '9') || c == '_'));
        if (!ok) return 0;
    }
    return 1;
}

int ss_parse(const char *line, size_t size, struct ss_message *m)
{
    static const char prefix[] = "OKSESS1 ";
    static const struct { const char *word; enum ss_kind kind; const char *key; } forms[] = {
        {"CREATE", SS_CREATE, "tty="}, {"LIST", SS_LIST, 0}, {"ACTIVATE", SS_ACTIVATE, "id="},
        {"TERMINATE", SS_TERMINATE, "id="}, {"CREATED", SS_CREATED, "id="}, {"OK", SS_OK, 0},
        {"ERROR", SS_ERROR, "code="},
    };
    memset(m, 0, sizeof(*m));
    if (size < sizeof(prefix) || size > SS_LINE || line[size - 1] != '\n' || memcmp(line, prefix, sizeof(prefix) - 1))
        return -1;
    for (size_t i = 0; i + 1 < size; ++i)
        if ((unsigned char)line[i] < 32 || (unsigned char)line[i] > 126) return -1;
    const char *rest = line + sizeof(prefix) - 1;
    size_t length = size - 1 - (sizeof(prefix) - 1);
    for (size_t f = 0; f < sizeof(forms) / sizeof(forms[0]); ++f) {
        size_t w = strlen(forms[f].word);
        if (length < w || memcmp(rest, forms[f].word, w)) continue;
        if (!forms[f].key) {
            if (length != w) continue;
            m->kind = forms[f].kind;
            return 0;
        }
        size_t k = strlen(forms[f].key);
        if (length < w + 1 + k || rest[w] != ' ' || memcmp(rest + w + 1, forms[f].key, k)) continue;
        const char *value = rest + w + 1 + k;
        size_t n = length - w - 1 - k;
        if (forms[f].kind == SS_CREATE || forms[f].kind == SS_ERROR) {
            if (n >= (forms[f].kind == SS_CREATE ? SS_TTY : sizeof(m->text)) ||
                !token(value, n, forms[f].kind == SS_ERROR)) return -1;
            memcpy(m->text, value, n);
        } else if (number(value, n, UINT32_MAX, &m->id) || !m->id) {
            return -1;
        }
        m->kind = forms[f].kind;
        return 0;
    }
    return -1;
}

size_t ss_encode(const struct ss_message *m, char *out, size_t capacity)
{
    static const char *words[] = {0, "CREATE tty=", "LIST", "ACTIVATE id=", "TERMINATE id=", "CREATED id=", "OK",
                                  "ERROR code="};
    if (m->kind <= SS_INVALID || m->kind > SS_ERROR || capacity < SS_LINE + 1) return 0;
    size_t size = 0;
    const char *parts[2] = {"OKSESS1 ", words[m->kind]};
    for (int i = 0; i < 2; ++i) {
        size_t n = strlen(parts[i]);
        memcpy(out + size, parts[i], n);
        size += n;
    }
    if (m->kind == SS_CREATE || m->kind == SS_ERROR) {
        size_t n = bounded_length(m->text, sizeof(m->text));
        if (n >= sizeof(m->text) || size + n + 1 > SS_LINE) return 0;
        memcpy(out + size, m->text, n);
        size += n;
    } else if (m->kind == SS_ACTIVATE || m->kind == SS_TERMINATE || m->kind == SS_CREATED) {
        char digits[12];
        unsigned count = 0;
        uint64_t v = m->id;
        do { digits[count++] = (char)('0' + v % 10); v /= 10; } while (v && count < sizeof(digits));
        while (count) out[size++] = digits[--count];
    }
    out[size++] = '\n';
    out[size] = 0;
    struct ss_message check;
    return ss_parse(out, size, &check) ? 0 : size;
}

void ss_init(struct ss_table *table) { memset(table, 0, sizeof(*table)); }

struct ss_session *ss_find(struct ss_table *table, uint32_t id)
{
    for (unsigned i = 0; id && i < SS_SESSIONS; ++i)
        if (table->sessions[i].id == id) return &table->sessions[i];
    return 0;
}

struct ss_session *ss_find_sid(struct ss_table *table, int32_t sid)
{
    for (unsigned i = 0; sid > 0 && i < SS_SESSIONS; ++i)
        if (table->sessions[i].id && table->sessions[i].sid == sid) return &table->sessions[i];
    return 0;
}

struct ss_session *ss_create(struct ss_table *table, uint32_t uid, uint32_t gid, int32_t leader, int32_t sid,
                             const char *tty)
{
    size_t n = bounded_length(tty, SS_TTY);
    if (leader <= 0 || sid <= 0 || !n || n >= SS_TTY || !token(tty, n, 0)) { errno = EINVAL; return 0; }
    if (ss_find_sid(table, sid)) { errno = EEXIST; return 0; }
    for (unsigned i = 0; i < SS_SESSIONS; ++i) {
        struct ss_session *s = &table->sessions[i];
        if (s->id) continue;
        memset(s, 0, sizeof(*s));
        s->id = ++table->next_id;
        s->uid = uid;
        s->gid = gid;
        s->leader = leader;
        s->sid = sid;
        memcpy(s->tty, tty, n);
        return s;
    }
    errno = EBUSY;
    return 0;
}

int ss_remove(struct ss_table *table, struct ss_session *session)
{
    uint32_t uid = session->uid;
    if (table->active == session->id) table->active = 0;
    memset(session, 0, sizeof(*session));
    for (unsigned i = 0; i < SS_SESSIONS; ++i)
        if (table->sessions[i].id && table->sessions[i].uid == uid) return 0;
    return 1;
}

unsigned ss_count(const struct ss_table *table)
{
    unsigned n = 0;
    for (unsigned i = 0; i < SS_SESSIONS; ++i) n += table->sessions[i].id != 0;
    return n;
}
