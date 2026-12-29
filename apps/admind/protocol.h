#ifndef OK_ADMIN_PROTOCOL_H
#define OK_ADMIN_PROTOCOL_H

/*
 * The protocol between admin and admind, version 1 (docs/ADMIN.md). Pure
 * functions over caller memory.
 *
 * admin to admind:
 *   OKADMIN1 AUTH secret=HEX         the administrator's password
 *   OKADMIN1 RUN tty=N bytes=M       after OK; M bytes follow
 * admind to admin:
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

#ifndef AD_PATH
#define AD_PATH "/run/admin.sock"
#endif

enum
{
    AD_LINE = 320, /* the longest line: AUTH with its secret */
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
    AD_AUTH,
    AD_RUN,
    AD_OK,
    AD_ERROR,
    AD_EXIT
};

struct ad_message
{
    enum ad_kind kind;
    uint32_t value; /* RUN: the terminal; EXIT: the status */
    uint32_t bytes; /* RUN */
    char code[AD_CODE];
    /* Whoever has the message clears it after use. */
    size_t secret_size;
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
