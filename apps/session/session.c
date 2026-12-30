#include "session.h"

#include <errno.h>

#include <string.h>

/* okcrt has no strnlen. */
static size_t bounded_length(const char* text, size_t capacity)
{
    size_t n = 0;
    while (n < capacity && text[n])
    {
        ++n;
    }
    return n;
}

static int number(const char* text, size_t size, uint64_t limit, uint64_t* value)
{
    uint64_t result = 0;
    if (!size || size > 10 || (size > 1 && text[0] == '0'))
    {
        return -1;
    }
    for (size_t i = 0; i < size; ++i)
    {
        if (text[i] < '0' || text[i] > '9')
        {
            return -1;
        }
        result = result * 10 + (uint64_t)(text[i] - '0');
    }
    if (result > limit)
    {
        return -1;
    }
    *value = result;
    return 0;
}

static int token(const char* text, size_t size, int error_code)
{
    if (!size)
    {
        return 0;
    }
    for (size_t i = 0; i < size; ++i)
    {
        char c = text[i];
        int ok = (c >= 'a' && c <= 'z') || c == '-' || (!error_code && ((c >= '0' && c <= '9') || c == '_'));
        if (!ok)
        {
            return 0;
        }
    }
    return 1;
}

int ss_name_valid(const char* name, size_t size)
{
    if (!size || size >= SS_NAME || !((name[0] >= 'a' && name[0] <= 'z') || name[0] == '_'))
    {
        return 0;
    }
    for (size_t i = 1; i < size; ++i)
    {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
        {
            return 0;
        }
    }
    return 1;
}

static int secret(const char* text, size_t size, struct ss_message* m)
{
    if (!size || size % 2 || size / 2 > SS_SECRET)
    {
        return -1;
    }
    for (size_t i = 0; i < size; ++i)
    {
        char c = text[i];
        int value = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (value < 0)
        {
            return -1;
        }
        m->secret[i / 2] = (unsigned char)(m->secret[i / 2] << 4 | value);
    }
    m->secret_size = size / 2;
    return 0;
}

enum arguments
{
    ARG_NONE,
    ARG_TTY,
    ARG_ID,
    ARG_CODE,
    ARG_FAULT,
    ARG_USER_SECRET,
    ARG_ID_SECRET
};

static const struct form
{
    const char* word;
    enum ss_kind kind;
    enum arguments arguments;
} forms[] = {
    {"CREATE", SS_CREATE, ARG_TTY},
    {"LIST", SS_LIST, ARG_NONE},
    {"ACTIVATE", SS_ACTIVATE, ARG_ID},
    {"TERMINATE", SS_TERMINATE, ARG_ID},
    {"STATE", SS_STATE, ARG_NONE},
    {"USERS", SS_USERS, ARG_NONE},
    {"ENROLL", SS_ENROLL, ARG_USER_SECRET},
    {"ENROLL_LOGIN", SS_ENROLL_LOGIN, ARG_USER_SECRET},
    {"AUTHENTICATE", SS_AUTHENTICATE, ARG_USER_SECRET},
    {"APPEARANCE", SS_APPEARANCE, ARG_ID},
    {"LOCK", SS_LOCK, ARG_ID},
    {"UNLOCK", SS_UNLOCK, ARG_ID_SECRET},
    {"LOGOUT", SS_LOGOUT, ARG_ID},
    {"SHUTDOWN", SS_SHUTDOWN, ARG_NONE},
    {"REBOOT", SS_REBOOT, ARG_NONE},
    {"FAULT", SS_FAULT, ARG_FAULT},
    {"WATCH", SS_WATCH, ARG_NONE},
    {"CREATED", SS_CREATED, ARG_ID},
    {"OK", SS_OK, ARG_NONE},
    {"ERROR", SS_ERROR, ARG_CODE},
};

static const char prefix[] = "OKSESS1 ";

/* " KEY=VALUE" at *at; VALUE ends at a space or the end. */
static int field(const char* text, size_t size, size_t* at, const char* key, const char** value, size_t* length)
{
    size_t k = strlen(key), start = *at;
    if (size - start < k + 2 || text[start] != ' ' || memcmp(text + start + 1, key, k) || text[start + 1 + k] != '=')
    {
        return -1;
    }
    start += k + 2;
    size_t end = start;
    while (end < size && text[end] != ' ')
    {
        ++end;
    }
    *value = text + start;
    *length = end - start;
    *at = end;
    return 0;
}

static int arguments_of(const char* text, size_t size, size_t at, const struct form* form, struct ss_message* m)
{
    const char* value;
    size_t n;
    switch (form->arguments)
    {
        case ARG_NONE:
            break;
        case ARG_TTY:
            if (field(text, size, &at, "tty", &value, &n) || n >= SS_TTY || !token(value, n, 0))
            {
                return -1;
            }
            memcpy(m->text, value, n);
            break;
        case ARG_FAULT:
        {
            uint64_t signal;
            if (field(text, size, &at, "app", &value, &n) || n >= sizeof(m->text) || !token(value, n, 0))
            {
                return -1;
            }
            memcpy(m->text, value, n);
            if (strchr(m->text, '_') || field(text, size, &at, "signal", &value, &n) || number(value, n, 127, &signal)
                || !signal)
            {
                return -1;
            }
            m->signal = (unsigned)signal;
            break;
        }
        case ARG_CODE:
            if (field(text, size, &at, "code", &value, &n) || n >= sizeof(m->text) || !token(value, n, 1))
            {
                return -1;
            }
            memcpy(m->text, value, n);
            break;
        case ARG_USER_SECRET:
            if (field(text, size, &at, "user", &value, &n) || !ss_name_valid(value, n))
            {
                return -1;
            }
            memcpy(m->text, value, n);
            break;
        case ARG_ID:
        case ARG_ID_SECRET:
            if (field(text, size, &at, "id", &value, &n) || number(value, n, UINT32_MAX, &m->id) || !m->id)
            {
                return -1;
            }
            break;
    }
    if (form->kind == SS_APPEARANCE)
    {
        if (field(text, size, &at, "look", &value, &n) || n != SS_LOOK_SIZE - 1)
        {
            return -1;
        }
        memcpy(m->text, value, n);
        if (!ss_look_valid(m->text))
        {
            return -1;
        }
    }
    if ((form->arguments == ARG_USER_SECRET || form->arguments == ARG_ID_SECRET)
        && (field(text, size, &at, "secret", &value, &n) || secret(value, n, m)))
    {
        return -1;
    }
    if ((form->kind == SS_ENROLL || form->kind == SS_ENROLL_LOGIN) && at < size)
    {
        if (field(text, size, &at, "locale", &value, &n) || n != 2
            || (memcmp(value, "en", 2) && memcmp(value, "zh", 2)))
        {
            return -1;
        }
        memcpy(m->locale, value, n);
    }
    return at == size ? 0 : -1;
}

/* The request or reply word at the start of text, delimited by a space or the end. */
static const struct form* form_of(const char* text, size_t size)
{
    size_t n = 0;
    while (n < size && text[n] != ' ' && text[n] != '\n')
    {
        ++n;
    }
    for (size_t f = 0; f < sizeof(forms) / sizeof(forms[0]); ++f)
    {
        if (strlen(forms[f].word) == n && !memcmp(text, forms[f].word, n))
        {
            return &forms[f];
        }
    }
    return 0;
}

static size_t line_limit(const struct form* form)
{
    return form && (form->arguments == ARG_USER_SECRET || form->arguments == ARG_ID_SECRET) ? SS_SECRET_LINE : SS_LINE;
}

int ss_line(const char* buffer, size_t used)
{
    size_t length = 0;
    while (length < used && buffer[length] != '\n')
    {
        ++length;
    }
    if (length < used)
    {
        ++length;
    }
    else if (used < SS_LINE)
    {
        return 0;
    }
    const size_t start = sizeof(prefix) - 1;
    const struct form* form =
        length > start && !memcmp(buffer, prefix, start) ? form_of(buffer + start, length - start) : 0;
    const size_t limit = line_limit(form);
    if (buffer[length - 1] == '\n')
    {
        return length <= limit ? (int)length : -1;
    }
    return used < limit ? 0 : -1;
}

int ss_parse(const char* line, size_t size, struct ss_message* m)
{
    memset(m, 0, sizeof(*m));
    if (size < sizeof(prefix) || line[size - 1] != '\n' || memcmp(line, prefix, sizeof(prefix) - 1))
    {
        return -1;
    }
    for (size_t i = 0; i + 1 < size; ++i)
    {
        if ((unsigned char)line[i] < 32 || (unsigned char)line[i] > 126)
        {
            return -1;
        }
    }
    const char* text = line + sizeof(prefix) - 1;
    const size_t length = size - sizeof(prefix);
    const struct form* form = form_of(text, length);
    if (!form || size > line_limit(form) || arguments_of(text, length, strlen(form->word), form, m))
    {
        memset(m, 0, sizeof(*m)); /* a refused line may have carried a secret */
        return -1;
    }
    m->kind = form->kind;
    return 0;
}

size_t ss_encode(const struct ss_message* m, char* out, size_t capacity)
{
    const struct form* form = 0;
    for (size_t f = 0; f < sizeof(forms) / sizeof(forms[0]); ++f)
    {
        if (forms[f].kind == m->kind)
        {
            form = &forms[f];
        }
    }
    if (!form || line_limit(form) != SS_LINE || capacity < SS_LINE + 1)
    {
        return 0;
    }
    size_t size = 0;
    const char* parts[3] = {
        prefix,
        form->word,
        form->arguments == ARG_FAULT  ? " app="
        : form->arguments == ARG_TTY  ? " tty="
        : form->arguments == ARG_CODE ? " code="
        : form->arguments == ARG_ID   ? " id="
                                      : ""
    };
    for (int i = 0; i < 3; ++i)
    {
        size_t n = strlen(parts[i]);
        memcpy(out + size, parts[i], n);
        size += n;
    }
    if (form->arguments == ARG_TTY || form->arguments == ARG_CODE || form->arguments == ARG_FAULT)
    {
        size_t n = bounded_length(m->text, sizeof(m->text));
        if (n >= sizeof(m->text) || size + n + 1 > SS_LINE)
        {
            return 0;
        }
        memcpy(out + size, m->text, n);
        size += n;
    }
    if (form->arguments == ARG_FAULT)
    {
        memcpy(out + size, " signal=", 8);
        size += 8;
    }
    if (form->arguments == ARG_ID || form->arguments == ARG_FAULT)
    {
        char digits[12];
        unsigned count = 0;
        uint64_t v = form->arguments == ARG_FAULT ? m->signal : m->id;
        do
        {
            digits[count++] = (char)('0' + v % 10);
            v /= 10;
        } while (v && count < sizeof(digits));
        while (count)
        {
            out[size++] = digits[--count];
        }
    }
    if (m->kind == SS_APPEARANCE)
    {
        if (!ss_look_valid(m->text))
        {
            return 0;
        }
        memcpy(out + size, " look=", 6);
        size += 6;
        memcpy(out + size, m->text, SS_LOOK_SIZE - 1);
        size += SS_LOOK_SIZE - 1;
    }
    out[size++] = '\n';
    out[size] = 0;
    struct ss_message check;
    return ss_parse(out, size, &check) ? 0 : size;
}

void ss_init(struct ss_table* table)
{
    memset(table, 0, sizeof(*table));
}

struct ss_session* ss_find(struct ss_table* table, uint32_t id)
{
    for (unsigned i = 0; id && i < SS_SESSIONS; ++i)
    {
        if (table->sessions[i].id == id)
        {
            return &table->sessions[i];
        }
    }
    return 0;
}

struct ss_session* ss_find_sid(struct ss_table* table, int32_t sid)
{
    for (unsigned i = 0; sid > 0 && i < SS_SESSIONS; ++i)
    {
        if (table->sessions[i].id && table->sessions[i].sid == sid)
        {
            return &table->sessions[i];
        }
    }
    return 0;
}

struct ss_session* ss_find_graphical(struct ss_table* table)
{
    for (unsigned i = 0; i < SS_SESSIONS; ++i)
    {
        if (table->sessions[i].id && table->sessions[i].phase != SS_CONSOLE)
        {
            return &table->sessions[i];
        }
    }
    return 0;
}

uint32_t ss_reserve(struct ss_table* table)
{
    if (!++table->next_id)
    {
        ++table->next_id;
    }
    return table->next_id;
}

static struct ss_session* insert(struct ss_table* table, uint32_t uid, uint32_t gid, int32_t leader, int32_t sid)
{
    if (leader <= 0 || sid <= 0)
    {
        errno = EINVAL;
        return 0;
    }
    if (ss_find_sid(table, sid))
    {
        errno = EEXIST;
        return 0;
    }
    for (unsigned i = 0; i < SS_SESSIONS; ++i)
    {
        struct ss_session* s = &table->sessions[i];
        if (s->id)
        {
            continue;
        }
        memset(s, 0, sizeof(*s));
        s->uid = uid;
        s->gid = gid;
        s->leader = leader;
        s->sid = sid;
        return s;
    }
    errno = EBUSY;
    return 0;
}

struct ss_session* ss_create(
    struct ss_table* table,
    uint32_t uid,
    uint32_t gid,
    int32_t leader,
    int32_t sid,
    const char* tty
)
{
    size_t n = bounded_length(tty, SS_TTY);
    if (!n || n >= SS_TTY || !token(tty, n, 0))
    {
        errno = EINVAL;
        return 0;
    }
    struct ss_session* s = insert(table, uid, gid, leader, sid);
    if (!s)
    {
        return 0;
    }
    unsigned consoles = 0, owned = 0;
    for (unsigned i = 0; i < SS_SESSIONS; ++i)
    {
        const struct ss_session* other = &table->sessions[i];
        if (other->id && other->phase == SS_CONSOLE)
        {
            ++consoles;
            owned += other->uid == uid;
        }
    }
    /* A desktop can start even while all console places are taken. */
    if (owned >= SS_CONSOLES_PER_USER || consoles >= SS_SESSIONS - 1)
    {
        errno = EBUSY;
        return 0;
    }
    s->id = ss_reserve(table);
    s->phase = SS_CONSOLE;
    memcpy(s->tty, tty, n);
    return s;
}

struct ss_session* ss_create_graphical(
    struct ss_table* table,
    uint32_t id,
    uint32_t uid,
    uint32_t gid,
    int32_t leader,
    const char* name
)
{
    size_t n = bounded_length(name, SS_NAME);
    if (!id || ss_find(table, id) || !ss_name_valid(name, n))
    {
        errno = EINVAL;
        return 0;
    }
    if (ss_find_graphical(table))
    {
        errno = EBUSY;
        return 0;
    }
    struct ss_session* s = insert(table, uid, gid, leader, leader);
    if (!s)
    {
        return 0;
    }
    s->id = id;
    s->phase = SS_RUNNING;
    memcpy(s->tty, "graphical", sizeof("graphical"));
    memcpy(s->name, name, n);
    return s;
}

int ss_remove(struct ss_table* table, struct ss_session* session)
{
    uint32_t uid = session->uid;
    memset(session, 0, sizeof(*session));
    for (unsigned i = 0; i < SS_SESSIONS; ++i)
    {
        if (table->sessions[i].id && table->sessions[i].uid == uid)
        {
            return 0;
        }
    }
    return 1;
}

unsigned ss_count(const struct ss_table* table)
{
    unsigned n = 0;
    for (unsigned i = 0; i < SS_SESSIONS; ++i)
    {
        n += table->sessions[i].id != 0;
    }
    return n;
}
