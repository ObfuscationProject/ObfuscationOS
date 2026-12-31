/* Let another writer complete between the first writer's write and rename. */
#include "gui.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int overlap, stalled;
static int foreign, ownership_error, owners, change_mode;
static ino_t owned, linked;
static int failed_syncs;
static int old_kernel; /* no rename that refuses an occupied name */
static const char *taken, *newer;

int __real_fstat(int fd, struct stat* status);

int __wrap_fstat(int fd, struct stat* status)
{
    int result = __real_fstat(fd, status);
    if (!result && foreign && status->st_ino == owned)
    {
        status->st_uid = getuid() + 1;
        status->st_gid = getgid() + 1;
    }
    return result;
}

int __real_fstatat(int parent, const char* name, struct stat* status, int flags);

int __wrap_fstatat(int parent, const char* name, struct stat* status, int flags)
{
    int result = __real_fstatat(parent, name, status, flags);
    if (!result && foreign)
    {
        status->st_uid = getuid() + 1;
        status->st_gid = getgid() + 1;
    }
    return result;
}

int __wrap_fchown(int fd, uid_t uid, gid_t gid)
{
    assert(foreign);
    assert(uid == getuid() + 1 || uid == (uid_t)-1);
    assert(gid == getgid() + 1 || gid == (gid_t)-1);
    owners |= (uid != (uid_t)-1) | ((gid != (gid_t)-1) << 1);
    struct stat status;
    assert(!__real_fstat(fd, &status));
    if (!ownership_error && foreign == 1)
    {
        owned = status.st_ino;
    }
    errno = ownership_error;
    return ownership_error ? -1 : 0;
}

ssize_t __real_write(int fd, const void* data, size_t size);

ssize_t __wrap_write(int fd, const void* data, size_t size)
{
    return stalled ? 0 : __real_write(fd, data, size);
}

static void expect(const char* path, const char* contents)
{
    char* data;
    size_t size;
    assert(!gui_read_file(path, 32, &data, &size));
    assert(size == strlen(contents) && !strcmp(data, contents));
    free(data);
}

long __real_syscall(long number, ...);

long __wrap_syscall(long number, ...)
{
    if (old_kernel)
    {
        errno = old_kernel;
        return -1;
    }
    va_list arguments;
    va_start(arguments, number);
    int from = va_arg(arguments, int);
    const char* source = va_arg(arguments, const char*);
    int to = va_arg(arguments, int);
    const char* target = va_arg(arguments, const char*);
    unsigned flags = va_arg(arguments, unsigned);
    va_end(arguments);
    return __real_syscall(number, from, source, to, target, flags);
}

static void put(const char* path, const char* text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0 && __real_write(fd, text, strlen(text)) == (ssize_t)strlen(text));
    close(fd);
}

int __real_fsync(int fd);

int __wrap_fsync(int fd)
{
    struct stat target;
    if (failed_syncs && !fstat(fd, &target) && target.st_ino == linked)
    {
        --failed_syncs;
        errno = ENOSPC;
        return -1;
    }
    if (change_mode)
    {
        assert(!chmod("note", 0400));
        change_mode = 0;
    }
    if (taken) /* somebody else's file under the temporary name */
    {
        assert(!unlink(taken));
        put(taken, "theirs");
        taken = NULL;
    }
    if (newer) /* saved under the old name while the file moves */
    {
        assert(!rename(newer, "note"));
        newer = NULL;
    }
    if (overlap)
    {
        overlap = 0;
        pid_t child = fork();
        assert(child >= 0);
        if (!child)
        {
            _exit(gui_durable_write("note", "second", 6) != 0);
        }
        int status;
        assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
        expect("note", "second");
    }
    return __real_fsync(fd);
}

static void linked_failure(void)
{
    assert(!mkdir("documents", 0700) && !chdir("documents"));
    put("original", "precious");
    assert(!link("original", "alias"));
    struct stat st;
    assert(!stat("alias", &st));
    linked = st.st_ino;
    char backup[64];
    snprintf(backup, sizeof(backup), ".okedit-backup-%llu", (unsigned long long)linked);
    gui_document* doc = NULL;
    char* data;
    size_t length;
    assert(!gui_document_open(&doc, "alias", 32, &data, &length));
    free(data);
    failed_syncs = 1;
    assert(gui_document_save(doc, "alias", "new", 3) == ENOSPC);
    expect("original", "precious");
    assert(access(backup, F_OK) && errno == ENOENT);
    failed_syncs = 2;
    assert(gui_document_save(doc, "alias", "new", 3) == ENOTRECOVERABLE);
    expect(backup, "precious");
    assert(!stat(backup, &st) && (st.st_mode & 0777) == 0600);
    assert(gui_document_save(doc, "alias", "another", 7) != 0);
    expect(backup, "precious");
    gui_document_close(doc);
    assert(!unlink("original") && !unlink("alias") && !unlink(backup));
    assert(!chdir("..") && !rmdir("documents"));
}

int main(void)
{
    linked_failure();
    char occupied[80];
    snprintf(occupied, sizeof(occupied), ".g%06x00", (unsigned)getpid() & 0xffffff);
    int fd = open(occupied, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0 && write(fd, "busy", 4) == 4);
    close(fd);
    overlap = 1;
    assert(gui_durable_create("note", "first", 5) == EEXIST);
    expect("note", "second");
    assert(gui_durable_create("note", "lost", 4) == EEXIST);
    assert(gui_move_file(occupied, "note") == EEXIST);
    assert(!gui_move_file("note", "moved") && access("note", F_OK));
    assert(!gui_move_file("moved", "note"));
    overlap = 1;
    assert(gui_durable_write("note", "lost", 4) == ESTALE);
    change_mode = 1;
    assert(gui_durable_write("note", "lost", 4) == ESTALE);
    assert(gui_durable_write("note", "lost", 4) == EACCES);
    assert(!chmod("note", 06755));
    assert(gui_durable_write("note", "lost", 4) == EPERM);
    expect("note", "second");
    expect(occupied, "busy");
    mode_t mask = umask(0);
    struct stat status;
    assert(!chmod("note", 0600));
    assert(!gui_durable_write("note", "first", 5));
    assert(!stat("note", &status) && (status.st_mode & 07777) == 0600);
    umask(0077);
    assert(!chmod("note", 0751));
    assert(!stat("note", &status));
    owned = status.st_ino;
    foreign = 2;
    assert(gui_durable_write("note", "lost", 4) == EPERM);
    foreign = 1;
    assert(!gui_durable_write("note", "first", 5) && owners == 3);
    assert(!stat("note", &status) && (status.st_mode & 07777) == 0751);
    ownership_error = EPERM;
    assert(gui_durable_write("note", "lost", 4) == EPERM);
    ownership_error = EIO;
    assert(gui_durable_write("note", "lost", 4) == EIO);
    foreign = 0;
    assert(!symlink("note", "link") && gui_durable_write("link", "lost", 4));
    assert(!lstat("link", &status) && S_ISLNK(status.st_mode));
    assert(gui_durable_create("link", "lost", 4) == EEXIST);
    assert(gui_move_file("note", "link") == EEXIST);
    assert(gui_move_file("link", "moved") == EOPNOTSUPP);
    /* A directory moves with its contents and replaces nothing. */
    assert(!mkdir("folder", 0755) && !mkdir("folder/inner", 0755) && !mkdir("vacant", 0755));
    assert(gui_move_file("folder", "vacant") == EEXIST && gui_move_file("folder", "note") == EEXIST);
    assert(!gui_move_file("folder", "renamed") && access("folder", F_OK) && !access("renamed/inner", F_OK));
    static const int answers[] = {ENOSYS, EINVAL, EOPNOTSUPP};
    for (int step = 0; step < 3; ++step)
    {
        /* Without that rename a folder stays, and a file still moves. */
        old_kernel = answers[step];
        assert(gui_move_file("renamed", "folder") == EOPNOTSUPP && !access("renamed/inner", F_OK));
        assert(gui_move_file("note", "link") == EEXIST && gui_move_file("note", "vacant") == EEXIST);
        assert(!gui_move_file("note", "moved") && access("note", F_OK));
        assert(!gui_move_file("moved", "note") && access("moved", F_OK));
    }
    put("newer", "newest");
    newer = "newer";
    assert(gui_move_file("note", "moved") == ESTALE);
    expect("note", "newest");
    expect("moved", "first");
    assert(!rename("moved", "note"));
    old_kernel = 0;
    assert(!gui_make_directory("made") && gui_make_directory("made") == EEXIST);
    assert(gui_remove("made", 0) && !gui_remove("made", 1) && gui_remove("made", 1) == ENOENT);
    assert(!rmdir("renamed/inner") && !rmdir("renamed") && !rmdir("vacant"));
    assert(!gui_remove("link", 0));
    expect("note", "first");
    char temporary[80];
    snprintf(temporary, sizeof(temporary), ".g%06x01", (unsigned)getpid() & 0xffffff);
    taken = temporary;
    assert(gui_durable_write("note", "lost", 4) == ESTALE);
    expect(temporary, "theirs");
    expect("note", "first");
    unlink(temporary);
    umask(mask);
    stalled = 1;
    alarm(2);
    assert(gui_durable_write("note", "stalled", 7) == EIO);
    alarm(0);
    stalled = 0;
    expect("note", "first");
    expect(occupied, "busy");
    char full[256];
    memset(full, 'n', sizeof(full) - 1);
    full[sizeof(full) - 1] = 0;
    assert(!gui_durable_write(full, "last", 4));
    expect(full, "last");
    unlink(full);
    unlink(occupied);
    unlink("note");
    return 0;
}
