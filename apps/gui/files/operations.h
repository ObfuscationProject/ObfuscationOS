#ifndef OK_FILES_OPERATIONS_H
#define OK_FILES_OPERATIONS_H

#include "../../../lib/archive/archive.h"

#include <sys/stat.h>

#define FILES_NAME_MAX 256
#define FILES_PATH_MAX ARC_PATH
#define FILES_FOREIGN (-3)
#define FILES_NO_TRASH (-4)

typedef struct files_entry
{
    char name[FILES_NAME_MAX];
    int directory, link; /* link: names a folder */
    unsigned long long size;
    char record[32];
    dev_t device;
    ino_t inode;
    int selected;
} files_entry;

typedef struct file_path
{
    char path[FILES_PATH_MAX];
    dev_t device;
    ino_t inode;
} file_path;

typedef struct file_task
{
    int (*progress)(void*, uint64_t, uint64_t);
    void* user;
    int replace, keep;
    file_path result;
    uint64_t size;
    struct stat info;
} file_task;

int files_join(char* out, size_t capacity, const char* directory, const char* name);
int files_list(void* context, const char* path, files_entry** out, size_t* count);
int files_properties(file_task* task, const file_path* source);
int files_transfer(file_task* task, const file_path* source, const char* target, int move);
int files_trash_path(char* path);
int files_trash(file_task* task, const file_path* source);
int files_trash_list(files_entry** out, size_t* count);
int files_restore(file_task* task, const file_path* record);
int files_purge(file_task* task, const file_path* source);
int files_empty(file_task* task);
int files_pack(file_task* task, const file_path* sources, size_t count, const char* target, enum arc_format format);
int files_unpack(file_task* task, const file_path* source, const char* target, archive* preview);
#endif
