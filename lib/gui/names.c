/*
 * okgui display names (gui.h, docs/NAMING.md): the registry of user-visible
 * component names and the desktop settings that pick plain or fun names and
 * the zh or en locale.
 *
 * Registry: GUI_NAMES_REGISTRY (or $OKGUI_NAMES), lines of six tab-separated
 * fields `id kind name-zh name-en plain-zh plain-en`; `#` comments. kind is
 * `app` (plain by default, the name fields are the opt-in fun names),
 * `platform` (a proper name shown in every mode; the plain fields describe
 * it) or `reserved` (a platform name with no code yet).
 * Settings: GUI_SETTINGS, then the user's own file ($HOME/.config/okgui/
 * settings.conf, unless root), or $OKGUI_SETTINGS alone; `key = value` lines:
 * `names = plain|fun` (plain by default), `locale = zh|en` (else $LANG:
 * zh* is zh, anything else en) and `wallpaper = NAME` (wallpaper.c).
 */
#define _GNU_SOURCE
#include "gui.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ENTRIES 48
#define FIELD 96
#define FIELDS 6

/* fields: id, kind, name zh, name en, plain zh, plain en. */
struct entry
{
    char fields[FIELDS][FIELD];
    gui_name_kind kind;
};

static struct
{
    int loaded;
    struct entry entries[MAX_ENTRIES];
    int count;
    gui_name_style style;
    gui_locale locale;
} names;

static char* trim(char* text)
{
    while (*text == ' ' || *text == '\t')
    {
        ++text;
    }
    char* end = text + strlen(text);
    while (end > text && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n' || end[-1] == '\r'))
    {
        *--end = 0;
    }
    return text;
}

int gui_settings_parse(const char* text, gui_name_style* style, gui_locale* locale, int* locale_set)
{
    *locale_set = 0;
    while (text && *text)
    {
        const char* end = strchr(text, '\n');
        size_t length = end ? (size_t)(end - text) : strlen(text);
        char line[160];
        snprintf(line, sizeof(line), "%.*s", (int)(length < sizeof(line) - 1 ? length : sizeof(line) - 1), text);
        text = end ? end + 1 : NULL;
        char* body = trim(line);
        char* equals = strchr(body, '=');
        if (!*body || *body == '#' || !equals)
        {
            continue;
        }
        *equals = 0;
        char *key = trim(body), *value = trim(equals + 1);
        if (!strcmp(key, "names"))
        {
            if (!strcmp(value, "fun"))
            {
                *style = GUI_NAMES_FUN;
            }
            else if (!strcmp(value, "plain"))
            {
                *style = GUI_NAMES_PLAIN;
            }
            else
            {
                return -1;
            }
        }
        else if (!strcmp(key, "locale"))
        {
            if (!strcmp(value, "zh"))
            {
                *locale = GUI_LOCALE_ZH;
            }
            else if (!strcmp(value, "en"))
            {
                *locale = GUI_LOCALE_EN;
            }
            else
            {
                return -1;
            }
            *locale_set = 1;
        }
    }
    return 0;
}

int gui_names_parse(const char* text)
{
    names.count = 0;
    while (text && *text)
    {
        const char* end = strchr(text, '\n');
        size_t length = end ? (size_t)(end - text) : strlen(text);
        char line[FIELDS * FIELD + 8];
        if (length >= sizeof(line))
        {
            return -1;
        }
        memcpy(line, text, length);
        line[length] = 0;
        text = end ? end + 1 : NULL;
        if (!line[0] || line[0] == '#')
        {
            continue;
        }
        if (names.count == MAX_ENTRIES)
        {
            return -1;
        }
        struct entry* entry = &names.entries[names.count];
        char* cursor = line;
        for (int field = 0; field < FIELDS; ++field)
        {
            char* tab = field < FIELDS - 1 ? strchr(cursor, '\t') : NULL;
            if (field < FIELDS - 1 && !tab)
            {
                return -1;
            }
            if (tab)
            {
                *tab = 0;
            }
            size_t size = strlen(cursor);
            if (!size || size >= FIELD || (field == FIELDS - 1 && strchr(cursor, '\t')))
            {
                return -1;
            }
            memcpy(entry->fields[field], cursor, size + 1);
            cursor = tab ? tab + 1 : cursor + size;
        }
        if (!strcmp(entry->fields[1], "app"))
        {
            entry->kind = GUI_NAME_APP;
        }
        else if (!strcmp(entry->fields[1], "platform"))
        {
            entry->kind = GUI_NAME_PLATFORM;
        }
        else if (!strcmp(entry->fields[1], "reserved"))
        {
            entry->kind = GUI_NAME_RESERVED;
        }
        else
        {
            return -1;
        }
        for (int index = 0; index < names.count; ++index)
        {
            if (!strcmp(names.entries[index].fields[0], entry->fields[0]))
            {
                return -1; /* one entry per id */
            }
        }
        ++names.count;
    }
    return 0;
}

void gui_names_configure(gui_name_style style, gui_locale locale)
{
    names.style = style;
    names.locale = locale;
    names.loaded = 1;
}

struct gui_settings_view
{
    char *own, *system;
};

static int read_layers(gui_name_style* style, gui_locale* locale, int* locale_set, gui_settings_view* view);

/* One settings file over the values so far; a malformed file changes nothing. */
static int read_settings(const char* path, gui_name_style* style, gui_locale* locale, int* locale_set, char** keep)
{
    char* data = NULL;
    size_t length = 0;
    int error = gui_read_regular(path, 4096, &data, &length);
    if (error)
    {
        return error;
    }
    gui_name_style next_style = *style;
    gui_locale next_locale = *locale;
    int next_set = 0;
    if (!gui_settings_parse(data, &next_style, &next_locale, &next_set))
    {
        *style = next_style;
        if (next_set)
        {
            *locale = next_locale;
            *locale_set = 1;
        }
    }
    if (keep)
    {
        *keep = data;
    }
    else
    {
        free(data);
    }
    return 0;
}

static int load_names(const char* registry, const char* settings, gui_settings_view* view)
{
    const char* registry_path = registry ? registry : getenv("OKGUI_NAMES");
    char* data = NULL;
    size_t length = 0;
    gui_name_style style = GUI_NAMES_PLAIN;
    const char* lang = getenv("LANG");
    gui_locale locale = GUI_LOCALE_EN;
    int locale_set = 0, error = 0;
    if (settings)
    {
        read_settings(settings, &style, &locale, &locale_set, NULL);
    }
    else
    {
        read_layers(&style, &locale, &locale_set, view);
    }
    if (!locale_set)
    {
        locale = lang && !strncmp(lang, "zh", 2) ? GUI_LOCALE_ZH : GUI_LOCALE_EN;
    }
    gui_names_configure(style, locale);
    error = gui_read_file(registry_path ? registry_path : GUI_NAMES_REGISTRY, 65536, &data, &length);
    if (!error && gui_names_parse(data))
    {
        error = EINVAL;
    }
    if (error)
    {
        names.count = 0;
    }
    free(data);
    return error;
}

int gui_names_load(const char* registry, const char* settings)
{
    return load_names(registry, settings, NULL);
}

int gui_appearance_visit(
    char* wallpaper,
    size_t capacity,
    void (*visit)(void*, const gui_settings_view*),
    void* context
)
{
    gui_settings_view view = {0};
    int error = load_names(NULL, NULL, &view);
    if (wallpaper)
    {
        gui_settings_lookup(&view, "wallpaper", wallpaper, capacity);
    }
    if (visit)
    {
        visit(context, &view);
    }
    free(view.own);
    free(view.system);
    return error;
}

int gui_appearance_load(char* wallpaper, size_t capacity)
{
    return gui_appearance_visit(wallpaper, capacity, NULL, NULL);
}

static const struct entry* find(const char* id)
{
    if (!names.loaded)
    {
        gui_names_load(NULL, NULL);
    }
    for (int index = 0; index < names.count; ++index)
    {
        if (!strcmp(names.entries[index].fields[0], id))
        {
            return &names.entries[index];
        }
    }
    return NULL;
}

const char* gui_display_name_as(const char* id, gui_name_style style, const char* fallback)
{
    const struct entry* entry = find(id);
    if (!entry)
    {
        return fallback;
    }
    /* A platform name is a proper name: the same in both styles. */
    const int plain = entry->kind == GUI_NAME_APP && style == GUI_NAMES_PLAIN;
    return entry->fields[(plain ? 4 : 2) + (names.locale == GUI_LOCALE_EN ? 1 : 0)];
}

const char* gui_display_name(const char* id, const char* fallback)
{
    if (!names.loaded)
    {
        gui_names_load(NULL, NULL);
    }
    return gui_display_name_as(id, names.style, fallback);
}

const char* gui_display_description(const char* id, const char* fallback)
{
    const struct entry* entry = find(id);
    return entry ? entry->fields[4 + (names.locale == GUI_LOCALE_EN ? 1 : 0)] : fallback;
}

int gui_name_kind_of(const char* id)
{
    const struct entry* entry = find(id);
    return entry ? (int)entry->kind : -1;
}

const char* gui_names_id(int index)
{
    if (!names.loaded)
    {
        gui_names_load(NULL, NULL);
    }
    return index >= 0 && index < names.count ? names.entries[index].fields[0] : NULL;
}

gui_name_style gui_names_style(void)
{
    return names.style;
}

gui_locale gui_names_locale(void)
{
    return names.locale;
}

const char* gui_text(const char* en, const char* zh)
{
    if (!names.loaded)
    {
        gui_names_load(NULL, NULL);
    }
    return names.locale == GUI_LOCALE_ZH ? zh : en;
}

const char* gui_settings_path(void)
{
    static char own[512];
    const char *path = getenv("OKGUI_SETTINGS"), *home = getenv("HOME");
    if (path)
    {
        return path;
    }
    /* Root administers the system's file; anyone else has a file of their own. */
    if (geteuid() == 0 || !home || home[0] != '/'
        || snprintf(own, sizeof(own), "%s/.config/okgui/settings.conf", home) >= (int)sizeof(own))
    {
        return GUI_SETTINGS;
    }
    return own;
}

int gui_settings_read(gui_name_style* style, gui_locale* locale, int* locale_set)
{
    return read_layers(style, locale, locale_set, NULL);
}

static int read_layers(gui_name_style* style, gui_locale* locale, int* locale_set, gui_settings_view* view)
{
    *style = GUI_NAMES_PLAIN;
    *locale = GUI_LOCALE_EN;
    *locale_set = 0;
    const char* path = gui_settings_path();
    int layered = strcmp(path, GUI_SETTINGS) != 0 && !getenv("OKGUI_SETTINGS");
    int system = layered ? read_settings(GUI_SETTINGS, style, locale, locale_set, view ? &view->system : NULL) : ENOENT;
    int error = read_settings(path, style, locale, locale_set, view ? &view->own : NULL);
    return error && system ? error : 0;
}

/* The value of `key` in settings text (the last line wins), or 0. */
static int setting(const char* text, const char* key, char* value, size_t capacity)
{
    int found = 0;
    for (const char* line = text; line && *line; line = strchr(line, '\n'), line = line ? line + 1 : NULL)
    {
        char copy[160];
        size_t length = strcspn(line, "\n");
        snprintf(copy, sizeof(copy), "%.*s", (int)(length < sizeof(copy) - 1 ? length : sizeof(copy) - 1), line);
        char *body = trim(copy), *equals = strchr(body, '=');
        if (*body == '#' || !equals)
        {
            continue;
        }
        *equals = 0;
        if (!strcmp(trim(body), key))
        {
            snprintf(value, capacity, "%s", trim(equals + 1));
            found = 1;
        }
    }
    return found;
}

int gui_settings_get(const char* key, char* value, size_t capacity)
{
    const char* paths[2] = {gui_settings_path(), GUI_SETTINGS};
    int count = getenv("OKGUI_SETTINGS") || !strcmp(paths[0], paths[1]) ? 1 : 2;
    for (int index = 0; index < count; ++index)
    {
        char* data = NULL;
        size_t length = 0;
        if (gui_read_regular(paths[index], 4096, &data, &length))
        {
            continue;
        }
        int found = setting(data, key, value, capacity);
        free(data);
        if (found)
        {
            return 1;
        }
    }
    return 0;
}

int gui_settings_own(const char* key)
{
    char *data = NULL, value[160];
    size_t length = 0;
    const int found =
        !gui_read_regular(gui_settings_path(), 4096, &data, &length) && setting(data, key, value, sizeof(value));
    free(data);
    return found;
}

static int make_parents(const char* path)
{
    char directory[512];
    snprintf(directory, sizeof(directory), "%s", path);
    char* last = strrchr(directory, '/');
    if (!last || last == directory)
    {
        return 0;
    }
    *last = 0;
    for (char* slash = directory + 1;; ++slash)
    {
        slash += strcspn(slash, "/");
        char kept = *slash;
        *slash = 0;
        if (mkdir(directory, 0755) == 0)
        {
            int error = gui_sync_parent(directory);
            if (error)
            {
                return error;
            }
        }
        else if (errno != EEXIST)
        {
            /* An ancestor this user may not write or even name: only a
             * missing last directory is an error. */
            struct stat status;
            if (stat(directory, &status))
            {
                return errno;
            }
        }
        if (!kept)
        {
            return 0;
        }
        *slash = kept;
    }
}

int gui_settings_lookup(const gui_settings_view* view, const char* key, char* value, size_t capacity)
{
    if (!view)
    {
        return gui_settings_get(key, value, capacity);
    }
    return setting(view->own, key, value, capacity) || setting(view->system, key, value, capacity);
}

static int update_settings(
    const char* path,
    const char* const* keys,
    const char* const* values,
    int count,
    int* replaced,
    const gui_settings_edit* edit
)
{
    char *old = NULL, text[4096];
    size_t length = 0, used = 0;
    int error = gui_read_regular(path, sizeof(text) - 512, &old, &length);
    if (error && error != ENOENT)
    {
        return error;
    }
    if (error)
    {
        used = (size_t)snprintf(text, sizeof(text), "# okgui settings (docs/NAMING.md)\n");
    }
    if (edit)
    {
        char* system = NULL;
        error = 0;
        if (!getenv("OKGUI_SETTINGS") && strcmp(path, GUI_SETTINGS))
        {
            error = gui_read_regular(GUI_SETTINGS, sizeof(text), &system, &length);
        }
        if (!error || error == ENOENT)
        {
            gui_settings_view view = {old, system};
            error = edit->prepare(edit->context, &view);
        }
        free(system);
        if (error)
        {
            free(old);
            return error;
        }
    }
    /* Every line that does not set one of the keys stays as it is. */
    for (const char* line = old; line && *line;)
    {
        size_t size = strcspn(line, "\n");
        char copy[160];
        snprintf(copy, sizeof(copy), "%.*s", (int)(size < sizeof(copy) - 1 ? size : sizeof(copy) - 1), line);
        char *body = trim(copy), *equals = strchr(body, '=');
        int replaced = 0;
        if (*body != '#' && equals)
        {
            *equals = 0;
            for (int index = 0; index < count; ++index)
            {
                replaced |= !strcmp(trim(body), keys[index]);
            }
        }
        if (!replaced)
        {
            memcpy(text + used, line, size);
            used += size;
            text[used++] = '\n';
        }
        line += size + (line[size] == '\n');
    }
    free(old);
    for (int index = 0; index < count; ++index)
    {
        if (values[index])
        {
            int wrote = snprintf(text + used, sizeof(text) - used, "%s = %s\n", keys[index], values[index]);
            if (wrote < 0 || (size_t)wrote >= sizeof(text) - used)
            {
                return EFBIG;
            }
            used += (size_t)wrote;
        }
    }
    /* Readers ignore the whole file on a malformed names or locale line. */
    text[used] = 0;
    gui_name_style style;
    gui_locale locale;
    int locale_set;
    if (gui_settings_parse(text, &style, &locale, &locale_set))
    {
        return EINVAL;
    }
    return gui_durable_write_result(path, text, used, replaced);
}

int gui_settings_set(const char* const* keys, const char* const* values, int count)
{
    int replaced;
    return gui_settings_set_result(keys, values, count, &replaced);
}

int gui_settings_set_result(const char* const* keys, const char* const* values, int count, int* replaced)
{
    return gui_settings_apply(keys, values, count, replaced, NULL);
}

int gui_settings_apply(
    const char* const* keys,
    const char* const* values,
    int count,
    int* replaced,
    const gui_settings_edit* edit
)
{
    *replaced = 0;
    const char* path = gui_settings_path();
    char lock[600];
    if (snprintf(lock, sizeof(lock), "%s.lock", path) >= (int)sizeof(lock))
    {
        return ENAMETOOLONG;
    }
    /* The greeter also reads the system file under a different UID. */
    int system = !strcmp(path, GUI_SETTINGS);
    mode_t previous = system ? umask(022) : 0;
    int error = make_parents(path);
    if (!error)
    {
        /* The settings inode changes on every rename. Keep the lock inode. */
        int fd = open(lock, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0)
        {
            error = errno;
        }
        else
        {
            while (flock(fd, LOCK_EX))
            {
                if (errno != EINTR)
                {
                    error = errno;
                    break;
                }
            }
            if (!error)
            {
                error = update_settings(path, keys, values, count, replaced, edit);
            }
            close(fd);
        }
    }
    if (system)
    {
        umask(previous);
    }
    return error;
}

int gui_settings_save(gui_name_style style, int locale_set, gui_locale locale)
{
    const char* const keys[] = {"names", "locale"};
    const char* const values[] = {
        style == GUI_NAMES_PLAIN ? "plain" : "fun",
        !locale_set               ? NULL
        : locale == GUI_LOCALE_ZH ? "zh"
                                  : "en"
    };
    return gui_settings_set(keys, values, 2);
}
