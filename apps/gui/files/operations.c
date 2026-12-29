/* All walks use checked components. No operation follows a link in a tree. */
#define _GNU_SOURCE
#include "operations.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DIR_FLAGS (O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
#define FILE_FLAGS (O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY)
#define CHUNK 32768

typedef struct node
{
    char* path;
    struct stat st;
} node;

typedef struct tree
{
    node* nodes;
    size_t count;
    uint64_t bytes;
} tree;

static int update(file_task* t, uint64_t n, uint64_t total)
{
    return t && t->progress && t->progress(t->user, n, total) ? ECANCELED : 0;
}

static int monitor(void* data, size_t n, size_t total)
{
    return update(data, n, total);
}

static const char* leaf(const char* path)
{
    const char* s = strrchr(path, '/');
    return s ? s + 1 : path;
}

int files_join(char* out, size_t capacity, const char* directory, const char* name)
{
    size_t n = strlen(directory);
    int used = snprintf(out, capacity, "%s%s%s", directory, n && directory[n - 1] == '/' ? "" : "/", name);
    return used < 0 || (size_t)used >= capacity ? -1 : 0;
}

static int component(const char* s)
{
    return *s && strcmp(s, ".") && strcmp(s, "..");
}

/* Return a pinned parent, optionally creating private extraction directories. */
static int parent_at(int root, const char* path, int create)
{
    if (!component(leaf(path)) || strlen(path) >= FILES_PATH_MAX)
    {
        errno = EINVAL;
        return -1;
    }
    char copy[FILES_PATH_MAX];
    strcpy(copy, path);
    char* s = copy;
    int fd = root == AT_FDCWD ? open(*s == '/' ? "/" : ".", DIR_FLAGS) : openat(root, ".", DIR_FLAGS);
    if (*s == '/')
    {
        s++;
    }
    char* slash;
    while (fd >= 0 && (slash = strchr(s, '/')))
    {
        *slash = 0;
        if (!component(s))
        {
            close(fd);
            errno = EINVAL;
            return -1;
        }
        if (create && !mkdirat(fd, s, 0700) && fsync(fd))
        {
            int error = errno;
            close(fd);
            errno = error;
            return -1;
        }
        int next = openat(fd, s, DIR_FLAGS);
        int error = errno;
        close(fd);
        if (next < 0)
        {
            errno = error;
            return -1;
        }
        fd = next;
        s = slash + 1;
    }
    return fd;
}

static int parent(const char* path)
{
    return parent_at(AT_FDCWD, path, 0);
}

static int identity(const struct stat* a, const struct stat* b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_uid == b->st_uid && a->st_mode == b->st_mode;
}

static int matches(const file_path* path, const struct stat* st)
{
    return !path->inode || (path->inode == st->st_ino && path->device == st->st_dev);
}

static int unchanged(const struct stat* a, const struct stat* b)
{
    return identity(a, b) && a->st_size == b->st_size && a->st_mtim.tv_sec == b->st_mtim.tv_sec
           && a->st_mtim.tv_nsec == b->st_mtim.tv_nsec;
}

static int check_at(int fd, const char* name, const struct stat* st, int contents)
{
    struct stat now;
    if (fstatat(fd, name, &now, AT_SYMLINK_NOFOLLOW))
    {
        return errno;
    }
    return (contents ? unchanged(st, &now) : identity(st, &now)) ? 0 : ESTALE;
}

static void release(tree* tr)
{
    for (size_t i = 0; i < tr->count; i++)
    {
        free(tr->nodes[i].path);
    }
    free(tr->nodes);
    *tr = (tree){0};
}

static int add(tree* tr, int fd, const char* path, int owned, int properties)
{
    struct stat st;
    if (fstatat(fd, leaf(path), &st, AT_SYMLINK_NOFOLLOW))
    {
        return errno;
    }
    if (owned && st.st_uid != geteuid())
    {
        return FILES_FOREIGN;
    }
    if (!properties && !S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))
    {
        return EOPNOTSUPP;
    }
    if (tr->count && st.st_dev != tr->nodes[0].st.st_dev)
    {
        return EXDEV;
    }
    if (tr->count >= 65536 || st.st_size < 0)
    {
        return EFBIG;
    }
    if (!(tr->count % 64))
    {
        node* nodes = realloc(tr->nodes, (tr->count + 64) * sizeof(*nodes));
        if (!nodes)
        {
            return ENOMEM;
        }
        tr->nodes = nodes;
    }
    if (!S_ISDIR(st.st_mode))
    {
        if ((uint64_t)st.st_size > UINT64_MAX - tr->bytes)
        {
            return EFBIG;
        }
        tr->bytes += st.st_size;
    }
    char* name = strdup(path);
    if (!name)
    {
        return ENOMEM;
    }
    tr->nodes[tr->count++] = (node){name, st};
    return 0;
}

static int open_node(const node* n)
{
    int fd = parent(n->path);
    if (fd < 0)
    {
        return -1;
    }
    int file = openat(fd, leaf(n->path), S_ISDIR(n->st.st_mode) ? DIR_FLAGS : FILE_FLAGS);
    int error = errno;
    close(fd);
    if (file < 0)
    {
        errno = error;
        return -1;
    }
    struct stat st;
    error = fstat(file, &st) ? errno : !unchanged(&n->st, &st) ? ESTALE : 0;
    if (error)
    {
        close(file);
        errno = error;
        return -1;
    }
    return file;
}

static int scan(tree* tr, const file_path* src, file_task* task, int owned, int properties)
{
    int fd = parent(src->path);
    if (fd < 0)
    {
        return errno;
    }
    int error = add(tr, fd, src->path, owned, properties);
    close(fd);
    if (!error && !matches(src, &tr->nodes[0].st))
    {
        return ESTALE;
    }
    for (size_t i = 0; !error && i < tr->count; i++)
    {
        if ((error = update(task, i, 0)))
        {
            break;
        }
        if (!S_ISDIR(tr->nodes[i].st.st_mode))
        {
            continue;
        }
        fd = open_node(&tr->nodes[i]);
        if (fd < 0)
        {
            return errno;
        }
        DIR* d = fdopendir(fd);
        if (!d)
        {
            error = errno;
            close(fd);
            break;
        }
        while (!error)
        {
            errno = 0;
            struct dirent* e = readdir(d);
            if (!e)
            {
                error = errno;
                break;
            }
            if (!component(e->d_name))
            {
                continue;
            }
            char path[FILES_PATH_MAX];
            if (files_join(path, sizeof(path), tr->nodes[i].path, e->d_name))
            {
                error = ENAMETOOLONG;
                break;
            }
            error = add(tr, fd, path, owned, properties);
            if (!error)
            {
                error = update(task, tr->count, 0);
            }
        }
        closedir(d);
    }
    return error;
}

int files_properties(file_task* task, const file_path* src)
{
    tree tr = {0};
    int error = scan(&tr, src, task, 0, 1);
    if (!error)
    {
        task->size = tr.bytes;
        task->info = tr.nodes[0].st;
    }
    release(&tr);
    return error;
}

static int space_for(const char* path, uint64_t bytes, size_t entries)
{
    struct statvfs fs;
    if (statvfs(path, &fs))
    {
        return errno;
    }
    uint64_t unit = fs.f_frsize ? fs.f_frsize : fs.f_bsize;
    if (!unit)
    {
        return EIO;
    }
    if (!fs.f_bavail)
    {
        return ENOSPC;
    }
    uint64_t blocks = bytes / unit + (bytes % unit != 0);
    return blocks > fs.f_bavail || entries > fs.f_bavail - blocks ? ENOSPC : 0;
}

static int check_space(const char* target, uint64_t bytes, size_t entries)
{
    char directory[FILES_PATH_MAX];
    if (strlen(target) >= sizeof(directory))
    {
        return ENAMETOOLONG;
    }
    strcpy(directory, target);
    char* slash = strrchr(directory, '/');
    if (slash)
    {
        slash[slash == directory] = 0;
    }
    return space_for(slash ? directory : ".", bytes, entries);
}

static int write_all(int fd, const void* data, size_t n)
{
    const unsigned char* p = data;
    while (n)
    {
        ssize_t used = write(fd, p, n);
        if (used < 0 && errno == EINTR)
        {
            continue;
        }
        if (used <= 0)
        {
            return used ? errno : EIO;
        }
        n -= used;
        p += used;
    }
    return 0;
}

static int copy_bytes(file_task* task, const node* n, int dest, uint8_t* memory, uint64_t* done, uint64_t total)
{
    int fd = open_node(n);
    if (fd < 0)
    {
        return errno;
    }
    int error = 0;
    uint8_t* buffer = memory ? memory : malloc(CHUNK);
    if (!buffer)
    {
        error = ENOMEM;
    }
    off_t left = n->st.st_size;
    while (!error && left)
    {
        ssize_t got = read(fd, buffer, left > CHUNK ? CHUNK : (size_t)left);
        if (got < 0 && errno == EINTR)
        {
            continue;
        }
        if (got <= 0)
        {
            error = got ? errno : ESTALE;
            break;
        }
        if (memory)
        {
            buffer += got;
        }
        else
        {
            error = write_all(dest, buffer, got);
        }
        left -= got;
        *done += got;
        if (!error)
        {
            error = update(task, *done, total);
        }
    }
    struct stat st;
    if (!error)
    {
        error = fstat(fd, &st) ? errno : !unchanged(&n->st, &st) ? ESTALE : 0;
    }
    if (!memory)
    {
        free(buffer);
    }
    close(fd);
    return error;
}

static int verify_tree(tree* tr)
{
    for (size_t i = 0; i < tr->count; i++)
    {
        node* n = tr->nodes + i;
        int fd = parent(n->path);
        if (fd < 0)
        {
            return errno;
        }
        int error = check_at(fd, leaf(n->path), &n->st, 1);
        close(fd);
        if (error)
        {
            return error;
        }
    }
    return 0;
}

static int erase(tree* tr, file_task* task)
{
    for (size_t i = tr->count; i; i--)
    {
        int error = update(task, tr->count - i, tr->count);
        if (error)
        {
            return error;
        }
        node* n = tr->nodes + i - 1;
        int fd = parent(n->path);
        if (fd < 0)
        {
            return errno;
        }
        int dir = S_ISDIR(n->st.st_mode);
        error = flock(fd, LOCK_EX) ? errno : check_at(fd, leaf(n->path), &n->st, !dir);
        if (!error && (unlinkat(fd, leaf(n->path), dir ? AT_REMOVEDIR : 0) || fsync(fd)))
        {
            error = errno;
        }
        close(fd);
        if (error)
        {
            return error;
        }
    }
    return 0;
}

/* At most one private root is visible before publication. */
typedef struct stage
{
    int parent, fd;
    char name[32];
    const char* target;
    struct stat made, previous;
    int replace, directory, created;
} stage;

static int prepare(stage* s, const char* path, int directory, int replace)
{
    *s = (stage){.parent = parent(path), .fd = -1, .directory = directory, .target = path};
    if (s->parent < 0)
    {
        return errno;
    }
    if (!fstatat(s->parent, leaf(path), &s->previous, AT_SYMLINK_NOFOLLOW))
    {
        if (!replace)
        {
            return EEXIST;
        }
        if (s->previous.st_uid != geteuid())
        {
            return FILES_FOREIGN;
        }
        if (!(directory ? S_ISDIR(s->previous.st_mode) : S_ISREG(s->previous.st_mode)))
        {
            return EINVAL;
        }
        s->replace = 1;
    }
    else if (errno != ENOENT)
    {
        return errno;
    }
    return 0;
}

static int begin(stage* s)
{
    for (unsigned i = 0; i < 256; i++)
    {
        snprintf(s->name, sizeof(s->name), ".files-%u-%u", (unsigned)getpid(), i);
        if (!strcmp(s->name, leaf(s->target)))
        {
            continue;
        }
        if (s->directory)
        {
            if (!mkdirat(s->parent, s->name, 0700))
            {
                s->fd = openat(s->parent, s->name, DIR_FLAGS);
                if (s->fd < 0)
                {
                    return errno;
                }
            }
        }
        else
        {
            s->fd = openat(s->parent, s->name, O_WRONLY | O_EXCL | O_CREAT | O_CLOEXEC, 0600);
        }
        if (s->fd >= 0)
        {
            if (fstat(s->fd, &s->made))
            {
                return errno;
            }
            s->created = 1;
            return 0;
        }
        if (errno != EEXIST)
        {
            return errno;
        }
    }
    return EBUSY;
}

static void finish(stage* s)
{
    if (s->fd >= 0)
    {
        close(s->fd);
    }
    if (s->created && !check_at(s->parent, s->name, &s->made, 0))
    {
        if (s->directory)
        {
            file_path tmp = {.device = s->made.st_dev, .inode = s->made.st_ino};
            size_t prefix = leaf(s->target) - s->target;
            if (prefix + strlen(s->name) < sizeof(tmp.path))
            {
                memcpy(tmp.path, s->target, prefix);
                strcpy(tmp.path + prefix, s->name);
                tree tr = {0};
                if (!scan(&tr, &tmp, NULL, 1, 0))
                {
                    erase(&tr, NULL);
                }
                release(&tr);
            }
        }
        else
        {
            unlinkat(s->parent, s->name, 0);
        }
    }
    if (s->parent >= 0)
    {
        close(s->parent);
    }
}

static int publish_at(stage* s, int from, const char* source, const struct stat* original, file_task* task)
{
    int dest = s->parent;
    const char* name = leaf(s->target);
    if (flock(dest, LOCK_EX))
    {
        return errno;
    }
    int error = check_at(from, source, original, 0);
    if (!error && s->replace)
    {
        error = check_at(dest, name, &s->previous, 1);
    }
    if (!error && s->replace)
    {
        if (renameat(from, source, dest, name))
        {
            error = errno;
        }
    }
    else if (!error && syscall(SYS_renameat2, from, source, dest, name, 1))
    {
        error = errno;
        if ((error == ENOSYS || error == EOPNOTSUPP || error == EINVAL) && !s->directory)
        {
            error = linkat(from, source, dest, name, 0) || fsync(dest) ? errno : check_at(from, source, original, 0);
            if (!error && unlinkat(from, source, 0))
            {
                error = errno;
            }
        }
    }
    if (!error)
    {
        s->created = 0;
        task->result = (file_path){.device = original->st_dev, .inode = original->st_ino};
        strcpy(task->result.path, s->target);
        if (fsync(dest) || (dest != from && fsync(from)))
        {
            error = errno;
        }
    }
    flock(dest, LOCK_UN);
    return error;
}

/* Keep a nonempty folder recoverable when the user chooses Replace. */
static int publish(stage* s, int from, const char* source, const struct stat* original, file_task* task)
{
    int error = publish_at(s, from, source, original, task);
    if (!s->replace || !s->directory || (error != ENOTEMPTY && error != EEXIST))
    {
        return error;
    }
    file_path existing = {.inode = s->previous.st_ino, .device = s->previous.st_dev};
    strcpy(existing.path, s->target);
    file_task backup = {.progress = task->progress, .user = task->user};
    error = files_trash(&backup, &existing);
    if (error)
    {
        return error;
    }
    s->replace = 0;
    error = publish_at(s, from, source, original, task);
    if (error)
    {
        files_restore(&(file_task){0}, &backup.result);
    }
    return error;
}

static int commit(stage* s, file_task* task)
{
    if (fstat(s->fd, &s->made) || fsync(s->fd))
    {
        return errno;
    }
    int error = close(s->fd) ? errno : 0;
    s->fd = -1;
    if (!error)
    {
        error = update(task, 1, 1);
    }
    if (!error)
    {
        error = publish(s, s->parent, s->name, &s->made, task);
    }
    return error;
}

static int copy_tree(stage* s, tree* tr, file_task* task)
{
    int error = check_space(s->target, tr->bytes, tr->count - 1);
    if (!error)
    {
        error = begin(s);
    }
    uint64_t done = 0;
    size_t prefix = strlen(tr->nodes[0].path) + 1;
    for (size_t i = 0; !error && i < tr->count; i++)
    {
        node* n = tr->nodes + i;
        int dir = S_ISDIR(n->st.st_mode);
        int fd = s->fd, p = -1;
        if ((error = update(task, done, tr->bytes)))
        {
            break;
        }
        if (i)
        {
            const char* relative = n->path + prefix;
            p = parent_at(s->fd, relative, 0);
            if (p < 0)
            {
                return errno;
            }
            if (dir)
            {
                error = mkdirat(p, leaf(relative), 0700) ? errno : 0;
            }
            else
            {
                fd = openat(p, leaf(relative), O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL, 0600);
                if (fd < 0)
                {
                    error = errno;
                }
            }
        }
        if (!error && !dir)
        {
            error = copy_bytes(task, n, fd, NULL, &done, tr->bytes);
            if (!error && fchmod(fd, n->st.st_mode & 0777))
            {
                error = errno;
            }
            if (!error && !i)
            {
                s->made.st_mode = (s->made.st_mode & ~0777) | (n->st.st_mode & 0777);
            }
            if (!error && fsync(fd))
            {
                error = errno;
            }
            if (i && close(fd) && !error)
            {
                error = errno;
            }
        }
        if (p >= 0)
        {
            if (!error && fsync(p))
            {
                error = errno;
            }
            close(p);
        }
    }
    if (!error)
    {
        error = verify_tree(tr);
    }
    if (!error)
    {
        error = commit(s, task);
    }
    return error;
}

static int inside(const char* a, const char* b)
{
    size_t length = strlen(a);
    return !strncmp(a, b, length) && (!b[length] || b[length] == '/');
}

static int transfer(file_task* task, const file_path* src, const char* target, int move, int owned)
{
    tree tr = {0};
    int error = scan(&tr, src, task, owned, 0);
    if (error)
    {
        release(&tr);
        return error;
    }
    const struct stat* st = &tr.nodes[0].st;
    int directory = S_ISDIR(st->st_mode);
    if (strcmp(src->path, target) && ((directory && inside(src->path, target)) || inside(target, src->path)))
    {
        release(&tr);
        return EINVAL;
    }
    stage s;
    char alternative[FILES_PATH_MAX];
    error = prepare(&s, target, directory, task->replace);
    for (int i = 2; error == EEXIST && task->keep && i <= 9999; i++)
    {
        finish(&s);
        const char* ext = strrchr(leaf(target), '.');
        if (directory || !ext || ext == leaf(target))
        {
            ext = target + strlen(target);
        }
        int n = snprintf(alternative, sizeof(alternative), "%.*s (%d)%s", (int)(ext - target), target, i, ext);
        if (n < 0 || (size_t)n >= sizeof(alternative))
        {
            release(&tr);
            return ENAMETOOLONG;
        }
        error = prepare(&s, alternative, directory, 0);
    }
    if (!error && s.replace && identity(st, &s.previous))
    {
        error = EINVAL;
    }
    if (!error && move)
    {
        int fd = parent(src->path);
        if (fd < 0)
        {
            error = errno;
        }
        else
        {
            error = verify_tree(&tr);
            if (!error)
            {
                error = publish(&s, fd, leaf(src->path), st, task);
            }
            close(fd);
        }
    }
    if ((!error && !move) || (error == EXDEV && move && s.parent >= 0))
    {
        error = copy_tree(&s, &tr, task);
        /* The destination and its parent have reached disk. Do not interrupt source cleanup. */
        if (!error && move)
        {
            error = verify_tree(&tr);
        }
        if (!error && move)
        {
            int p = parent(s.target);
            if (p < 0)
            {
                error = errno;
            }
            else
            {
                error = check_at(p, leaf(s.target), &s.made, 0);
                close(p);
            }
        }
        if (!error && move)
        {
            error = erase(&tr, NULL);
        }
    }
    finish(&s);
    release(&tr);
    return error;
}

int files_transfer(file_task* task, const file_path* src, const char* target, int move)
{
    return transfer(task, src, target, move, 0);
}

static int read_node(const node* n, uint8_t** bytes, file_task* task)
{
    if (!S_ISREG(n->st.st_mode))
    {
        return EINVAL;
    }
    if ((uint64_t)n->st.st_size > ARC_LIMIT)
    {
        return EFBIG;
    }
    *bytes = malloc(n->st.st_size ? n->st.st_size : 1);
    if (!*bytes)
    {
        return ENOMEM;
    }
    uint64_t done = 0;
    return copy_bytes(task, n, -1, *bytes, &done, n->st.st_size);
}

static int write_data(int fd, const uint8_t* p, size_t size, file_task* task)
{
    size_t done = 0;
    while (done < size)
    {
        size_t n = size - done > CHUNK ? CHUNK : size - done;
        int error = write_all(fd, p + done, n);
        if (error)
        {
            return error;
        }
        done += n;
        if (update(task, done, size))
        {
            return ECANCELED;
        }
    }
    return fsync(fd) ? errno : 0;
}

int files_pack(file_task* task, const file_path* sources, size_t count, const char* target, enum arc_format format)
{
    if (!count || count > ARC_COUNT)
    {
        return EINVAL;
    }
    stage s;
    int error = prepare(&s, target, 0, 0);
    archive a = {0};
    for (size_t i = 0; !error && i < count; i++)
    {
        tree tr = {0};
        error = scan(&tr, &sources[i], task, 0, 0);
        if (!error && (tr.count > ARC_COUNT - a.count || tr.bytes > ARC_LIMIT - a.total))
        {
            error = EFBIG;
        }
        size_t prefix = leaf(sources[i].path) - sources[i].path;
        if (!error)
        {
            arc_entry* entries = realloc(a.entries, (a.count + tr.count) * sizeof(*entries));
            if (!entries)
            {
                error = ENOMEM;
            }
            else
            {
                a.entries = entries;
            }
        }
        for (size_t j = 0; !error && j < tr.count; j++)
        {
            node* n = tr.nodes + j;
            arc_entry* e = &a.entries[a.count++];
            *e = (arc_entry){.directory = S_ISDIR(n->st.st_mode)};
            strcpy(e->name, n->path + prefix);
            if (!e->directory)
            {
                e->size = n->st.st_size;
                a.total += e->size;
                error = read_node(n, &e->data, task);
            }
        }
        if (!error)
        {
            error = verify_tree(&tr);
        }
        release(&tr);
    }
    uint8_t* data = NULL;
    size_t size = 0;
    if (!error)
    {
        error = arc_write(&a, format, &data, &size, (arc_monitor){monitor, task});
    }
    arc_free(&a);
    if (!error)
    {
        error = check_space(target, size, 0);
    }
    if (!error)
    {
        error = begin(&s);
    }
    if (!error)
    {
        error = write_data(s.fd, data, size, task);
    }
    if (!error)
    {
        error = commit(&s, task);
    }
    free(data);
    finish(&s);
    return error;
}

static int extract(file_task* task, archive* a, const char* target)
{
    stage s;
    int error = prepare(&s, target, 1, 0);
    if (!error)
    {
        error = check_space(target, a->total, a->count);
    }
    if (!error)
    {
        error = begin(&s);
    }
    for (size_t i = 0; !error && i < a->count; i++)
    {
        arc_entry* e = a->entries + i;
        error = update(task, i, a->count);
        if (error)
        {
            break;
        }
        if (strlen(e->name) + strlen(target) + 1 >= FILES_PATH_MAX)
        {
            error = ENAMETOOLONG;
            break;
        }
        int p = parent_at(s.fd, e->name, 1);
        if (p < 0)
        {
            error = errno;
            break;
        }
        const char* name = leaf(e->name);
        if (e->directory)
        {
            if (mkdirat(p, name, 0700))
            {
                if (errno != EEXIST)
                {
                    error = errno;
                }
                else
                {
                    int fd = openat(p, name, DIR_FLAGS);
                    if (fd < 0)
                    {
                        error = errno;
                    }
                    else
                    {
                        close(fd);
                    }
                }
            }
        }
        else
        {
            int fd = openat(p, name, O_CLOEXEC | O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
            if (fd < 0)
            {
                error = errno;
            }
            else
            {
                error = write_data(fd, e->data, e->size, task);
                if (close(fd) && !error)
                {
                    error = errno;
                }
            }
        }
        if (!error && fsync(p))
        {
            error = errno;
        }
        close(p);
    }
    if (!error)
    {
        error = commit(&s, task);
    }
    finish(&s);
    return error;
}

int files_unpack(file_task* task, const file_path* src, const char* target, archive* preview)
{
    tree tr = {0};
    archive a = {0};
    int fd = parent(src->path);
    if (fd < 0)
    {
        return errno;
    }
    int error = add(&tr, fd, src->path, 0, 0);
    close(fd);
    if (!error && !matches(src, &tr.nodes[0].st))
    {
        error = ESTALE;
    }
    uint8_t* p = NULL;
    if (!error)
    {
        error = read_node(tr.nodes, &p, task);
    }
    if (!error)
    {
        error = arc_read(&a, p, tr.bytes, (arc_monitor){monitor, task});
    }
    free(p);
    release(&tr);
    if (!error && preview)
    {
        *preview = a;
        return 0;
    }
    if (!error)
    {
        error = extract(task, &a, target);
    }
    arc_free(&a);
    return error;
}

int files_trash_path(char* path)
{
    const char* home = getenv("HOME");
    if (!home || *home != '/')
    {
        if (geteuid())
        {
            return ENOENT;
        }
        home = "/root";
    }
    char name[32];
    snprintf(name, sizeof(name), ".Trash-%lu", (unsigned long)geteuid());
    return files_join(path, FILES_PATH_MAX, home, name) ? ENAMETOOLONG : 0;
}

static int private_dir(const char* path, int create)
{
    int p = parent(path);
    if (p < 0)
    {
        return errno;
    }
    int error = 0;
    if (create)
    {
        if (!mkdirat(p, leaf(path), 0700))
        {
            error = fsync(p) ? errno : 0;
        }
        else if (errno != EEXIST)
        {
            error = errno;
        }
    }
    struct stat st;
    if (!error && fstatat(p, leaf(path), &st, AT_SYMLINK_NOFOLLOW))
    {
        error = errno;
    }
    if (!error && (!S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077)))
    {
        error = EACCES;
    }
    close(p);
    return error;
}

static int forget(const char* folder)
{
    int fd = open(folder, DIR_FLAGS);
    if (fd < 0)
    {
        return errno;
    }
    int error = unlinkat(fd, "path", 0) && errno != ENOENT ? errno : 0;
    if (!error && fsync(fd))
    {
        error = errno;
    }
    close(fd);
    if (!error && rmdir(folder))
    {
        error = errno;
    }
    if (!error)
    {
        int p = parent(folder);
        if (p < 0)
        {
            return errno;
        }
        error = fsync(p) ? errno : 0;
        close(p);
    }
    return error;
}

int files_trash(file_task* task, const file_path* src)
{
    char bin[FILES_PATH_MAX], folder[FILES_PATH_MAX], target[FILES_PATH_MAX];
    int error = files_trash_path(bin);
    if (error)
    {
        return error;
    }
    if (src->path[0] != '/' || inside(bin, src->path) || inside(src->path, bin))
    {
        return EINVAL;
    }
    struct stat st;
    if (lstat(src->path, &st))
    {
        return errno;
    }
    if (st.st_uid != geteuid())
    {
        return FILES_FOREIGN;
    }
    if ((error = private_dir(bin, 1)))
    {
        return error;
    }
    int n = snprintf(folder, sizeof(folder), "%s/t-XXXXXX", bin);
    if (n < 0 || (size_t)n + 6 >= sizeof(folder))
    {
        return ENAMETOOLONG;
    }
    if (!mkdtemp(folder))
    {
        return errno;
    }
    files_join(target, sizeof(target), folder, "item");
    int dir = open(folder, DIR_FLAGS);
    if (dir < 0)
    {
        return errno;
    }
    int fd = openat(dir, "path", O_WRONLY | O_CLOEXEC | O_EXCL | O_CREAT, 0600);
    if (fd < 0)
    {
        error = errno;
    }
    else
    {
        error = write_all(fd, src->path, strlen(src->path));
        if (!error && fsync(fd))
        {
            error = errno;
        }
        if (close(fd) && !error)
        {
            error = errno;
        }
    }
    if (!error && fsync(dir))
    {
        error = errno;
    }
    close(dir);
    int p = open(bin, DIR_FLAGS);
    if (p < 0)
    {
        error = errno;
    }
    else
    {
        if (fsync(p))
        {
            error = errno;
        }
        close(p);
    }
    if (!error)
    {
        error = transfer(task, src, target, 1, 1);
    }
    if (error && lstat(target, &st) && errno == ENOENT)
    {
        forget(folder);
    }
    if (!error)
    {
        strcpy(task->result.path, leaf(folder));
    }
    return error;
}

static int trash_record(const char* id, file_path* item, char* original, char* folder)
{
    char bin[FILES_PATH_MAX];
    if (strncmp(id, "t-", 2) || strlen(id) != 8 || strchr(id, '/'))
    {
        return EINVAL;
    }
    int error = files_trash_path(bin);
    if (error)
    {
        return error;
    }
    if (files_join(folder, FILES_PATH_MAX, bin, id) || files_join(item->path, FILES_PATH_MAX, folder, "item"))
    {
        return ENAMETOOLONG;
    }
    if ((error = private_dir(bin, 0)) || (error = private_dir(folder, 0)))
    {
        return error;
    }
    int d = open(folder, DIR_FLAGS);
    if (d < 0)
    {
        return errno;
    }
    int fd = openat(d, "path", FILE_FLAGS);
    error = fd < 0 ? errno : 0;
    close(d);
    if (!error)
    {
        struct stat st;
        if (fstat(fd, &st))
        {
            error = errno;
        }
        else if (!S_ISREG(st.st_mode) || st.st_uid != geteuid() || st.st_size < 2 || st.st_size >= FILES_PATH_MAX)
        {
            error = EINVAL;
        }
        else
        {
            ssize_t n = read(fd, original, FILES_PATH_MAX);
            if (n != st.st_size || original[0] != '/' || memchr(original, 0, n))
            {
                error = EINVAL;
            }
            else
            {
                original[n] = 0;
                if (!component(leaf(original)) || inside(bin, original))
                {
                    error = EINVAL;
                }
            }
        }
        close(fd);
    }
    return error;
}

int files_restore(file_task* task, const file_path* record)
{
    char original[FILES_PATH_MAX], folder[FILES_PATH_MAX];
    file_path item = *record;
    int error = trash_record(record->path, &item, original, folder);
    if (!error)
    {
        error = transfer(task, &item, original, 1, 1);
    }
    return error ? error : forget(folder);
}

static int listing(const char* path, files_entry** out, size_t* count, int trash)
{
    DIR* d = opendir(path);
    if (!d)
    {
        return errno;
    }
    files_entry* entries = NULL;
    size_t used = 0;
    int error = 0;
    for (;;)
    {
        errno = 0;
        struct dirent* e = readdir(d);
        if (!e)
        {
            error = errno;
            break;
        }
        if (!component(e->d_name))
        {
            continue;
        }
        struct stat st;
        char original[FILES_PATH_MAX], folder[FILES_PATH_MAX];
        const char* name = e->d_name;
        if (trash)
        {
            file_path item = {0};
            if (trash_record(name, &item, original, folder) || lstat(item.path, &st))
            {
                continue;
            }
            name = leaf(original);
        }
        else if (fstatat(dirfd(d), name, &st, AT_SYMLINK_NOFOLLOW))
        {
            continue;
        }
        if (strlen(name) >= FILES_NAME_MAX)
        {
            error = ENAMETOOLONG;
            break;
        }
        if (!(used % 32))
        {
            if (used >= SIZE_MAX / sizeof(*entries) - 32)
            {
                error = ENOMEM;
                break;
            }
            files_entry* next = realloc(entries, (used + 32) * sizeof(*entries));
            if (!next)
            {
                error = ENOMEM;
                break;
            }
            entries = next;
        }
        files_entry* row = entries + used++;
        *row = (files_entry){
            .directory = S_ISDIR(st.st_mode),
            .size = st.st_size,
            .device = st.st_dev,
            .inode = st.st_ino
        };
        strcpy(row->name, name);
        if (trash)
        {
            strcpy(row->record, e->d_name);
        }
    }
    closedir(d);
    if (error)
    {
        free(entries);
        return error;
    }
    *out = entries;
    *count = used;
    return 0;
}

int files_list(void* context, const char* path, files_entry** out, size_t* count)
{
    return listing(path, out, count, 0);
}

int files_trash_list(files_entry** out, size_t* count)
{
    *out = NULL;
    *count = 0;
    char bin[FILES_PATH_MAX];
    int error = files_trash_path(bin);
    if (error)
    {
        return error;
    }
    error = private_dir(bin, 0);
    return error == ENOENT ? 0 : error ? error : listing(bin, out, count, 1);
}

int files_empty(file_task* task)
{
    files_entry* entries = NULL;
    size_t count = 0;
    int error = files_trash_list(&entries, &count);
    for (size_t i = 0; !error && i < count; i++)
    {
        file_path item = {.inode = entries[i].inode, .device = entries[i].device};
        char original[FILES_PATH_MAX], folder[FILES_PATH_MAX];
        error = trash_record(entries[i].record, &item, original, folder);
        tree tr = {0};
        if (!error)
        {
            error = scan(&tr, &item, task, 1, 0);
        }
        if (!error)
        {
            error = erase(&tr, task);
        }
        if (!error)
        {
            error = forget(folder);
        }
        release(&tr);
    }
    free(entries);
    return error;
}
