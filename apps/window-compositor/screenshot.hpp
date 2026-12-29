#pragma once

#include "../gui/session/shot.h"
#include "controls.hpp"
#include "scene.hpp"

namespace ok::screen
{
// One private, one-shot stream. A slow reader cannot hold up composition or lock.
struct Screenshot
{
    int listener{-1}, fd{-1};
    shot_grant grant{};
    unsigned char request[sizeof(grant) + 1]{};
    size_t received{}, sent{}, length{};
    unsigned char* reply{};
    uint32_t desktop{};
    pid_t manager{};
    uint64_t deadline{};

    void drop()
    {
        if (fd >= 0)
        {
            close(fd);
        }
        free(reply);
        fd = -1;
        reply = nullptr;
        received = sent = length = deadline = 0;
    }

    void stop()
    {
        drop();
        if (listener >= 0)
        {
            close(listener);
            unlink(SHOT_SOCKET);
            listener = -1;
        }
        desktop = 0;
        manager = 0;
    }

    // Closing the listener also withdraws grants still in the accept queue.
    void shown(const UserDesktops& users, uint32_t id, pid_t pid)
    {
        if (pid > 0 && id)
        {
            for (unsigned i = 0; i < users.count; ++i)
            {
                if (users.entries[i].desktop == id)
                {
                    if (id != desktop || pid != manager)
                    {
                        stop();
                        if (DisplayControls::start_listener(listener, SHOT_SOCKET, 0077))
                        {
                            desktop = id;
                            manager = pid;
                        }
                        else
                        {
                            stop();
                        }
                    }
                    return;
                }
            }
        }
        stop();
    }

    void watch(pollfd* fds) const
    {
        fds[0] = {listener, POLLIN, 0};
        fds[1] = {fd, static_cast<short>(reply ? POLLOUT : POLLIN), 0};
    }

    bool dispatch(const pollfd* fds, const UserDesktops& users, uint64_t now)
    {
        if (fd >= 0 && (now >= deadline || (fds[1].revents & (POLLHUP | POLLERR | POLLNVAL))))
        {
            drop();
        }
        if (fd >= 0 && reply && (fds[1].revents & POLLOUT))
        {
            auto n = send(fd, reply + sent, length - sent, MSG_DONTWAIT | MSG_NOSIGNAL);
            if (n > 0)
            {
                sent += n;
            }
            if (sent == length || !n || (n < 0 && errno != EAGAIN && errno != EINTR))
            {
                drop();
            }
        }
        if (fd >= 0 && (fds[1].revents & POLLIN))
        {
            auto n = recv(fd, request + received, sizeof(request) - received, MSG_DONTWAIT);
            if (n > 0)
            {
                received += n;
                if (received == sizeof(request))
                {
                    memcpy(&grant, request, sizeof(grant));
                    if (grant.desktop == desktop && users.allowed(desktop, grant.uid) && mode() >= SHOT_SCREEN
                        && mode() <= SHOT_AREA)
                    {
                        deadline = now + 5000;
                        return true;
                    }
                    drop();
                }
            }
            else if (!n || (errno != EAGAIN && errno != EINTR))
            {
                drop();
            }
        }
        if (listener >= 0 && (fds[0].revents & POLLIN))
        {
            uid_t uid{};
            pid_t pid{};
            int peer = DisplayControls::accept_peer(listener, uid, &pid);
            if (peer >= 0)
            {
                if (uid == 0 && pid == manager && manager > 0)
                {
                    drop();
                    fd = peer;
                    deadline = now + 120000;
                }
                else
                {
                    close(peer);
                }
            }
        }
        return false;
    }

    unsigned mode() const
    {
        return request[sizeof(grant)];
    }

    // Only after a successful PRESENT of the scene fetched for this request.
    void capture(
        const Scene& scene,
        std::span<const ok_window_scene_window> entries,
        const Canvas& canvas,
        const UserDesktops& users,
        uint64_t now
    )
    {
        if (received != sizeof(request) || reply)
        {
            return;
        }
        if (now >= deadline || scene.desktop != grant.desktop || !users.allowed(scene.desktop, grant.uid))
        {
            drop();
            return;
        }
        Rect area = canvas.clip;
        if (mode() == SHOT_WINDOW)
        {
            area = {};
            for (size_t i = 0; i < entries.size(); ++i)
            {
                if (entries[i].kind == OK_WINDOW_KIND_TOPLEVEL && scene.items[i].focused)
                {
                    area = outline(scene.items[i]).intersection(canvas.clip);
                    break;
                }
            }
        }
        if (area.empty() || area.width > 8192 || area.height > 8192)
        {
            drop();
            return;
        }
        shot_extent extent{static_cast<uint32_t>(area.width), static_cast<uint32_t>(area.height)};
        size_t row = extent.width * sizeof(uint32_t);
        length = sizeof(extent) + row * extent.height;
        reply = static_cast<unsigned char*>(malloc(length));
        if (!reply)
        {
            drop();
            return;
        }
        memcpy(reply, &extent, sizeof(extent));
        for (int y = 0; y < area.height; ++y)
        {
            memcpy(reply + sizeof(extent) + y * row, canvas.row(area.y + y) + area.x, row);
        }
        deadline = now + 30000;
    }
};
} // namespace ok::screen
