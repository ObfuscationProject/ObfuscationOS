#include "inventory.h"

#include "../disks/device.h"

#include <string.h>

void dd_reset(struct dd_snapshot* snapshot)
{
    snapshot->count = 0;
}

static int terminated(const char* text, size_t capacity)
{
    for (size_t i = 0; i < capacity; ++i)
    {
        if (!text[i])
        {
            return 1;
        }
    }
    return 0;
}

int dd_add(struct dd_snapshot* snapshot, const struct dd_entry* entry)
{
    if (snapshot->count >= DD_ENTRIES || !terminated(entry->name, sizeof(entry->name)) || !entry->name[0])
    {
        return -1;
    }
    snapshot->entries[snapshot->count++] = *entry;
    return 0;
}

static int compare(const struct dd_entry* a, const struct dd_entry* b)
{
    if (a->kind != b->kind)
    {
        return a->kind < b->kind ? -1 : 1;
    }
    /* CPUs sort numerically. */
    if (a->kind == DD_CPU)
    {
        size_t la = strlen(a->name), lb = strlen(b->name);
        if (la != lb)
        {
            return la < lb ? -1 : 1;
        }
    }
    return strcmp(a->name, b->name);
}

// Before sorting, the disk suffix is in the same order as /run/disks.
void dd_media(struct dd_snapshot* snapshot, const struct media_snapshot* media)
{
    unsigned slot = 0, keep = 0;
    for (unsigned i = 0; i < snapshot->count; ++i)
    {
        struct dd_entry* entry = &snapshot->entries[i];
        if (entry->kind == DD_DISK && slot < DISK_MAX)
        {
            const struct media_state* state = &media->slots[slot++];
            if (entry->type == '0' && !strncmp(entry->name, state->name, sizeof(state->name)))
            {
                if (!state->sectors)
                {
                    continue;
                }
                entry->sectors = state->sectors;
                entry->inode = state->arrival;
            }
        }
        snapshot->entries[keep++] = *entry;
    }
    snapshot->count = keep;
}

void dd_sort(struct dd_snapshot* snapshot)
{
    /* Insertion sort: at most DD_ENTRIES elements. */
    for (unsigned i = 1; i < snapshot->count; ++i)
    {
        struct dd_entry value = snapshot->entries[i];
        unsigned j = i;
        while (j > 0 && compare(&snapshot->entries[j - 1], &value) > 0)
        {
            snapshot->entries[j] = snapshot->entries[j - 1];
            --j;
        }
        snapshot->entries[j] = value;
    }
}

static int same(const struct dd_entry* a, const struct dd_entry* b)
{
    return a->type == b->type && a->major == b->major && a->minor == b->minor && a->mode == b->mode && a->uid == b->uid
           && a->gid == b->gid && a->inode == b->inode && a->logical_bytes == b->logical_bytes
           && a->sectors == b->sectors && a->partition == b->partition;
}

unsigned dd_diff(
    const struct dd_snapshot* before,
    const struct dd_snapshot* after,
    void (*report)(void* context, enum dd_change change, const struct dd_entry* entry),
    void* context
)
{
    unsigned i = 0, j = 0, changes = 0;
    while (i < before->count || j < after->count)
    {
        int order = i == before->count ? 1 : j == after->count ? -1 : compare(&before->entries[i], &after->entries[j]);
        if (order < 0)
        {
            if (report)
            {
                report(context, DD_REMOVED, &before->entries[i]);
            }
            ++i, ++changes;
        }
        else if (order > 0)
        {
            if (report)
            {
                report(context, DD_ADDED, &after->entries[j]);
            }
            ++j, ++changes;
        }
        else
        {
            if (!same(&before->entries[i], &after->entries[j]))
            {
                if (report)
                {
                    report(context, DD_CHANGED, &after->entries[j]);
                }
                ++changes;
            }
            ++i, ++j;
        }
    }
    return changes;
}

void dd_policy_applied(struct dd_snapshot* snapshot, const struct dd_rule* rule, uint64_t inode)
{
    for (unsigned i = 0; i < snapshot->count; ++i)
    {
        struct dd_entry* entry = &snapshot->entries[i];
        if (entry->kind == DD_NODE && entry->inode == inode && !strcmp(entry->name, rule->path))
        {
            entry->uid = rule->uid;
            entry->gid = rule->gid;
            entry->mode = rule->mode;
            return;
        }
    }
}

struct out
{
    char* bytes;
    size_t size, capacity;
    int overflow;
};

static void put(struct out* o, const char* text)
{
    size_t length = strlen(text);
    if (o->overflow || length >= o->capacity - o->size)
    {
        o->overflow = 1;
        return;
    }
    memcpy(o->bytes + o->size, text, length);
    o->size += length;
}

static void put_number(struct out* o, uint64_t value, unsigned base, unsigned width)
{
    char digits[24];
    unsigned count = 0;
    do
    {
        digits[count++] = "0123456789abcdef"[value % base];
        value /= base;
    } while (value);
    while (count < width)
    {
        digits[count++] = '0';
    }
    char text[24];
    for (unsigned i = 0; i < count; ++i)
    {
        text[i] = digits[count - 1 - i];
    }
    text[count] = 0;
    put(o, text);
}

size_t dd_encode(const struct dd_snapshot* snapshot, uint64_t generation, char* out, size_t capacity)
{
    struct out o = {out, 0, capacity, 0};
    if (!capacity)
    {
        return 0;
    }
    put(&o, "OK_DEVD_SNAPSHOT 1 generation=");
    put_number(&o, generation, 10, 0);
    put(&o, " count=");
    put_number(&o, snapshot->count, 10, 0);
    put(&o, "\n");
    for (unsigned i = 0; i < snapshot->count; ++i)
    {
        const struct dd_entry* e = &snapshot->entries[i];
        if (e->kind == DD_NODE)
        {
            put(&o, "node path=");
            put(&o, e->name);
            put(&o, e->type == 'c' ? " type=char" : e->type == 'b' ? " type=block" : " type=dir");
            put(&o, " inode=");
            put_number(&o, e->inode, 10, 0);
            if (e->type == 'd')
            {
            }
            else if (e->major || e->minor)
            {
                put(&o, " dev=");
                put_number(&o, e->major, 10, 0);
                put(&o, ":");
                put_number(&o, e->minor, 10, 0);
            }
            else
            {
                put(&o, " dev=unreported");
            }
            put(&o, " mode=");
            put_number(&o, e->mode & 07777, 8, 4);
            put(&o, " uid=");
            put_number(&o, e->uid, 10, 0);
            put(&o, " gid=");
            put_number(&o, e->gid, 10, 0);
        }
        else if (e->kind == DD_DISK)
        {
            put(&o, "disk name=");
            put(&o, e->name);
            put(&o, " logical_bytes=");
            put_number(&o, e->logical_bytes, 10, 0);
            put(&o, " sectors512=");
            put_number(&o, e->sectors, 10, 0);
            put(&o, e->type == '1' ? " selected=1 partition=" : " selected=0 partition=");
            put_number(&o, e->partition, 10, 0);
        }
        else if (e->kind == DD_CPU)
        {
            put(&o, "cpu id=");
            put(&o, e->name);
            put(&o, e->type == '1' ? " online=1" : " online=0");
        }
        else
        {
            put(&o, "module name=");
            put(&o, e->name);
        }
        put(&o, "\n");
    }
    put(&o, "END\n");
    if (o.overflow)
    {
        return 0;
    }
    out[o.size] = 0;
    return o.size;
}

int dd_cpulist(const char* text, size_t size, uint64_t* mask)
{
    uint64_t result = 0;
    size_t at = 0;
    if (size && text[size - 1] == '\n')
    {
        --size;
    }
    if (!size)
    {
        *mask = 0;
        return 0;
    } /* Linux prints an empty line for "none". */
    while (at < size)
    {
        unsigned first = 0, last;
        size_t start = at;
        while (at < size && text[at] >= '0' && text[at] <= '9')
        {
            first = first * 10 + (unsigned)(text[at++] - '0');
        }
        if (at == start || at - start > 2 || (at - start > 1 && text[start] == '0'))
        {
            return -1;
        }
        last = first;
        if (at < size && text[at] == '-')
        {
            ++at;
            start = at;
            last = 0;
            while (at < size && text[at] >= '0' && text[at] <= '9')
            {
                last = last * 10 + (unsigned)(text[at++] - '0');
            }
            if (at == start || at - start > 2 || (at - start > 1 && text[start] == '0') || last <= first)
            {
                return -1;
            }
        }
        if (last > 63)
        {
            return -1;
        }
        for (unsigned cpu = first; cpu <= last; ++cpu)
        {
            result |= 1ull << cpu;
        }
        if (at < size)
        {
            if (text[at] != ',' || at + 1 == size)
            {
                return -1;
            }
            ++at;
        }
    }
    *mask = result;
    return 0;
}

static int word(const char* line, size_t size, size_t* at, const char** start, size_t* length)
{
    if (*at >= size)
    {
        return -1;
    }
    *start = line + *at;
    size_t stop = *at;
    while (stop < size && line[stop] != ' ')
    {
        ++stop;
    }
    *length = stop - *at;
    if (!*length)
    {
        return -1;
    }
    *at = stop < size ? stop + 1 : stop;
    if (stop < size && *at == size)
    {
        return -1;
    }
    return 0;
}

static int decimal(const char* text, size_t length, uint32_t limit, uint32_t* value)
{
    uint64_t result = 0;
    if (!length || length > 10 || (length > 1 && text[0] == '0'))
    {
        return -1;
    }
    for (size_t i = 0; i < length; ++i)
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
    *value = (uint32_t)result;
    return 0;
}

static int octal(const char* text, size_t length, uint32_t* value)
{
    uint32_t result = 0;
    if (length < 3 || length > 4)
    {
        return -1;
    }
    for (size_t i = 0; i < length; ++i)
    {
        if (text[i] < '0' || text[i] > '7')
        {
            return -1;
        }
        result = result * 8 + (uint32_t)(text[i] - '0');
    }
    if (result > 07777)
    {
        return -1;
    }
    *value = result;
    return 0;
}

static int name_ok(const char* text, size_t length, size_t capacity)
{
    if (!length || length >= capacity)
    {
        return 0;
    }
    for (size_t i = 0; i < length; ++i)
    {
        char c = text[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
        {
            return 0;
        }
    }
    return 1;
}

int dd_disks(struct dd_snapshot* snapshot, const char* text, size_t size)
{
    const unsigned initial = snapshot->count;
    unsigned selected = 0;
    for (size_t at = 0; at < size;)
    {
        size_t end = at;
        while (end < size && text[end] != '\n')
        {
            ++end;
        }
        const char* field[5];
        size_t length[5];
        for (unsigned i = 0; i < 5; ++i)
        {
            if (word(text, end, &at, &field[i], &length[i]))
            {
                goto invalid;
            }
        }
        struct dd_entry disk = {.kind = DD_DISK};
        if (end == size || at != end || !name_ok(field[0], length[0], DD_PATH)
            || decimal(field[1], length[1], 4096, &disk.logical_bytes)
            || (disk.logical_bytes != 512 && disk.logical_bytes != 4096) || length[2] > 20
            || (field[2][0] == '0' && (length[2] > 1 || field[3][0] != '0')) || length[3] != 1
            || (field[3][0] != '0' && field[3][0] != '1') || decimal(field[4], length[4], 128, &disk.partition))
        {
            goto invalid;
        }
        disk.type = field[3][0];
        selected += disk.type == '1';
        if (selected > 1 || (disk.partition && disk.type != '1'))
        {
            goto invalid;
        }
        memcpy(disk.name, field[0], length[0]);
        for (unsigned i = initial; i < snapshot->count; ++i)
        {
            if (!strcmp(snapshot->entries[i].name, disk.name))
            {
                goto invalid;
            }
        }
        for (size_t i = 0; i < length[2]; ++i)
        {
            unsigned digit = (unsigned)(field[2][i] - '0');
            if (digit > 9 || disk.sectors > UINT64_MAX / 10
                || (disk.sectors == UINT64_MAX / 10 && digit > UINT64_MAX % 10))
            {
                goto invalid;
            }
            disk.sectors = disk.sectors * 10 + digit;
        }
        if (dd_add(snapshot, &disk))
        {
            goto invalid;
        }
        at = end + 1;
    }
    if (selected)
    {
        return 0;
    }
invalid:
    snapshot->count = initial;
    return -1;
}

int dd_config_parse(const char* bytes, size_t size, struct dd_config* config)
{
    static const char header[] = "OK_DEVD_CONFIG 1\n";
    struct dd_config parsed = {.interval_ms = 500};
    if (size > DD_CONFIG_BYTES || size < sizeof(header) - 1 || memcmp(bytes, header, sizeof(header) - 1)
        || bytes[size - 1] != '\n')
    {
        return -1;
    }
    for (size_t i = 0; i < size; ++i)
    {
        if (bytes[i] != '\n' && ((unsigned char)bytes[i] < 32 || (unsigned char)bytes[i] > 126))
        {
            return -1;
        }
    }
    for (size_t offset = sizeof(header) - 1; offset < size;)
    {
        size_t end = offset;
        while (bytes[end] != '\n')
        {
            ++end;
        }
        const char* line = bytes + offset;
        size_t length = end - offset, at = 0, n;
        const char* w;
        offset = end + 1;
        if (!length || line[0] == '#')
        {
            continue;
        }
        if (word(line, length, &at, &w, &n))
        {
            return -1;
        }
        if (n == 4 && !memcmp(w, "node", 4))
        {
            struct dd_rule rule = {0};
            if (parsed.rules == DD_RULES || word(line, length, &at, &w, &n) || n < 6 || n >= DD_PATH
                || memcmp(w, "/dev/", 5))
            {
                return -1;
            }
            for (size_t i = 5; i < n; ++i)
            {
                if (!((w[i] >= 'a' && w[i] <= 'z') || (w[i] >= '0' && w[i] <= '9') || w[i] == '/' || w[i] == '-'
                      || w[i] == '_')
                    || (w[i] == '/' && w[i - 1] == '/'))
                {
                    return -1;
                }
            }
            memcpy(rule.path, w, n);
            if (word(line, length, &at, &w, &n) || decimal(w, n, UINT32_MAX - 1, &rule.uid)
                || word(line, length, &at, &w, &n) || decimal(w, n, UINT32_MAX - 1, &rule.gid)
                || word(line, length, &at, &w, &n) || octal(w, n, &rule.mode) || at != length)
            {
                return -1;
            }
            for (unsigned i = 0; i < parsed.rules; ++i)
            {
                if (!strcmp(parsed.rule[i].path, rule.path))
                {
                    return -1;
                }
            }
            parsed.rule[parsed.rules++] = rule;
        }
        else if (n == 4 && !memcmp(w, "load", 4))
        {
            if (parsed.loads == DD_LOADS || word(line, length, &at, &w, &n) || !name_ok(w, n, sizeof(parsed.load[0]))
                || at != length)
            {
                return -1;
            }
            memcpy(parsed.load[parsed.loads], w, n);
            parsed.load[parsed.loads][n] = 0;
            ++parsed.loads;
        }
        else if (n == 11 && !memcmp(w, "interval-ms", 11))
        {
            if (word(line, length, &at, &w, &n) || decimal(w, n, 10000, &parsed.interval_ms) || parsed.interval_ms < 100
                || at != length)
            {
                return -1;
            }
        }
        else
        {
            return -1;
        }
    }
    *config = parsed;
    return 0;
}
