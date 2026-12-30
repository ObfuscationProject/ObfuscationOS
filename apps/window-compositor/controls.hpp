#pragma once

#include <ok/uapi/window.h>
#include "../../lib/gui/display_client.h"
#include "../seat/display_size.h"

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
        if (!*desktop || !*uid || desktop[strspn(desktop, "0123456789")] || uid[strspn(uid, "0123456789")])
        {
            return false;
        }
        auto id = strtoull(desktop, nullptr, 10);
        auto user = strtoull(uid, nullptr, 10);
        return id <= UINT32_MAX && user < UINT32_MAX && assign(static_cast<uint32_t>(id), static_cast<uint32_t>(user));
    }

    bool assign(uint32_t id, uint32_t uid)
    {
        for (unsigned i = 0; i < count; ++i)
        {
            if (entries[i].desktop == id)
            {
                return entries[i].uid == uid;
            }
        }
        if (!id || uid == UINT32_MAX || count == OK_WINDOW_MAX_DESKTOPS)
        {
            return false;
        }
        entries[count++] = {id, uid};
        return true;
    }

    bool remove(uint32_t id, uint32_t uid)
    {
        for (unsigned i = 0; i < count; ++i)
        {
            if (entries[i].desktop == id && entries[i].uid == uid)
            {
                entries[i] = entries[--count];
                return true;
            }
        }
        return false;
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
        uint32_t desktop{};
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
    static constexpr unsigned watch_count = capacity + 3;
    static constexpr const char* manager_path = GUI_DISPLAY_SOCKET "-users";
    int listener{-1}, manager_listener{-1}, manager{-1};
    pid_t manager_pid{};

    enum : uint32_t
    {
        register_desktop = 1,
        revoke_desktop = 2
    };

    struct Update
    {
        uint32_t operation, desktop, uid;
    } update{};

    static_assert(sizeof(Update) == 12);
    size_t received{};
    Peer clients[capacity]{};
    Peer* owner{};
    uint32_t desktop{};
    unsigned reported_seconds{};
    display_trial trial{};
    gui_display_reply reply{};

    static bool start_listener(int& fd, const char* path, mode_t creation_mask)
    {
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        strcpy(address.sun_path, path);
        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0)
        {
            return false;
        }
        unlink(address.sun_path);
        mode_t mask = umask(creation_mask);
        int bound = bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address));
        umask(mask);
        return !bound && !listen(fd, capacity);
    }

    bool start()
    {
        return start_listener(listener, GUI_DISPLAY_SOCKET, 0) && start_listener(manager_listener, manager_path, 0077);
    }

    void disconnect(uint32_t id = 0)
    {
        for (auto& peer : clients)
        {
            if (!id || id == peer.desktop)
            {
                peer.drop();
            }
        }
    }

    void stop()
    {
        disconnect();
        if (manager >= 0)
        {
            close(manager);
            manager = -1;
        }
        if (manager_listener >= 0)
        {
            close(manager_listener);
            manager_listener = -1;
            unlink(manager_path);
        }
        if (listener >= 0)
        {
            close(listener);
            listener = -1;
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
        fds[capacity + 1] = {manager_listener, POLLIN, 0};
        fds[capacity + 2] = {manager, POLLIN, 0};
        return watch_count;
    }

    void tell(Peer& peer, gui_display_status status, uint64_t now)
    {
        reply.status = trial.phase != display_idle ? (&peer == owner ? GUI_DISPLAY_TRIAL : GUI_DISPLAY_BUSY) : status;
        reply.seconds = 0;
        if (&peer == owner)
        {
            reported_seconds = reply.seconds = display_seconds(&trial, now);
        }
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

    static int accept_peer(int socket, uid_t& uid, pid_t* pid = nullptr)
    {
        int fd = accept4(socket, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd >= 0)
        {
            ucred cred{};
            socklen_t size = sizeof(cred);
            if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) || size != sizeof(cred))
            {
                close(fd);
                return -1;
            }
            uid = cred.uid;
            if (pid)
            {
                *pid = cred.pid;
            }
        }
        return fd;
    }

    bool read_update(UserDesktops& users)
    {
        auto* bytes = reinterpret_cast<unsigned char*>(&update);
        auto n = recv(manager, bytes + received, sizeof(update) - received, MSG_DONTWAIT);
        if (n <= 0)
        {
            return n < 0 && (errno == EAGAIN || errno == EINTR);
        }
        received += n;
        if (received != sizeof(update))
        {
            return true;
        }
        received = 0;
        unsigned char accepted = 0;
        if (update.operation == register_desktop)
        {
            accepted = users.assign(update.desktop, update.uid);
        }
        else if (update.operation == revoke_desktop && users.remove(update.desktop, update.uid))
        {
            disconnect(update.desktop);
            accepted = 1;
        }
        return send(manager, &accepted, 1, MSG_DONTWAIT | MSG_NOSIGNAL) == 1;
    }

    bool dispatch(const pollfd* fds, UserDesktops& users, uint32_t shown, uint64_t now)
    {
        // Revoke before a queued Keep can be applied, even during vblank waits.
        auto events = fds[capacity + 2].revents;
        if (events && ((events & (POLLHUP | POLLERR | POLLNVAL)) || !read_update(users)))
        {
            close(manager);
            manager = -1;
            users.count = 0;
            disconnect();
        }
        if (fds[capacity + 1].revents & POLLIN)
        {
            uid_t uid{};
            pid_t pid{};
            int fd = accept_peer(manager_listener, uid, &pid);
            if (fd >= 0)
            {
                if (uid == 0 && manager < 0)
                {
                    manager = fd;
                    manager_pid = pid;
                    received = 0;
                    users.count = 0;
                    disconnect();
                }
                else
                {
                    close(fd);
                }
            }
        }
        bool changed = false;
        for (unsigned i = 0; i < capacity; ++i)
        {
            auto& peer = clients[i];
            if (peer.fd < 0 || !fds[i + 1].revents)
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
            uid_t uid{};
            int fd = accept_peer(listener, uid);
            if (fd >= 0)
            {
                if (users.allowed(shown, uid))
                {
                    for (auto& peer : clients)
                    {
                        if (peer.fd < 0 && &peer != owner)
                        {
                            peer.fd = fd;
                            peer.uid = uid;
                            peer.desktop = shown;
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
