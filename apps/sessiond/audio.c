#include "audio.h"

#include <ok/syscall.h>
#include <ok/uapi/audio.h>
#include "../../lib/audio/protocol.h"
#include "../login/system_users.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

static int controller = -1, capability = -1;
static struct audio_grant grant;

static int control(unsigned request, void* arg)
{
    int r;
    do
    {
        r = (int)ok_syscall_ret(ok_syscall3(OK_SYS_IOCTL, controller, request, (long)arg));
    } while (r < 0 && errno == EINTR);
    if (r < 0 && errno == ENXIO)
    {
        close(controller);
        controller = -1;
        unlink(AUDIO_GRANT);
    }
    return r;
}

static int change(int active)
{
    struct ok_audio_info info = {.size = sizeof info, .version = OK_AUDIO_UAPI_VERSION};
    if (controller < 0 || control(OK_AUDIO_IOC_GET_INFO, &info) || info.session == UINT64_MAX)
    {
        return -1;
    }
    if (active && info.active && info.session == grant.session)
    {
        /* A repeat registration must leave the live lease alone. */
        return 1;
    }
    struct ok_audio_session session = {sizeof session, OK_AUDIO_UAPI_VERSION, info.session + 1, (uint32_t)active, 0};
    if (control(OK_AUDIO_IOC_SESSION, &session))
    {
        return -1;
    }
    grant.session = session.generation;
    return 0;
}

static int directory(const char* path, mode_t mode)
{
    struct stat st;
    if ((mkdir(path, 0700) < 0 && errno != EEXIST) || lstat(path, &st) || !S_ISDIR(st.st_mode))
    {
        return -1;
    }
    if ((st.st_uid != OK_SYSTEM_AUDIO_UID || st.st_gid != OK_SYSTEM_AUDIO_UID)
        && chown(path, OK_SYSTEM_AUDIO_UID, OK_SYSTEM_AUDIO_UID))
    {
        return -1;
    }
    return chmod(path, mode);
}

void session_audio_init(void)
{
    unlink(AUDIO_GRANT);
    controller = open("/dev/audio0", O_RDONLY | O_CLOEXEC);
    if (controller < 0)
    {
        return;
    }
    if (change(0) || directory(AUDIO_DIRECTORY, 0711))
    {
        if (controller >= 0)
        {
            close(controller);
            controller = -1;
        }
        return;
    }
    directory(AUDIO_STORE, 0700);
}

void session_audio_stop(int logout)
{
    /* The kernel fences old writable opens before we touch the filesystem. */
    if (controller >= 0)
    {
        if (change(0) && controller >= 0)
        {
            perror("sessiond: audio revoke");
        }
        unlink(AUDIO_GRANT);
    }
    if (logout && capability >= 0)
    {
        close(capability);
        capability = -1;
        memset(&grant, 0, sizeof grant);
    }
}

int session_audio_new(void)
{
    session_audio_stop(1);
    if (controller < 0)
    {
        return -1;
    }
    size_t used = 0;
    while (used < sizeof grant.token)
    {
        ssize_t n = getrandom(grant.token + used, sizeof grant.token - used, 0);
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0)
        {
            return -1;
        }
        used += (size_t)n;
    }
    int fd = memfd_create("audio", MFD_ALLOW_SEALING | MFD_CLOEXEC);
    if (fd < 0)
    {
        return -1;
    }
    if (fd < 3 || ftruncate(fd, sizeof grant.token) || write(fd, grant.token, sizeof grant.token) != sizeof grant.token
        || fcntl(fd, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_WRITE | F_SEAL_SEAL))
    {
        close(fd);
        return -1;
    }
    capability = fd;
    return fd;
}

void session_audio_activate(uint32_t uid)
{
    if (capability < 0 || change(1))
    {
        return;
    }
    grant.uid = uid;
    const char* temp = AUDIO_GRANT ".new";
    unlink(temp);
    int fd = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0400);
    if (fd >= 0)
    {
        int ok = write(fd, &grant, sizeof grant) == sizeof grant
                 && !fchown(fd, OK_SYSTEM_AUDIO_UID, OK_SYSTEM_AUDIO_UID) && !fchmod(fd, 0400);
        if (!close(fd) && ok && !rename(temp, AUDIO_GRANT))
        {
            return;
        }
        unlink(temp);
    }
    session_audio_stop(0);
}
