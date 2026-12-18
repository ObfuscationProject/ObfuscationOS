/*
 * desktop-settings: the desktop's settings until the Settings app exists
 * (docs/NAMING.md). It edits the okgui settings file (GUI_SETTINGS, or
 * $OKGUI_SETTINGS) with a durable replacement, so the choice survives a
 * power cut; applications read it when they start.
 *
 *   desktop-settings show
 *   desktop-settings names fun|plain       fun (joke) or plain display names
 *   desktop-settings locale zh|en|auto     auto: $LANG decides
 *   desktop-settings name ID               the display name of ID now
 *
 * Markers:
 *   OK_SETTINGS names=fun|plain locale=zh|en|auto path=PATH result=E
 *   OK_SETTINGS name id=ID value=HEX
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "gui.h"

static const char *settings_path(void)
{
    const char *path = getenv("OKGUI_SETTINGS");
    return path ? path : GUI_SETTINGS;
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

int main(int argc, char **argv)
{
    if (argc < 2 || (strcmp(argv[1], "show") && argc != 3)) {
        fprintf(stderr, "usage: desktop-settings show | names fun|plain | locale zh|en|auto | name ID\n");
        return 2;
    }
    const char *path = settings_path();
    gui_name_style style = GUI_NAMES_FUN;
    gui_locale locale = GUI_LOCALE_EN;
    int locale_set = 0;
    char *data = NULL;
    size_t length = 0;
    if (!gui_read_file(path, 4096, &data, &length)) {
        gui_settings_parse(data, &style, &locale, &locale_set);
        free(data);
    }
    int error = 0;
    if (!strcmp(argv[1], "name")) {
        gui_names_load(NULL, NULL);
        const char *value = gui_display_name(argv[2], argv[2]);
        char hex[2 * 256 + 1];
        size_t size = strlen(value) < 256 ? strlen(value) : 256;
        gui_hex(hex, value, size);
        printf("%s\nOK_SETTINGS name id=%s value=%s\n", value, argv[2], hex);
        return 0;
    }
    if (!strcmp(argv[1], "names")) {
        if (!strcmp(argv[2], "fun"))
            style = GUI_NAMES_FUN;
        else if (!strcmp(argv[2], "plain"))
            style = GUI_NAMES_PLAIN;
        else
            return 2;
    } else if (!strcmp(argv[1], "locale")) {
        if (!strcmp(argv[2], "zh") || !strcmp(argv[2], "en")) {
            locale = !strcmp(argv[2], "zh") ? GUI_LOCALE_ZH : GUI_LOCALE_EN;
            locale_set = 1;
        } else if (!strcmp(argv[2], "auto")) {
            locale_set = 0;
        } else {
            return 2;
        }
    } else if (strcmp(argv[1], "show")) {
        return 2;
    }
    if (strcmp(argv[1], "show")) {
        char text[128];
        int used = snprintf(text, sizeof(text), "# desktop-settings (docs/NAMING.md)\nnames = %s\n%s%s%s",
                            style == GUI_NAMES_PLAIN ? "plain" : "fun", locale_set ? "locale = " : "",
                            locale_set ? (locale == GUI_LOCALE_ZH ? "zh" : "en") : "", locale_set ? "\n" : "");
        error = make_parent(path);
        if (!error)
            error = gui_durable_write(path, text, (size_t)used);
    }
    printf("OK_SETTINGS names=%s locale=%s path=%s result=%d\n", style == GUI_NAMES_PLAIN ? "plain" : "fun",
           locale_set ? (locale == GUI_LOCALE_ZH ? "zh" : "en") : "auto", path, error);
    return error ? 1 : 0;
}
