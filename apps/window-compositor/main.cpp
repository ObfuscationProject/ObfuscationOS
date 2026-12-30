// The window compositor (docs/WINDOW_COMPOSITOR.md): reads the scene of the
// kernel's window service, composes it and presents it. It holds the seat lease
// and nothing that a window needs, so another one can take over at any time.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1 // clock_gettime() with -std=c++23.
#endif

#include <ok/uapi/display.h>
#include <ok/uapi/input.h>
#include "../../lib/gui/reports.h"
#include "../lib/startup.h"
#include "../seat/display_size.h"
#include "../seat/present.h"
#include "../seat/scanout.h"
#include "broker.hpp"
#include "controls.hpp"
#include "pictures.hpp"
#include "scene.hpp"
#include "screenshot.hpp"
#include "titles.hpp"

#include <algorithm>
#include <new>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DISPLAY_PREFERENCE
#define DISPLAY_PREFERENCE "/var/display/size"
#define DISPLAY_ROLLBACK "/run/wayland/display-previous"
#endif

namespace ok::screen
{
namespace
{
struct Options
{
    const char* display{};
    const char* fonts{"/usr/share/fonts/okgui"};
    bool trace{};
    UserDesktops users{};
};

[[noreturn]] void fail(const char* step)
{
    printf("OK_WINDOW_COMPOSITOR fail=%s errno=%d\n", step, errno);
    exit(1);
}

std::uint64_t milliseconds()
{
    timespec now{};
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
    {
        fail("clock");
    }
    return static_cast<std::uint64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
}

template <typename Record>
int request(int fd, unsigned long number, Record& record)
{
    record.size = sizeof(record);
    return ioctl(fd, number, &record);
}

struct Retry
{
    std::uint64_t due{};
    int delay{};

    void schedule(std::uint64_t now)
    {
        delay = present_delay(delay);
        due = now + delay;
    }

    int timeout(std::uint64_t now, int other = -1) const
    {
        if (!due)
        {
            return other;
        }
        const int left = due > now ? static_cast<int>(due - now) : 0;
        return other < 0 || left < other ? left : other;
    }
};

struct Mirror
{
    int fd{-1};
    scanout frame{};
    bool reset{true};
    Retry retry{};

    bool take_retry(std::uint64_t now)
    {
        if (!retry.due || now < retry.due)
        {
            return false;
        }
        // A missing picture can postpone PRESENT beyond this poll.
        retry.due = 0;
        return true;
    }

    void close_output()
    {
        if (fd >= 0)
        {
            scanout_drop(fd, &frame);
            close(fd);
            fd = -1;
        }
    }

    bool map()
    {
        ok_display_info info{};
        scanout_drop(fd, &frame);
        retry = {};
        reset = true;
        if (scanout_info(fd, &info) || scanout_map(fd, &info, info.active_mode, &frame))
        {
            close_output();
            return false;
        }
        return true;
    }
};

class Compositor
{
public:
    explicit Compositor(const Options& options)
        : options_(options)
    {
    }

    bool open_all()
    {
        ok_seat_lease lease{};
        seat_ = open("/dev/seat0", O_RDWR | O_CLOEXEC);
        lease.version = OK_SEAT_UAPI_VERSION;
        if (seat_ < 0)
        {
            fail("seat");
        }
        if (!broker_.service())
        {
            if (request(seat_, OK_SEAT_IOC_ACQUIRE, lease) != 0)
            {
                fail("seat");
            }
        }
        else
        {
            lease.size = sizeof(lease);
            STARTUP_WAIT("compositor", "seatd");
            if (!broker_.take(seat_, lease))
            {
                fail("seatd");
            }
        }
        STARTUP("compositor", "lease");
        if (!open_display())
        {
            return false;
        }
        windows_ = open("/dev/windows", O_RDWR | O_NONBLOCK | O_CLOEXEC);
        ok_window_connect connect{};
        connect.version = OK_WINDOW_UAPI_VERSION;
        connect.role = OK_WINDOW_ROLE_COMPOSITOR;
        if (windows_ < 0)
        {
            fail("open-windows");
        }
        if (request(windows_, OK_WINDOW_IOC_CONNECT, connect) != 0)
        {
            // Before CONNECT the lost lease shows up as a refused role.
            if (errno == EPERM || errno == ENXIO)
            {
                return false;
            }
            fail("connect");
        }
        if (!set_screen())
        {
            return false;
        }
        if (controls_.trial.phase != display_idle)
        {
            if (controls_.trial.phase != display_returning || controls_.trial.previous != frame_.index
                || display_end(&controls_.trial, DISPLAY_ROLLBACK))
            {
                retry_return();
            }
        }
        STARTUP("compositor", "config");
        if (!controls_.start())
        {
            printf("OK_WINDOW_COMPOSITOR controls=unavailable errno=%d\n", errno);
            controls_.stop();
        }
        if (!options_.display)
        {
            for (unsigned i = 0; i < OK_DISPLAY_MAX_DEVICES; ++i)
            {
                if (i == primary_)
                {
                    continue;
                }
                char path[24];
                snprintf(path, sizeof(path), "/dev/display%u", i);
                auto& output = mirrors_[mirror_count_];
                output.fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
                if (output.fd >= 0 && output.map())
                {
                    printf(
                        "OK_WINDOW_COMPOSITOR mirror=%s mode=%ux%u\n",
                        path,
                        output.frame.buffer.width,
                        output.frame.buffer.height
                    );
                    ++mirror_count_;
                }
            }
        }

        printf(
            "OK_WINDOW_COMPOSITOR ready display=%s mode=%dx%d\n",
            display_name_,
            canvas_.clip.width,
            canvas_.clip.height
        );
        return true;
    }

    void stop()
    {
        for (auto& output : mirrors_)
        {
            output.close_output();
        }
        shot_.stop();
        controls_.stop();
    }

    // Until the lease is taken away.
    void run()
    {
        STARTUP("compositor", "ready");
        if (!show_scene())
        {
            return;
        }
        for (;;)
        {
            // SCENE coalesces while we wait. A hangup still ends the lease.
            pollfd sources[5 + DisplayControls::watch_count + OK_DISPLAY_MAX_DEVICES] =
                {{display_, POLLIN, 0}, {windows_, 0, 0}, {broker_.descriptor(), POLLIN, 0}};
            int timeout = -1;
            if (!presenting_ && !unmapped_ && scene_retry_.due)
            {
                // Neither a queued SCENE nor an overdue picture may defeat the backoff.
                timeout = scene_retry_.timeout(milliseconds());
            }
            else if (!presenting_ && !unmapped_)
            {
                sources[1].events = POLLIN;
                const auto now = milliseconds();
                timeout = title_retry_.timeout(now, pictures_.timeout(now));
            }
            const int work_timeout = timeout;
            bool watching = false;
            for (const auto& peer : controls_.clients)
            {
                watching |= peer.fd >= 0;
            }
            if (check_at_ && watching)
            {
                timeout = Retry{check_at_}.timeout(milliseconds(), timeout);
            }
            const auto count = controls_.watch(sources + 3, sources[1].events & POLLIN);
            const auto& trial = controls_.trial;
            if (trial.phase != display_idle)
            {
                const int wait = display_wait(&trial, milliseconds());
                timeout = timeout < 0 ? wait : std::min(timeout, wait);
            }
            shot_.watch(sources + 3 + count);
            if (shot_.deadline)
            {
                timeout = Retry{shot_.deadline}.timeout(milliseconds(), timeout);
            }
            auto* outputs = sources + 5 + count;
            for (unsigned i = 0; i < mirror_count_; ++i)
            {
                const auto& output = mirrors_[i];
                outputs[i] = {output.fd, POLLIN, 0};
                if (output.fd >= 0 && (sources[1].events & POLLIN) && output.retry.due)
                {
                    timeout = output.retry.timeout(milliseconds(), timeout);
                }
            }
            const int ready = poll(sources, 5 + count + mirror_count_, timeout);
            if (ready < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                fail("poll");
            }
            if (sources[2].revents && broker_.withdrawn())
            {
                return;
            }
            if ((sources[0].revents & POLLIN) && !read_display())
            {
                return;
            }
            if ((sources[0].revents | sources[1].revents) & (POLLERR | POLLHUP | POLLNVAL))
            {
                return;
            }
            for (unsigned i = 0; i < mirror_count_; ++i)
            {
                auto& output = mirrors_[i];
                if (output.fd < 0)
                {
                    continue;
                }
                if (outputs[i].revents & (POLLERR | POLLHUP | POLLNVAL))
                {
                    output.close_output();
                    continue;
                }
                if (outputs[i].revents & POLLIN)
                {
                    ok_display_event event{};
                    const auto n = read(output.fd, &event, sizeof(event));
                    if (n == sizeof(event) && event.type == OK_DISPLAY_EVENT_LEASE_REVOKED)
                    {
                        return;
                    }
                    if (n == sizeof(event) && event.type == OK_DISPLAY_EVENT_MODE_CHANGED)
                    {
                        repaint_ |= output.map();
                    }
                }
                if (output.retry.due && output.take_retry(milliseconds()))
                {
                    repaint_ = true;
                }
            }
            // Refresh a stale hint before the first Settings snapshot.
            if (check_at_ && (watching || (count && sources[3].revents & POLLIN)) && milliseconds() >= check_at_)
            {
                check_at_ = milliseconds() + 1000;
                if (!refresh(true))
                {
                    return;
                }
            }
            if (count || trial.phase != display_idle)
            {
                const auto now = milliseconds();
                if (count)
                {
                    repaint_ |= controls_.dispatch(sources + 3, options_.users, shown_, now);
                    shot_.shown(options_.users, shown_, controls_.manager >= 0 ? controls_.manager_pid : 0);
                    repaint_ |= shot_.dispatch(sources + 3 + count, options_.users, now);
                }
                if (trial.phase != display_idle
                    && (display_left(&trial, now) <= 0 || (controls_.owner && controls_.owner->fd < 0)))
                {
                    restore();
                }
                else if (controls_.owner && controls_.reported_seconds != display_seconds(&trial, now))
                {
                    controls_.tell(*controls_.owner, GUI_DISPLAY_TRIAL, now);
                }
                if (lost_)
                {
                    return;
                }
            }
            if (presenting_ || unmapped_)
            {
                continue;
            }
            bool changed = repaint_ || (ready == 0 && timeout == work_timeout)
                           || (scene_retry_.due && milliseconds() >= scene_retry_.due);
            if (sources[1].revents & POLLIN)
            {
                ok_window_event event{};
                const auto count = read(windows_, &event, sizeof(event));
                if (count == static_cast<ssize_t>(sizeof(event)) && event.size == sizeof(event))
                {
                    changed |= event.type == OK_WINDOW_EVENT_SCENE;
                }
                else if (count >= 0 || (errno != EAGAIN && errno != EINTR))
                {
                    return;
                }
            }
            repaint_ = false;
            if (changed && !show_scene())
            {
                return;
            }
        }
    }

    // Every reason to end is the end of the lease: the successor starts clean.
    void release_seat()
    {
        close(windows_);
        // Asked once: the kernel refuses a caller that no longer has the lease.
        const bool failed = ioctl(seat_, OK_SEAT_IOC_RELEASE, 0UL) != 0;
        const bool revoked = failed && (errno == EACCES || errno == EAGAIN);
        close(display_);
        close(seat_);
        broker_.released(revoked);
    }

    void release_views()
    {
        reset_capacity();
        pictures_.drop_unused({});
        titles_.drop_others({});
        if (frame_.pixels)
        {
            munmap(frame_.pixels, static_cast<std::size_t>(frame_.buffer.length));
            frame_.pixels = nullptr;
        }
    }

private:
    void reset_capacity()
    {
        free(overflow_);
        overflow_ = nullptr;
        capacity_ = initial_capacity;
    }

    // False when the rescue chord took the lease meanwhile.
    bool open_display()
    {
        for (unsigned device = 0; device < OK_DISPLAY_MAX_DEVICES; ++device)
        {
            char node[24];
            snprintf(node, sizeof(node), "/dev/display%u", device);
            display_ = open(node, O_RDWR | O_NONBLOCK | O_CLOEXEC);
            ok_display_info info{};
            if (display_ < 0)
            {
                continue;
            }
            if (scanout_info(display_, &info) != 0)
            {
                close(display_);
                continue;
            }
            info.name[OK_DISPLAY_NAME_CAPACITY - 1] = '\0';
            if (options_.display && strcmp(options_.display, info.name) != 0)
            {
                close(display_);
                continue;
            }
            snprintf(display_name_, sizeof(display_name_), "%s", info.name);
            mode_count_ = info.mode_count;
            for (unsigned i = 0; i < mode_count_; ++i)
            {
                sizes_[i] = {info.modes[i].width, info.modes[i].height};
                controls_.reply.width[i] = sizes_[i].width;
                controls_.reply.height[i] = sizes_[i].height;
            }
            controls_.reply.count = mode_count_;
            controls_.reply.suggested = -1;
            const int previous = read_size(DISPLAY_ROLLBACK, sizes_, mode_count_);
            display_recover(&controls_.trial, previous);
            const int choice = previous != size_missing ? previous : read_size(DISPLAY_PREFERENCE, sizes_, mode_count_);
            auto index = info.active_mode;
            if (choice >= 0 && static_cast<unsigned>(choice) != index)
            {
                if (!scanout_set(display_, choice))
                {
                    index = choice;
                }
            }
            auto active = index;
            bool preferred = active != info.active_mode;
            for (;;)
            {
                if (index == active || scanout_set(display_, index) == 0)
                {
                    active = index;
                    if (scanout_map(display_, &info, index, &frame_) == 0)
                    {
                        break;
                    }
                }
                if (errno == EACCES)
                {
                    return false;
                }
                if (preferred)
                {
                    preferred = false;
                    index = info.active_mode;
                    continue;
                }
                if (!index)
                {
                    fail("display-buffer");
                }
                --index;
                printf("OK_WINDOW_COMPOSITOR fallback=%ux%u\n", info.modes[index].width, info.modes[index].height);
            }
            primary_ = device;
            use_buffer();
            if (!strcmp(info.name, "virtio-gpu0"))
            {
                check_at_ = milliseconds() + 1000;
            }
            return true;
        }
        errno = ENODEV;
        fail("display");
    }

    bool set_screen()
    {
        ok_window_screen screen{};
        screen.width = static_cast<std::uint32_t>(canvas_.clip.width);
        screen.height = static_cast<std::uint32_t>(canvas_.clip.height);
        screen.title = title_height;
        screen.button = button_width;
        screen.border = border;
        screen.grip = grip;
        if (request(windows_, OK_WINDOW_IOC_SET_SCREEN, screen) != 0)
        {
            if (errno == ENXIO)
            {
                return false;
            }
            fail("set-screen");
        }

        return true;
    }

    void use_buffer()
    {
        for (auto& output : mirrors_)
        {
            output.reset = true;
        }
        controls_.reply.active = frame_.index;
        const auto& buffer = frame_.buffer;
        canvas_ = {
            frame_.pixels,
            static_cast<int>(buffer.pitch / 4),
            {0, 0, static_cast<int>(buffer.width), static_cast<int>(buffer.height)}
        };
        damage_ = Damage(canvas_.clip);
        damage_.add_everything();
    }

    bool refresh(bool poll_host)
    {
        if (frame_.retry_restore || unmapped_)
        {
            return true;
        }
        ok_display_info info{};
        if (scanout_info(display_, &info) != 0)
        {
            return errno != EACCES;
        }
        const auto hint = poll_host ? scanout_hint(&info) : 0;
        const int suggestion = hint ? static_cast<int>(hint) : -1;
        bool changed = info.active_mode != frame_.index;
        if (changed && !install(info, info.active_mode))
        {
            return false;
        }
        if (changed && controls_.owner)
        {
            restore();
            return !lost_;
        }
        if (poll_host && controls_.reply.suggested != suggestion)
        {
            controls_.reply.suggested = suggestion;
            changed = true;
        }
        if (changed)
        {
            controls_.broadcast(GUI_DISPLAY_IDLE, milliseconds());
        }
        return true;
    }

    bool install(const ok_display_info& info, unsigned index)
    {
        if (index == frame_.index)
        {
            if (unmapped_)
            {
                repaint_ = true;
            }
            unmapped_ = false;
            return true;
        }
        // SET_MODE cancels a pending flip. Only the replacement frame may
        // acknowledge the new scene, even if an old vblank is queued.
        presenting_ = false;
        repaint_ = true;
        scene_retry_ = {};
        scanout next{};
        if (scanout_map(display_, &info, index, &next) != 0)
        {
            damage_.add_everything();
            if (controls_.trial.phase != display_idle)
            {
                unmapped_ = true;
                return true;
            }
            if (!scanout_restore(display_, &frame_))
            {
                return true;
            }
            if (frame_.retry_restore)
            {
                repaint_ = false;
                scene_retry_.schedule(milliseconds());
                return true;
            }
            for (;;)
            {
                if (errno == EACCES)
                {
                    return false;
                }
                if (!index)
                {
                    fail("display-buffer");
                }
                --index;
                if (index != frame_.index && scanout_set(display_, index) == 0
                    && scanout_map(display_, &info, index, &next) == 0)
                {
                    printf("OK_WINDOW_COMPOSITOR fallback=%ux%u\n", next.buffer.width, next.buffer.height);
                    break;
                }
            }
        }
        scanout_drop(display_, &frame_);
        unmapped_ = false;
        frame_ = next;
        use_buffer();
        return set_screen();
    }

    int change(unsigned index)
    {
        if (frame_.retry_restore)
        {
            errno = EAGAIN;
            return -1;
        }
        ok_display_info info{};
        if (scanout_info(display_, &info) || (index != info.active_mode && scanout_set(display_, index)))
        {
            lost_ = errno == EACCES;
            return -1;
        }
        lost_ = !install(info, index);
        if (lost_ || frame_.index != index)
        {
            errno = ENOMEM;
            return display_unmapped;
        }
        return 0;
    }

    void retry_return()
    {
        auto now = milliseconds();
        display_retry(&controls_.trial, now, present_retryable(errno));
    }

    void restore()
    {
        auto& control = controls_;
        auto& trial = control.trial;
        if (control.owner)
        {
            control.owner->command = -1;
            control.owner = nullptr;
        }
        if (trial.phase == display_reading)
        {
            display_recover(&trial, read_size(DISPLAY_ROLLBACK, sizes_, mode_count_));
        }
        else
        {
            trial.phase = display_returning;
        }
        if (trial.phase == display_reading
            || (trial.phase == display_returning && (change(trial.previous) || display_end(&trial, DISPLAY_ROLLBACK))))
        {
            retry_return();
        }
        control.broadcast(trial.phase == display_idle ? GUI_DISPLAY_REVERTED : GUI_DISPLAY_BUSY, milliseconds());
    }

    // Authorize against this GET_SCENE, even when a lock raced the request.
    void commands(uint32_t desktop)
    {
        auto& control = controls_;
        shown_ = desktop;
        shot_.shown(options_.users, desktop, control.manager >= 0 ? control.manager_pid : 0);
        if (control.owner && (desktop != control.desktop || display_left(&control.trial, milliseconds()) <= 0))
        {
            restore();
        }
        for (auto& peer : control.clients)
        {
            if (peer.command < 0 || lost_)
            {
                continue;
            }
            unsigned cmd = peer.command;
            peer.command = -1;
            if (desktop != peer.desktop || !options_.users.allowed(desktop, peer.uid))
            {
                control.tell(peer, GUI_DISPLAY_FAILED, milliseconds());
            }
            else if (control.owner == &peer && cmd == GUI_DISPLAY_REVERT)
            {
                restore();
            }
            else if (control.owner == &peer && cmd == GUI_DISPLAY_KEEP)
            {
                if (display_left(&control.trial, milliseconds()) <= 0 || display_end(&control.trial, DISPLAY_ROLLBACK))
                {
                    restore();
                    continue;
                }
                control.owner = nullptr;
                int error = save_size(DISPLAY_PREFERENCE, sizes_[frame_.index]);
                control.broadcast(error ? GUI_DISPLAY_UNSAVED : GUI_DISPLAY_SAVED, milliseconds());
            }
            else if (
                cmd < mode_count_ && !frame_.retry_restore
                && !display_begin(&control.trial, DISPLAY_ROLLBACK, sizes_, mode_count_, frame_.index)
            )
            {
                const int result = change(cmd);
                if (result)
                {
                    if (result == display_unmapped || display_end(&control.trial, DISPLAY_ROLLBACK))
                    {
                        restore();
                    }
                    else
                    {
                        control.tell(peer, GUI_DISPLAY_FAILED, milliseconds());
                    }
                    continue;
                }
                control.desktop = desktop;
                control.owner = &peer;
                auto now = milliseconds();
                control.trial.deadline = now + display_trial_ms;
                control.broadcast(GUI_DISPLAY_TRIAL, now);
            }
            else
            {
                control.tell(peer, GUI_DISPLAY_FAILED, milliseconds());
            }
        }
    }

    // False when the service has ended this connection with the lease.
    bool show_scene()
    {
        static_assert(sizeof(ok_window_scene_window) == 336);
        if (activation_.busy && activation_expired(&activation_, milliseconds()))
        {
            // The rescue console may still be giving the display back. The
            // successor tries again.
            printf("OK_WINDOW_COMPOSITOR activation=expired\n");
            return false;
        }
        if (frame_.retry_restore && scanout_restore(display_, &frame_))
        {
            if (frame_.retry_restore)
            {
                scene_retry_.schedule(milliseconds());
                return true;
            }
            if (errno == EACCES || !refresh(false))
            {
                return false;
            }
            if (frame_.retry_restore)
            {
                return true;
            }
            repaint_ = false;
        }
        ok_window_scene_window* entries;
        ok_window_scene record{};
        for (;;)
        {
            entries = overflow_ ? overflow_ : small_;
            record.capacity = capacity_;
            record.windows = reinterpret_cast<std::uintptr_t>(entries);
            if (request(windows_, OK_WINDOW_IOC_GET_SCENE, record) == 0)
            {
                if (controls_.listener >= 0)
                {
                    commands(record.desktop);
                    if (lost_)
                    {
                        return false;
                    }
                    if (frame_.retry_restore || unmapped_)
                    {
                        return true;
                    }
                    if (repaint_)
                    {
                        // SET_SCREEN may have moved every window.
                        repaint_ = false;
                        continue;
                    }
                }
                break;
            }
            if (errno == ENOSPC && capacity_ < OK_WINDOW_MAX_DESKTOP_WINDOWS)
            {
                // GET_SCENE fills a fresh snapshot on every attempt.
                const auto next = std::min<std::uint32_t>(2 * capacity_, OK_WINDOW_MAX_DESKTOP_WINDOWS);
                auto* larger = static_cast<ok_window_scene_window*>(realloc(overflow_, next * sizeof(*entries)));
                if (larger)
                {
                    overflow_ = larger;
                    capacity_ = next;
                    continue;
                }
                reset_capacity();
                scene_retry_.schedule(milliseconds());
                return true;
            }
            if (errno == EFAULT)
            {
                damage_.add_everything();
                scene_retry_.schedule(milliseconds());
                return true;
            }
            if (errno == ENOMEM)
            {
                // The desktop may have shrunk by the next attempt.
                reset_capacity();
                scene_retry_.schedule(milliseconds());
                return true;
            }
            if (errno != ENXIO)
            {
                fail("get-scene");
            }
            return false;
        }
        if (!record.serial || record.count > record.capacity)
        {
            return false;
        }
        auto& now = scenes_[newest_ ^ 1];
        const auto& before = scenes_[newest_];
        now.desktop = record.desktop;
        now.cursor = record.cursor;
        now.pointer_x = record.pointer_x;
        now.pointer_y = record.pointer_y;
        now.count = record.count;
        now.placement = {};
        const std::span<const ok_window_scene_window> visible{entries, now.count};
        pictures_.drop_unused(visible);
        titles_.drop_others(visible);
        const auto now_ms = milliseconds();
        for (std::size_t i = 0; i < now.count; ++i)
        {
            if (entries[i].size != sizeof(entries[i]))
            {
                return false;
            }
            now.items[i] = item_of(entries[i], now_ms);
            const auto& layer = entries[i];
            if (layer.kind == OK_WINDOW_KIND_LAYER && layer.width == 296 + shadow && layer.height == 210 + shadow)
            {
                ok_window_title title{};
                title.window = layer.window;
                unsigned id = 0, zone = 0;
                if (!request(windows_, OK_WINDOW_IOC_GET_TITLE, title) && title.serial == layer.title
                    && sscanf(title.title, "okgui-preview-%u-%u", &id, &zone) == 2)
                {
                    now.items[i].preview = id;
                    now.placement = placement(zone, canvas_.clip);
                }
            }
        }
        if (now.cursor == OK_WINDOW_CURSOR_MOVE)
        {
            for (const auto& item : now.windows())
            {
                if (item.focused && item.framed)
                {
                    now.placement = placement(edge_zone(now.pointer_x, now.pointer_y, canvas_.clip), canvas_.clip);
                }
            }
        }
        if (titles_.needs_retry())
        {
            title_retry_.schedule(now_ms);
        }
        else
        {
            title_retry_ = {};
        }
        // GET_SCENE consumes damage even when the display refuses the result.
        // Keep every overwritten area until the display accepts a frame.
        difference(before, now, damage_);
        for (const auto& item : now.windows())
        {
            if (!item.pixels)
            {
                // FRAME_DONE would also acknowledge the omitted picture.
                damage_.add_everything();
                scene_retry_ = {};
                return true;
            }
        }
        const auto pixels = compose(now, canvas_, damage_);
        // Also when nothing changed: the programs draw as fast as frames are told.
        ok_display_present present{};
        present.handle = frame_.buffer.handle;
        present.flags = OK_DISPLAY_PRESENT_EVENT;
        present.scene = record.serial;
        if (request(display_, OK_DISPLAY_IOC_PRESENT, present) != 0)
        {
            const int error = errno;
            if (present_retryable(error))
            {
                const auto now = milliseconds();
                scene_retry_.schedule(now);
                scene_retry_.due = now + display_retry_delay(&activation_, error, now, scene_retry_.delay);
                return true;
            }
            if (errno != EACCES && errno != ENXIO)
            {
                fail("present");
            }
            return false; // The display lease is gone.
        }
        scene_retry_ = {};
        activation_ = {};
        long long mirrored = 0, scanout_pixels = canvas_.clip.area();
        for (auto& output : mirrors_)
        {
            if (output.fd < 0 || (!output.reset && damage_.empty()))
            {
                continue;
            }
            const auto& b = output.frame.buffer;
            const Canvas target{
                output.frame.pixels,
                static_cast<int>(b.pitch / 4),
                {0, 0, static_cast<int>(b.width), static_cast<int>(b.height)}
            };
            mirrored += mirror(canvas_, target, damage_, output.reset);
            ok_display_present copy{};
            copy.handle = b.handle;
            copy.scene = record.serial;
            if (request(output.fd, OK_DISPLAY_IOC_PRESENT, copy))
            {
                if (errno == EACCES || errno == ENXIO)
                {
                    return false;
                }
                output.reset = true;
                output.retry.schedule(milliseconds());
            }
            else
            {
                scanout_pixels += target.clip.area();
                output.retry = {};
                output.reset = false;
            }
        }
        shot_.capture(now, visible, canvas_, options_.users, milliseconds());
        newest_ ^= 1;
        presenting_ = true;
        sequence_ = present.sequence;
        serial_ = record.serial;
        if (options_.trace)
        {
            trace(now, damage_);
            printf(
                "OK_WINDOW_PIXELS frame=%u composed=%lld copied=%lld scanout=%lld\n",
                serial_,
                pixels.composed,
                pixels.copied + mirrored,
                scanout_pixels
            );
        }
        damage_ = Damage(canvas_.clip);
        return true;
    }

    Item item_of(const ok_window_scene_window& window, std::uint64_t now_ms)
    {
        Item item{};
        item.window = window.window;
        item.content = {window.x, window.y, static_cast<int>(window.width), static_cast<int>(window.height)};
        item.toplevel = item.framed = window.kind == OK_WINDOW_KIND_TOPLEVEL;
        item.framed = item.framed && !(window.flags & OK_WINDOW_SCENE_UNDECORATED);
        item.unresponsive = window.flags & OK_WINDOW_SCENE_UNRESPONSIVE;
        item.focused = window.flags & OK_WINDOW_SCENE_FOCUSED;
        item.maximized = window.state & OK_WINDOW_STATE_MAXIMIZED;
        item.alpha = window.format == OK_WINDOW_FORMAT_ARGB8888;
        item.pixels = pictures_.get(windows_, window, now_ms);
        item.pitch = static_cast<int>(window.pitch / 4);
        if (item.framed)
        {
            if (!fonts_checked_ && title_room(item) > 0)
            {
                fonts_checked_ = true;
                STARTUP("compositor", "title-fonts-start");
                printf("OK_WINDOW_COMPOSITOR fonts=%d\n", titles_.open_fonts(options_.fonts));
                STARTUP("compositor", "title-fonts");
            }
            item.title_serial = window.title;
            item.title = titles_.get(windows_, window.window, window.title, title_room(item));
        }
        for (; item.damage_count < window.damage_count && item.damage_count < OK_WINDOW_MAX_DAMAGE; ++item.damage_count)
        {
            const auto& part = window.damage[item.damage_count];
            item.damage[item.damage_count] = {
                static_cast<int>(part.x),
                static_cast<int>(part.y),
                static_cast<int>(part.width),
                static_cast<int>(part.height)
            };
        }
        return item;
    }

    // False when the lease is gone.
    bool read_display()
    {
        for (;;)
        {
            ok_display_event event{};
            const auto count = read(display_, &event, sizeof(event));
            if (count < 0 && errno == EINTR)
            {
                continue;
            }
            if (count < 0 && errno == EAGAIN)
            {
                return true;
            }
            if (count != static_cast<ssize_t>(sizeof(event)) || event.type == OK_DISPLAY_EVENT_LEASE_REVOKED)
            {
                return false;
            }
            if (event.type == OK_DISPLAY_EVENT_MODE_CHANGED && !refresh(false))
            {
                return false;
            }
            if (event.type != OK_DISPLAY_EVENT_VBLANK || !presenting_ || event.sequence != sequence_)
            {
                continue;
            }
            presenting_ = false;
            STARTUP_ONCE("compositor", "first-frame");
            broker_.shown();
            ok_window_frame frame{};
            frame.serial = serial_;
            frame.milliseconds = static_cast<std::uint32_t>(event.timestamp_ns / 1000000u);
            if (request(windows_, OK_WINDOW_IOC_FRAME_DONE, frame) != 0)
            {
                if (errno != ENXIO)
                {
                    fail("frame-done");
                }
                return false;
            }
        }
    }

    // One line for each frame, for the guest gate.
    void trace(const Scene& scene, const Damage& damage) const
    {
        long long area = 0;
        for (const auto& part : damage)
        {
            area += part.area();
        }
        printf(
            "OK_WINDOW_COMPOSITOR frame=%u desktop=%u cursor=%u pointer=%d,%d damage=%lld windows=",
            serial_,
            scene.desktop,
            scene.cursor,
            scene.pointer_x,
            scene.pointer_y,
            area
        );
        for (const auto& item : scene.windows())
        {
            printf(
                "%u:%d,%d,%dx%d%s%s%s%s;",
                item.window,
                item.content.x,
                item.content.y,
                item.content.width,
                item.content.height,
                item.framed ? "f" : "",
                item.focused ? "k" : "",
                item.maximized ? "m" : "",
                item.pixels ? "" : "e"
            );
        }
        printf(" end\n");
    }

    Options options_;
    int seat_{-1};
    int display_{-1};
    unsigned primary_{}, mirror_count_{};
    std::array<Mirror, OK_DISPLAY_MAX_DEVICES> mirrors_{};
    int windows_{-1};
    char display_name_[OK_DISPLAY_NAME_CAPACITY]{};
    display_size sizes_[OK_DISPLAY_MAX_MODES]{};
    unsigned mode_count_{};
    bool unmapped_{};
    scanout frame_{};
    std::uint64_t check_at_{};
    DisplayControls controls_{};
    Screenshot shot_{};
    std::uint32_t shown_{};
    bool lost_{};
    bool repaint_{};
    Canvas canvas_{};
    Pictures pictures_{};
    Titles titles_{};
    bool fonts_checked_{};
    static constexpr std::uint32_t initial_capacity = 8;
    ok_window_scene_window small_[initial_capacity];
    ok_window_scene_window* overflow_{};
    std::uint32_t capacity_{initial_capacity};
    activation activation_{};
    Retry scene_retry_{}, title_retry_{};
    std::array<Scene, 2> scenes_{};
    std::size_t newest_{};
    bool presenting_{};
    std::uint64_t sequence_{};
    Broker broker_{};
    std::uint32_t serial_{};
    Damage damage_{Rect{}};
};

int run(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    Options options;
    for (int i = 1; i < argc; ++i)
    {
        if (strcmp(argv[i], "--trace") == 0)
        {
            options.trace = true;
        }
        else if (strcmp(argv[i], "--user-desktop") == 0 && i + 2 < argc && options.users.add(argv[i + 1], argv[i + 2]))
        {
            i += 2;
        }
        else if (strcmp(argv[i], "--display") == 0 && i + 1 < argc)
        {
            options.display = argv[++i];
        }
        else if (strcmp(argv[i], "--fonts") == 0 && i + 1 < argc)
        {
            options.fonts = argv[++i];
        }
        else
        {
            fprintf(
                stderr,
                "usage: window-compositor [--display NAME] [--fonts DIRECTORY] [--user-desktop ID UID] [--trace]\n"
            );
            return 2;
        }
    }
    options.trace |= gui_reports_enabled() != 0;
    // Too large for the stack, and made once.
    alignas(Compositor) static std::byte storage[sizeof(Compositor)];
    auto& compositor = *new (storage) Compositor(options);
    if (compositor.open_all())
    {
        compositor.run();
    }
    compositor.stop();
    compositor.release_views();
    compositor.release_seat();
    printf("OK_WINDOW_COMPOSITOR end=lease\n");
    return 0;
}
} // namespace
} // namespace ok::screen

int main(int argc, char** argv)
{
    STARTUP("compositor", "start");
    return ok::screen::run(argc, argv);
}
