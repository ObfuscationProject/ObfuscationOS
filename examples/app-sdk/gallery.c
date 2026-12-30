#include <gui/appkit.h>
#include <gui/gui.h>

struct gallery
{
    ak_app* app;
    ak_view *theme, *menu, *field, *list, *table, *tree, *progress, *scroll, *split, *toast, *dialog;
    unsigned flags;
    int size;
};

static void hide(ak_app* app, int id, void* user)
{
    (void)app;
    (void)id;
    ak_show(user, 0);
}

static void toast(struct gallery* g, const char* message)
{
    ak_set_text(g->toast, message);
    ak_show(g->toast, 1);
    ak_timer(g->app, 1, 3500, 0, hide, g->toast);
}

static void change(ak_view* v, int value, void* user)
{
    struct gallery* g = user;
    if (v == g->theme || v == g->menu)
    {
        if (v == g->theme)
        {
            g->flags = (g->flags & ~AK_DARK) | (value ? AK_DARK : 0);
        }
        else if (value == 0)
        {
            g->size = g->size == 14 ? 17 : 14;
        }
        else if (value == 1)
        {
            g->flags ^= AK_REDUCED_MOTION;
        }
        else
        {
            g->flags ^= AK_RTL;
        }
        if (ak_style(g->app, g->flags, g->size))
        {
            toast(g, "Could not load the fonts");
        }
    }
    else if (v == g->dialog)
    {
        toast(g, value ? "Accepted" : "Cancelled");
    }
    else if (v == g->field)
    {
        toast(g, ak_text(v));
    }
    else if (v == g->list || v == g->table || v == g->tree)
    {
        ak_set_value(g->progress, (value + 1) * 20);
    }
    else
    {
        ak_show(g->dialog, 1);
    }
}

static void drop(ak_view* target, ak_view* source, int row, void* user)
{
    (void)target;
    (void)source;
    struct gallery* g = user;
    ak_set_value(g->progress, (row + 1) * 20);
    toast(g, "Row dropped");
}

static void paint(ak_view* v, gui_canvas* c, int x, int y, void* user)
{
    struct gallery* g = user;
    for (int i = 0; i < 8; i++)
    {
        gui_icon_draw(
            c,
            gui_icon_find(i % 2 ? "editor" : "calc"),
            x + 8,
            y + 8 + 40 * i,
            24,
            g->flags & AK_DARK ? OK_THEME_PAPER : OK_THEME_INK,
            OK_THEME_CINNABAR
        );
        gui_fill(
            c,
            x + 44,
            y + 16 + 40 * i,
            ak_bounds(v).width - 72,
            8,
            g->flags & AK_DARK ? OK_THEME_LINE_DARK : OK_THEME_AGED_LINE
        );
    }
}

static int gallery_build(struct gallery* g)
{
    ak_view *button, *open, *hint;
    g->size = 14;
    if (ak_add(g->app, AK_TABS, (ak_rect){16, 16, 204, 36}, "", change, g, &g->theme) || ak_append(g->theme, 0, "Light")
        || ak_append(g->theme, 0, "Dark")
        || ak_add(g->app, AK_BUTTON, (ak_rect){232, 16, 148, 36}, "Options", NULL, NULL, &button)
        || ak_menu(button, change, g, &g->menu) || ak_append(g->menu, 0, "Text size")
        || ak_append(g->menu, 0, "Reduced motion") || ak_append(g->menu, 0, "Right to left")
        || ak_add(g->app, AK_BUTTON, (ak_rect){392, 16, 172, 36}, "Show dialog", change, g, &open)
        || ak_primary(open, 1)
        || ak_add(g->app, AK_FIELD, (ak_rect){16, 68, 548, 36}, "Edit me and press Enter", change, g, &g->field)
        || ak_add(g->app, AK_SPLIT, (ak_rect){16, 120, 548, 116}, "", NULL, NULL, &g->split)
        || ak_add(g->app, AK_LIST, (ak_rect){16, 120, 200, 116}, "", change, g, &g->list)
        || ak_add(g->app, AK_TABLE, (ak_rect){228, 120, 336, 116}, "", change, g, &g->table)
        || ak_panes(g->split, g->list, g->table) || ak_set_value(g->split, 36) || ak_append(g->list, 0, "Documents")
        || ak_append(g->list, 0, "Music") || ak_append(g->list, 0, "Pictures") || ak_append(g->table, 0, "Name\tSize")
        || ak_append(g->table, 0, "Notes\t2 KB") || ak_append(g->table, 0, "Ridge\t4 KB")
        || ak_add(g->app, AK_TREE, (ak_rect){16, 252, 252, 116}, "", change, g, &g->tree)
        || ak_append(g->tree, 0, "Home") || ak_append(g->tree, 1, "Projects") || ak_append(g->tree, 2, "Gallery")
        || ak_append(g->tree, 1, "Downloads")
        || ak_add(g->app, AK_SCROLL, (ak_rect){280, 252, 284, 116}, "", NULL, NULL, &g->scroll)
        || ak_content(g->scroll, 320, paint, g)
        || ak_add(g->app, AK_PROGRESS, (ak_rect){16, 384, 548, 20}, "", NULL, NULL, &g->progress)
        || ak_set_value(g->progress, 40) || ak_accept(g->progress, drop, g)
        || ak_add(
            g->app,
            AK_LABEL,
            (ak_rect){16, 408, 548, 32},
            "Drag a row to the progress bar or press Enter on a row.",
            NULL,
            NULL,
            &hint
        )
        || ak_add(g->app, AK_DIALOG, (ak_rect){120, 160, 340, 124}, "Accept this choice?", change, g, &g->dialog)
        || ak_add(g->app, AK_TOAST, (ak_rect){100, 390, 380, 44}, "", NULL, NULL, &g->toast))
    {
        return 1;
    }
    return 0;
}

#ifndef GALLERY_TEST
int main(void)
{
    struct gallery g = {0};
    int error = ak_create(&g.app, "org.example.gallery", NULL);
    if (!error)
    {
        error = gallery_build(&g);
    }
    if (!error)
    {
        error = ak_run(g.app, "Widget gallery", 580, 448);
    }
    ak_destroy(g.app);
    return !!error;
}
#endif
