/* Package manifest, signed repository index and version ordering; the rules
 * are the same as tools/okpkg.py (the host reference). */
#include <netproto/netproto.h>
#include <okpkg/okpkg.h>
#include <stdarg.h>
#include <string.h>

static const char package_magic[] = "OKPKG 1\n";
static const char index_magic[] = "OKPKGINDEX 1";

static int fail(char* error, size_t size, const char* format, ...)
{
    if (error && size)
    {
        va_list args;
        va_start(args, format);
        okpkg_vformat(error, size, format, args);
        va_end(args);
    }
    return -1;
}

static int is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int is_lower_alnum(char c)
{
    return (c >= 'a' && c <= 'z') || is_digit(c);
}

int okpkg_check_name(const char* name)
{
    size_t size = strlen(name);
    if (!size || size > OKPKG_NAME_MAX || !is_lower_alnum(name[0]))
    {
        return -1;
    }
    for (size_t i = 1; i < size; ++i)
    {
        if (!is_lower_alnum(name[i]) && name[i] != '+' && name[i] != '_' && name[i] != '-')
        {
            return -1;
        }
    }
    return 0;
}

/* digits{1,5} (. digits{1,5}){0,3} (- digits{1,4})? */
int okpkg_check_version(const char* version)
{
    size_t size = strlen(version);
    if (!size || size > OKPKG_VERSION_MAX)
    {
        return -1;
    }
    size_t i = 0;
    for (int part = 0;; ++part)
    {
        size_t start = i;
        while (i < size && is_digit(version[i]))
        {
            ++i;
        }
        if (i == start || i - start > 5)
        {
            return -1;
        }
        if (i == size)
        {
            return 0;
        }
        if (version[i] == '.' && part < 3)
        {
            ++i;
            continue;
        }
        if (version[i] != '-')
        {
            return -1;
        }
        start = ++i;
        while (i < size && is_digit(version[i]))
        {
            ++i;
        }
        return i == size && i > start && i - start <= 4 ? 0 : -1;
    }
}

static void version_parts(const char* version, unsigned long parts[5])
{
    memset(parts, 0, 5 * sizeof(parts[0]));
    int index = 0;
    for (const char* p = version; *p; ++p)
    {
        if (is_digit(*p))
        {
            parts[index] = parts[index] * 10 + (unsigned long)(*p - '0');
        }
        else if (*p == '.')
        {
            ++index;
        }
        else if (*p == '-')
        {
            index = 4;
        }
    }
}

int okpkg_version_compare(const char* left, const char* right)
{
    unsigned long a[5], b[5];
    version_parts(left, a);
    version_parts(right, b);
    for (int i = 0; i < 5; ++i)
    {
        if (a[i] != b[i])
        {
            return a[i] < b[i] ? -1 : 1;
        }
    }
    return 0;
}

static int component_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || is_digit(c) || c == '.' || c == '_' || c == '+'
           || c == '-';
}

int okpkg_check_path(const char* path)
{
    size_t size = strlen(path);
    if (!size || size > OKPKG_PATH_MAX || path[0] == '/' || path[size - 1] == '/')
    {
        return -1;
    }
    size_t start = 0;
    for (size_t i = 0; i <= size; ++i)
    {
        if (i < size && path[i] != '/')
        {
            if (!component_char(path[i]))
            {
                return -1;
            }
            continue;
        }
        size_t length = i - start;
        if (!length || length > OKPKG_COMPONENT_MAX)
        {
            return -1;
        }
        if ((length == 1 && path[start] == '.') || (length == 2 && path[start] == '.' && path[start + 1] == '.'))
        {
            return -1;
        }
        start = i + 1;
    }
    return 0;
}

int okpkg_parse_hex(const char* text, size_t digits, uint8_t* out)
{
    for (size_t i = 0; i < digits; ++i)
    {
        char c = text[i];
        int value = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (value < 0)
        {
            return -1;
        }
        if (i % 2)
        {
            out[i / 2] = (uint8_t)(out[i / 2] | value);
        }
        else
        {
            out[i / 2] = (uint8_t)(value << 4);
        }
    }
    return 0;
}

/* Split one line into at most `capacity` space-separated fields in place. */
static size_t split(char* line, char** fields, size_t capacity)
{
    size_t count = 0;
    char* p = line;
    while (count < capacity)
    {
        fields[count++] = p;
        char* space = strchr(p, ' ');
        if (!space)
        {
            return count;
        }
        *space = '\0';
        p = space + 1;
    }
    return capacity + 1; /* too many fields */
}

static int parse_decimal(const char* text, uint64_t limit, uint64_t* value)
{
    size_t size = strlen(text);
    if (!size || size > 10 || (size > 1 && text[0] == '0'))
    {
        return -1;
    }
    uint64_t result = 0;
    for (size_t i = 0; i < size; ++i)
    {
        if (!is_digit(text[i]))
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

/* Four octal digits from a short list: no set-id bits, no group or world
 * write except the sticky 1777 directory. */
static int parse_mode(const char* text, int directory, unsigned* mode)
{
    static const unsigned files[] = {0755, 0644, 0700, 0600, 0555, 0444};
    static const unsigned directories[] = {0755, 0700, 01777};
    const unsigned* allowed = directory ? directories : files;
    size_t count = directory ? 3 : 6;
    if (strlen(text) != 4)
    {
        return -1;
    }
    unsigned value = 0;
    for (int i = 0; i < 4; ++i)
    {
        if (text[i] < '0' || text[i] > '7')
        {
            return -1;
        }
        value = value * 8 + (unsigned)(text[i] - '0');
    }
    for (size_t i = 0; i < count; ++i)
    {
        if (value == allowed[i])
        {
            *mode = value;
            return 0;
        }
    }
    return -1;
}

static int copy_field(char* out, size_t capacity, const char* value)
{
    size_t size = strlen(value);
    if (size >= capacity)
    {
        return -1;
    }
    memcpy(out, value, size + 1);
    return 0;
}

static const struct okpkg_entry* find_entry(const struct okpkg_manifest* manifest, const char* path)
{
    /* Entries are sorted; a linear scan is enough at 256 entries. */
    for (size_t i = 0; i < manifest->count; ++i)
    {
        if (!strcmp(manifest->entries[i].path, path))
        {
            return &manifest->entries[i];
        }
    }
    return NULL;
}

/* A relative symlink must stay inside the package tree. */
static int symlink_contained(const char* path, const char* target)
{
    if (!*target || target[0] == '/' || strlen(target) > OKPKG_PATH_MAX || target[strlen(target) - 1] == '/')
    {
        return -1;
    }
    int depth = 0;
    for (const char* p = path; *p; ++p)
    {
        if (*p == '/')
        {
            ++depth;
        }
    }
    const char* p = target;
    while (*p)
    {
        const char* end = strchr(p, '/');
        size_t length = end ? (size_t)(end - p) : strlen(p);
        if (!length)
        {
            return -1;
        }
        if (length == 2 && p[0] == '.' && p[1] == '.')
        {
            if (--depth < 0)
            {
                return -1;
            }
        }
        else if (!(length == 1 && p[0] == '.'))
        {
            for (size_t i = 0; i < length; ++i)
            {
                if (!component_char(p[i]))
                {
                    return -1;
                }
            }
            ++depth;
        }
        p += length;
        if (*p == '/')
        {
            ++p;
        }
    }
    return 0;
}

/* Follow components in lookup order, including links before "..". */
static const struct okpkg_entry* executable_export(const struct okpkg_manifest* manifest, const char* path)
{
    char pending[256], resolved[OKPKG_PATH_MAX + 1] = "";
    strcpy(pending, path);
    unsigned links = 2; /* public link and cur */
    const char* part = pending;
    while (*part)
    {
        const char* slash = strchr(part, '/');
        size_t length = slash ? (size_t)(slash - part) : strlen(part);
        if (length == 2 && !strncmp(part, "..", 2))
        {
            if (!*resolved)
            {
                return NULL;
            }
            char* parent = strrchr(resolved, '/');
            *(parent ? parent : resolved) = '\0';
        }
        else if (length != 1 || *part != '.')
        {
            size_t base = strlen(resolved);
            size_t start = base + (base != 0);
            if (start + length > OKPKG_PATH_MAX)
            {
                return NULL;
            }
            resolved[base] = '/';
            memcpy(resolved + start, part, length);
            resolved[start + length] = '\0';
            const struct okpkg_entry* entry = find_entry(manifest, resolved);
            if (!entry)
            {
                return NULL;
            }
            if (entry->kind == OKPKG_SYMLINK)
            {
                size_t target = strlen(entry->target), tail = slash ? strlen(slash) : 0;
                if (++links > 40 || target + tail >= sizeof(pending))
                {
                    return NULL;
                }
                if (slash)
                {
                    memmove(pending + target, slash, tail);
                }
                memcpy(pending, entry->target, target);
                pending[target + tail] = '\0';
                resolved[base] = '\0';
                part = pending;
                continue;
            }
            if (!(entry->mode & 0001))
            {
                return NULL;
            }
            if (entry->kind == OKPKG_FILE)
            {
                return slash ? NULL : entry;
            }
        }
        if (!slash)
        {
            return NULL;
        }
        part = slash + 1;
    }
    return NULL;
}

int okpkg_decode_manifest(
    const char* text,
    size_t size,
    struct okpkg_manifest* manifest,
    char* error,
    size_t error_size
)
{
    static char copy[OKPKG_MANIFEST_MAX + 1];
    memset(manifest, 0, sizeof(*manifest));
    if (!size || size > OKPKG_MANIFEST_MAX || text[size - 1] != '\n')
    {
        return fail(error, error_size, "manifest is empty, too large or unterminated");
    }
    if (memchr(text, '\0', size))
    {
        return fail(error, error_size, "manifest holds a NUL byte");
    }
    memcpy(copy, text, size);
    copy[size] = '\0';
    char* line = copy;
    unsigned number = 0;
    int ended = 0;
    uint64_t offset = 0;
    while (*line)
    {
        char* newline = strchr(line, '\n');
        *newline = '\0';
        char* next = newline + 1;
        if (ended)
        {
            return fail(error, error_size, "data after the manifest end");
        }
        char* space = strchr(line, ' ');
        const char* key = line;
        char* value = space ? space + 1 : newline;
        if (space)
        {
            *space = '\0';
        }
        if (number < 4)
        {
            static const char* const order[] = {"name", "version", "arch", "layout"};
            if (strcmp(key, order[number]))
            {
                return fail(error, error_size, "manifest must start with name, version, arch, layout");
            }
            if (number == 0 && (okpkg_check_name(value) || copy_field(manifest->name, sizeof(manifest->name), value)))
            {
                return fail(error, error_size, "invalid package name");
            }
            if (number == 1
                && (okpkg_check_version(value) || copy_field(manifest->version, sizeof(manifest->version), value)))
            {
                return fail(error, error_size, "invalid package version");
            }
            if (number == 2 && (!*value || copy_field(manifest->arch, sizeof(manifest->arch), value)))
            {
                return fail(error, error_size, "invalid package architecture");
            }
            if (number == 3)
            {
                if (!strcmp(value, "store"))
                {
                    manifest->layout = OKPKG_LAYOUT_STORE;
                }
                else if (!strcmp(value, "system"))
                {
                    manifest->layout = OKPKG_LAYOUT_SYSTEM;
                }
                else
                {
                    return fail(error, error_size, "invalid package layout");
                }
            }
            ++number;
            line = next;
            continue;
        }
        ++number;
        if (!strcmp(key, "summary") && number == 5)
        {
            if (copy_field(manifest->summary, sizeof(manifest->summary), value))
            {
                return fail(error, error_size, "summary too long");
            }
            line = next;
            continue;
        }
        if (!strcmp(key, "end") && !space)
        {
            ended = 1;
            line = next;
            continue;
        }
        char* fields[5];
        size_t count = split(value, fields, 4);
        if (!strcmp(key, "export"))
        {
            if (count != 1 || manifest->layout != OKPKG_LAYOUT_STORE)
            {
                return fail(error, error_size, "bad export line");
            }
            struct okpkg_entry* entry = (struct okpkg_entry*)find_entry(manifest, fields[0]);
            if (!entry || entry->kind == OKPKG_DIR || strncmp(fields[0], "bin/", 4) || strchr(fields[0] + 4, '/')
                || strlen(fields[0] + 4) > OKPKG_NAME_MAX || entry->exported)
            {
                return fail(error, error_size, "bad export: %s", fields[0]);
            }
            entry->exported = 1;
            ++manifest->exports;
            line = next;
            continue;
        }
        if (manifest->exports)
        {
            return fail(error, error_size, "entries follow the exports");
        }
        if (manifest->count == OKPKG_ENTRIES_MAX)
        {
            return fail(error, error_size, "package holds too many entries");
        }
        struct okpkg_entry* entry = &manifest->entries[manifest->count];
        if (count > 4 || okpkg_check_path(fields[0]))
        {
            return fail(error, error_size, "bad entry line: %s", key);
        }
        if (find_entry(manifest, fields[0]))
        {
            return fail(error, error_size, "duplicate package path: %s", fields[0]);
        }
        if (manifest->count && strcmp(fields[0], manifest->entries[manifest->count - 1].path) <= 0)
        {
            return fail(error, error_size, "package entries are not sorted");
        }
        char parent[OKPKG_PATH_MAX + 1];
        copy_field(parent, sizeof(parent), fields[0]);
        char* slash = strrchr(parent, '/');
        if (slash)
        {
            *slash = '\0';
            const struct okpkg_entry* dir = find_entry(manifest, parent);
            if (!dir || dir->kind != OKPKG_DIR)
            {
                return fail(error, error_size, "package path precedes its directory: %s", fields[0]);
            }
        }
        copy_field(entry->path, sizeof(entry->path), fields[0]);
        if (!strcmp(key, "dir") && count == 2 && !parse_mode(fields[1], 1, &entry->mode))
        {
            entry->kind = OKPKG_DIR;
        }
        else if (
            !strcmp(key, "file") && count == 4 && !parse_mode(fields[1], 0, &entry->mode)
            && !parse_decimal(fields[2], OKPKG_PACKAGE_MAX, &entry->size) && strlen(fields[3]) == 64
            && !okpkg_parse_hex(fields[3], 64, entry->sha256)
        )
        {
            entry->kind = OKPKG_FILE;
            entry->offset = offset;
            offset += entry->size;
            if (offset > OKPKG_PACKAGE_MAX)
            {
                return fail(error, error_size, "package payload too large");
            }
        }
        else if (!strcmp(key, "symlink") && count == 2 && !symlink_contained(fields[0], fields[1]))
        {
            entry->kind = OKPKG_SYMLINK;
            copy_field(entry->target, sizeof(entry->target), fields[1]);
        }
        else
        {
            return fail(error, error_size, "bad manifest line: %s %s", key, fields[0]);
        }
        ++manifest->count;
        line = next;
    }
    if (number < 4 || !ended)
    {
        return fail(error, error_size, "manifest is not terminated by end");
    }
    manifest->payload = offset;
    return 0;
}

int okpkg_check_activation(const struct okpkg_manifest* manifest, char* error, size_t error_size)
{
    for (size_t i = 0; i < manifest->count; ++i)
    {
        const struct okpkg_entry* entry = &manifest->entries[i];
        if (manifest->layout == OKPKG_LAYOUT_STORE && entry->kind == OKPKG_DIR && (entry->mode & 0022))
        {
            return fail(error, error_size, "writable store directory: %s", entry->path);
        }
        if (entry->exported && !executable_export(manifest, entry->path))
        {
            return fail(error, error_size, "bad export: %s", entry->path);
        }
    }
    return 0;
}

int okpkg_parse_manifest(const char* text, size_t size, struct okpkg_manifest* manifest, char* error, size_t error_size)
{
    if (okpkg_decode_manifest(text, size, manifest, error, error_size))
    {
        return -1;
    }
    return okpkg_check_activation(manifest, error, error_size);
}

/* Store launcher declarations are ordinary signed files in OKPKG 1. */

const char* okpkg_launcher_file(const char* path)
{
    static const char prefix[] = "share/applications/";
    if (strncmp(path, prefix, sizeof(prefix) - 1))
    {
        return NULL;
    }
    const char* file = path + sizeof(prefix) - 1;
    size_t n = strlen(file);
    return n >= 8 && !strchr(file, '/') && !strcmp(file + n - 8, ".desktop") ? file : NULL;
}

static int readable(const struct okpkg_manifest* m, const struct okpkg_entry* file)
{
    if (file->kind != OKPKG_FILE || !(file->mode & 4))
    {
        return 0;
    }
    for (size_t i = 0; i < m->count; ++i)
    {
        const struct okpkg_entry* e = &m->entries[i];
        size_t n = strlen(e->path);
        if (e->kind == OKPKG_DIR && !(e->mode & 1) && !strncmp(file->path, e->path, n) && file->path[n] == '/')
        {
            return 0;
        }
    }
    return 1;
}

static int label(const char* text)
{
    const uint8_t* p = (const uint8_t*)text;
    if (!*p || *p == ' ' || text[strlen(text) - 1] == ' ')
    {
        return 0;
    }
    while (*p)
    {
        unsigned c = *p++;
        if (c < 32 || c == 127)
        {
            return 0;
        }
        if (c < 128)
        {
            continue;
        }
        if (c < 0xc2 || c > 0xf4 || (c == 0xc2 && *p < 0xa0) || (c == 0xe0 && *p < 0xa0) || (c == 0xed && *p >= 0xa0)
            || (c == 0xf0 && *p < 0x90) || (c == 0xf4 && *p >= 0x90))
        {
            return 0;
        }
        for (int n = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3; n; --n)
        {
            if ((*p++ & 0xc0) != 0x80)
            {
                return 0;
            }
        }
    }
    return 1;
}

static int launcher_fields(struct okpkg_launcher* app, char* text)
{
    char order[4] = "";

    struct field
    {
        const char* key;
        char* value;
        size_t capacity;
    };

#define FIELD(key, value)                                                                                              \
    {                                                                                                                  \
        key, value, sizeof(value)                                                                                      \
    }
    const struct field keys[] = {
        FIELD("ID", app->id),
        FIELD("EXEC", app->exec),
        FIELD("ORDER", order),
        FIELD("ICON", app->icon),
        FIELD("APP_ID", app->app_id),
        FIELD("NAME_EN", app->en),
        FIELD("NAME_ZH", app->zh)
    };
#undef FIELD
    while (text)
    {
        char* line = text;
        text = strchr(line, '\n');
        if (text)
        {
            *text++ = 0;
        }
        if (!*line || *line == '#')
        {
            continue;
        }
        char* value = strchr(line, '=');
        if (!value || !value[1])
        {
            return -1;
        }
        *value++ = 0;
        size_t i = 0, count = sizeof(keys) / sizeof(keys[0]);
        while (i < count && strcmp(keys[i].key, line))
        {
            ++i;
        }
        if (i == count || *keys[i].value || copy_field(keys[i].value, keys[i].capacity, value))
        {
            return -1;
        }
        if (keys[i].value != app->en && keys[i].value != app->zh)
        {
            for (const unsigned char* p = (const unsigned char*)value; *p; ++p)
            {
                if (*p < 32 || *p > 126)
                {
                    return -1;
                }
            }
        }
    }
    if (!*order || !label(app->en) || !label(app->zh))
    {
        return -1;
    }
    for (char* p = order; *p; ++p)
    {
        if (*p < '0' || *p > '9')
        {
            return -1;
        }
        app->order = app->order * 10 + (*p - '0');
    }
    return 0;
}

int okpkg_parse_launcher(
    const struct okpkg_manifest* m,
    const struct okpkg_entry* file,
    const uint8_t* bytes,
    struct okpkg_launcher* app
)
{
    const char* name = okpkg_launcher_file(file->path);
    if (!name || m->layout != OKPKG_LAYOUT_STORE || !readable(m, file) || file->size > OKPKG_LAUNCHER_MAX
        || memchr(bytes, 0, (size_t)file->size))
    {
        return -1;
    }
    char text[OKPKG_LAUNCHER_MAX + 1];
    memcpy(text, bytes, (size_t)file->size);
    text[file->size] = 0;
    memset(app, 0, sizeof(*app));
    if (launcher_fields(app, text) || !*app->id
        || strspn(app->id, "abcdefghijklmnopqrstuvwxyz0123456789-") != strlen(app->id)
        || strlen(name) != strlen(app->id) + 8 || strncmp(name, app->id, strlen(app->id))
        || strncmp(app->exec, "/usr/pkg/bin/", 13))
    {
        return -1;
    }
    unsigned words = 1;
    for (const char* p = app->exec; *p; ++p)
    {
        if (*p == ' ' && (!p[1] || p[1] == ' ' || ++words > 15))
        {
            return -1;
        }
    }
    const char* path = app->exec + sizeof("/usr/pkg/") - 1;
    size_t n = strcspn(path, " ");
    for (size_t i = 0; i < m->count; ++i)
    {
        const struct okpkg_entry* e = &m->entries[i];
        if (e->exported && strlen(e->path) == n && !memcmp(e->path, path, n))
        {
            app->command = e->path + 4;
            app->program = executable_export(m, e->path);
        }
        if (!strcmp(e->path, app->icon) && !strncmp(app->icon, "share/icons/", 12) && readable(m, e) && e->size >= 33
            && e->size <= OKPKG_ICON_MAX)
        {
            app->picture = e;
        }
    }
    if (!app->program)
    {
        return -1;
    }
    if (!*app->icon)
    {
        strcpy(app->icon, "app");
    }
    if (app->picture)
    {
        return 0;
    }
    static const char* const icons[] = {
        "app",
        "terminal",
        "editor",
        "files",
        "settings",
        "tasks",
        "calc",
        "screenshot",
        "logs",
        "viewer",
        "pkg",
        "lockscreen",
        "logout",
        "restart",
        "shutdown",
        "network",
        "network-wait",
        "network-off"
    };
    for (size_t i = 0; i < sizeof(icons) / sizeof(icons[0]); ++i)
    {
        if (!strcmp(app->icon, icons[i]))
        {
            return 0;
        }
    }
    return -1;
}

int okpkg_parse_package(
    const uint8_t* blob,
    size_t size,
    struct okpkg_manifest* manifest,
    const uint8_t** payload,
    size_t* manifest_offset,
    size_t* manifest_size,
    char* error,
    size_t error_size
)
{
    size_t magic = sizeof(package_magic) - 1;
    if (size < magic || memcmp(blob, package_magic, magic))
    {
        return fail(error, error_size, "not an OKPKG 1 package");
    }
    if (size > OKPKG_PACKAGE_MAX + OKPKG_MANIFEST_MAX + 64)
    {
        return fail(error, error_size, "package too large");
    }
    const char* header = (const char*)blob + magic;
    size_t rest = size - magic;
    if (rest < 10 || memcmp(header, "manifest ", 9))
    {
        return fail(error, error_size, "bad package manifest header");
    }
    char digits[8];
    size_t i = 0;
    while (9 + i < rest && header[9 + i] != '\n' && i < 7)
    {
        digits[i] = header[9 + i];
        ++i;
    }
    digits[i] = '\0';
    uint64_t length;
    if (9 + i >= rest || header[9 + i] != '\n' || parse_decimal(digits, OKPKG_MANIFEST_MAX, &length) || !length)
    {
        return fail(error, error_size, "bad package manifest header");
    }
    size_t start = magic + 9 + i + 1;
    if (length > size - start)
    {
        return fail(error, error_size, "package manifest is truncated");
    }
    if (okpkg_parse_manifest((const char*)blob + start, (size_t)length, manifest, error, error_size))
    {
        return -1;
    }
    const uint8_t* data = blob + start + length;
    size_t data_size = size - start - (size_t)length;
    if (data_size != manifest->payload)
    {
        return fail(error, error_size, "package payload length differs from its manifest");
    }
    for (size_t e = 0; e < manifest->count; ++e)
    {
        const struct okpkg_entry* entry = &manifest->entries[e];
        if (manifest->layout == OKPKG_LAYOUT_STORE && okpkg_launcher_file(entry->path))
        {
            struct okpkg_launcher launcher;
            if (okpkg_parse_launcher(manifest, entry, data + entry->offset, &launcher))
            {
                return fail(error, error_size, "invalid launcher or export: %s", entry->path);
            }
        }
        if (entry->kind != OKPKG_FILE)
        {
            continue;
        }
        struct np_sha256 hash;
        uint8_t digest[32];
        np_sha256_init(&hash);
        np_sha256_update(&hash, data + entry->offset, (size_t)entry->size);
        np_sha256_final(&hash, digest);
        if (memcmp(digest, entry->sha256, 32))
        {
            return fail(error, error_size, "payload hash mismatch: %s", entry->path);
        }
    }
    *payload = data;
    if (manifest_offset)
    {
        *manifest_offset = start;
    }
    if (manifest_size)
    {
        *manifest_size = (size_t)length;
    }
    return 0;
}

int okpkg_parse_index(const char* text, size_t size, struct okpkg_index* index, char* error, size_t error_size)
{
    static char copy[OKPKG_INDEX_MAX + 1];
    memset(index, 0, sizeof(*index));
    if (!size || size > OKPKG_INDEX_MAX || text[size - 1] != '\n' || memchr(text, '\0', size))
    {
        return fail(error, error_size, "index is empty, too large or unterminated");
    }
    memcpy(copy, text, size);
    copy[size] = '\0';
    char* line = copy;
    unsigned number = 0;
    int ended = 0;
    while (*line)
    {
        char* newline = strchr(line, '\n');
        *newline = '\0';
        char* next = newline + 1;
        if (ended)
        {
            return fail(error, error_size, "data after the index end");
        }
        if (number == 0)
        {
            if (strcmp(line, index_magic))
            {
                return fail(error, error_size, "not an OKPKGINDEX 1 index");
            }
        }
        else if (number == 1)
        {
            if (strncmp(line, "arch ", 5) || copy_field(index->arch, sizeof(index->arch), line + 5) || !index->arch[0])
            {
                return fail(error, error_size, "bad index architecture");
            }
        }
        else if (number == 2)
        {
            uint64_t serial;
            if (strncmp(line, "serial ", 7) || parse_decimal(line + 7, 0xffffffffu, &serial) || !serial)
            {
                return fail(error, error_size, "bad index serial");
            }
            index->serial = (uint32_t)serial;
        }
        else if (!strcmp(line, "end"))
        {
            ended = 1;
        }
        else
        {
            char* fields[8];
            if (strncmp(line, "pkg ", 4) || split(line + 4, fields, 6) != 6)
            {
                return fail(error, error_size, "bad index line %u", number + 1);
            }
            if (index->count == OKPKG_INDEX_ROWS_MAX)
            {
                return fail(error, error_size, "index holds too many packages");
            }
            struct okpkg_index_row* row = &index->rows[index->count];
            char expected[OKPKG_COMPONENT_MAX + 8];
            if (okpkg_check_name(fields[0]) || okpkg_check_version(fields[1])
                || copy_field(row->name, sizeof(row->name), fields[0])
                || copy_field(row->version, sizeof(row->version), fields[1])
                || copy_field(row->file, sizeof(row->file), fields[3])
                || parse_decimal(fields[4], OKPKG_PACKAGE_MAX + OKPKG_MANIFEST_MAX + 64, &row->size)
                || strlen(fields[5]) != 64 || okpkg_parse_hex(fields[5], 64, row->sha256))
            {
                return fail(error, error_size, "bad index line %u", number + 1);
            }
            if (!strcmp(fields[2], "store"))
            {
                row->layout = OKPKG_LAYOUT_STORE;
            }
            else if (!strcmp(fields[2], "system"))
            {
                row->layout = OKPKG_LAYOUT_SYSTEM;
            }
            else
            {
                return fail(error, error_size, "bad index layout on line %u", number + 1);
            }
            okpkg_format(expected, sizeof(expected), "%s-%s.okpkg", row->name, row->version);
            if (strcmp(expected, row->file))
            {
                return fail(error, error_size, "index file name differs: %s", row->file);
            }
            for (size_t r = 0; r < index->count; ++r)
            {
                if (!strcmp(index->rows[r].name, row->name) && !strcmp(index->rows[r].version, row->version))
                {
                    return fail(error, error_size, "duplicate index package %s %s", row->name, row->version);
                }
            }
            ++index->count;
        }
        ++number;
        line = next;
    }
    if (!ended || number < 3)
    {
        return fail(error, error_size, "index is not terminated by end");
    }
    return 0;
}

int okpkg_parse_signature(const char* text, size_t size, char key_id[17], uint8_t signature[64])
{
    /* "ed25519 " + 16 + " " + 128 + "\n" */
    if (size != 8 + 16 + 1 + 128 + 1 || memcmp(text, "ed25519 ", 8) || text[24] != ' ' || text[153] != '\n')
    {
        return -1;
    }
    uint8_t id[8];
    if (okpkg_parse_hex(text + 8, 16, id) || okpkg_parse_hex(text + 25, 128, signature))
    {
        return -1;
    }
    memcpy(key_id, text + 8, 16);
    key_id[16] = '\0';
    return 0;
}
