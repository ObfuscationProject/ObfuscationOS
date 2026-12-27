/* A full home directory in an ordinary session. */
#define main ime_main
#define gui_durable_write save_file
#include "../../apps/gui/ime/main.c"
#undef main
#include <assert.h>

static int result;

int save_file(const char* path, const void* data, size_t length)
{
    return result;
}

int main(void)
{
    setenv("OKGUI_TRACE", "0", 1);
    static struct ime ime;
    ime_learned entry;
    ime.learn.entries = &entry;
    strcpy(ime.learned_path, "private");
    int messages[2];
    assert(pipe(messages) == 0 && dup2(messages[1], 1) == 1);
    close(messages[1]);
    ime.learn.changed = 1;
    learned_save(&ime);
    result = ENOSPC;
    ime.learn.changed = 1;
    learned_save(&ime);
    assert(ime.learn.changed);
    result = 0;
    learned_save(&ime);
    assert(!ime.learn.changed);
    close(1);
    char expected[128], actual[128] = {0};
    int size = snprintf(expected, sizeof(expected), "OK_IME error=save errno=%d\n", ENOSPC);
    assert(read(messages[0], actual, sizeof(actual)) == size && !strcmp(expected, actual));
    close(messages[0]);
    return 0;
}
