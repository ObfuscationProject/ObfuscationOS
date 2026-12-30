/* ObfuscationOS package format (decision 0005, docs/PACKAGES.md).
 *
 * Pure C11 over the C library's string functions only: SHA-512, Ed25519
 * signature verification (RFC 8032), the package manifest, the signed
 * repository index and version ordering. File system work is apps/pkg. The
 * host tool tools/oap.py writes the same formats and is the reference. */
#ifndef OAP_OAP_H
#define OAP_OAP_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

/* Also read by the host writer. */
#define OAP_FORMAT_NAME "OAP"
#define OAP_FORMAT_VERSION "1"
#define OAP_EXTENSION ".oap"
#define OAP_INDEX_MAGIC OAP_FORMAT_NAME "INDEX " OAP_FORMAT_VERSION

#define OAP_COMPONENT_MAX 31u /* kernel VFS name limit */
#define OAP_PATH_MAX 200u
#define OAP_NAME_MAX 24u
#define OAP_VERSION_MAX 23u
#define OAP_ARCH_MAX 15u
#define OAP_SUMMARY_MAX 120u
#define OAP_ENTRIES_MAX 256u
#define OAP_MANIFEST_MAX 65536u
#define OAP_PACKAGE_MAX (32u * 1024u * 1024u)
#define OAP_INDEX_ROWS_MAX 128u
#define OAP_INDEX_MAX 32768u

struct oap_sha512
{
    uint64_t state[8];
    uint64_t bytes;
    uint8_t block[128];
    size_t used;
};

void oap_sha512_init(struct oap_sha512* hash);
void oap_sha512_update(struct oap_sha512* hash, const uint8_t* bytes, size_t size);
void oap_sha512_final(struct oap_sha512* hash, uint8_t digest[64]);

/* 0 when `signature` is a valid Ed25519 signature of `message` under
 * `public_key`; -1 otherwise (including a non-canonical S). */
int oap_ed25519_verify(const uint8_t signature[64], const uint8_t* message, size_t size, const uint8_t public_key[32]);

enum oap_kind
{
    OAP_DIR,
    OAP_FILE,
    OAP_SYMLINK
};

enum oap_layout
{
    OAP_LAYOUT_STORE,
    OAP_LAYOUT_SYSTEM
};

struct oap_entry
{
    enum oap_kind kind;
    unsigned mode;
    uint64_t size;   /* files */
    uint64_t offset; /* files: offset of the contents in the payload */
    uint8_t sha256[32];
    int exported;
    char path[OAP_PATH_MAX + 1];
    char target[OAP_PATH_MAX + 1]; /* symlinks */
};

struct oap_manifest
{
    char name[OAP_NAME_MAX + 1];
    char version[OAP_VERSION_MAX + 1];
    char arch[OAP_ARCH_MAX + 1];
    enum oap_layout layout;
    char summary[OAP_SUMMARY_MAX + 1];
    size_t count;
    size_t exports;
    uint64_t payload; /* total payload bytes the manifest declares */
    struct oap_entry entries[OAP_ENTRIES_MAX];
};

#define OAP_LAUNCHER_MAX 4096u
#define OAP_ICON_MAX 32768u
#define OAP_ICON_SIDE 64u

struct oap_launcher
{
    char id[32], exec[256], app_id[64], icon[OAP_PATH_MAX + 1], en[96], zh[96];
    int order;
    const char* command;
    const struct oap_entry *program, *picture;
};

/* File name or NULL. The pointers refer to the checked manifest. */
const char* oap_launcher_file(const char* path);
int oap_parse_launcher(
    const struct oap_manifest* manifest,
    const struct oap_entry* file,
    const uint8_t* bytes,
    struct oap_launcher* app
);

struct oap_index_row
{
    char name[OAP_NAME_MAX + 1];
    char version[OAP_VERSION_MAX + 1];
    enum oap_layout layout;
    char file[OAP_COMPONENT_MAX + 1];
    uint64_t size;
    uint8_t sha256[32];
};

struct oap_index
{
    char arch[OAP_ARCH_MAX + 1];
    uint32_t serial;
    size_t count;
    struct oap_index_row rows[OAP_INDEX_ROWS_MAX];
};

/* Every parser returns 0 or -1 with a message in `error`. */
int oap_check_name(const char* name);
int oap_check_version(const char* version);
int oap_check_path(const char* path);
/* <0, 0, >0 like strcmp; both versions must be valid. */
int oap_version_compare(const char* left, const char* right);

/* Decode installed OAP 1 records without admitting them for activation. */
int oap_decode_manifest(const char* text, size_t size, struct oap_manifest* manifest, char* error, size_t error_size);
int oap_check_activation(const struct oap_manifest* manifest, char* error, size_t error_size);
/* Decode and check current activation policy. */
int oap_parse_manifest(const char* text, size_t size, struct oap_manifest* manifest, char* error, size_t error_size);
/* A whole package in memory: framing, manifest and every file's SHA-256.
 * On success *payload points at the payload inside `blob`. */
int oap_parse_package(
    const uint8_t* blob,
    size_t size,
    struct oap_manifest* manifest,
    const uint8_t** payload,
    size_t* manifest_offset,
    size_t* manifest_size,
    char* error,
    size_t error_size
);
int oap_parse_index(const char* text, size_t size, struct oap_index* index, char* error, size_t error_size);
/* `ed25519 <key id> <signature>`: the key id (16 hex digits) and signature. */
int oap_parse_signature(const char* text, size_t size, char key_id[17], uint8_t signature[64]);
/* The first 8 bytes of SHA-256(public key) as 16 lower-case hex digits. */
void oap_key_id(const uint8_t public_key[32], char key_id[17]);
int oap_parse_hex(const char* text, size_t digits, uint8_t* out);

/* snprintf for %s %c %d %u %lu %zu %% only (no stdio, no floating point):
 * returns the full length; the output is truncated and NUL-terminated. */
size_t oap_vformat(char* out, size_t capacity, const char* format, va_list args);
size_t oap_format(char* out, size_t capacity, const char* format, ...);

#endif
