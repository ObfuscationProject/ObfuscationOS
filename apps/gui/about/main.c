#include "appkit.h"
#include "gui.h"

#include <stdlib.h>
#include <string.h>

static void done(ak_view* button, int index, void* user)
{
    ak_quit(user);
}

static int build(ak_app* app)
{
    ak_view *label, *list, *button;
    const char* lines[] = {
        "ObfuscationOS",
        gui_text("Test release. Back up your work outside the system.", "这是测试版，请在系统外另存一份备份。"),
        gui_text("Include VERSION_ID below when reporting a problem.", "反馈问题时，请附上下方的 VERSION_ID。")
    };
    for (int i = 0; i < 3; ++i)
    {
        int error = ak_add(app, AK_LABEL, (ak_rect){16, 12 + i * 26, 440, 26}, lines[i], NULL, NULL, &label);
        if (error)
        {
            return error;
        }
    }
    int error = ak_add(app, AK_LIST, (ak_rect){16, 100, 440, 128}, "", NULL, NULL, &list);
    if (error)
    {
        return error;
    }
    char* release = NULL;
    size_t length;
    int rows = 0;
    if (!ak_read("/etc/os-release", 4096, &release, &length))
    {
        char* next = NULL;
        for (char* line = strtok_r(release, "\r\n", &next); line && !error; line = strtok_r(NULL, "\r\n", &next))
        {
            error = ak_append(list, 0, line);
            rows++;
        }
        free(release);
    }
    if (!rows)
    {
        error = ak_append(
            list,
            0,
            gui_text("Release details unavailable. Reopen About to retry.", "没有版本信息。请重新打开关于重试。")
        );
    }
    if (error)
    {
        return error;
    }
    error = ak_add(app, AK_BUTTON, (ak_rect){360, 240, 96, 32}, gui_text("Done", "完成"), done, app, &button);
    if (error)
    {
        return error;
    }
    ak_escape(button);
    ak_primary(button, 1);
    return ak_focus(button);
}

int main(void)
{
    ak_app* app = NULL;
    const char* title = gui_display_name("about", "About");
    int error = ak_create(&app, "org.obfuscationos.about", NULL);
    if (!error)
    {
        error = build(app);
    }
    if (!error)
    {
        error = ak_run(app, title, 472, 288);
    }
    ak_destroy(app);
    return !!error;
}
