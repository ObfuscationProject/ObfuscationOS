#pragma once

#include <ok/uapi/window.h>
#include "../../lib/gui/display_client.h"

#include <poll.h>
#include <sys/stat.h>

#include <stdlib.h>

namespace ok::screen
{
// The scene identifies the desktop. Only the manager knows whose it is.
struct UserDesktops
{
    struct Entry
    {
        uint32_t desktop;
        uid_t uid;
    } entries[OK_WINDOW_MAX_DESKTOPS]{};

    unsigned count{};

    bool add(const char* desktop, const char* uid)
    {
        if (count == OK_WINDOW_MAX_DESKTOPS || !*desktop || !*uid || desktop[strspn(desktop, "0123456789")]
            || uid[strspn(uid, "0123456789")])
        {
            return false;
        }
        auto id = strtoull(desktop, nullptr, 10);
        auto user = strtoull(uid, nullptr, 10);
        if (!id || id > UINT32_MAX || user >= UINT32_MAX)
        {
            return false;
        }
        entries[count++] = {static_cast<uint32_t>(id), static_cast<uid_t>(user)};
        return true;
    }

    bool allowed(uint32_t desktop, uid_t uid) const
    {
        for (unsigned i = 0; i < count; ++i)
        {
            if (entries[i].desktop == desktop)
            {
                return entries[i].uid == uid;
            }
        }
        return false;
    }
};

struct DisplayControls
{
    struct Peer
    {
        int fd{-1};
        uid_t uid{};
        int command{-1};

        void drop()
        {
            if (fd >= 0)
            {
                close(fd);
                fd = -1;
            }
            command = -1;
        }
    };

    static constexpr unsigned capacity = 8;
    int listener{-1};
    Peer clients[capacity]{};
    Peer* owner{};
    uint32_t desktop{}, previous{};
    uint64_t deadline{}, tick{};
    unsigned restore_ms{};
    gui_display_reply reply{};

    bool start()
    {
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        strcpy(address.sun_path, GUI_DISPLAY_SOCKET);
        listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (listener < 0)
        {
            return false;
        }
        unlink(address.sun_path);
        mode_t mask = umask(0);
        int bound = bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address));
        umask(mask);
        return !bound && !listen(listener, capacity);
    }

    void stop()
    {
        if (listener >= 0)
        {
            for (auto& peer : clients)
            {
                peer.drop();
            }
            close(listener);
            unlink(GUI_DISPLAY_SOCKET);
        }
    }

    unsigned watch(pollfd* fds, bool commands)
    {
        if (listener < 0)
        {
            return 0;
        }
        fds[0] = {listener, POLLIN, 0};
        for (unsigned i = 0; i < capacity; ++i)
        {
            auto& peer = clients[i];
            fds[i + 1] = {peer.fd, static_cast<short>(commands && peer.command < 0 ? POLLIN : 0), 0};
        }
        return capacity + 1;
    }

    void tell(Peer& peer, gui_display_status status, uint64_t now)
    {
        reply.status = owner ? (&peer == owner ? GUI_DISPLAY_TRIAL : GUI_DISPLAY_BUSY) : status;
        reply.seconds = &peer == owner && now < deadline ? (deadline - now + 999) / 1000 : 0;
        if (send(peer.fd, &reply, sizeof(reply), MSG_DONTWAIT | MSG_NOSIGNAL) != sizeof(reply))
        {
            peer.drop();
        }
    }

    void broadcast(gui_display_status status, uint64_t now)
    {
        for (auto& peer : clients)
        {
            if (peer.fd >= 0)
            {
                tell(peer, status, now);
            }
        }
    }

    bool dispatch(const pollfd* fds, const UserDesktops& users, uint32_t shown, uint64_t now)
    {
        bool changed = false;
        for (unsigned i = 0; i < capacity; ++i)
        {
            auto& peer = clients[i];
            if (!fds[i + 1].revents)
            {
                continue;
            }
            unsigned char byte;
            if (recv(peer.fd, &byte, 1, MSG_DONTWAIT) != 1)
            {
                peer.drop();
            }
            else
            {
                peer.command = byte;
                changed = true;
            }
        }
        if (fds[0].revents & POLLIN)
        {
            int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (fd >= 0)
            {
                ucred cred{};
                socklen_t size = sizeof(cred);
                if (!getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) && size == sizeof(cred)
                    && users.allowed(shown, cred.uid))
                {
                    for (auto& peer : clients)
                    {
                        if (peer.fd < 0 && &peer != owner)
                        {
                            peer.fd = fd;
                            peer.uid = cred.uid;
                            tell(peer, GUI_DISPLAY_IDLE, now);
                            return changed;
                        }
                    }
                }
                close(fd);
            }
        }
        return changed;
    }
};
} // namespace ok::screen
