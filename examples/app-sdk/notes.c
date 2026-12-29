#include <errno.h>

#include <gui/appkit.h>
#include <stdlib.h>

struct note
{
    ak_app* app;
    ak_view *field, *status;
};

static void save(ak_view* sender, int value, void* user)
{
    (void)sender;
    (void)value;
    struct note* n = user;
    int error = ak_save(n->app, "note", ak_text(n->field));
    ak_set_text(n->status, error ? "Save failed" : "Saved");
    ak_focus(n->field);
}

int main(void)
{
    struct note n = {0};
    ak_view* button;
    char* text = NULL;
    int error = ak_create(&n.app, "org.example.notes", NULL);
    if (!error)
    {
        error = ak_load(n.app, "note", &text);
        if (error == ENOENT)
        {
            error = 0;
        }
    }
    if (!error)
    {
        error = ak_add(n.app, AK_FIELD, (ak_rect){16, 16, 400, 36}, text, save, &n, &n.field);
    }
    free(text);
    if (!error)
    {
        error = ak_add(n.app, AK_LABEL, (ak_rect){16, 64, 272, 32}, "Enter to save this note", NULL, NULL, &n.status);
    }
    if (!error)
    {
        error = ak_add(n.app, AK_BUTTON, (ak_rect){304, 64, 112, 32}, "Save", save, &n, &button);
    }
    if (!error)
    {
        error = ak_run(n.app, "Notes", 432, 112);
    }
    ak_destroy(n.app);
    return !!error;
}
