#ifndef OK_ADMIN_PROTOCOL_H
#define OK_ADMIN_PROTOCOL_H

/*
 * The protocol of admind, version 1 (docs/ADMIN.md). Pure
 * functions over caller memory.
 *
 * client to admind:
 *   OKADMIN1 DISKS                  one OKD1 media request
 *   OKADMIN1 PASSWD current=HEX new=HEX   the peer's own account
 *   OKADMIN1 RESET name=NAME new=HEX      UID 0 only
 *   OKADMIN1 CONTROL secret=HEX REQUEST   one service operation, root uses -
 *   OKADMIN1 AUTH secret=HEX         the administrator's password
 *   OKADMIN1 RUN tty=N bytes=M       after OK; M bytes follow
 * admind to client:
 *   OKADMIN1 OK
 *   OKADMIN1 ERROR code=NAME
 *   OKADMIN1 EXIT status=N           the command ended, as a shell counts
 *
 * The bytes of RUN are strings that each end in NUL: the working directory,
 * the terminal's type (may be empty), then the command and its arguments. No
 * command asks for a shell. N names /dev/pts/N, which has to be the caller's.
 */

#include <stddef.h>
#include <stdint.h>

/* CONTROL with either exact selector returns "LOG1", a two-byte
 * big-endian count, then that many bytes, or a normal ERROR line. */
#define AD_LOG_CURRENT "LOG CURRENT"
#define AD_LOG_PREVIOUS "LOG PREVIOUS"
#define AD_LOG_MAX 8192u
#define AD_LOG_HEADER 6u

#ifndef AD_PATH
#define AD_PATH "/run/admin.sock"
#endif

enum
{
    AD_LINE = 560, /* PASSWD with two full secrets */
    AD_NAME = 32,
    AD_SECRET = 128,
    AD_CODE = 16,
    AD_BYTES = 32768,
    AD_STRINGS = 512,
    AD_DIRECTORY = 0, /* the strings before the command */
    AD_TERM = 1,
    AD_COMMAND = 2
};

enum ad_kind
{
    AD_INVALID,
    AD_PASSWD,
    AD_RESET,
    AD_AUTH,
    AD_CONTROL,
    AD_RUN,
    AD_OK,
    AD_ERROR,
    AD_EXIT,
    AD_DISKS
};

struct ad_message
{
    enum ad_kind kind;
    uint32_t value; /* RUN: the terminal; EXIT: the status */
    uint32_t bytes; /* RUN */
    char code[AD_CODE];
    /* Whoever has the message clears it after use. */
    char name[AD_NAME];
    char control[96];
    size_t current_size;
    unsigned char current[AD_SECRET];
    size_t secret_size; /* AUTH or the new password */
    unsigned char secret[AD_SECRET];
};

/* One line including its LF. -1: no message of this protocol. */
int ad_parse(const char* line, size_t size, struct ad_message* message);
/* The size of the line in out[AD_LINE], or 0. */
size_t ad_encode(const struct ad_message* message, char* out);
/* The strings of RUN in place, with a final null pointer. Their number, or -1:
 * no final NUL, an absent or relative directory, an odd terminal type, an
 * empty command or too many strings. */
int ad_strings(char* bytes, size_t size, char* strings[AD_STRINGS + 1]);

#endif
