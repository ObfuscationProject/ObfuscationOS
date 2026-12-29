/* ObfuscationOS package format (decision 0005, docs/PACKAGES.md).
 *
 * Pure C11 over the C library's string functions only: SHA-512, Ed25519
 * signature verification (RFC 8032), the package manifest, the signed
 * repository index and version ordering. File system work is apps/pkg. The
 * host tool tools/okpkg.py writes the same formats and is the reference. */
#ifndef OKPKG_OKPKG_H
#define OKPKG_OKPKG_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

/* Also read by the host writer. */
#define OKPKG_FORMAT_NAME "OKPKG"
#define OKPKG_FORMAT_VERSION "1"
#define OKPKG_EXTENSION ".okpkg"
#define OKPKG_INDEX_MAGIC OKPKG_FORMAT_NAME "INDEX " OKPKG_FORMAT_VERSION

#define OKPKG_COMPONENT_MAX 31u /* kernel VFS name limit */
#define OKPKG_PATH_MAX 200u
#define OKPKG_NAME_MAX 24u
#define OKPKG_VERSION_MAX 23u
#define OKPKG_ARCH_MAX 15u
#define OKPKG_SUMMARY_MAX 120u
#define OKPKG_ENTRIES_MAX 256u
#define OKPKG_MANIFEST_MAX 65536u
#define OKPKG_PACKAGE_MAX (32u * 1024u * 1024u)
#define OKPKG_INDEX_ROWS_MAX 128u
#define OKPKG_INDEX_MAX 32768u

struct okpkg_sha512
{
    uint64_t state[8];
    uint64_t bytes;
    uint8_t block[128];
    size_t used;
};

void okpkg_sha512_init(struct okpkg_sha512* hash);
void okpkg_sha512_update(struct okpkg_sha512* hash, const uint8_t* bytes, size_t size);
void okpkg_sha512_final(struct okpkg_sha512* hash, uint8_t digest[64]);

/* 0 when `signature` is a valid Ed25519 signature of `message` under
 * `public_key`; -1 otherwise (including a non-canonical S). */
int okpkg_ed25519_verify(
    const uint8_t signature[64],
    const uint8_t* message,
    size_t size,
    const uint8_t public_key[32]
);

enum okpkg_kind
{
    OKPKG_DIR,
    OKPKG_FILE,
    OKPKG_SYMLINK
};

enum okpkg_layout
{
    OKPKG_LAYOUT_STORE,
    OKPKG_LAYOUT_SYSTEM
};

struct okpkg_entry
{
    enum okpkg_kind kind;
    unsigned mode;
    uint64_t size;   /* files */
    uint64_t offset; /* files: offset of the contents in the payload */
    uint8_t sha256[32];
    int exported;
    char path[OKPKG_PATH_MAX + 1];
    char target[OKPKG_PATH_MAX + 1]; /* symlinks */
};

struct okpkg_manifest
{
    char name[OKPKG_NAME_MAX + 1];
    char version[OKPKG_VERSION_MAX + 1];
    char arch[OKPKG_ARCH_MAX + 1];
    enum okpkg_layout layout;
    char summary[OKPKG_SUMMARY_MAX + 1];
    size_t count;
    size_t exports;
    uint64_t payload; /* total payload bytes the manifest declares */
    struct okpkg_entry entries[OKPKG_ENTRIES_MAX];
};

#define OKPKG_LAUNCHER_MAX 4096u
#define OKPKG_ICON_MAX 32768u
#define OKPKG_ICON_SIDE 64u

struct okpkg_launcher
{
    char id[32], exec[256], app_id[64], icon[OKPKG_PATH_MAX + 1], en[96], zh[96];
    int order;
    const char* command;
    const struct okpkg_entry *program, *picture;
};

/* File name or NULL. The pointers refer to the checked manifest. */
const char* okpkg_launcher_file(const char* path);
int okpkg_parse_launcher(
    const struct okpkg_manifest* manifest,
    const struct okpkg_entry* file,
    const uint8_t* bytes,
    struct okpkg_launcher* app
);

struct okpkg_index_row
{
    char name[OKPKG_NAME_MAX + 1];
    char version[OKPKG_VERSION_MAX + 1];
    enum okpkg_layout layout;
    char file[OKPKG_COMPONENT_MAX + 1];
    uint64_t size;
    uint8_t sha256[32];
};

struct okpkg_index
{
    char arch[OKPKG_ARCH_MAX + 1];
    uint32_t serial;
    size_t count;
    struct okpkg_index_row rows[OKPKG_INDEX_ROWS_MAX];
};

/* Every parser returns 0 or -1 with a message in `error`. */
int okpkg_check_name(const char* name);
int okpkg_check_version(const char* version);
int okpkg_check_path(const char* path);
/* <0, 0, >0 like strcmp; both versions must be valid. */
int okpkg_version_compare(const char* left, const char* right);

/* Decode installed OKPKG 1 records without admitting them for activation. */
int okpkg_decode_manifest(
    const char* text,
    size_t size,
    struct okpkg_manifest* manifest,
    char* error,
    size_t error_size
);
int okpkg_check_activation(const struct okpkg_manifest* manifest, char* error, size_t error_size);
/* Decode and check current activation policy. */
int okpkg_parse_manifest(
    const char* text,
    size_t size,
    struct okpkg_manifest* manifest,
    char* error,
    size_t error_size
);
/* A whole package in memory: framing, manifest and every file's SHA-256.
 * On success *payload points at the payload inside `blob`. */
int okpkg_parse_package(
    const uint8_t* blob,
    size_t size,
    struct okpkg_manifest* manifest,
    const uint8_t** payload,
    size_t* manifest_offset,
    size_t* manifest_size,
    char* error,
    size_t error_size
);
int okpkg_parse_index(const char* text, size_t size, struct okpkg_index* index, char* error, size_t error_size);
/* `ed25519 <key id> <signature>`: the key id (16 hex digits) and signature. */
int okpkg_parse_signature(const char* text, size_t size, char key_id[17], uint8_t signature[64]);
/* The first 8 bytes of SHA-256(public key) as 16 lower-case hex digits. */
void okpkg_key_id(const uint8_t public_key[32], char key_id[17]);
int okpkg_parse_hex(const char* text, size_t digits, uint8_t* out);

/* snprintf for %s %c %d %u %lu %zu %% only (no stdio, no floating point):
 * returns the full length; the output is truncated and NUL-terminated. */
size_t okpkg_vformat(char* out, size_t capacity, const char* format, va_list args);
size_t okpkg_format(char* out, size_t capacity, const char* format, ...);

#endif
