/* One short request per connection. Only the launcher supplies an identity. */
#ifndef OK_NOTIFICATION_SERVICE_H
#define OK_NOTIFICATION_SERVICE_H

enum
{
    NOTE_IDENTIFY = 1,
    CLOCK_IDENTIFY,
    CLOCK_ABANDONED
};

static void note_listen(struct desktop* d)
{
    d->note_fd = d->note_listener = -1;
    if (gui_notify_address(&d->notify_address))
    {
        return;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        return;
    }
    unlink(d->notify_address.sun_path);
    mode_t mask = umask(0177);
    int bad = bind(fd, (struct sockaddr*)&d->notify_address, sizeof(d->notify_address));
    umask(mask);
    if (bad || listen(fd, 4) || gui_shell_watch(d->shell, fd, POLLIN))
    {
        close(fd);
        if (!bad)
        {
            unlink(d->notify_address.sun_path);
        }
        return;
    }
    d->note_listener = fd;
}

static void note_close(struct desktop* d)
{
    if (d->note_fd >= 0)
    {
        if (d->lookup == CLOCK_IDENTIFY)
        {
            d->lookup = CLOCK_ABANDONED;
        }
        gui_shell_unwatch(d->shell, d->note_fd);
        close(d->note_fd);
    }
    d->note_fd = -1;
    d->note_deadline = 0;
    d->note_used = 0;
}

static void note_read(struct desktop* d)
{
    if (d->lookup == CLOCK_IDENTIFY)
    {
        note_close(d);
        return;
    }
    ssize_t n = recv(d->note_fd, d->note_line + d->note_used, sizeof(d->note_line) - d->note_used, 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
    {
        return;
    }
    if (n <= 0 || gui_now_ms() >= d->note_deadline)
    {
        note_close(d);
        return;
    }
    d->note_used += (size_t)n;
    if (!memchr(d->note_line, '\n', d->note_used) && d->note_used < sizeof(d->note_line))
    {
        return;
    }
    size_t size = d->note_used;
    int clock_call = !d->lookup && clock_parse(d->note_line, size, &d->request);
    if (!clock_call)
    {
        note_close(d);
    }
    if (size == 14 && !memcmp(d->note_line, "OKNOTE1 PANEL\n", 14))
    {
        if (!ending(d) && !d->surfaces[SURFACE_CONFIRM].layer && dk_post_allowed(&d->inbox, "@panel", gui_now_ms()))
        {
            open_popup(d, SURFACE_INBOX);
        }
        return;
    }
    if (d->lookup || (!clock_call && dk_post_parse(d->note_line, size, d->note_body, &d->note_action)))
    {
        return;
    }
#ifdef OK_GUI_NATIVE
    struct native_command who = {.action = NATIVE_IDENTIFY, .shot = (uint32_t)d->note_pid};
    ssize_t sent = d->control < 0 ? -1 : write(d->control, &who, sizeof(who));
    if (sent == sizeof(who))
    {
        d->lookup = clock_call ? CLOCK_IDENTIFY : NOTE_IDENTIFY;
        return;
    }
    else if (sent > 0)
    {
        shutdown(d->control, SHUT_RDWR);
    }
#else
    for (int i = 0; i < d->programs.count; i++)
    {
        const pg_child* child = &d->programs.children[i];
        if (child->pid == d->note_pid)
        {
            if (clock_call)
            {
                clock_reply(d, child->entry);
            }
            else
            {
                post_program(d, child->entry);
            }
            return;
        }
    }
#endif
    if (clock_call)
    {
        note_close(d);
    }
}

static void note_peer(struct desktop* d, int fd)
{
    if (fd < 0)
    {
        return;
    }
    struct ucred peer;
    socklen_t size = sizeof(peer);
    if (d->note_fd >= 0 || getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) || size != sizeof(peer)
        || peer.uid != geteuid() || peer.pid <= 1 || gui_shell_watch(d->shell, fd, POLLIN))
    {
        close(fd);
        return;
    }
    d->note_fd = fd;
    d->note_pid = peer.pid;
    d->note_deadline = gui_now_ms() + 500;
    note_read(d);
    if (d->note_fd >= 0)
    {
        schedule(d);
    }
}

static void note_accept(struct desktop* d)
{
    note_peer(d, accept4(d->note_listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK));
}
#endif
