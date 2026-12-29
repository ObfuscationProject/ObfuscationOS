/* Hosted driver for lib/okpkg (tests/tools/test_package_manager.py, scope=model).
 *
 *   okpkg_cli sha512 FILE                   hex digest
 *   okpkg_cli verify PUBHEX SIGHEX FILE     "valid" or "invalid"
 *   okpkg_cli package FILE                  "ok NAME VERSION ENTRIES EXPORTS" or "error MESSAGE"
 *   okpkg_cli manifest FILE                 the same for manifest text alone
 *   okpkg_cli index FILE                    "ok ARCH SERIAL ROWS" or "error MESSAGE"
 *   okpkg_cli vercmp A B                    -1, 0 or 1 (both must be valid versions)
 *   okpkg_cli check-version V | check-path P | check-name N    "valid" or "invalid"
 *   okpkg_cli format                        a fixed formatter vector */
#include <okpkg/okpkg.h>
#ifdef OKPKG_HOST_ICONS
#include "../../lib/image/image.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t* load(const char* path, size_t* size)
{
    FILE* file = fopen(path, "rb");
    if (!file)
    {
        perror(path);
        exit(2);
    }
    size_t capacity = 1 << 16, used = 0;
    uint8_t* data = malloc(capacity);
    for (;;)
    {
        if (used == capacity)
        {
            data = realloc(data, capacity *= 2);
        }
        size_t n = fread(data + used, 1, capacity - used, file);
        if (!n)
        {
            break;
        }
        used += n;
    }
    fclose(file);
    *size = used;
    return data;
}

static int hex_in(const char* text, uint8_t* out, size_t bytes)
{
    return strlen(text) == 2 * bytes ? okpkg_parse_hex(text, 2 * bytes, out) : -1;
}

static struct okpkg_manifest manifest;
static struct okpkg_index index_value;

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        return 2;
    }
    const char* command = argv[1];
    char error[200] = "";
    size_t size;
    if (!strcmp(command, "sha512") && argc == 3)
    {
        uint8_t *data = load(argv[2], &size), digest[64];
        struct okpkg_sha512 hash;
        okpkg_sha512_init(&hash);
        /* Feed in uneven pieces to exercise buffering. */
        for (size_t offset = 0, step = 1; offset < size; offset += step, step = step * 3 % 200 + 1)
        {
            okpkg_sha512_update(&hash, data + offset, offset + step > size ? size - offset : step);
        }
        okpkg_sha512_final(&hash, digest);
        for (int i = 0; i < 64; ++i)
        {
            printf("%02x", digest[i]);
        }
        printf("\n");
        free(data);
        return 0;
    }
    if (!strcmp(command, "verify") && argc == 5)
    {
        uint8_t key[32], signature[64];
        if (hex_in(argv[2], key, 32) || hex_in(argv[3], signature, 64))
        {
            return 2;
        }
        uint8_t* data = load(argv[4], &size);
        printf("%s\n", okpkg_ed25519_verify(signature, data, size, key) ? "invalid" : "valid");
        free(data);
        return 0;
    }
#ifdef OKPKG_HOST_ICONS
    if (!strcmp(command, "launcher") && argc == 3)
    {
        uint8_t* data = load(argv[2], &size);
        const uint8_t* payload;
        int status = okpkg_parse_package(data, size, &manifest, &payload, NULL, NULL, error, sizeof(error));
        for (size_t i = 0; !status && i < manifest.count; ++i)
        {
            const struct okpkg_entry* file = &manifest.entries[i];
            struct okpkg_launcher app;
            if (!okpkg_launcher_file(file->path))
            {
                continue;
            }
            if (okpkg_parse_launcher(&manifest, file, payload + file->offset, &app))
            {
                snprintf(error, sizeof(error), "invalid launcher or export: %.160s", file->path);
                status = -1;
            }
            else if (app.picture)
            {
                image icon = {0};
                if (image_icon(&icon, payload + app.picture->offset, (size_t)app.picture->size, OKPKG_ICON_SIDE))
                {
                    snprintf(error, sizeof(error), "bad launcher icon: %.160s", app.icon);
                    status = -1;
                }
                image_free(&icon);
            }
        }
        free(data);
        puts(status ? error : "ok launcher");
        return 0;
    }
#endif
    if ((!strcmp(command, "package") || !strcmp(command, "manifest")) && argc == 3)
    {
        uint8_t* data = load(argv[2], &size);
        const uint8_t* payload;
        int status = !strcmp(command, "package")
                         ? okpkg_parse_package(data, size, &manifest, &payload, NULL, NULL, error, sizeof(error))
                         : okpkg_parse_manifest((const char*)data, size, &manifest, error, sizeof(error));
        if (status)
        {
            printf("error %s\n", error);
        }
        else
        {
            printf(
                "ok %s %s %lu %lu\n",
                manifest.name,
                manifest.version,
                (unsigned long)manifest.count,
                (unsigned long)manifest.exports
            );
        }
        free(data);
        return 0;
    }
    if (!strcmp(command, "index") && argc == 3)
    {
        uint8_t* data = load(argv[2], &size);
        if (okpkg_parse_index((const char*)data, size, &index_value, error, sizeof(error)))
        {
            printf("error %s\n", error);
        }
        else
        {
            printf("ok %s %u %lu\n", index_value.arch, index_value.serial, (unsigned long)index_value.count);
        }
        free(data);
        return 0;
    }
    if (!strcmp(command, "vercmp") && argc == 4)
    {
        if (okpkg_check_version(argv[2]) || okpkg_check_version(argv[3]))
        {
            return 2;
        }
        printf("%d\n", okpkg_version_compare(argv[2], argv[3]));
        return 0;
    }
    if (argc == 3
        && (!strcmp(command, "check-version") || !strcmp(command, "check-path") || !strcmp(command, "check-name")))
    {
        int status = command[6] == 'v'   ? okpkg_check_version(argv[2])
                     : command[6] == 'p' ? okpkg_check_path(argv[2])
                                         : okpkg_check_name(argv[2]);
        printf("%s\n", status ? "invalid" : "valid");
        return 0;
    }
    if (!strcmp(command, "format") && argc == 2)
    {
        char small[8], line[128];
        size_t full = okpkg_format(small, sizeof(small), "%s-%u", "abcdef", 12345u);
        okpkg_format(
            line,
            sizeof(line),
            "%s|%c|%d|%d|%u|%lu|%zu|%%|%q",
            "text",
            'x',
            -42,
            0,
            4294967295u,
            18446744073709551615ul,
            (size_t)7
        );
        printf("%s %zu %s\n", small, full, line);
        return 0;
    }
    return 2;
}
