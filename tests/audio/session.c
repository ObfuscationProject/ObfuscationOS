/* A control open and a sequence of confirmed desktop changes. */
#define _GNU_SOURCE
#include "../../apps/login/system_users.h"
#include "../../lib/audio/protocol.h"

#include <unistd.h>

#include <assert.h>
#undef AUDIO_GRANT
#define OK_SYSTEM_AUDIO_UID geteuid()
#define AUDIO_GRANT "active"
#include "../../apps/sessiond/audio.c"

static uint64_t generation;
static unsigned active;
static int lost;

long ok_syscall_ret(long r)
{
    return r;
}

long ok_syscall3(long number, long fd, long request, long arg)
{
    assert(number == OK_SYS_IOCTL && fd == controller);
    if (lost)
    {
        errno = ENXIO;
        return -1;
    }
    if (request == OK_AUDIO_IOC_GET_INFO)
    {
        struct ok_audio_info* info = (void*)arg;
        assert(info->size == sizeof *info && info->version == OK_AUDIO_UAPI_VERSION);
        info->session = generation;
        info->active = active;
    }
    else
    {
        struct ok_audio_session* next = (void*)arg;
        assert(request == OK_AUDIO_IOC_SESSION && next->generation == generation + 1);
        generation = next->generation;
        active = next->active;
    }
    return 0;
}

static void check_grant(int fd, uint32_t uid)
{
    struct audio_grant g;
    int f = open(AUDIO_GRANT, O_RDONLY);
    assert(f >= 0 && read(f, &g, sizeof g) == sizeof g);
    close(f);
    unsigned char token[16];
    assert(
        active && g.uid == uid && g.session == generation && pread(fd, token, 16, 0) == 16
        && !memcmp(token, g.token, 16)
    );
    assert(write(fd, "x", 1) < 0);
}

int main(void)
{
    assert(!ok_account_name_available("audio"));
    assert(session_audio_new() < 0);
    controller = open("/dev/null", O_RDONLY);
    assert(controller >= 0);
    int fd = session_audio_new();
    assert(fd >= 3 && !active && access(AUDIO_GRANT, F_OK));
    session_audio_activate(1001);
    check_grant(fd, 1001);
    uint64_t current = generation;
    session_audio_activate(1001);
    assert(generation == current);
    ++generation;
    session_audio_activate(1001);
    assert(generation == current + 2);
    check_grant(fd, 1001);
    active = 0;
    session_audio_activate(1001);
    check_grant(fd, 1001);
    int old = dup(fd);
    assert(old >= 0);
    session_audio_stop(0);
    assert(!active && access(AUDIO_GRANT, F_OK));
    ++generation;
    session_audio_activate(1001);
    check_grant(fd, 1001);
    session_audio_stop(1);
    session_audio_activate(1001);
    assert(!active && access(AUDIO_GRANT, F_OK));
    fd = session_audio_new();
    unsigned char prior[16];
    assert(pread(old, prior, 16, 0) == 16 && memcmp(prior, grant.token, 16));
    close(old);
    session_audio_activate(1001);
    check_grant(fd, 1001);
    session_audio_stop(1);
    fd = session_audio_new();
    session_audio_activate(1002);
    check_grant(fd, 1002);
    int device = controller;
    lost = 1;
    session_audio_stop(0);
    assert(controller < 0 && fcntl(device, F_GETFD) < 0 && errno == EBADF && access(AUDIO_GRANT, F_OK));
    session_audio_stop(1);
    assert(capability < 0 && session_audio_new() < 0);
    return 0;
}
