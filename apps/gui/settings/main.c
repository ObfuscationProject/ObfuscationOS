/*
 * desktop-settings: the desktop settings from the command line (docs/NAMING.md);
 * wlsettings is the window for the same file. It edits the okgui settings file (GUI_SETTINGS, or
 * $OKGUI_SETTINGS) with a durable replacement, so the choice survives a
 * power cut; applications read it when they start.
 *
 *   desktop-settings show
 *   desktop-settings names plain|fun       plain (the default) or fun app names
 *   desktop-settings locale zh|en|auto     auto: $LANG decides
 *   desktop-settings name ID               the display name of ID now
 *
 * Markers:
 *   OK_SETTINGS names=plain|fun locale=zh|en|auto path=PATH result=E
 *   OK_SETTINGS name id=ID kind=app|platform|reserved|none value=HEX
 */
#define _GNU_SOURCE
#include "gui.h"
#include "reports.h"

#include <errno.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char** argv)
{
    if (argc < 2 || (strcmp(argv[1], "show") && argc != 3))
    {
        fprintf(stderr, "usage: desktop-settings show | names plain|fun | locale zh|en|auto | name ID\n");
        return 2;
    }
    const char* path = gui_settings_path();
    gui_name_style style;
    gui_locale locale;
    int locale_set;
    int error = 0;
    if (!strcmp(argv[1], "name"))
    {
        gui_names_load(NULL, NULL);
        const char* value = gui_display_name(argv[2], argv[2]);
        char hex[2 * 256 + 1];
        size_t size = strlen(value) < 256 ? strlen(value) : 256;
        gui_hex(hex, value, size);
        static const char* const kinds[] = {"app", "platform", "reserved"};
        const int kind = gui_name_kind_of(argv[2]);
        puts(value);
        if (gui_reports_enabled())
        {
            printf("OK_SETTINGS name id=%s kind=%s value=%s\n", argv[2], kind < 0 ? "none" : kinds[kind], hex);
        }
        return 0;
    }
    if (strcmp(argv[1], "show"))
    {
        const char* key = argv[1];
        const char* value = argv[2];
        int names = !strcmp(key, "names") && (!strcmp(value, "plain") || !strcmp(value, "fun"));
        int locale_key =
            !strcmp(key, "locale") && (!strcmp(value, "zh") || !strcmp(value, "en") || !strcmp(value, "auto"));
        if (!names && !locale_key)
        {
            return 2;
        }
        if (!strcmp(value, "auto"))
        {
            value = NULL;
        }
        error = gui_settings_set(&key, &value, 1);
    }
    gui_settings_read(&style, &locale, &locale_set);
    printf(
        "OK_SETTINGS names=%s locale=%s path=%s result=%d\n",
        style == GUI_NAMES_PLAIN ? "plain" : "fun",
        locale_set ? (locale == GUI_LOCALE_ZH ? "zh" : "en") : "auto",
        gui_reports_enabled() ? path : "-",
        error
    );
    return error ? 1 : 0;
}
