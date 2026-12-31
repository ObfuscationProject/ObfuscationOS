#ifndef OBFUSCATION_EQ_H
#define OBFUSCATION_EQ_H

/*
 * The calls of the kernel's event queue (ok/uapi/event_queue.h, manual in the
 * kernel's docs/modules/event-queue.md) for native (okcrt) and musl programs.
 * Header only. Every call returns what ioctl does: -1 and errno, or a result.
 */

#include <ok/uapi/event_queue.h>
#include <ok/uapi/syscall.h>

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    /* `record` is one of the header's records, aligned to 8 bytes. */
    static inline int eq_control(int queue, unsigned ordinal, void* record)
    {
        return ioctl(queue, EQ_COMMAND + ordinal, record);
    }

    static inline int eq_send_value(int queue, unsigned ordinal, uint64_t value)
    {
        __attribute__((aligned(8))) struct eq_value record = {{sizeof(struct eq_value), EQ_VERSION, 0}, value};
        return eq_control(queue, ordinal, &record);
    }

    /* A queue for `depth` operations, 0 for the usual 128. close() releases it. */
    static inline int eq_open(unsigned depth)
    {
        __attribute__((
            aligned(8)
        )) struct eq_setup record = {{sizeof(struct eq_setup), EQ_VERSION, 0}, depth ? depth : 128U, 0};
        const int queue = open("/dev/events", O_RDWR | O_CLOEXEC);
        if (queue >= 0 && eq_control(queue, EQ_SETUP, &record) < 0)
        {
            const int error = errno;
            close(queue);
            errno = error;
            return -1;
        }
        return queue;
    }

    /* A nonnegative result accepted all of `ops`. -1 accepted none of them. */
    static inline int eq_enter(
        int queue,
        const struct eq_op* ops,
        unsigned count,
        struct eq_result* results,
        unsigned capacity,
        uint64_t until
    )
    {
        __attribute__((aligned(8))) struct eq_batch batch = {
            sizeof(struct eq_batch),
            EQ_VERSION,
            0,
            count,
            capacity,
            count ? (uint64_t)(uintptr_t)ops : 0,
            capacity ? (uint64_t)(uintptr_t)results : 0,
            until
        };
        return eq_control(queue, EQ_ENTER, &batch);
    }

    static inline int eq_cancel(int queue, uint64_t id)
    {
        return eq_send_value(queue, EQ_CANCEL, id);
    }

    /* Any thread of the process may call this one. */
    static inline int eq_kick(int queue)
    {
        return eq_send_value(queue, EQ_KICK, 0);
    }

    static inline int eq_shutdown(int queue)
    {
        return eq_send_value(queue, EQ_SHUTDOWN, 0);
    }

    /*
     * The errno for a negative eq_result.result, 0 for any other. Results carry
     * the kernel's own numbers, which MIPS programs do not use above 34.
     */
    static inline int eq_errno(int64_t result)
    {
        if (result >= 0)
        {
            return 0;
        }
        switch (-result)
        {
#define EQ_ERROR(name)                                                                                                 \
    case OK_##name:                                                                                                    \
        return name
            EQ_ERROR(EPROTO);
            EQ_ERROR(ENOTSOCK);
            EQ_ERROR(EMSGSIZE);
            EQ_ERROR(EOPNOTSUPP);
            EQ_ERROR(ENETDOWN);
            EQ_ERROR(ENETUNREACH);
            EQ_ERROR(ECONNABORTED);
            EQ_ERROR(ECONNRESET);
            EQ_ERROR(ENOBUFS);
            EQ_ERROR(ENOTCONN);
            EQ_ERROR(ETIMEDOUT);
            EQ_ERROR(ECONNREFUSED);
            EQ_ERROR(EHOSTUNREACH);
            EQ_ERROR(ECANCELED);
#undef EQ_ERROR
            default:
                return -result <= 34 ? (int)-result : EIO;
        }
    }

#ifdef __cplusplus
}
#endif

#endif
