/* Real directory entries, with failures at individual storage boundaries. */
#define _GNU_SOURCE
#include "operations.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int cross, full, deny, foreign, fail_sync, published, synced, fail_write, removed;
static const char* moving;
static uint8_t bytes[90000];

long __real_syscall(long number, ...);

long __wrap_syscall(long number, ...)
{
    assert(number == SYS_renameat2);
    va_list args;
    va_start(args, number);
    int from = va_arg(args, int);
    const char* old = va_arg(args, const char*);
    int to = va_arg(args, int);
    const char* name = va_arg(args, const char*);
    int flags = va_arg(args, int);
    va_end(args);
    if (cross && strncmp(old, ".files-", 7))
    {
        errno = EXDEV;
        return -1;
    }
    long result = __real_syscall(number, from, old, to, name, flags);
    if (!result && cross)
    {
        published = 1;
    }
    return result;
}

int __real_fsync(int fd);

int __wrap_fsync(int fd)
{
    if (published && cross && !synced)
    {
        assert(!access(moving, F_OK));
        if (fail_sync)
        {
            errno = EIO;
            return -1;
        }
        synced = 1;
    }
    return __real_fsync(fd);
}

int __real_statvfs(const char*, struct statvfs*);

int __wrap_statvfs(const char* path, struct statvfs* fs)
{
    if (deny)
    {
        errno = EACCES;
        return -1;
    }
    int result = __real_statvfs(path, fs);
    if (!result && full)
    {
        fs->f_bavail = 0;
    }
    return result;
}

ssize_t __real_write(int, const void*, size_t);

ssize_t __wrap_write(int fd, const void* data, size_t size)
{
    if (fail_write)
    {
        errno = ENOSPC;
        return -1;
    }
    return __real_write(fd, data, size);
}

uid_t __real_geteuid(void);

uid_t __wrap_geteuid(void)
{
    return __real_geteuid() + foreign;
}

static void make(const char* name)
{
    int fd = open(name, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0 && write(fd, bytes, sizeof(bytes)) == sizeof(bytes) && !close(fd));
}

static void intact(const char* name)
{
    uint8_t copy[sizeof(bytes)];
    int fd = open(name, O_RDONLY);
    assert(
        fd >= 0 && read(fd, copy, sizeof(copy)) == sizeof(copy) && !memcmp(bytes, copy, sizeof(bytes)) && !close(fd)
    );
}

static int interrupt(void* data, uint64_t done, uint64_t total)
{
    if (!total || done < 32768)
    {
        return 0;
    }
    if (!data)
    {
        return 1;
    }
    if (!removed++)
    {
        assert(!unlink("source"));
        make("source");
    }
    return 0;
}

static void transfers(void)
{
    file_path src = {.path = "source"};
    make(src.path);
    file_task task = {0};
    full = 1;
    assert(files_transfer(&task, &src, "target", 0) == ENOSPC && access("target", F_OK));
    full = 0;
    deny = 1;
    assert(files_transfer(&task, &src, "target", 0) == EACCES);
    deny = 0;
    fail_write = 1;
    assert(files_transfer(&task, &src, "target", 0) == ENOSPC && access("target", F_OK));
    fail_write = 0;
    task.progress = interrupt;
    assert(files_transfer(&task, &src, "target", 0) == ECANCELED && access("target", F_OK));
    task.user = &task;
    assert(files_transfer(&task, &src, "target", 0) == ESTALE && access("target", F_OK));
    intact(src.path);
    task = (file_task){0};
    assert(!chmod("source", 0750));
    assert(!files_transfer(&task, &src, "target", 0));
    struct stat mode;
    assert(!stat("target", &mode) && (mode.st_mode & 0777) == 0750);
    intact("target");
    assert(files_transfer(&task, &src, "target", 0) == EEXIST);
    task.keep = 1;
    assert(!files_transfer(&task, &src, "target", 0));
    intact("target (2)");
    task = (file_task){.replace = 1};
    assert(!truncate("target", 0) && !files_transfer(&task, &src, "target", 0));
    intact("target");
    assert(!symlink("target", "link"));
    assert(files_transfer(&task, &src, "link", 0) && files_transfer(&task, &(file_path){.path = "link"}, "target", 0));
    intact("target");
    assert(!unlink("link"));
    task = (file_task){0};
    cross = fail_sync = 1;
    moving = "source";
    assert(files_transfer(&task, &src, "unsynced", 1) == EIO && published && !synced);
    intact("source");
    published = fail_sync = 0;
    assert(!files_transfer(&task, &src, "moved", 1) && synced && access("source", F_OK));
    intact("moved");
    cross = published = synced = 0;
}

static void trash(const char* root)
{
    assert(!setenv("HOME", root, 1));
    file_path source;
    memset(&source, 0, sizeof(source));
    assert(!files_join(source.path, sizeof(source.path), root, "folder"));
    assert(!mkdir("folder", 0700));
    make("folder/note");
    file_task task = {0};
    assert(!files_properties(&task, &source) && task.size == sizeof(bytes) && task.info.st_uid == geteuid());
    foreign = 1;
    assert(files_trash(&task, &source) == FILES_FOREIGN);
    foreign = 0;
    assert(!files_trash(&task, &source) && access("folder", F_OK));
    char bin[FILES_PATH_MAX];
    struct stat st;
    assert(!files_trash_path(bin) && !stat(bin, &st) && !(st.st_mode & 077));
    files_entry* list = NULL;
    size_t count = 0;
    assert(!files_trash_list(&list, &count) && count == 1 && !strcmp(list->name, "folder") && list->directory);
    file_path record = {0};
    strcpy(record.path, list->record);
    free(list);
    assert(!mkdir("folder", 0700) && files_restore(&task, &record) == EEXIST && !rmdir("folder"));
    assert(!files_restore(&task, &record));
    intact("folder/note");
    cross = 1;
    moving = "folder";
    assert(!files_trash(&task, &source) && synced && access("folder", F_OK));
    cross = published = synced = 0;
    record = task.result;
    assert(!files_restore(&task, &record));
    intact("folder/note");
    assert(!files_trash(&task, &source));
    assert(!files_empty(&task) && !files_trash_list(&list, &count) && !count);
    free(list);
    assert(!mkdir("old", 0700) && !mkdir("replacement", 0700));
    make("old/note");
    make("replacement/new");
    file_path newdir = {0};
    char old[FILES_PATH_MAX];
    assert(
        !files_join(old, sizeof(old), root, "old") && !files_join(newdir.path, sizeof(newdir.path), root, "replacement")
    );
    task.replace = 1;
    assert(!files_transfer(&task, &newdir, old, 0));
    intact("old/new");
    task.replace = 0;
    assert(!files_empty(&task));
    assert(!rmdir(bin) && !symlink("moved", bin));
    assert(!files_join(source.path, sizeof(source.path), root, "moved"));
    assert(files_trash(&task, &source) == EACCES);
    intact("moved");
}

static void archives(void)
{
    file_path src = {.path = "docs"};
    assert(!mkdir("docs", 0700));
    make("docs/txt");
    file_task task = {0};
    assert(files_transfer(&task, &src, "docs/sub", 0) == EINVAL);
    assert(!files_transfer(&task, &src, "newdocs", 0));
    intact("newdocs/txt");
    task.progress = interrupt;
    assert(files_pack(&task, &src, 1, "cancel.zip", ARC_ZIP) == ECANCELED && access("cancel.zip", F_OK));
    task.progress = NULL;
    file_path zip = {.path = "docs.zip"};
    assert(!files_pack(&task, &src, 1, zip.path, ARC_ZIP));
    archive a;
    assert(!files_unpack(&task, &zip, NULL, &a) && a.count == 2 && a.total == sizeof(bytes));
    arc_free(&a);
    assert(!symlink("docs", "outside"));
    assert(files_unpack(&task, &zip, "outside/result", NULL) && access("docs/result", F_OK));
    task.progress = interrupt;
    assert(files_unpack(&task, &zip, "restored", NULL) == ECANCELED && access("restored", F_OK));
    task.progress = NULL;
    assert(!files_unpack(&task, &zip, "restored", NULL));
    intact("restored/docs/txt");
    assert(files_unpack(&task, &zip, "restored", NULL) == EEXIST);
}

int main(void)
{
    for (size_t i = 0; i < sizeof(bytes); i++)
    {
        bytes[i] = i % 239;
    }
    assert(!mkdir("operations", 0700) && !chdir("operations"));
    char* root = getcwd(NULL, 0);
    assert(root);
    transfers();
    trash(root);
    archives();
    free(root);
    return 0;
}
