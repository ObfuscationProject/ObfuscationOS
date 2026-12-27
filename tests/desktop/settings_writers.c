/* Exercise a real window action and the CLI without opening a window. */
#define main settings_cli
#include "../../apps/gui/settings/main.c"
#undef main
#define main settings_window
#include "../../apps/gui/settings/wlsettings.c"
#undef main
#include "../../apps/gui/settings/prefs.c"

#include <sys/stat.h>
#include <unistd.h>

#include <assert.h>

static char message[160];
static int fail_write, fail_directory;

int __real_fsync(int);

int __wrap_fsync(int fd)
{
    struct stat status;
    if (fail_directory && !fstat(fd, &status) && S_ISDIR(status.st_mode))
    {
        errno = EIO;
        return -1;
    }
    return __real_fsync(fd);
}

int gui_set_text(gui_widget* widget, const char* value)
{
    (void)widget;
    snprintf(message, sizeof(message), "%s", value);
    return 0;
}

static void checkpoint(const char* phase)
{
    if (getenv("PAUSE_AT") && !strcmp(getenv("PAUSE_AT"), phase))
    {
        unsetenv("PAUSE_AT");
        puts(phase);
        fflush(stdout);
        if (getchar() == EOF)
        {
            _exit(2);
        }
    }
}

int __real_flock(int, int);

int __wrap_flock(int fd, int operation)
{
    checkpoint("locking");
    return __real_flock(fd, operation);
}

ssize_t __real_write(int, const void*, size_t);

ssize_t __wrap_write(int fd, const void* data, size_t size)
{
    if (fail_write)
    {
        fail_write = 0;
        errno = ENOSPC;
        return -1;
    }
    checkpoint("opened");
    return __real_write(fd, data, size);
}

int __real_renameat(int, const char*, int, const char*);

int __wrap_renameat(int parent, const char* from, int target, const char* to)
{
    assert(parent == target && !strchr(from, '/') && !strchr(to, '/') && strcmp(from, to));
    assert(strlen(from) <= 10);
    checkpoint("closed");
    int result = __real_renameat(parent, from, target, to);
    checkpoint("renamed");
    return result;
}

int main(int argc, char** argv)
{
    if (argc == 3 && !strcmp(argv[1], "file"))
    {
        return gui_durable_write(gui_settings_path(), argv[2], strlen(argv[2]));
    }
    if (argc == 2 && !strcmp(argv[1], "collision"))
    {
        char leaf[11];
        snprintf(leaf, sizeof(leaf), ".g%06x00", (unsigned)getpid() & 0xffffff);
        assert(!gui_durable_write(leaf, "old", 3));
        assert(!gui_durable_write("other", "new", 3));
        char* data;
        size_t length;
        assert(!gui_read_file(leaf, 16, &data, &length) && !strcmp(data, "old"));
        free(data);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "recover"))
    {
        gui_widget names = {0}, language = {0}, wallpaper = {0};
        gui_chrome chrome = {0};
        prefs_app app = {
            .io = {.save = real_save},
            .chrome = &chrome,
            .names = &names,
            .language = &language,
            .wallpaper = &wallpaper
        };
        prefs_set(&app, 1, PREFS_LOCALE_ZH, GUI_WALLPAPER_MOUNTAINS);
        prefs_titles(&app, "Upsettings", "Settings");
        app.retitled = 0;
        fail_write = 1;
        names.selected = 0;
        names_action(&names, 0, &app);
        assert(names.selected == 1 && app.plain && !app.retitled && !strcmp(chrome.name, "Settings"));
        assert(strstr(message, "Not saved"));
        fail_write = 1;
        language.selected = PREFS_LOCALE_EN;
        language_action(&language, language.selected, &app);
        assert(language.selected == PREFS_LOCALE_ZH && app.locale_mode == PREFS_LOCALE_ZH);
        fail_write = 1;
        wallpaper.selected = GUI_WALLPAPER_PAPER;
        wallpaper_action(&wallpaper, wallpaper.selected, &app);
        assert(wallpaper.selected == GUI_WALLPAPER_MOUNTAINS && app.wallpaper_choice == wallpaper.selected);
        wallpaper.selected = GUI_WALLPAPER_PAPER;
        wallpaper_action(&wallpaper, wallpaper.selected, &app);
        assert(app.plain && app.wallpaper_choice == wallpaper.selected && strstr(message, "Saved."));
        fail_directory = 1;
        names.selected = 0;
        names_action(&names, 0, &app);
        assert(!names.selected && !app.plain && app.retitled && !strcmp(chrome.name, "Upsettings"));
        assert(strstr(message, "sync failed"));
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "window"))
    {
        gui_widget wallpaper = {0};
        prefs_app app = {.io = {.save = real_save}};
        wallpaper_action(&wallpaper, GUI_WALLPAPER_PAPER, &app);
        return 0;
    }
    return settings_cli(argc, argv);
}
