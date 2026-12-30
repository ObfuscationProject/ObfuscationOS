#pragma once
#include <stddef.h>
#include <stdint.h>

#define SETUP_SOCKET "/run/setup.sock"
#define SETUP_SETTINGS "/etc/okgui/settings.conf"
#define SETUP_FIRST "/etc/okgui/first"
#define SETUP_IMAGE "/boot/desktop"
#define SETUP_BLOCK 4096
#ifndef SETUP_BLOCKS
#define SETUP_BLOCKS 16384
#endif
#define SETUP_MAX_ROWS (50 * 130)

enum setup_kind
{
    SETUP_LIST = 1,
    SETUP_INSTALL,
    SETUP_REBOOT,
    SETUP_PREFS,
    SETUP_LIVE_ZONE
};

enum setup_content
{
    CONTENT_UNKNOWN,
    CONTENT_LIVE,
    CONTENT_TABLE,
    CONTENT_BAD_TABLE,
    CONTENT_EXT4,
    CONTENT_FAT,
    CONTENT_NTFS,
    CONTENT_SYSTEM,
    CONTENT_EMPTY,
    CONTENT_PENDING,
    CONTENT_GAP,
    CONTENT_COUNT
};

enum setup_state
{
    AVAILABLE,
    BUSY,
    SMALL,
    UNAVAILABLE,
    OCCUPIED,
    STATE_COUNT
};

enum setup_event
{
    TARGET = 1,
    LISTED,
    CHECKING,
    WRITING,
    VERIFYING,
    COMPLETE,
    SAVED,
    RESTARTING,
    DENIED,
    CHANGED,
    BAD_IMAGE,
    READ_FAILED,
    WRITE_FAILED,
    VERIFY_FAILED,
    SAVE_FAILED,
    REBOOT_FAILED
};

/* Fixed local frames, with no addresses, paths, or caller-defined offsets. */
struct setup_request
{
    char magic[4];
    uint8_t kind, step, language, keyboard, zone, look, large, network;
    uint32_t row;
    uint8_t ticket[16];
    char confirmation[32];
};

struct setup_reply
{
    uint64_t sectors;
    uint32_t event, value, part, content, state;
    uint8_t ticket[16];
    char target[32], model[42];
    uint16_t logical;
};

int setup_parse(const void* bytes, size_t length, struct setup_request* out);
int setup_allowed(unsigned uid, int live, unsigned kind);
int setup_confirm(const struct setup_request* request, const struct setup_reply* rows, unsigned count);
