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
 * Settings: GUI_SETTINGS (or $OKGUI_SETTINGS), `key = value` lines:
 * `names = plain|fun` (plain by default) and `locale = zh|en` (else $LANG:
 * zh* is zh, anything else en).
 */
#include "gui.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_ENTRIES 48
#define FIELD 96
#define FIELDS 6

/* fields: id, kind, name zh, name en, plain zh, plain en. */
struct entry {
    char fields[FIELDS][FIELD];
    gui_name_kind kind;
};

static struct {
    int loaded;
    struct entry entries[MAX_ENTRIES];
    int count;
    gui_name_style style;
    gui_locale locale;
} names;

static char *trim(char *text)
{
    while (*text == ' ' || *text == '\t')
        ++text;
    char *end = text + strlen(text);
    while (end > text && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n' || end[-1] == '\r'))
        *--end = 0;
    return text;
}

int gui_settings_parse(const char *text, gui_name_style *style, gui_locale *locale, int *locale_set)
{
    *locale_set = 0;
    while (text && *text) {
        const char *end = strchr(text, '\n');
        size_t length = end ? (size_t)(end - text) : strlen(text);
        char line[160];
        snprintf(line, sizeof(line), "%.*s", (int)(length < sizeof(line) - 1 ? length : sizeof(line) - 1), text);
        text = end ? end + 1 : NULL;
        char *body = trim(line);
        char *equals = strchr(body, '=');
        if (!*body || *body == '#' || !equals)
            continue;
        *equals = 0;
        char *key = trim(body), *value = trim(equals + 1);
        if (!strcmp(key, "names")) {
            if (!strcmp(value, "fun"))
                *style = GUI_NAMES_FUN;
            else if (!strcmp(value, "plain"))
                *style = GUI_NAMES_PLAIN;
            else
                return -1;
        } else if (!strcmp(key, "locale")) {
            if (!strcmp(value, "zh"))
                *locale = GUI_LOCALE_ZH;
            else if (!strcmp(value, "en"))
                *locale = GUI_LOCALE_EN;
            else
                return -1;
            *locale_set = 1;
        }
    }
    return 0;
}

int gui_names_parse(const char *text)
{
    names.count = 0;
    while (text && *text) {
        const char *end = strchr(text, '\n');
        size_t length = end ? (size_t)(end - text) : strlen(text);
        char line[FIELDS * FIELD + 8];
        if (length >= sizeof(line))
            return -1;
        memcpy(line, text, length);
        line[length] = 0;
        text = end ? end + 1 : NULL;
        if (!line[0] || line[0] == '#')
            continue;
        if (names.count == MAX_ENTRIES)
            return -1;
        struct entry *entry = &names.entries[names.count];
        char *cursor = line;
        for (int field = 0; field < FIELDS; ++field) {
            char *tab = field < FIELDS - 1 ? strchr(cursor, '\t') : NULL;
            if (field < FIELDS - 1 && !tab)
                return -1;
            if (tab)
                *tab = 0;
            size_t size = strlen(cursor);
            if (!size || size >= FIELD || (field == FIELDS - 1 && strchr(cursor, '\t')))
                return -1;
            memcpy(entry->fields[field], cursor, size + 1);
            cursor = tab ? tab + 1 : cursor + size;
        }
        if (!strcmp(entry->fields[1], "app"))
            entry->kind = GUI_NAME_APP;
        else if (!strcmp(entry->fields[1], "platform"))
            entry->kind = GUI_NAME_PLATFORM;
        else if (!strcmp(entry->fields[1], "reserved"))
            entry->kind = GUI_NAME_RESERVED;
        else
            return -1;
        for (int index = 0; index < names.count; ++index)
            if (!strcmp(names.entries[index].fields[0], entry->fields[0]))
                return -1; /* one entry per id */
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

int gui_names_load(const char *registry, const char *settings)
{
    const char *registry_path = registry ? registry : getenv("OKGUI_NAMES");
    const char *settings_path = settings ? settings : getenv("OKGUI_SETTINGS");
    char *data = NULL;
    size_t length = 0;
    gui_name_style style = GUI_NAMES_PLAIN;
    const char *lang = getenv("LANG");
    gui_locale locale = lang && !strncmp(lang, "zh", 2) ? GUI_LOCALE_ZH : GUI_LOCALE_EN;
    int locale_set = 0, error = 0;
    if (!gui_read_file(settings_path ? settings_path : GUI_SETTINGS, 4096, &data, &length)) {
        gui_name_style parsed_style = style;
        gui_locale parsed_locale = locale;
        if (!gui_settings_parse(data, &parsed_style, &parsed_locale, &locale_set)) {
            style = parsed_style;
            if (locale_set)
                locale = parsed_locale;
        }
        free(data);
    }
    gui_names_configure(style, locale);
    data = NULL;
    error = gui_read_file(registry_path ? registry_path : GUI_NAMES_REGISTRY, 65536, &data, &length);
    if (!error && gui_names_parse(data))
        error = EINVAL;
    if (error)
        names.count = 0;
    free(data);
    return error;
}

static const struct entry *find(const char *id)
{
    if (!names.loaded)
        gui_names_load(NULL, NULL);
    for (int index = 0; index < names.count; ++index)
        if (!strcmp(names.entries[index].fields[0], id))
            return &names.entries[index];
    return NULL;
}

const char *gui_display_name_as(const char *id, gui_name_style style, const char *fallback)
{
    const struct entry *entry = find(id);
    if (!entry)
        return fallback;
    /* A platform name is a proper name: the same in both styles. */
    const int plain = entry->kind == GUI_NAME_APP && style == GUI_NAMES_PLAIN;
    return entry->fields[(plain ? 4 : 2) + (names.locale == GUI_LOCALE_EN ? 1 : 0)];
}

const char *gui_display_name(const char *id, const char *fallback)
{
    if (!names.loaded)
        gui_names_load(NULL, NULL);
    return gui_display_name_as(id, names.style, fallback);
}

const char *gui_display_description(const char *id, const char *fallback)
{
    const struct entry *entry = find(id);
    return entry ? entry->fields[4 + (names.locale == GUI_LOCALE_EN ? 1 : 0)] : fallback;
}

int gui_name_kind_of(const char *id)
{
    const struct entry *entry = find(id);
    return entry ? (int)entry->kind : -1;
}

const char *gui_names_id(int index)
{
    if (!names.loaded)
        gui_names_load(NULL, NULL);
    return index >= 0 && index < names.count ? names.entries[index].fields[0] : NULL;
}

gui_name_style gui_names_style(void) { return names.style; }
gui_locale gui_names_locale(void) { return names.locale; }

const char *gui_settings_path(void)
{
    const char *path = getenv("OKGUI_SETTINGS");
    return path ? path : GUI_SETTINGS;
}

int gui_settings_read(gui_name_style *style, gui_locale *locale, int *locale_set)
{
    *style = GUI_NAMES_PLAIN;
    *locale = GUI_LOCALE_EN;
    *locale_set = 0;
    char *data = NULL;
    size_t length = 0;
    int error = gui_read_file(gui_settings_path(), 4096, &data, &length);
    if (!error) {
        gui_settings_parse(data, style, locale, locale_set);
        free(data);
    }
    return error;
}

static int make_parent(const char *path)
{
    char directory[512];
    snprintf(directory, sizeof(directory), "%s", path);
    char *slash = strrchr(directory, '/');
    if (!slash || slash == directory)
        return 0;
    *slash = 0;
    if (mkdir(directory, 0755) == 0)
        return gui_sync_parent(directory);
    return errno == EEXIST ? 0 : errno;
}

int gui_settings_save(gui_name_style style, int locale_set, gui_locale locale)
{
    char text[128];
    int used = snprintf(text, sizeof(text), "# okgui settings (docs/NAMING.md)\nnames = %s\n%s%s%s",
                        style == GUI_NAMES_PLAIN ? "plain" : "fun", locale_set ? "locale = " : "",
                        locale_set ? (locale == GUI_LOCALE_ZH ? "zh" : "en") : "", locale_set ? "\n" : "");
    const char *path = gui_settings_path();
    int error = make_parent(path);
    return error ? error : gui_durable_write(path, text, (size_t)used);
}
