/* A full home directory in an ordinary session, and files that are not ours any more. */
#define _GNU_SOURCE
#define ime_store_open tested_store_open
#define ime_store_save tested_store_save
#define ime_store_close tested_store_close
#define main ime_main
#include "../../apps/gui/ime/main.c"
#undef main
int sync_parent(const char* path);
int save_file(gui_document* doc, const char* path, const void* data, size_t length);
#define gui_sync_parent sync_parent
#define gui_document_save save_file
#include "../../apps/gui/ime/store.c"
#undef gui_sync_parent
#undef gui_document_save
#include <sys/wait.h>

#include <assert.h>

static int result, syncs, fail_sync;

int gui_document_save(gui_document*, const char*, const void*, size_t);
int gui_sync_parent(const char*);

int sync_parent(const char* path)
{
    return ++syncs == fail_sync ? EIO : gui_sync_parent(path);
}

int save_file(gui_document* doc, const char* path, const void* data, size_t length)
{
    return result ? result : gui_document_save(doc, path, data, length);
}

static void put(const char* path, const char* text)
{
    assert(!gui_durable_write(path, text, strlen(text)));
}

static int holds(const char* path, const char* text)
{
    char* data;
    size_t size;
    assert(!gui_read_file(path, 1u << 20, &data, &size));
    int same = !strcmp(data, text);
    free(data);
    return same;
}

int main(void)
{
    static const char path[] = "home/config/words";
    setenv("OKGUI_TRACE", "0", 1);
    ime_learned entry;
    ime_learn learn = {.entries = &entry, .changed = 1};
    ime_store store = IME_STORE_CLOSED, second = IME_STORE_CLOSED;
    struct stat st;

    /* The directories are made and on the disk before the file. */
    fail_sync = 2;
    assert(!ime_store_open(&store, path, &learn, NULL) && store.path[0] && store.unsynced && !store.file);
    fail_sync = syncs + 1;
    assert(ime_store_save(&store, &learn, NULL) == EIO && learn.changed && store.path[0] && access(path, F_OK));
    result = ENOSPC;
    assert(ime_store_save(&store, &learn, NULL) == ENOSPC && learn.changed && store.path[0]);
    result = 0;
    assert(!ime_store_save(&store, &learn, NULL) && !learn.changed);
    assert(!stat(path, &st) && (st.st_mode & 07777) == 0600);
    /* What was shared is not any more. */
    assert(!chmod(path, 0644));
    learn.changed = 1;
    assert(ime_store_save(&store, &learn, NULL) == ESTALE && !store.path[0]);
    assert(!ime_store_open(&store, path, &learn, NULL) && store.file);
    learn.changed = 1;
    assert(!ime_store_save(&store, &learn, NULL) && !stat(path, &st) && (st.st_mode & 07777) == 0600);

    /* One owner. Another input method keeps its words to itself. */
    assert(ime_store_open(&second, path, &learn, NULL) == EWOULDBLOCK && !second.path[0]);

    /* Gone is written again, changed is not. */
    assert(!unlink(path));
    learn.changed = 1;
    assert(!ime_store_save(&store, &learn, NULL) && !access(path, F_OK));
    put(path, "restored");
    learn.changed = 1;
    assert(ime_store_save(&store, &learn, NULL) == ESTALE && !store.path[0] && store.lock < 0);
    assert(!ime_store_save(&store, &learn, NULL) && holds(path, "restored"));

    /* Damaged ones are kept, each under a name of its own; so is one too large to read. */
    put("home/config/words.bad", "first");
    learn.changed = 0;
    assert(!ime_store_open(&store, path, &learn, NULL) && store.aside && !strcmp(store.aside, "damaged"));
    assert(
        access(path, F_OK) && holds("home/config/words.bad", "first") && holds("home/config/words.bad1", "restored")
    );
    learn.changed = 1;
    assert(!ime_store_save(&store, &learn, NULL));
    ime_store_close(&store);
    static char large[IME_LEARNED_FILE + 2];
    memset(large, 'x', sizeof(large) - 1);
    put(path, large);
    store.aside = NULL;
    assert(!ime_store_open(&store, path, &learn, NULL) && store.aside && !access("home/config/words.bad2", F_OK));
    learn.changed = 1;
    assert(!ime_store_save(&store, &learn, NULL));
    ime_store_close(&store);

    /* A console nobody reads does not hold up the keyboard. */
    int messages[2];
    assert(!pipe(messages) && dup2(messages[1], 1) == 1);
    close(messages[1]);
    gui_best_effort_messages();
    char block[1000];
    memset(block, 'x', sizeof(block) - 1);
    block[sizeof(block) - 1] = 0;
    alarm(5);
    for (int count = 0; count < 1000; ++count)
    {
        gui_message("%s\n", block);
    }
    alarm(0);
    assert(!(fcntl(1, F_GETFL) & O_NONBLOCK));
    assert(!system("rm -r home"));
    close(messages[0]); /* the writer gives up, the exit does not wait for it */
    signal(SIGPIPE, SIG_IGN);
    return 0;
}
