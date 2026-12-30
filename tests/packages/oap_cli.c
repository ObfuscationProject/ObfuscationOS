/* Hosted driver for lib/oap (tests/tools/test_package_manager.py, scope=model).
 *
 *   oap_cli sha512 FILE                   hex digest
 *   oap_cli verify PUBHEX SIGHEX FILE     "valid" or "invalid"
 *   oap_cli package FILE                  "ok NAME VERSION ENTRIES EXPORTS" or "error MESSAGE"
 *   oap_cli manifest FILE                 the same for manifest text alone
 *   oap_cli index FILE                    "ok ARCH SERIAL ROWS" or "error MESSAGE"
 *   oap_cli vercmp A B                    -1, 0 or 1 (both must be valid versions)
 *   oap_cli check-version V | check-path P | check-name N    "valid" or "invalid"
 *   oap_cli format                        a fixed formatter vector */
#include <oap/oap.h>
#ifdef OAP_HOST_ICONS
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
    return strlen(text) == 2 * bytes ? oap_parse_hex(text, 2 * bytes, out) : -1;
}

static struct oap_manifest manifest;
static struct oap_index index_value;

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
        struct oap_sha512 hash;
        oap_sha512_init(&hash);
        /* Feed in uneven pieces to exercise buffering. */
        for (size_t offset = 0, step = 1; offset < size; offset += step, step = step * 3 % 200 + 1)
        {
            oap_sha512_update(&hash, data + offset, offset + step > size ? size - offset : step);
        }
        oap_sha512_final(&hash, digest);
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
        printf("%s\n", oap_ed25519_verify(signature, data, size, key) ? "invalid" : "valid");
        free(data);
        return 0;
    }
#ifdef OAP_HOST_ICONS
    if (!strcmp(command, "launcher") && argc == 3)
    {
        uint8_t* data = load(argv[2], &size);
        const uint8_t* payload;
        int status = oap_parse_package(data, size, &manifest, &payload, NULL, NULL, error, sizeof(error));
        for (size_t i = 0; !status && i < manifest.count; ++i)
        {
            const struct oap_entry* file = &manifest.entries[i];
            struct oap_launcher app;
            if (!oap_launcher_file(file->path))
            {
                continue;
            }
            if (oap_parse_launcher(&manifest, file, payload + file->offset, &app))
            {
                snprintf(error, sizeof(error), "invalid launcher or export: %.160s", file->path);
                status = -1;
            }
            else if (app.picture)
            {
                image icon = {0};
                if (image_icon(&icon, payload + app.picture->offset, (size_t)app.picture->size, OAP_ICON_SIDE))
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
                         ? oap_parse_package(data, size, &manifest, &payload, NULL, NULL, error, sizeof(error))
                         : oap_parse_manifest((const char*)data, size, &manifest, error, sizeof(error));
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
        if (oap_parse_index((const char*)data, size, &index_value, error, sizeof(error)))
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
        if (oap_check_version(argv[2]) || oap_check_version(argv[3]))
        {
            return 2;
        }
        printf("%d\n", oap_version_compare(argv[2], argv[3]));
        return 0;
    }
    if (argc == 3
        && (!strcmp(command, "check-version") || !strcmp(command, "check-path") || !strcmp(command, "check-name")))
    {
        int status = command[6] == 'v'   ? oap_check_version(argv[2])
                     : command[6] == 'p' ? oap_check_path(argv[2])
                                         : oap_check_name(argv[2]);
        printf("%s\n", status ? "invalid" : "valid");
        return 0;
    }
    if (!strcmp(command, "format") && argc == 2)
    {
        char small[8], line[128];
        size_t full = oap_format(small, sizeof(small), "%s-%u", "abcdef", 12345u);
        oap_format(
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
