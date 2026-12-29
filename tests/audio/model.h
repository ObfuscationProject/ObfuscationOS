#define _GNU_SOURCE
#include "../../lib/audio/protocol.h"

#include <unistd.h>
#undef AUDIO_UID
#undef AUDIO_DIRECTORY
#undef AUDIO_STORE
#undef AUDIO_GRANT
#define AUDIO_UID geteuid()
#define AUDIO_DIRECTORY "."
#define AUDIO_STORE "."
#define AUDIO_GRANT "./grant"

#include <sys/socket.h>

#include <assert.h>

/* Peer identity is injected, including the unrelated-user case. */
static inline int model_peer(int fd, int level, int option, void* data, socklen_t* size)
{
    assert(fd >= 0 && level == SOL_SOCKET && option == SO_PEERCRED && *size == sizeof(struct ucred));
    *(struct ucred*)data = (struct ucred){.pid = getpid(), .uid = geteuid(), .gid = getegid()};
    return 0;
}

#define getsockopt model_peer

static inline ssize_t model_send(int fd, const void* p, size_t bytes, int flags)
{
    assert(flags == MSG_NOSIGNAL);
    return write(fd, p, bytes > 93 ? 93 : bytes);
}

static inline ssize_t model_recv(int fd, void* p, size_t bytes, int flags)
{
    assert(!flags);
    return read(fd, p, bytes);
}

#define send model_send
#define recv model_recv
