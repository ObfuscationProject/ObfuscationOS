/* A full home directory in an ordinary session. */
#define main ime_main
#define gui_sync_parent sync_parent
#define gui_durable_write_private save_file
#include "../../apps/gui/ime/main.c"
#undef main
#undef gui_durable_write_private
#undef gui_sync_parent
#include <assert.h>

static int result, syncs;

int gui_durable_write_private(const char*, const void*, size_t);
int gui_sync_parent(const char*);

int sync_parent(const char* path)
{
    if (++syncs == 2)
    {
        return EIO;
    }
    return gui_sync_parent(path);
}

int save_file(const char* path, const void* data, size_t length)
{
    return result ? result : gui_durable_write_private(path, data, length);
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
    assert(!gui_durable_write("private", "", 0) && !chmod("private", 0644));
    learned_save(&ime);
    struct stat st;
    assert(!stat("private", &st) && (st.st_mode & 07777) == 0600);
    assert(!unlink("private"));
    result = ENOSPC;
    ime.learn.changed = 1;
    learned_save(&ime);
    assert(ime.learn.changed && ime.save_at > gui_now_ms());
    result = 0;
    strcpy(ime.learned_path, "config/okgui/private");
    learned_save(&ime);
    assert(syncs == 2 && ime.learn.changed && ime.save_at && access(ime.learned_path, F_OK));
    learned_save(&ime);
    assert(syncs == 4 && !ime.learn.changed && !ime.save_at);
    assert(!stat(ime.learned_path, &st) && (st.st_mode & 07777) == 0600);
    assert(!unlink(ime.learned_path) && !rmdir("config/okgui") && !rmdir("config"));
    close(1);
    char expected[128], actual[128] = {0};
    int size =
        snprintf(expected, sizeof(expected), "OK_IME error=save errno=%d\nOK_IME error=save errno=%d\n", ENOSPC, EIO);
    assert(read(messages[0], actual, sizeof(actual)) == size && !strcmp(expected, actual));
    close(messages[0]);
    return 0;
}
