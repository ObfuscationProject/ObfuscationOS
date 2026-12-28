/*
 * The file of the user's words (learn.h) and who may write it. One input
 * method at a time owns it, for as long as it runs (PATH.lock); another keeps
 * its words in memory. The file is replaced only while it is the one that was
 * read or written here last: a newer one, restored by the user, stays.
 */
#ifndef OK_IME_STORE_H
#define OK_IME_STORE_H

#include "gui.h"
#include "learn.h"

typedef struct ime_store
{
    char path[512]; /* "": in memory only */
    int lock;       /* -1: not owned yet */
    int unsynced;   /* a directory whose new entry may not be on the disk */
    gui_document* file;
    const char* aside; /* "damaged" when the old file was put aside, else NULL */
} ime_store;

#define IME_STORE_CLOSED {.lock = -1}

/* Reads the words. 0, or an errno value; words are not kept on the disk when
 * the path is empty then. A damaged file is moved to PATH.bad, PATH.bad1, ... */
int ime_store_open(ime_store* store, const char* path, ime_learn* learn, const ime_dict* dict);
/* 0, or an errno value: again later while the path is not empty. */
int ime_store_save(ime_store* store, ime_learn* learn, const ime_dict* dict);
void ime_store_close(ime_store* store);

#endif
