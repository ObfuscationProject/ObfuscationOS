#pragma once

#include <ok/uapi/input.h>
#include "../lib/startup.h"

extern "C"
{
#include "../seat/seat_protocol.h"
}

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace ok::screen
{
// The seat broker's client (docs/SEAT_SESSION.md, "Compositor contract"). As a
// service this process may take the lease only when seatd enables it. One
// process serves one grant: it exits when the grant ends, and its successor
// registers anew. The windows stay in the kernel meanwhile.
class Broker
{
public:
    // Only PID1 passes a readiness descriptor. Without one the lease is taken directly.
    bool service()
    {
        const char* value = getenv("OK_SERVICE_READY_FD");
        if (!value)
        {
            return false;
        }
        char* end{};
        const long descriptor = strtol(value, &end, 10);
        ready_ = !*end && descriptor >= 3 && descriptor < 1024 ? static_cast<int>(descriptor) : -1;
        unsetenv("OK_SERVICE_READY_FD");
        if (ready_ >= 0)
        {
            fcntl(ready_, F_SETFD, FD_CLOEXEC);
        }
        return true;
    }

    // Waits for the grant, however long another holder or the rescue console
    // has the seat, and takes the lease. False when seatd is gone.
    bool take(int seat, ok_seat_lease& lease)
    {
        if (!connect_seatd() || !say(SP_OPEN))
        {
            return false;
        }
        for (;;)
        {
            sp_message message{};
            if (!receive(message, true))
            {
                return false;
            }
            if (message.kind == SP_OPENED)
            {
                printf("OK_WINDOW_COMPOSITOR seatd=opened id=%llu\n", static_cast<unsigned long long>(message.id));
                notify();
                STARTUP("compositor", "registered");
                STARTUP_WAIT("compositor", "seatd");
                continue;
            }
            if (message.kind == SP_DISABLE && message.grant == grant_)
            {
                // seatd takes back a grant whose ACQUIRE failed, and retries later.
                if (!say(SP_DISABLED))
                {
                    return false;
                }
                continue;
            }
            if (message.kind != SP_ENABLE)
            {
                return false;
            }
            grant_ = message.grant;
            if (!ioctl(seat, OK_SEAT_IOC_ACQUIRE, &lease))
            {
                generation_ = lease.generation;
                return true;
            }
            const auto error = static_cast<uint64_t>(errno);
            if (!say(SP_ACQUIRE_FAILED, 0, error))
            {
                return false;
            }
        }
    }

    int descriptor() const
    {
        return fd_;
    }

    // The first presentation completed.
    void shown()
    {
        if (fd_ >= 0 && !reported_)
        {
            reported_ = say(SP_ACQUIRED, generation_);
        }
    }

    // The descriptor is readable: true when the seat has to be given back.
    bool withdrawn()
    {
        sp_message message{};
        while (receive(message, false))
        {
            if (message.kind == SP_DISABLE && message.grant == grant_)
            {
                disabled_ = true;
                return true;
            }
        }
        return fd_ < 0;
    }

    // The lease is over. After the rescue chord seatd keeps the seat free
    // until an administrator's SWITCH, so only the kernel's own revocation is
    // reported as one. Any other end shows as the closed connection.
    void released(bool revoked)
    {
        // A chord during a DISABLE counts too: it cancels the handoff.
        if (fd_ >= 0 && revoked)
        {
            say(SP_REVOKED);
        }
        if (fd_ >= 0 && disabled_)
        {
            say(SP_DISABLED);
        }
    }

private:
    bool connect_seatd()
    {
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        strcpy(address.sun_path, SP_PATH);
        fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        ucred peer{};
        socklen_t length = sizeof(peer);
        if (fd_ >= 0 && !connect(fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address))
            && !getsockopt(fd_, SOL_SOCKET, SO_PEERCRED, &peer, &length) && peer.uid == 0)
        {
            return true;
        }
        drop();
        return false;
    }

    void drop()
    {
        if (fd_ >= 0)
        {
            close(fd_);
        }
        fd_ = -1;
    }

    void notify()
    {
        if (ready_ >= 0)
        {
            while (write(ready_, "R", 1) < 0 && errno == EINTR)
            {
            }
            close(ready_);
            ready_ = -1;
        }
    }

    bool say(sp_kind kind, uint64_t generation = 0, uint64_t error = 0)
    {
        sp_message message{};
        message.kind = kind;
        message.grant = grant_;
        message.generation = generation;
        message.error = error;
        char line[SP_LINE + 1];
        const auto size = sp_encode(&message, line, sizeof(line));
        if (size && send(fd_, line, size, MSG_NOSIGNAL) == static_cast<ssize_t>(size))
        {
            return true;
        }
        drop();
        return false;
    }

    bool receive(sp_message& message, bool wait)
    {
        while (fd_ >= 0)
        {
            const int length = sp_line(input_, used_);
            if (length > 0)
            {
                const bool good = !sp_parse(input_, static_cast<size_t>(length), &message);
                used_ -= static_cast<size_t>(length);
                memmove(input_, input_ + length, used_);
                if (good)
                {
                    return true;
                }
            }
            if (length)
            {
                break;
            }
            pollfd source{fd_, POLLIN, 0};
            if (wait && poll(&source, 1, -1) < 0 && errno != EINTR)
            {
                break;
            }
            const auto count = recv(fd_, input_ + used_, sizeof(input_) - used_, 0);
            if (count > 0)
            {
                used_ += static_cast<size_t>(count);
            }
            else if (!count || (errno != EAGAIN && errno != EINTR))
            {
                break;
            }
            else if (!wait)
            {
                return false;
            }
        }
        drop();
        return false;
    }

    int fd_{-1}, ready_{-1};
    uint64_t grant_{}, generation_{};
    bool reported_{}, disabled_{};
    char input_[2 * SP_LINE]{};
    size_t used_{};
};
} // namespace ok::screen
