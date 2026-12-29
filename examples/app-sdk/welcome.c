#include <gui/appkit.h>

static void close_window(ak_view* sender, int value, void* user)
{
    (void)sender;
    (void)value;
    ak_quit(user);
}

int main(void)
{
    ak_app* app = NULL;
    ak_view *greeting, *done;
    int error = ak_create(&app, "org.example.welcome", NULL);
    if (!error)
    {
        error = ak_add(app, AK_LABEL, (ak_rect){20, 16, 240, 32}, "Hello from ObfuscationOS!", NULL, NULL, &greeting);
    }
    if (!error)
    {
        error = ak_add(app, AK_BUTTON, (ak_rect){160, 64, 96, 32}, "Done", close_window, app, &done);
    }
    if (!error)
    {
        error = ak_primary(done, 1);
    }
    if (!error)
    {
        error = ak_run(app, "Welcome", 280, 120);
    }
    ak_destroy(app);
    return !!error;
}
