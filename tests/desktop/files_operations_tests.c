/* Real directory entries, with failures at individual storage boundaries. */
#define _GNU_SOURCE
#include "operations.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int cross, full, deny, foreign, fail_sync, published, synced, fail_write, removed;
static int unplug;
static const char* moving;
static uint8_t bytes[90000];

static int root_move, owners, refuse_item, change_dest;
int __real_fchown(int, uid_t, gid_t);

int __wrap_fchown(int fd, uid_t user, gid_t group)
{
    if (root_move)
    {
        assert(user == getuid() && group == getgid());
        owners++;
        return 0;
    }
    return __real_fchown(fd, user, group);
}

int __real_unlinkat(int, const char*, int);

int __wrap_unlinkat(int fd, const char* name, int flags)
{
    if (refuse_item && !strcmp(name, "item"))
    {
        refuse_item = 0;
        errno = EACCES;
        return -1;
    }
    return __real_unlinkat(fd, name, flags);
}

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
        if (change_dest)
        {
            assert(!truncate("changed", 1));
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
    if (unplug && !--unplug)
    {
        errno = ENODEV;
        return -1;
    }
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
    return root_move ? 0 : __real_geteuid() + foreign;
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
    cross = 1;
    unplug = 2;
    assert(files_transfer(&task, &src, "target", 1) == ENODEV && !published && access("target", F_OK));
    intact(src.path);
    cross = 0;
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
    /* At the component limit, make room for the suffix between whole characters. */
    char name[FILES_NAME_MAX], other[FILES_NAME_MAX];
    for (int i = 0; i < 83; ++i)
    {
        memcpy(name + 3 * i, "中", 3);
    }
    strcpy(name + 249, "ab.txt");
    memcpy(other, name, 246);
    strcpy(other + 246, " (2).txt");
    make(name);
    assert(!truncate(name, 0));
    assert(!files_transfer(&task, &src, name, 0));
    intact(other);
    assert(!stat(name, &mode) && !mode.st_size);
    assert(!unlink(name) && !unlink(other));
    /* The suffix budget ends after the base but before its accent. */
    memset(name, 'a', 246);
    strcpy(name + 246, "e\u0301.txt");
    memcpy(other, name, 246);
    strcpy(other + 246, " (2).txt");
    make(name);
    assert(!files_transfer(&task, &src, name, 0));
    intact(other);
    assert(!unlink(name) && !unlink(other));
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
    assert(!files_unpack(&task, &zip, "outside/result", NULL));
    intact("docs/result/docs/txt");
    assert(!files_purge(&task, &(file_path){.path = "docs/result"}) && access("docs/result", F_OK));
    task.progress = interrupt;
    assert(files_unpack(&task, &zip, "restored", NULL) == ECANCELED && access("restored", F_OK));
    task.progress = NULL;
    assert(!files_unpack(&task, &zip, "restored", NULL));
    intact("restored/docs/txt");
    assert(files_unpack(&task, &zip, "restored", NULL) == EEXIST);
}

static file_path absolute(const char* name)
{
    file_path path = {0};
    assert(!files_join(path.path, sizeof(path.path), getenv("HOME"), name));
    return path;
}

static void set_home(void)
{
    char* cwd = getcwd(NULL, 0);
    assert(cwd && !setenv("HOME", cwd, 1));
    free(cwd);
}

static void metadata(int move)
{
    struct timespec times[2] = {{12345678, 0}, {87654321, 0}};
    file_path src = {.path = "tree"};
    file_task task = {0};
    assert(!mkdir("tree", 0700) && !mkdir("tree/sub", 0700));
    make("tree/sub/run");
    const char* paths[] = {"tree", "tree/sub", "tree/sub/run"};
    const char* copies[] = {"copy", "copy/sub", "copy/sub/run"};
    for (int i = 0; i < 3; i++)
    {
        assert(!chmod(paths[i], 0755 - i) && !utimensat(AT_FDCWD, paths[i], times, 0));
    }
    moving = "tree";
    cross = root_move = move;
    assert(!files_transfer(&task, &src, "copy", move));
    assert(!move || (owners == 3 && access("tree", F_OK)));
    cross = root_move = published = synced = 0;
    for (int i = 0; i < 3; i++)
    {
        struct stat st;
        assert(!stat(copies[i], &st) && (st.st_mode & 0777) == (unsigned)(0755 - i));
        assert(st.st_atime == times[0].tv_sec && st.st_mtime == times[1].tv_sec);
    }
}

static void changed_destination(void)
{
    file_path src = {.path = "original"};
    moving = src.path;
    make(moving);
    cross = change_dest = 1;
    assert(files_transfer(&(file_task){0}, &src, "changed", 1) == ESTALE);
    intact(moving);
    cross = change_dest = synced = published = 0;
}

static void is_link(const char* path, const char* value)
{
    char buf[FILES_PATH_MAX];
    assert(readlink(path, buf, sizeof(buf)) == (ssize_t)strlen(value) && !memcmp(buf, value, strlen(value)));
}

static void links(void)
{
    file_task task = {0};
    file_path src = absolute("alias");
    make("file");
    assert(!symlink("file", "alias"));
    assert(!files_transfer(&task, &src, "duplicate", 0));
    is_link("duplicate", "file");
    assert(!files_trash(&task, &src));
    file_path record = task.result;
    assert(!files_restore(&task, &record));
    is_link(src.path, "file");
    cross = 1;
    moving = src.path;
    assert(!files_transfer(&task, &src, "moved-link", 1) && synced);
    cross = published = synced = 0;
    is_link("moved-link", "file");
    assert(!mkdir("links", 0700) && !symlink("../file", "links/out") && !symlink("missing", "links/dangling"));
    src = absolute("links");
    assert(!files_transfer(&task, &src, "other", 0));
    is_link("other/dangling", "missing");
    assert(!files_trash(&task, &src) && !files_empty(&task));
    intact("file");
}

static void round_trip(int format, const char* member, int link)
{
    file_task task = {0};
    file_path src = {.path = "input"}, packed = {.path = "packed"};
    char original[FILES_PATH_MAX], extracted[FILES_PATH_MAX];
    assert(!files_join(original, sizeof(original), "input", member));
    assert(!files_join(extracted, sizeof(extracted), "output/input", member));
    assert(!mkdir("input", 0700));
    make(original);
    assert(!chmod(original, 0777) && !chmod("input", 0750));
    if (link)
    {
        assert(!symlink(member, "input/alias"));
    }
    assert(!files_pack(&task, &src, 1, packed.path, format));
    assert(!files_unpack(&task, &packed, "output", NULL));
    intact(extracted);
    if (link)
    {
        is_link("output/input/alias", member);
    }
    struct stat st;
    assert(!stat(extracted, &st) && (st.st_mode & 07777) == 0755);
    assert(!stat("output/input", &st) && (st.st_mode & 07777) == 0750);
}

static void linked_parent(void)
{
    file_path home = absolute("via"), src = absolute("via/a");
    file_task task = {0};
    assert(!mkdir("actual", 0700) && !symlink("actual", "via"));
    make("via/a");
    assert(!setenv("HOME", home.path, 1));
    assert(!files_transfer(&task, &src, "via/b", 0));
    intact("actual/b");
    assert(!files_pack(&task, &src, 1, "via/packed", ARC_TAR));
    assert(!files_trash(&task, &src));
    file_path record = task.result;
    assert(!files_restore(&task, &record));
    intact("actual/a");
}

static void abandoned(void)
{
    char bin[FILES_PATH_MAX];
    file_task task = {0};
    assert(!files_trash_path(bin) && !mkdir(bin, 0700) && !chdir(bin));
    assert(!mkdir("t-abcdef", 0700) && !mkdir("t-abcdef/.files-42-0", 0700));
    make("t-abcdef/.files-42-0/data");
    make("t-abcdef/path");
    make("unrelated");
    assert(!files_empty(&task) && access("t-abcdef", F_OK));
    intact("unrelated");
    assert(!chdir(".."));
}

static void empty_more(int deny_first)
{
    file_task task = {0};
    file_path a = absolute("one"), b = absolute("two");
    if (deny_first)
    {
        make("one");
    }
    else
    {
        assert(!mkdir("one", 0700));
        assert(!mkdir("one/sub", 0700));
        make("one/sub/note");
        assert(!chmod("one/sub", 0500));
    }
    make("two");
    assert(!files_trash(&task, &a) && !files_trash(&task, &b));
    refuse_item = deny_first;
    assert(files_empty(&task) == (deny_first ? EACCES : 0));
    size_t count;
    files_entry* rows;
    assert(!files_trash_list(&rows, &count) && count == (size_t)deny_first);
    if (deny_first)
    {
        assert(strstr(task.result.path, rows[0].name));
    }
    free(rows);
}

/* A rename carries what no copy could. A copy refuses it and leaves the source. */
static void special(void)
{
    file_task task = {0};
    file_path src = absolute("tree"), fifo = absolute("fifo");
    assert(!mkdir("tree", 0700) && !mkfifo("tree/pipe", 0600) && !mkfifo("fifo", 0600));
    assert(files_transfer(&task, &src, "copy", 0) == EOPNOTSUPP && access("copy", F_OK));
    cross = 1;
    moving = "tree";
    assert(files_transfer(&task, &src, "copy", 1) == EOPNOTSUPP && files_trash(&task, &fifo) == FILES_NO_TRASH);
    cross = 0;
    assert(!files_trash(&task, &fifo) && access("fifo", F_OK));
    assert(!chmod("tree", 0));
    assert(!files_transfer(&task, &src, "closed", 1) && access("tree", F_OK));
    src = absolute("closed");
    assert(!files_purge(&task, &src) && access("closed", F_OK));
}

/* The copy keeps the closed mode. The source goes all the same. */
static void closed_source(void)
{
    file_path src = {.path = "tree"};
    struct stat st;
    assert(!mkdir("tree", 0700) && !mkdir("tree/sub", 0700));
    make("tree/sub/note");
    assert(!chmod("tree/sub", 0500) && !chmod("tree", 0500));
    cross = 1;
    moving = "tree";
    assert(!files_transfer(&(file_task){0}, &src, "moved", 1) && access("tree", F_OK));
    cross = published = synced = 0;
    intact("moved/sub/note");
    assert(!stat("moved/sub", &st) && (st.st_mode & 0777) == 0500);
    /* A failure after the modes are set still removes the staging folder. */
    file_path again = {.path = "moved"};
    cross = fail_sync = 1;
    published = synced = 0;
    moving = "moved";
    assert(files_transfer(&(file_task){0}, &again, "none", 1) == EIO);
    cross = fail_sync = published = 0;
    assert(!files_purge(&(file_task){0}, &again) && !files_purge(&(file_task){0}, &(file_path){.path = "none"}));
}

static void unavailable(void)
{
    file_task task = {0};
    file_path src = absolute("folder"), home = {0};
    strcpy(home.path, getenv("HOME"));
    char bin[FILES_PATH_MAX];
    size_t count;
    files_entry* rows;
    assert(!mkdir("folder", 0700) && !mkdir("folder/closed", 0700) && !symlink("../kept", "folder/closed/link"));
    make("folder/closed/note");
    make("kept");
    fail_write = 1;
    assert(files_trash(&task, &src) == FILES_NO_TRASH);
    fail_write = 0;
    intact("folder/closed/note");
    assert(!files_trash_path(bin) && !files_list(NULL, bin, &rows, &count) && !count);
    free(rows);
    assert(!chmod(bin, 0500) && files_trash(&task, &src) == FILES_NO_TRASH && !chmod(bin, 0700));
    /* No room for the copy that another file system needs. */
    cross = full = 1;
    moving = src.path;
    assert(files_trash(&task, &src) == FILES_NO_TRASH);
    cross = full = 0;
    intact("folder/closed/note");
    foreign = 1;
    assert(files_purge(&task, &src) == FILES_FOREIGN);
    foreign = 0;
    assert(files_purge(&task, &home) == EINVAL);
    assert(!chmod("folder/closed", 0) && !files_purge(&task, &src) && access("folder", F_OK));
    intact("kept");
}

/* Another window is still copying into this record. */
static void busy_record(void)
{
    char bin[FILES_PATH_MAX];
    assert(!files_trash_path(bin) && !mkdir(bin, 0700) && !chdir(bin) && !mkdir("t-abcdef", 0700));
    make("t-abcdef/path");
    int fd = open("t-abcdef/path", O_RDONLY);
    assert(fd >= 0 && !flock(fd, LOCK_EX));
    assert(!files_empty(&(file_task){0}) && !access("t-abcdef/path", F_OK) && !close(fd));
    assert(!files_empty(&(file_task){0}) && access("t-abcdef", F_OK) && !chdir(".."));
}

static void link_names(void)
{
    file_task task = {0};
    file_path src = {.path = "tree"}, link = {.path = "packed-link"};
    size_t count;
    files_entry* rows;
    assert(!mkdir("tree", 0700) && !symlink("../../outside", "tree/out"));
    assert(files_pack(&task, &src, 1, "out.tar", ARC_TAR) == EOPNOTSUPP && access("out.tar", F_OK));
    assert(!unlink("tree/out"));
    make("tree/note");
    assert(!files_pack(&task, &src, 1, "in.tar", ARC_TAR) && !symlink("in.tar", link.path));
    archive a;
    assert(!files_unpack(&task, &link, NULL, &a) && a.count == 2);
    arc_free(&a);
    assert(!symlink("tree", "alias") && !files_list(NULL, ".", &rows, &count) && count == 4);
    for (size_t i = 0; i < count; i++)
    {
        assert(rows[i].link == !strcmp(rows[i].name, "alias"));
        assert(rows[i].directory == !strcmp(rows[i].name, "tree"));
    }
    free(rows);
    /* Through a link a folder could be copied into itself. */
    assert(files_transfer(&task, &src, "alias/again", 0) == EINVAL && access("tree/again", F_OK));
}

static void recovery(void)
{
#define CASE(dir, test)                                                                                                \
    do                                                                                                                 \
    {                                                                                                                  \
        assert(!mkdir(dir, 0700) && !chdir(dir));                                                                      \
        set_home();                                                                                                    \
        test;                                                                                                          \
        assert(!chdir(".."));                                                                                          \
    } while (0)
    CASE("permissions", metadata(0));
    CASE("owners", metadata(1));
    CASE("changed", changed_destination());
    CASE("symlinks", links());
    CASE("via", linked_parent());
    CASE("cleanup", abandoned());
    CASE("busy", busy_record());
    CASE("special", special());
    CASE("closed", closed_source());
    CASE("full", unavailable());
    CASE("names", link_names());
    CASE("left", empty_more(1));
    CASE("modes", empty_more(0));
    for (int format = ARC_STORE; format <= ARC_GZIP; format++)
    {
        char name[32];
        snprintf(name, sizeof(name), "pack%d", format);
        CASE(name, round_trip(format, "run", 0));
        snprintf(name, sizeof(name), "names%d", format);
        CASE(name, round_trip(format, "a:b\\c.txt", 0));
        snprintf(name, sizeof(name), "links%d", format);
        CASE(name, round_trip(format, "run", 1));
    }
#undef CASE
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
    recovery();
    free(root);
    return 0;
}
