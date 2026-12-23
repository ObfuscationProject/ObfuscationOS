/*
 * The request interface of the "files-fixture" test module
 * (drivers/test/files_fixture.cpp), shared by the module and its two guest
 * probes (tests/native/module_files_probe.c, tests/musl/module_files.c).
 * scripts/test_module_files.py is the gate that loads the module and runs the
 * probes; docs/DRIVER_MODULES.md ("Module files gate") describes it.
 *
 * This is a test fixture, not a product interface: the module is built with
 * the driver modules but staged only in the module-files fixture image.
 *
 * C and C++; fixed-width fields with natural alignment, the same layout on
 * all ten profiles (the u64 field is first, so no profile pads differently).
 */
#ifndef OS_DRIVERS_TEST_FILES_FIXTURE_H
#define OS_DRIVERS_TEST_FILES_FIXTURE_H

#include <stdint.h>

/* A dynamic major (not 226, which a DRM driver will take). */
#define OK_FILES_FIXTURE_NODE "/dev/okfixture/files0"
#define OK_FILES_FIXTURE_MODULE "/lib/modules/files-fixture.okmod"

/* Requests: raw words passed through by the kernel. 'O' 'F' and a number,
 * below 2^31 so a 32-bit int request never sign-extends. */
#define OK_FILES_FIXTURE_ECHO 0x4f460001u       /* arg: struct ok_files_fixture_echo * */
#define OK_FILES_FIXTURE_MAKE_ANON 0x4f460002u  /* arg: 1 for close-on-exec; returns the new fd */
#define OK_FILES_FIXTURE_CHECK_ANON 0x4f460003u /* arg: fd; 1 anon kind, 0 another module file, -EBADF */
#define OK_FILES_FIXTURE_ARM_WAKE 0x4f460004u   /* arg: delay in ms (1-10000); -EBUSY when already armed */
#define OK_FILES_FIXTURE_COUNTS 0x4f460005u     /* arg: struct ok_files_fixture_counts * */
#define OK_FILES_FIXTURE_ANON_VALUE 0x4f460006u /* on an anonymous file: its token */
#define OK_FILES_FIXTURE_MAP_INFO 0x4f460007u   /* arg: struct ok_files_fixture_map_info *; -ENODEV without mmap */
#define OK_FILES_FIXTURE_MAP_PEEK 0x4f460008u   /* arg: struct ok_files_fixture_peek *; returns the byte */
#define OK_FILES_FIXTURE_SCRATCH 0x4f46000au    /* arg: struct ok_files_fixture_scratch *: this open's write scratch */
#define OK_FILES_FIXTURE_EVICT                                                                                         \
    0x4f460009u /* zap every mapping, move to the other run with the next pattern; returns the generation */
/* Signals (ObfuscationKernel module-files.md "Signals"); -ENOTTY when the
 * kernel header lacks OK_MODULE_FILE_SIGNALS. */
#define OK_FILES_FIXTURE_ARM_COMPLETE                                                                                  \
    0x4f46000bu /* arg: delay in ms (1-10000): a work item completes this open's completion */
#define OK_FILES_FIXTURE_WAIT_COMPLETE                                                                                 \
    0x4f46000cu /* interruptible wait for this open's completion: 0, or -ERESTARTSYS (restart or EINTR) */
#define OK_FILES_FIXTURE_HOLD_MUTEX                                                                                    \
    0x4f46000du                                 /* arg: ms (1-10000): a work item holds the module's mutex that long   \
                                                 */
#define OK_FILES_FIXTURE_LOCK_MUTEX 0x4f46000eu /* interruptible lock of the module's mutex: 0, or -EINTR */

/* The byte a read returns after the module's wake. */
#define OK_FILES_FIXTURE_WAKE_BYTE 0x5au
/* The token of every anonymous file the module creates. */
#define OK_FILES_FIXTURE_ANON_TOKEN 0x0a17u
/* The mmap fake offset of the buffer object and its size. */
#define OK_FILES_FIXTURE_MAP_OFFSET 0x10000000u
#define OK_FILES_FIXTURE_MAP_PAGES 2u
#define OK_FILES_FIXTURE_PAGE 4096u

struct ok_files_fixture_echo
{
    uint32_t value;       /* in */
    uint32_t result;      /* out: value * 3 + 1 */
    uint32_t pid;         /* out: the caller's pid as the module saw it */
    uint32_t tid;         /* out: the caller's tid */
    uint32_t personality; /* out: 1 when the caller runs in the Linux personality */
    uint32_t reserved;
};

/* Monotonic counters since the module loaded. */
struct ok_files_fixture_counts
{
    uint32_t opens;         /* device opens */
    uint32_t releases;      /* device releases */
    uint32_t anon_creates;  /* anonymous files created */
    uint32_t anon_releases; /* anonymous files released */
    uint32_t ioctls;        /* device ioctls (this one included) */
    uint32_t reads;         /* device reads that returned data */
    uint32_t eagain;        /* device reads that returned -EAGAIN */
    uint32_t polls;         /* device poll calls */
    uint32_t wakes;         /* native_module_file_wake calls by the work item */
    uint32_t mmaps;         /* mappings created (mmap accepted) */
    uint32_t map_opens;     /* mappings duplicated (fork, split) */
    uint32_t map_closes;    /* mappings closed */
    uint32_t faults;        /* pages supplied */
    uint32_t evictions;     /* evict requests that zapped */
    uint32_t mmap_built;    /* 1 when the module was built with the kernel's mapping interface */
    uint32_t signals_built; /* 1 when the module was built with OK_MODULE_FILE_SIGNALS */
    uint32_t waits;         /* WAIT_COMPLETE and LOCK_MUTEX calls that started waiting */
    uint32_t waiting;       /* callers inside such a wait now */
    uint32_t interrupted;   /* waits that a signal ended */
    uint32_t held;          /* 1 while the HOLD_MUTEX work item holds the mutex */
    uint32_t reserved;
};

/* What this open's write and read saw: write stores min(size, 16 - p % 16)
 * bytes at scratch[p % 16] for position p (pwrite's offset, or the stream
 * position a writev segment starts at) and returns that count. */
struct ok_files_fixture_scratch
{
    uint8_t data[16];
    uint64_t last_write_position;
    uint64_t last_read_position;
    uint32_t writes;
    uint32_t reserved;
};

struct ok_files_fixture_map_info
{
    uint64_t offset;     /* the fake offset to pass to mmap */
    uint32_t pages;      /* object pages */
    uint32_t generation; /* the pattern's generation */
};

struct ok_files_fixture_peek
{
    uint32_t page;
    uint32_t offset;
};

/* The byte at `offset` of object page `page` for pattern generation `g`. */
static inline uint8_t ok_files_fixture_pattern(uint32_t g, uint32_t page, uint32_t offset)
{
    return (uint8_t)(0x40u + g * 0x11u + page * 31u + offset * 7u);
}

#endif
