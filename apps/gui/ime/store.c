#define _GNU_SOURCE
#include "store.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    ASIDE = 10
};

static int give_up(ime_store* store, int error)
{
    ime_store_close(store);
    store->path[0] = 0;
    return error;
}

static int make_directory(const char* path)
{
    if (mkdir(path, 0700) && errno != EEXIST)
    {
        return errno;
    }
    /* An earlier mkdir may have succeeded before its parent's sync failed. */
    return gui_sync_parent(path);
}

/* The file's directory and the one above, both on the disk. */
static int make_directories(ime_store* store)
{
    char directory[sizeof(store->path)];
    strcpy(directory, store->path);
    char* last = strrchr(directory, '/');
    if (last && last != directory)
    {
        *last = 0;
        char* above = strrchr(directory, '/');
        if (above && above != directory)
        {
            *above = 0;
            int error = make_directory(directory);
            if (error)
            {
                return error;
            }
            *above = '/';
        }
        int error = make_directory(directory);
        if (error)
        {
            return error;
        }
    }
    store->unsynced = 0;
    return 0;
}

static int own(ime_store* store)
{
    char path[sizeof(store->path) + 8];
    if (store->lock >= 0)
    {
        return 0;
    }
    snprintf(path, sizeof(path), "%s.lock", store->path);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
    {
        return errno;
    }
    if (flock(fd, LOCK_EX | LOCK_NB))
    {
        int error = errno;
        close(fd);
        return error;
    }
    store->lock = fd;
    return 0;
}

static int put_aside(ime_store* store)
{
    struct stat status;
    int error = EEXIST;
    for (int number = 0; number < ASIDE && error == EEXIST; ++number)
    {
        char aside[sizeof(store->path) + 8];
        snprintf(aside, sizeof(aside), number ? "%s.bad%d" : "%s.bad", store->path, number);
        error = gui_move_file(store->path, aside);
    }
    if (error && lstat(store->path, &status) && errno == ENOENT)
    {
        /* Moved, but not yet for certain: again with the next save. */
        store->unsynced = 1;
        error = 0;
    }
    return error;
}

/* Learns the state of the file; `learn` NULL: there must be none. ENOENT: there is none. */
static int look(ime_store* store, ime_learn* learn, const ime_dict* dict)
{
    char* data;
    size_t size;
    int error = gui_document_open_private(&store->file, store->path, IME_LEARNED_FILE, &data, &size);
    if (error)
    {
        return error;
    }
    error = !learn ? ESTALE : ime_learn_parse(learn, dict, data, size) ? EFBIG : 0;
    free(data);
    if (error)
    {
        gui_document_close(store->file);
        store->file = NULL;
    }
    return error;
}

int ime_store_open(ime_store* store, const char* path, ime_learn* learn, const ime_dict* dict)
{
    if (strlen(path) >= sizeof(store->path))
    {
        return ENAMETOOLONG;
    }
    strcpy(store->path, path);
    int error = make_directories(store);
    if (!error)
    {
        error = own(store);
    }
    if (error)
    {
        struct stat status;
        /* Nothing there to lose: the first save tries again. */
        if (error != EWOULDBLOCK && lstat(path, &status) && errno == ENOENT)
        {
            store->unsynced = 1;
            return 0;
        }
        return give_up(store, error);
    }
    error = look(store, learn, dict);
    if (error == EFBIG) /* or damaged */
    {
        error = put_aside(store);
        store->aside = error ? NULL : "damaged";
        if (!error)
        {
            error = look(store, NULL, dict);
        }
    }
    return !error || error == ENOENT ? 0 : give_up(store, error);
}

/* Our file or its directory went away: nothing newer is in its place. */
static int start_over(ime_store* store)
{
    struct stat status;
    if (!lstat(store->path, &status) || errno != ENOENT)
    {
        return ESTALE;
    }
    ime_store_close(store);
    int error = make_directories(store);
    if (!error)
    {
        error = own(store);
    }
    if (error)
    {
        return error == EWOULDBLOCK ? ESTALE : error;
    }
    error = look(store, NULL, NULL);
    return error == ENOENT ? 0 : error;
}

int ime_store_save(ime_store* store, ime_learn* learn, const ime_dict* dict)
{
    if (!store->path[0] || !learn->changed)
    {
        return 0;
    }
    size_t size;
    char* data = ime_learn_format(learn, dict, &size);
    int error = !data ? ENOMEM : store->unsynced ? make_directories(store) : 0;
    if (!error && !store->file)
    {
        error = start_over(store);
    }
    if (!error)
    {
        error = gui_document_save(store->file, store->path, data, size);
        if (error == ESTALE || error == ENOENT)
        {
            error = start_over(store);
            if (!error)
            {
                error = gui_document_save(store->file, store->path, data, size);
            }
        }
    }
    free(data);
    if (error)
    {
        learn->changed = 1;
    }
    return error == ESTALE ? give_up(store, error) : error;
}

void ime_store_close(ime_store* store)
{
    gui_document_close(store->file);
    store->file = NULL;
    if (store->lock >= 0)
    {
        close(store->lock);
    }
    store->lock = -1;
}
