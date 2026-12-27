/* Exercise a real window action and the CLI without opening a window. */
#define main settings_cli
#include "../../apps/gui/settings/main.c"
#undef main
#define main settings_window
#include "../../apps/gui/settings/wlsettings.c"
#undef main
#include "../../apps/gui/settings/prefs.c"

#include <unistd.h>

int gui_set_text(gui_widget* widget, const char* value)
{
    (void)widget;
    (void)value;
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
    checkpoint("opened");
    return __real_write(fd, data, size);
}

int __real_rename(const char*, const char*);

int __wrap_rename(const char* from, const char* to)
{
    checkpoint("closed");
    int result = __real_rename(from, to);
    checkpoint("renamed");
    return result;
}

int main(int argc, char** argv)
{
    if (argc == 3 && !strcmp(argv[1], "file"))
    {
        return gui_durable_write(gui_settings_path(), argv[2], strlen(argv[2]));
    }
    if (argc == 2 && !strcmp(argv[1], "window"))
    {
        prefs_app app = {.io = {.save = real_save}};
        wallpaper_action(NULL, GUI_WALLPAPER_PAPER, &app);
        return 0;
    }
    return settings_cli(argc, argv);
}
