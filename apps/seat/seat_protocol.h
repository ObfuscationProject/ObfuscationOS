#ifndef OK_SEAT_PROTOCOL_H
#define OK_SEAT_PROTOCOL_H

/*
 * seatd wire protocol, version 1 (docs/SEAT_SESSION.md): one ASCII line per
 * message, LF-terminated, at most SP_LINE bytes including the LF, canonical
 * unsigned decimals. Pure functions over caller buffers.
 *
 * Client to seatd:
 *   OKSEAT1 OPEN                                  register as a seat client
 *   OKSEAT1 ACQUIRED grant=G generation=N         the kernel lease it took
 *   OKSEAT1 ACQUIRE-FAILED grant=G errno=E        its ACQUIRE failed
 *   OKSEAT1 REVOKED grant=G                     kernel revoked an acquired lease
 *   OKSEAT1 DISABLED grant=G                      it released the lease
 *   OKSEAT1 STATUS                                one-shot status
 *   OKSEAT1 SWITCH id=N                           one-shot control, root only
 *   OKSEAT1 REVOKE                                one-shot control, root only
 * seatd to client:
 *   OKSEAT1 OPENED id=N
 *   OKSEAT1 ENABLE grant=G                        acquire the lease now
 *   OKSEAT1 DISABLE grant=G                       release it and acknowledge
 *   OKSEAT1 OK
 *   OKSEAT1 ERROR code=NAME
 *   OKSEAT1 STATUS active=ID enables=N switches=N revocations=N forced=N
 *   CLIENT id=N pid=N uid=N state=NAME grant=G generation=N error=E   (per client)
 *   END
 */

#include <errno.h>

#include <stddef.h>
#include <stdint.h>

/* okcrt's errno.h lacks these; they are internal codes here, never passed
 * to the kernel (ACQUIRE-FAILED carries the kernel's own errno value). */
#ifndef EPROTO
#define EPROTO 71
#endif
#ifndef EALREADY
#define EALREADY 114
#endif
#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif
#ifndef ESTALE
#define ESTALE 116
#endif

#define SP_PATH "/run/seatd.sock"
#define SP_NAME "seatd.sock"
#define SP_LINE 96u

enum sp_kind
{
    SP_INVALID,
    /* requests */
    SP_OPEN,
    SP_ACQUIRED,
    SP_ACQUIRE_FAILED,
    SP_REVOKED,
    SP_DISABLED,
    SP_STATUS,
    SP_KEYBOARD,
    SP_MOUSE,
    SP_DEFAULTS,
    SP_SWITCH,
    SP_REVOKE,
    /* seatd messages */
    SP_OPENED,
    SP_ENABLE,
    SP_DISABLE,
    SP_OK,
    SP_ERROR,
};

struct sp_message
{
    enum sp_kind kind;
    uint64_t id, grant, generation, error;
    char code[24];
    uint64_t first, second;
};

/* Canonical unsigned decimal: no sign, padding or leading zero. */
int sp_unsigned(const char* bytes, size_t size, uint64_t limit, uint64_t* value);
/* Find one complete line in bytes[0, size). Returns its length including the
 * LF, 0 when incomplete, -1 when malformed (oversized, NUL or control bytes). */
int sp_line(const char* bytes, size_t size);
/* Parse one complete line (with its LF). 0 on success, -1 malformed. */
int sp_parse(const char* line, size_t size, struct sp_message* message);
/* Encode into out[SP_LINE]; returns the length or 0 on overflow. */
size_t sp_encode(const struct sp_message* message, char* out, size_t capacity);
const char* sp_errno_code(int error);

#endif
