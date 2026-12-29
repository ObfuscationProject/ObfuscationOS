/* Desktop entries and the network state (desktop.h, docs/plans/DESKTOP_CONTRACT.md). */
#include "desktop.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* `[a-z0-9-]`, not empty. */
static int is_id(const char* text)
{
    size_t length = strlen(text);
    return length && strspn(text, "abcdefghijklmnopqrstuvwxyz0123456789-") == length;
}

static int copy(char* out, size_t capacity, const char* value, size_t length)
{
    if (!length || length >= capacity || *out) /* empty, too long or given twice */
    {
        return -1;
    }
    memcpy(out, value, length);
    out[length] = 0;
    return 0;
}

int dk_entry_parse(const char* stem, const char* text, dk_entry* out)
{
    char order[8] = "";
    memset(out, 0, sizeof(*out));
    for (const char* line = text; *line;)
    {
        size_t length = strcspn(line, "\n");
        const char* equals = memchr(line, '=', length);
        if (length && *line != '#')
        {
            if (!equals)
            {
                return -1;
            }
            size_t key = (size_t)(equals - line), size = length - key - 1;
            const char* value = equals + 1;
            for (size_t index = 0; index < size; ++index)
            {
                if ((unsigned char)value[index] < 0x20 || (unsigned char)value[index] > 0x7e)
                {
                    return -1;
                }
            }
            int bad = 0;
#define KEY(name) (key == sizeof(name) - 1 && !memcmp(line, name, sizeof(name) - 1))
            if (KEY("ID"))
            {
                bad = copy(out->id, sizeof(out->id), value, size);
            }
            else if (KEY("EXEC"))
            {
                bad = copy(out->exec, sizeof(out->exec), value, size);
            }
            else if (KEY("NAME_KEY"))
            {
                bad = copy(out->name_key, sizeof(out->name_key), value, size);
            }
            else if (KEY("ICON"))
            {
                bad = copy(out->icon, sizeof(out->icon), value, size);
            }
            else if (KEY("APP_ID"))
            {
                bad = copy(out->app_id, sizeof(out->app_id), value, size);
            }
            else if (KEY("ORDER"))
            {
                bad = copy(order, sizeof(order), value, size);
            }
            else
            {
                bad = 1;
            }
#undef KEY
            if (bad)
            {
                return -1;
            }
        }
        line += length + (line[length] == '\n');
    }
    if (!is_id(out->id) || strcmp(out->id, stem) || !is_id(out->name_key) || out->exec[0] != '/'
        || strstr(out->exec, "  ") || out->exec[strlen(out->exec) - 1] == ' ' || !order[0] || strlen(order) > 3
        || strspn(order, "0123456789") != strlen(order))
    {
        return -1;
    }
    out->order = atoi(order);
    if (!out->icon[0])
    {
        snprintf(out->icon, sizeof(out->icon), "%.*s", (int)sizeof(out->icon) - 1, out->name_key);
    }
    if (!out->app_id[0])
    {
        snprintf(out->app_id, sizeof(out->app_id), "org.obfuscationos.%s", out->name_key);
    }
    return 0;
}

const char* dk_entry_name(const dk_entry* entry)
{
    return entry->owner[0] ? gui_text(entry->en, entry->zh) : gui_display_name(entry->name_key, entry->id);
}

void dk_entries_free(dk_entry* entries, int count)
{
    for (int i = 0; i < count; ++i)
    {
        free(entries[i].pixels);
    }
}

int dk_entry_order(const void* a, const void* b)
{
    const dk_entry *left = a, *right = b;
    return left->order != right->order ? left->order - right->order : strcmp(left->id, right->id);
}

int dk_entries_load(
    const char* directory,
    dk_entry* entries,
    int capacity,
    int* skipped,
    void (*report)(const char* file)
)
{
    int count = 0;
    *skipped = 0;
    DIR* dir = opendir(directory);
    if (!dir)
    {
        return 0;
    }
    struct dirent* item;
    while ((item = readdir(dir)))
    {
        size_t length = strlen(item->d_name);
        if (length <= 8 || strcmp(item->d_name + length - 8, ".desktop"))
        {
            continue;
        }
        char path[512], stem[256], *text = NULL;
        size_t size;
        snprintf(stem, sizeof(stem), "%.*s", (int)(length - 8), item->d_name);
        int bad = snprintf(path, sizeof(path), "%s/%s", directory, item->d_name) >= (int)sizeof(path)
                  || gui_read_file(path, 4096, &text, &size) != 0 || count >= capacity || strlen(text) != size
                  || dk_entry_parse(stem, text, &entries[count]) != 0;
        free(text);
        if (!bad)
        {
            ++count;
            continue;
        }
        ++*skipped;
        if (report)
        {
            report(item->d_name);
        }
    }
    closedir(dir);
    qsort(entries, (size_t)count, sizeof(*entries), dk_entry_order);
    return count;
}

int dk_entry_argv(const dk_entry* entry, char* buffer, size_t size, char** argv, int capacity)
{
    int count = 0;
    if (strlen(entry->exec) >= size)
    {
        return -1;
    }
    memcpy(buffer, entry->exec, strlen(entry->exec) + 1);
    for (char* word = buffer; word;)
    {
        if (count + 1 >= capacity)
        {
            return -1;
        }
        argv[count++] = word;
        word = strchr(word, ' ');
        if (word)
        {
            *word++ = 0;
        }
    }
    argv[count] = NULL;
    return count;
}

/* The first "KEY VALUE" line of netd's state. */
static void net_value(const char* text, const char* key, char* out, size_t capacity)
{
    size_t length = strlen(key);
    out[0] = 0;
    for (const char* line = text; *line;)
    {
        size_t size = strcspn(line, "\n");
        if (size > length + 1 && !memcmp(line, key, length) && line[length] == ' ' && size - length - 1 < capacity)
        {
            memcpy(out, line + length + 1, size - length - 1);
            out[size - length - 1] = 0;
            return;
        }
        line += size + (line[size] == '\n');
    }
}

void dk_net_parse(const char* text, dk_net* out)
{
    memset(out, 0, sizeof(*out));
    if (!text)
    {
        return;
    }
    net_value(text, "interface", out->interface, sizeof(out->interface));
    net_value(text, "address", out->address, sizeof(out->address));
    net_value(text, "gateway", out->gateway, sizeof(out->gateway));
    net_value(text, "method", out->method, sizeof(out->method));
    net_value(text, "address6", out->address6, sizeof(out->address6));
    net_value(text, "gateway6", out->gateway6, sizeof(out->gateway6));
    char link[8], applied[8];
    net_value(text, "link", link, sizeof(link));
    net_value(text, "applied", applied, sizeof(applied));
    if (!strncmp(out->address, "0.0.0.0/", 8) || !strcmp(applied, "no"))
    {
        out->address[0] = 0;
    }
    out->state = !strcmp(link, "down") ? DK_NET_OFF : out->address[0] || out->address6[0] ? DK_NET_UP : DK_NET_WAIT;
}
