#include "../../lib/archive/archive.h"

#include <errno.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int stop(void* context, size_t n, size_t total)
{
    return n >= 16384;
}

static void fixture(const char* path, int valid)
{
    FILE* f = fopen(path, "rb");
    assert(f && !fseek(f, 0, SEEK_END));
    long size = ftell(f);
    assert(size > 0 && size < 1048576);
    rewind(f);
    uint8_t* data = malloc(size);
    assert(data && fread(data, 1, size, f) == (size_t)size);
    fclose(f);
    archive a;
    int error = arc_read(&a, data, size, (arc_monitor){0});
    if (valid)
    {
        assert(!error && a.count == 1 && !strcmp(a.entries[0].name, "docs/data"));
        assert(a.total == 65536);
        for (size_t i = 0; i < a.total; i++)
        {
            assert(a.entries[0].data[i] == i % 251);
        }
    }
    else
    {
        assert(error && !a.count && !a.entries);
    }
    arc_free(&a);
    free(data);
}

int main(int argc, char** argv)
{
    static uint8_t payload[65536];
    for (size_t i = 0; i < sizeof(payload); i++)
    {
        payload[i] = i % 251;
    }
    arc_entry entries[] = {
        {.name = "docs", .directory = 1},
        {.name = "docs/data", .size = sizeof(payload), .data = payload},
        {.name = "empty"}
    };
    archive a = {.entries = entries, .count = 3};
    const char* outputs[] = {"store.zip", "out.zip", "out.tar", "out.tar.gz"};
    for (int format = ARC_STORE; format <= ARC_GZIP; format++)
    {
        uint8_t* data;
        size_t length;
        archive read;
        assert(!arc_write(&a, format, &data, &length, (arc_monitor){0}));
        assert(arc_probe(data, length) && !arc_read(&read, data, length, (arc_monitor){0}));
        assert(read.count == 3 && read.entries[0].directory && read.total == sizeof(payload));
        assert(!memcmp(read.entries[1].data, payload, sizeof(payload)));
        arc_free(&read);
        FILE* f = fopen(outputs[format], "wb");
        assert(f && fwrite(data, 1, length, f) == length && !fclose(f));
        if (format == ARC_ZIP || format == ARC_GZIP)
        {
            assert(length < sizeof(payload) / 4);
            assert(arc_read(&read, data, length, (arc_monitor){.update = stop}) == ECANCELED);
            uint8_t* cancelled;
            size_t size;
            assert(arc_write(&a, format, &cancelled, &size, (arc_monitor){.update = stop}) == ECANCELED && !cancelled);
        }
        assert(arc_read(&read, data, length / 2, (arc_monitor){0}));
        if (format == ARC_TAR)
        {
            data[0] ^= 1;
        }
        else if (format == ARC_GZIP)
        {
            data[length - 8] ^= 1;
        }
        else
        {
            data[30] = '.';
        }
        assert(arc_read(&read, data, length, (arc_monitor){0}));
        free(data);
    }
    for (int i = 1; i < argc; i++)
    {
        fixture(argv[i], !strncmp(argv[i], "good", 4));
    }
    return 0;
}
