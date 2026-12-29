#ifndef OK_ARCHIVE_H
#define OK_ARCHIVE_H

#include <stddef.h>
#include <stdint.h>

#define ARC_LIMIT (64u << 20)
#define ARC_COUNT 4096
#define ARC_PATH 1024

enum arc_format
{
    ARC_STORE,
    ARC_ZIP,
    ARC_TAR,
    ARC_GZIP
};

typedef struct arc_entry
{
    char name[ARC_PATH];
    uint8_t* data;
    size_t size;
    int directory, link; /* the data of a link is its target, without a terminator */
    unsigned mode;       /* permission bits, or 0 where the archive has none */
} arc_entry;

typedef struct archive
{
    arc_entry* entries;
    size_t count, total;
} archive;

/* Return nonzero to cancel. A phase can restart for each member. */
typedef int (*arc_progress)(void*, size_t done, size_t total);

typedef struct arc_monitor
{
    arc_progress update;
    void* user;
} arc_monitor;

/* Whether the link stays inside the archive's folder, through other such links too. */
int arc_link_ok(const arc_entry* e);
int arc_probe(const void* bytes, size_t length);
int arc_read(archive* out, const void* bytes, size_t length, arc_monitor monitor);
void arc_free(archive* a);
/* The caller owns the returned buffer. */
int arc_write(const archive* a, enum arc_format format, uint8_t** data, size_t* size, arc_monitor monitor);

#endif
