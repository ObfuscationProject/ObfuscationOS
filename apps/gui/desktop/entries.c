/* Desktop entries and the network state (desktop.h, docs/plans/DESKTOP_CONTRACT.md). */
#include "desktop.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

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

static int load(
    const char* directory,
    dk_entry** list,
    int grow,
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
        if (grow && count == capacity && count < DK_MAX_ENTRIES)
        {
            int next = capacity ? capacity * 2 : 16;
            if (next > DK_MAX_ENTRIES)
            {
                next = DK_MAX_ENTRIES;
            }
            dk_entry* larger = realloc(*list, (size_t)next * sizeof(**list));
            if (!larger)
            {
                closedir(dir);
                free(*list);
                *list = NULL;
                return -1;
            }
            *list = larger;
            capacity = next;
        }
        char path[512], stem[256], *text = NULL;
        size_t size;
        snprintf(stem, sizeof(stem), "%.*s", (int)(length - 8), item->d_name);
        int bad = count >= capacity
                  || snprintf(path, sizeof(path), "%s/%s", directory, item->d_name) >= (int)sizeof(path)
                  || gui_read_file(path, 4096, &text, &size) != 0 || strlen(text) != size
                  || dk_entry_parse(stem, text, &(*list)[count]) != 0;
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
    if (count > 1)
    {
        qsort(*list, (size_t)count, sizeof(**list), dk_entry_order);
    }
    return count;
}

int dk_entries_read(const char* directory, dk_entry** entries, int* skipped, void (*report)(const char*))
{
    *entries = NULL;
    return load(directory, entries, 1, 0, skipped, report);
}

int dk_entries_load(const char* directory, dk_entry* entries, int capacity, int* skipped, void (*report)(const char*))
{
    return load(directory, &entries, 0, capacity, skipped, report);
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
static void net_field(const char* line, size_t size, const char* key, char* out, size_t capacity)
{
    size_t length = strlen(key);
    if (!*out && size > length + 1 && !memcmp(line, key, length) && line[length] == ' ' && size - length - 1 < capacity)
    {
        memcpy(out, line + length + 1, size - length - 1);
        out[size - length - 1] = 0;
    }
}

static void net_line(dk_net* net, const char* line, size_t length)
{
    net_field(line, length, "interface", net->interface, sizeof(net->interface));
    net_field(line, length, "address", net->address, sizeof(net->address));
    net_field(line, length, "gateway", net->gateway, sizeof(net->gateway));
    net_field(line, length, "method", net->method, sizeof(net->method));
    net_field(line, length, "address6", net->address6, sizeof(net->address6));
    net_field(line, length, "gateway6", net->gateway6, sizeof(net->gateway6));
    net_field(line, length, "link", net->link, sizeof(net->link));
    net_field(line, length, "applied", net->applied, sizeof(net->applied));
    if (!strncmp(net->address, "0.0.0.0/", 8) || !strcmp(net->applied, "no"))
    {
        net->address[0] = 0;
    }
    net->state = !strcmp(net->link, "down") || !strcmp(net->link, "unplugged") ? DK_NET_OFF
                 : *net->address || *net->address6                             ? DK_NET_UP
                                                                               : DK_NET_WAIT;
}

void dk_net_parse(const char* text, dk_net* out)
{
    *out = (dk_net){0};
    if (text)
    {
        do
        {
            size_t size = strcspn(text, "\n");
            net_line(out, text, size);
            text += size;
        } while (*text && *++text);
    }
}

int dk_net_read(const char* path, dk_net* net)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    struct stat status;
    *net = (dk_net){0};
    if (fd < 0)
    {
        return -1;
    }
    if (fstat(fd, &status) || !S_ISREG(status.st_mode) || status.st_size > 8192)
    {
        close(fd);
        return -1;
    }
    /* All panel fields fit one short line each, before the resolver details. */
    char block[256], line[64];
    size_t used = 0, total = 0;
    for (;;)
    {
        ssize_t n = read(fd, block, sizeof(block));
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n < 0 || (total += (size_t)n) > 8192)
        {
            close(fd);
            *net = (dk_net){0};
            return -1;
        }
        for (ssize_t i = 0; i < n && block[i]; ++i)
        {
            if (block[i] == '\n')
            {
                net_line(net, line, used);
                used = 0;
            }
            else if (used < sizeof(line))
            {
                line[used++] = block[i];
            }
        }
        if (!n || memchr(block, 0, (size_t)n))
        {
            net_line(net, line, used);
            break;
        }
    }
    close(fd);
    return 0;
}
