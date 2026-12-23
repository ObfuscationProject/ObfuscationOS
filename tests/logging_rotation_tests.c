/* Hosted actual-code checks of logd's rotation policy: the configuration
 * parser and multi-generation rotation of the real store over a host
 * directory. Not native persistence or guest evidence. */
#define _GNU_SOURCE
#include <ok/socket.h>
#include <ok/syscall.h>
#include "../apps/logging/logging.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char fixture[256];
static int directory_syncs;

int ok_sync_persistent(int fd)
{
    struct stat s;
    assert(!fstat(fd, &s));
    directory_syncs += S_ISDIR(s.st_mode);
    return 0;
}

static int fixture_open(const char* path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT)
    {
        va_list a;
        va_start(a, flags);
        mode = (mode_t)va_arg(a, int);
        va_end(a);
    }
    return open(!strcmp(path, "/") ? fixture : path, flags, mode);
}

/* The host fixture is owned by the test user; the store requires root. */
static int root_fstat(int fd, struct stat* s)
{
    int r = fstat(fd, s);
    if (!r)
    {
        s->st_uid = s->st_gid = 0;
    }
    return r;
}

static int root_fstatat(int d, const char* p, struct stat* s, int f)
{
    int r = fstatat(d, p, s, f);
    if (!r)
    {
        s->st_uid = s->st_gid = 0;
    }
    return r;
}

#define open fixture_open
#define fstat root_fstat
#define fstatat root_fstatat
#include "../apps/logging/protocol.c"
#include "../apps/logging/store.c"
#undef open
#undef fstat
#undef fstatat

static void config(void)
{
    size_t limit;
    unsigned keep;
    const char good[] = "OK_LOGD_CONFIG 1\n# rotation\nlimit-bytes 1024\nkeep 3\n\n";
    assert(!lg_config_parse(good, sizeof(good) - 1, &limit, &keep) && limit == 1024 && keep == 3);
    const char minimal[] = "OK_LOGD_CONFIG 1\n";
    assert(!lg_config_parse(minimal, sizeof(minimal) - 1, &limit, &keep) && limit == LG_LIMIT && keep == 1);
    static const char* bad[] = {
        "OK_LOGD_CONFIG 2\n",
        "OK_LOGD_CONFIG 1\nkeep 0\n",
        "OK_LOGD_CONFIG 1\nkeep 9\n",
        "OK_LOGD_CONFIG 1\nlimit-bytes 1023\n",
        "OK_LOGD_CONFIG 1\nlimit-bytes 8193\n",
        "OK_LOGD_CONFIG 1\nlimit-bytes 01024\n",
        "OK_LOGD_CONFIG 1\nkeep 2\nkeep 3\n",
        "OK_LOGD_CONFIG 1\nkeep  2\n",
        "OK_LOGD_CONFIG 1\nkeep 2 \n",
        "OK_LOGD_CONFIG 1\nkeep 2",
        "OK_LOGD_CONFIG 1\nrotate daily\n",
        "OK_LOGD_CONFIG 1\nkeep\t2\n"
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        assert(lg_config_parse(bad[i], strlen(bad[i]), &limit, &keep) < 0);
    }
}

static size_t file_size(const char* name)
{
    char path[320];
    struct stat s;
    snprintf(path, sizeof(path), "%s/var/log/%s", fixture, name);
    if (stat(path, &s) < 0)
    {
        assert(errno == ENOENT);
        return 0;
    }
    return (size_t)s.st_size;
}

static void first_last(const char* name, uint64_t* first, uint64_t* last)
{
    char path[320];
    unsigned char bytes[LG_LIMIT + 1];
    snprintf(path, sizeof(path), "%s/var/log/%s", fixture, name);
    int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    ssize_t n = read(fd, bytes, sizeof(bytes));
    assert(n > 0 && !close(fd));
    assert(lg_scan(bytes, (size_t)n, first, last) == 0);
}

static void rotation(void)
{
    char path[320];
    char pattern[] = "/tmp/ok-logrot-XXXXXX";
    assert(mkdtemp(pattern));
    strcpy(fixture, pattern);
    snprintf(path, sizeof(path), "%s/var", fixture);
    assert(!mkdir(path, 0755));
    snprintf(path, sizeof(path), "%s/var/log", fixture);
    assert(!mkdir(path, 0700));
    lg_store_policy(1024, 3);
    struct lg_store store;
    lg_store_reset(&store);
    assert(!lg_store_open(&store));
    const struct ok_ucred peer = {.pid = 9, .uid = 0, .gid = 0};
    unsigned char payload[200];
    memset(payload, 'x', sizeof(payload));
    uint64_t sequence = 0;
    for (int i = 0; i < 40; ++i)
    {
        assert(!lg_store_append(&store, (uint64_t)i, &peer, payload, sizeof(payload), &sequence));
    }
    assert(sequence == 40);
    /* Bounded files, exactly keep generations, nothing older. */
    assert(file_size("system.log") <= 1024 && file_size("system.prev") <= 1024);
    assert(file_size("system.prev.2") && file_size("system.prev.3") && !file_size("system.prev.4"));
    /* Generations are contiguous and ordered: prev.3 < prev.2 < prev < log. */
    uint64_t f3, l3, f2, l2, f1, l1, f0, l0;
    first_last("system.prev.3", &f3, &l3);
    first_last("system.prev.2", &f2, &l2);
    first_last("system.prev", &f1, &l1);
    first_last("system.log", &f0, &l0);
    assert(l3 + 1 == f2 && l2 + 1 == f1 && l1 + 1 == f0 && l0 == 40);
    assert(!lg_store_close(&store));
    /* Reopening continues the sequence after the newest generation. */
    lg_store_reset(&store);
    assert(!lg_store_open(&store));
    assert(!lg_store_append(&store, 99, &peer, payload, 10, &sequence) && sequence == 41);
    assert(!lg_store_close(&store));
    /* keep 1 is the original store: no older generation is ever created. */
    const char* names[] = {"system.log", "system.prev", "system.prev.2", "system.prev.3"};
    for (unsigned i = 0; i < 4; ++i)
    {
        snprintf(path, sizeof(path), "%s/var/log/%s", fixture, names[i]);
        unlink(path);
    }
    lg_store_policy(1024, 1);
    lg_store_reset(&store);
    assert(!lg_store_open(&store));
    for (int i = 0; i < 20; ++i)
    {
        assert(!lg_store_append(&store, (uint64_t)i, &peer, payload, sizeof(payload), &sequence));
    }
    assert(file_size("system.prev") && !file_size("system.prev.2"));
    assert(!lg_store_close(&store));
    for (unsigned i = 0; i < 2; ++i)
    {
        snprintf(path, sizeof(path), "%s/var/log/%s", fixture, names[i]);
        unlink(path);
    }
    snprintf(path, sizeof(path), "%s/var/log", fixture);
    assert(!rmdir(path));
    snprintf(path, sizeof(path), "%s/var", fixture);
    assert(!rmdir(path));
    assert(!rmdir(fixture));
}

int main(void)
{
    config();
    rotation();
    puts("logd rotation policy controls passed");
    return 0;
}
