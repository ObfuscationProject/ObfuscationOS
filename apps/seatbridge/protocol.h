/*
 * The seat bridge protocol: records between seatbridge (a native-personality
 * process that holds the seat0 lease) and the Wayland compositor (a static
 * musl, Linux-personality process) over an AF_UNIX socketpair.
 *
 * Why a bridge: the kernel routes the seat0 UAPI (OK_SEAT_IOC_*,
 * OK_DISPLAY_IOC_*, OK_INPUT_IOC_*, display mmap and input reads) for the
 * native personality only (kernel docs/modules/display-input.md, "Not yet":
 * Linux personality access). Until the Linux personality reaches seat0, the
 * bridge owns the lease, the dumb buffer and the input queues, and the
 * compositor draws into a shared frame (a memfd the bridge creates and passes
 * with SCM_RIGHTS). docs/COMPOSITOR.md describes the protocol and its exit.
 *
 * Every record is OKSB_RECORD_SIZE bytes in the host byte order (both ends run
 * on the same machine). This header is shared by C code built against okcrt,
 * musl and the host C library, so it uses only <stdint.h> and <stddef.h>.
 */
#ifndef OK_SEATBRIDGE_PROTOCOL_H
#define OK_SEATBRIDGE_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

#define OKSB_VERSION 1u
#define OKSB_RECORD_SIZE 64u
#define OKSB_NAME_CAPACITY 16u
/* The compositor's end of the socketpair, after the bridge's dup2. */
#define OKSB_DEFAULT_FD 3

enum oksb_type {
    /* bridge -> compositor; carries the frame memfd (SCM_RIGHTS).
     * arg[0] version, arg[1] width, arg[2] height, arg[3] pitch in bytes,
     * arg[4] input device count, arg[5] refresh in mHz; wide[0] frame length;
     * wide[1] lease generation; text = display device name. */
    OKSB_HELLO = 1,
    /* bridge -> compositor, one per input device after HELLO.
     * arg[0] index, arg[1] capabilities (1 << type per event type); text = name. */
    OKSB_DEVICE = 2,
    /* compositor -> bridge: scan out the frame.
     * serial = frame number; arg[0..3] = x, y, width, height of the rectangle
     * whose read-back digest PRESENTED reports (width 0: none). */
    OKSB_PRESENT = 3,
    /* bridge -> compositor: the frame was copied to the dumb buffer, presented
     * and its vblank started. serial = the PRESENT's; arg[0] read-back digest
     * of the rectangle; arg[1] read-back digest of the whole frame;
     * wide[0] vblank sequence; wide[1] vblank timestamp (CLOCK_MONOTONIC ns). */
    OKSB_PRESENTED = 4,
    /* bridge -> compositor: one input event.
     * arg[0] device index, arg[1] type, arg[2] code, arg[3] value (int32);
     * wide[0] timestamp (CLOCK_MONOTONIC ns). */
    OKSB_INPUT = 5,
    /* bridge -> compositor: the kernel revoked the lease (rescue chord). */
    OKSB_REVOKED = 6,
    /* compositor -> bridge: the compositor is done; release the lease. */
    OKSB_BYE = 7,
};

struct oksb_record {
    uint32_t type;
    uint32_t serial;
    uint32_t arg[6];
    uint64_t wide[2];
    char text[OKSB_NAME_CAPACITY];
};

typedef char oksb_record_size_check[sizeof(struct oksb_record) == OKSB_RECORD_SIZE ? 1 : -1];

/* Input event types and codes (evdev numbering, as the kernel UAPI). */
#define OKSB_EV_SYN 0u
#define OKSB_EV_KEY 1u
#define OKSB_EV_REL 2u
#define OKSB_EV_ABS 3u
#define OKSB_SYN_REPORT 0u
#define OKSB_REL_X 0u
#define OKSB_REL_Y 1u
#define OKSB_REL_WHEEL 8u
#define OKSB_BTN_MISC 0x100u
#define OKSB_BTN_LEFT 0x110u
#define OKSB_BTN_TASK 0x117u
#define OKSB_KEY_ESC 1u
#define OKSB_KEY_A 30u

/*
 * The frame digest: 32-bit FNV-1a over the rows of a rectangle, each XRGB8888
 * pixel masked to 0x00ffffff and fed as four little-endian bytes. The test
 * client, the compositor, the bridge and the guest harness compute the same
 * value, so a pixel that differs anywhere in the rectangle changes it.
 */
#define OKSB_DIGEST_INIT 0x811c9dc5u

static inline uint32_t oksb_digest_pixel(uint32_t hash, uint32_t pixel)
{
    pixel &= 0x00ffffffu;
    for (int byte = 0; byte < 4; ++byte) {
        hash ^= (pixel >> (8 * byte)) & 0xffu;
        hash *= 0x01000193u;
    }
    return hash;
}

static inline uint32_t oksb_digest_rect(const uint32_t *pixels, uint32_t pitch_pixels, uint32_t x, uint32_t y,
                                        uint32_t width, uint32_t height)
{
    uint32_t hash = OKSB_DIGEST_INIT;
    for (uint32_t row = 0; row < height; ++row) {
        const uint32_t *line = pixels + (size_t)(y + row) * pitch_pixels + x;
        for (uint32_t column = 0; column < width; ++column)
            hash = oksb_digest_pixel(hash, line[column]);
    }
    return hash;
}

#endif
