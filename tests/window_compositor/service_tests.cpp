// Run the compositor with a scripted display, window service and clock.
#include <ok/uapi/display.h>
#include <ok/uapi/input.h>
#include "../../apps/seat/display_size.h"
#include "../../apps/window-compositor/titles.hpp"
#include "../idle_clock.h"

#define SHOT_SOCKET "screenshot.sock"
#define GUI_DISPLAY_SOCKET "display.sock"
#include "../../lib/gui/display_client.h"
#define DISPLAY_PREFERENCE "size"
#define DISPLAY_ROLLBACK "display-previous"

#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

namespace
{
constexpr int display = 10, windows = 11;
constexpr int width = 240;
constexpr off_t offset = 0x73000;
// After recovery the picture stays for one more frame, then the client replaces it.
constexpr unsigned recovered = 10, replaced = 12, locked = 13, narrow = 15, failed_title = 16, wide = 18, empty = 19;
constexpr int waits[]{25, 50, 100, 200, 400, 800, 1000, 1000};
std::uint32_t screen[width * 120], picture[500 * 40];
unsigned scene, completed, lookups, attempts, reads;
unsigned growth;
unsigned failures, backoffs, capacity = 8;
int elapsed;
bool mapped, pending;
unsigned display_event;
unsigned long end_at;
int end_error;
bool ended, retiring, refused;
unsigned offered, retries;
unsigned busy;
bool revoke_busy, released;
bool resizing, startup, trials;
gui_display_client client{};
unsigned shown = 7, phase;
unsigned switches, screens, drops, frames, mode, rollbacks;

int device_request(int, unsigned long number, unsigned long arg)
{
    if (number == OK_SEAT_IOC_RELEASE)
    {
        // On the way out, and only once: a second one would look like the rescue chord.
        assert(!released);
        released = true;
        return 0;
    }
    if ((startup || trials) && number == OK_DISPLAY_IOC_SET_MODE)
    {
        if (trials && phase == 3 && arg == 0)
        {
            errno = ENOMEM;
            return -1;
        }
        mode = arg;
        return 0;
    }
    if (number == OK_DISPLAY_IOC_DESTROY_BUFFER)
    {
        assert(arg);
        ++drops;
    }
    else
    {
        assert(number == OK_DISPLAY_IOC_SET_MODE && (switches == 1 || switches == 2));
        if (switches == 1 && !rollbacks++)
        {
            errno = EAGAIN;
            return -1;
        }
        if (switches == 2 && arg == 0)
        {
            errno = ENOMEM;
            return -1;
        }
        assert(arg == switches - 1);
        mode = arg;
    }
    return 0;
}

int device_open(const char* path, int)
{
    if (!std::strcmp(path, "/dev/virtio-gpu-size"))
    {
        errno = ENOENT;
        return -1;
    }
    if (!std::strcmp(path, "/dev/windows"))
    {
        return windows;
    }
    if (!std::strcmp(path, "/dev/seat0") || !std::strcmp(path, "/dev/display0"))
    {
        return display;
    }
    errno = ENOENT;
    return -1;
}

int device_clock(clockid_t clock, timespec* now)
{
    assert(clock == CLOCK_MONOTONIC);
    *now = {elapsed / 1000, (elapsed % 1000) * 1000000L};
    return 0;
}

void* device_map(void*, std::size_t length, int protection, int flags, int fd, off_t at)
{
    if (fd == display)
    {
        if (resizing && (switches == 1 || mode == 2))
        {
            return MAP_FAILED;
        }
        return screen;
    }
    assert(!mapped && length == sizeof(picture) && protection == PROT_READ && flags == MAP_SHARED);
    assert(at == offset && fd == windows);
    ++attempts;
    if (end_at != OK_DISPLAY_IOC_PRESENT && (scene < recovered || scene == replaced || scene == locked))
    {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    mapped = true;
    return picture;
}

int device_unmap(void* address, std::size_t length)
{
    if (address == screen)
    {
        assert(length == sizeof(screen));
        return 0;
    }
    assert(mapped && address == picture && length == sizeof(picture));
    mapped = false;
    return 0;
}

int device_request(int, unsigned long number, void* record)
{
    assert(!ended);
    if (number == end_at)
    {
        ended = true;
        errno = end_error;
        return -1;
    }
    switch (number)
    {
        case OK_SEAT_IOC_RELEASE:
            assert(false); // device_request() has it
            break;
        case OK_SEAT_IOC_ACQUIRE:
            released = false;
            break;
        case OK_WINDOW_IOC_CONNECT:
            assert(static_cast<ok_window_connect*>(record)->version == 3);
            break;
        case OK_WINDOW_IOC_SET_SCREEN:
            if (resizing)
            {
                ++screens;
                assert(static_cast<ok_window_screen*>(record)->height == 120 - mode * 40);
            }
            break;
        case OK_DISPLAY_IOC_GET_INFO:
        {
            auto& info = *static_cast<ok_display_info*>(record);
            if (trials)
            {
                strcpy(info.name, "virtio-gpu0");
            }
            info.version = OK_DISPLAY_UAPI_VERSION;
            info.mode_count = 3;
            info.modes[2].width = width;
            info.modes[2].height = 40;
            info.active_mode = mode;
            info.modes[1].width = width;
            info.modes[1].height = 80;
            info.modes[0].width = width;
            info.modes[0].height = 120;
            break;
        }
        case OK_DISPLAY_IOC_CREATE_BUFFER:
            static_cast<ok_display_buffer_request*>(record)->handle = 1 + mode;
            static_cast<ok_display_buffer_request*>(record)->pitch = width * 4;
            static_cast<ok_display_buffer_request*>(record)->length = sizeof(screen);
            break;
        case OK_WINDOW_IOC_GET_SCENE:
        {
            assert(!pending);
            auto& next = *static_cast<ok_window_scene*>(record);
            if (trials)
            {
                next.serial = ++frames;
                next.desktop = shown;
                next.cursor = OK_WINDOW_CURSOR_HIDDEN;
                break;
            }
            if (resizing)
            {
                next.serial = ++frames;
                next.cursor = OK_WINDOW_CURSOR_HIDDEN;
                break;
            }
            if (retiring)
            {
                next.serial = 100 + offered;
                next.cursor = OK_WINDOW_CURSOR_HIDDEN;
                return 0;
            }
            assert(next.capacity == capacity);
            if (!scene && capacity < OK_WINDOW_MAX_DESKTOP_WINDOWS)
            {
                capacity *= 2;
                errno = ENOSPC;
                return -1;
            }
            if ((scene == recovered && failures < 8) || scene == empty)
            {
                assert(failures == backoffs);
                ++failures;
                capacity = 8;
                errno = ENOMEM;
                return -1;
            }
            next.serial = ++scene;
            next.desktop = scene >= locked ? 2 : 1;
            next.count = scene == empty ? 0 : 1;
            next.cursor = OK_WINDOW_CURSOR_HIDDEN;
            auto& item = *reinterpret_cast<ok_window_scene_window*>(next.windows);
            item = {};
            item.size = sizeof(item);
            item.flags = scene == narrow ? OK_WINDOW_SCENE_UNRESPONSIVE : 0;
            item.window = next.desktop;
            item.picture = scene < replaced ? 41 : (scene == replaced ? 42 : 43);
            item.offset = offset;
            item.length = sizeof(picture);
            item.kind = OK_WINDOW_KIND_TOPLEVEL;
            item.x = scene == wide ? -300 : 20;
            item.y = 60;
            item.width = scene == wide ? 500 : (scene == narrow ? 100 : 200);
            item.height = 40;
            item.format = OK_WINDOW_FORMAT_XRGB8888;
            item.pitch = item.width * 4;
            item.title = 9;
            if (scene == recovered + 1)
            {
                const unsigned x = refused ? 9 : 3;
                picture[x] = 0x123400 + x;
                item.damage_count = 1;
                item.damage[0] = {x, 0, 1, 1};
                if (!refused)
                {
                    next.serial = 999;
                    screen[0] = 0xabcdef; // Neither retry should touch the background.
                }
            }
            break;
        }
        case OK_WINDOW_IOC_GET_TITLE:
            assert(scene != narrow);
            if (++lookups == 1)
            {
                errno = ENXIO;
                return -1;
            }
            static_cast<ok_window_title*>(record)->serial = 9;
            break;
        case OK_DISPLAY_IOC_PRESENT:
            if (trials)
            {
                assert(static_cast<ok_display_present*>(record)->scene == frames);
                pending = true;
                static_cast<ok_display_present*>(record)->sequence = frames;
                break;
            }
            if (resizing)
            {
                auto& present = *static_cast<ok_display_present*>(record);
                assert(present.scene == frames && present.handle == mode + 1 && frames == switches + 1);
                assert(screen[width * (120 - mode * 40) - 1] != 0xff999999);
                present.sequence = frames;
                pending = true;
                break;
            }
            assert(!pending && (retiring || scene == empty || mapped));
            if (scene == narrow)
            {
                assert(screen[45 * width + 24] == OK_THEME_GAMBOGE);
            }
            assert(
                static_cast<ok_display_present*>(record)->scene
                == (retiring ? 100 + offered : (scene == recovered + 1 && !refused ? 999 : scene))
            );
            if (retiring)
            {
                if (++offered <= (busy ? busy : std::size(waits)))
                {
                    assert(!busy || elapsed < 1000);
                    errno = busy || offered == 2 ? EBUSY : EAGAIN;
                    return -1;
                }
                assert(offered == retries + 1);
                pending = true;
                static_cast<ok_display_present*>(record)->sequence = 1;
                return 0;
            }
            if (scene == recovered + 1)
            {
                assert(screen[0] == 0xabcdef && screen[60 * width + 23] == picture[3]);
                if (!refused)
                {
                    refused = true;
                    screen[60 * width + 23] = 0;
                    --scene;
                    errno = EAGAIN;
                    return -1;
                }
                assert(screen[60 * width + 29] == picture[9]);
                screen[0] = OK_THEME_INK;
            }
            pending = true;
            static_cast<ok_display_present*>(record)->sequence = scene;
            if (scene < locked)
            {
                assert(lookups == (scene == 1 ? 1u : 2u));
                assert(
                    screen[45 * width + 32] == (scene == 1 ? OK_THEME_TITLE_INACTIVE : OK_THEME_TITLE_INACTIVE_TEXT)
                );
            }
            if (scene == failed_title || scene == failed_title + 1)
            {
                assert(
                    screen[45 * width + 32]
                    == (scene == failed_title ? OK_THEME_TITLE_INACTIVE : OK_THEME_TITLE_INACTIVE_TEXT)
                );
            }
            if (scene == wide)
            {
                // The first screen width of the same title is now off screen.
                assert(screen[45 * width + 10] == OK_THEME_TITLE_INACTIVE_TEXT);
            }
            assert(mapped == ((scene >= recovered && scene < replaced) || (scene > locked && scene < empty)));
            assert(screen[60 * width + 20] == (mapped ? picture[0] : OK_THEME_INK));
            break;
        case OK_WINDOW_IOC_FRAME_DONE:
            if (trials)
            {
                pending = false;
                break;
            }
            if (resizing)
            {
                assert(switches >= 50 && static_cast<ok_window_frame*>(record)->serial == switches + 1);
                if (switches == 50)
                {
                    pending = false;
                    break;
                }
                ended = true;
                pending = false;
                errno = ENXIO;
                return -1;
            }
            if (retiring)
            {
                assert(pending && static_cast<ok_window_frame*>(record)->serial == 99 + offered);
                pending = false;
                retiring = false;
                ended = true;
                errno = ENXIO;
                return -1;
            }
            assert(pending && static_cast<ok_window_frame*>(record)->serial == scene);
            pending = false;
            completed = scene;
            break;
        default:
            std::abort();
    }
    return 0;
}

uid_t peer_uid = 1000;
int manager = -1;
unsigned registration;

int peer_credentials(int, int level, int option, void* data, socklen_t* length)
{
    assert(level == SOL_SOCKET && option == SO_PEERCRED && *length == sizeof(ucred));
    *static_cast<ucred*>(data) = {getpid(), peer_uid, getgid()};
    return 0;
}

int connect_manager()
{
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    strcpy(address.sun_path, GUI_DISPLAY_SOCKET "-users");
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    assert(fd >= 0 && !connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)));
    return fd;
}

void expect_ack(unsigned char expected)
{
    unsigned char ack;
    assert(read(manager, &ack, 1) == 1 && ack == expected);
}

void expect_closed(int fd)
{
    char byte;
    auto n = read(fd, &byte, 1);
    assert(n == 0 || (n < 0 && errno == ECONNRESET));
    close(fd);
}

void register_user()
{
    const uint32_t add[]{1, 7, 1000}, wrong[]{2, 7, 1001};
    switch (registration++)
    {
        case 0:
            manager = connect_manager();
            break;
        case 1:
            expect_closed(manager);
            peer_uid = 0;
            manager = connect_manager();
            break;
        case 2:
            assert(write(manager, add, 4) == 4);
            break;
        case 3:
        {
            char byte;
            assert(read(manager, &byte, 1) == -1 && errno == EAGAIN);
            assert(write(manager, add + 1, 8) == 8);
            break;
        }
        case 4:
            expect_ack(1);
            assert(write(manager, wrong, sizeof(wrong)) == sizeof(wrong));
            break;
        case 5:
            expect_ack(0);
            peer_uid = 1001;
            client.fd = gui_display_connect();
            assert(client.fd >= 0);
            break;
    }
}

int device_poll(pollfd* sources, nfds_t count, int timeout)
{
    if (trials)
    {
        if (pending)
        {
            display_event = OK_DISPLAY_EVENT_VBLANK;
            sources[0].revents = POLLIN;
            return 1;
        }
        if (registration < 6)
        {
            if (!registration)
            {
                // A quiet ten minutes with only the manager and the listeners.
                elapsed += idle_quiet(timeout);
                assert(frames == 1);
            }
            assert(count > 2);
            register_user();
            int ready = poll(sources + 2, count - 2, 0);
            assert(ready > 0);
            return ready;
        }
        if (phase == 3)
        {
            static unsigned seconds;
            if (!seconds)
            {
                gui_display failed{};
                assert(gui_display_receive(&client, &failed) == 1 && failed.status == GUI_DISPLAY_BUSY);
            }
            assert(mode == 1 && !access(DISPLAY_ROLLBACK, F_OK) && timeout == 1000);
            elapsed += timeout;
            if (++seconds == 10)
            {
                ++phase;
            }
            return 0;
        }
        if (phase >= 14)
        {
            if (phase == 14)
            {
                expect_ack(1);
                expect_closed(client.fd);
                assert(mode == 1 && access(DISPLAY_ROLLBACK, F_OK));
                const uint32_t add[]{1, 7, 1000};
                assert(write(manager, add, sizeof(add)) == sizeof(add));
            }
            else if (phase == 15)
            {
                expect_ack(1);
                client.fd = gui_display_connect();
                assert(client.fd >= 0);
            }
            else if (phase == 16)
            {
                gui_display idle{};
                assert(gui_display_receive(&client, &idle) == 1 && idle.status == GUI_DISPLAY_IDLE);
                close(manager);
            }
            else
            {
                expect_closed(client.fd);
                sources[0].revents = POLLHUP;
                return 1;
            }
            ++phase;
            int ready = poll(sources + 2, count - 2, 0);
            assert(ready > 0);
            return ready;
        }
        gui_display output{};
        if (!phase || phase == 11)
        {
            if (!phase)
            {
                expect_closed(client.fd);
                peer_uid = 1000;
            }
            else
            {
                assert(mode == 1 && access(DISPLAY_ROLLBACK, F_OK));
            }
            client.fd = gui_display_connect();
            assert(client.fd >= 0);
        }
        else
        {
            assert(gui_display_receive(&client, &output) == 1);
            assert(output.count == 3 && output.active == mode);
            switch (phase)
            {
                case 1:
                    assert(output.status == GUI_DISPLAY_IDLE && !mode && timeout == 1000);
                    output.try_mode(output.context, 1);
                    break;
                case 2:
                    assert(output.status == GUI_DISPLAY_TRIAL && output.seconds == 15 && mode == 1);
                    assert(timeout <= 1000 && timeout > 0);
                    // A queued Keep at expiry cannot cause a second reply.
                    output.finish(output.context, 1);
                    elapsed += 15000;
                    break;
                case 4:
                    assert(output.status == GUI_DISPLAY_REVERTED && !mode);
                    output.try_mode(output.context, 1);
                    break;
                case 5:
                    assert(output.status == GUI_DISPLAY_TRIAL && mode == 1);
                    shown = 8;
                    output.finish(output.context, 1);
                    break;
                case 6:
                    assert(output.status == GUI_DISPLAY_REVERTED && !mode && access(DISPLAY_PREFERENCE, F_OK));
                    output.try_mode(output.context, 1);
                    break;
                case 7:
                    assert(output.status == GUI_DISPLAY_FAILED && !mode);
                    shown = 7;
                    output.try_mode(output.context, 1);
                    break;
                case 8:
                    assert(output.status == GUI_DISPLAY_TRIAL && mode == 1);
                    output.finish(output.context, 1);
                    break;
                case 9:
                    assert(output.status == GUI_DISPLAY_SAVED && mode == 1 && !access(DISPLAY_PREFERENCE, F_OK));
                    output.try_mode(output.context, 0);
                    break;
                case 10:
                    assert(output.status == GUI_DISPLAY_TRIAL && !mode);
                    close(client.fd);
                    break;
                case 12:
                    assert(output.status == GUI_DISPLAY_IDLE && mode == 1);
                    output.try_mode(output.context, 0);
                    break;
                case 13:
                {
                    // Revocation wins even if Keep is already readable.
                    assert(output.status == GUI_DISPLAY_TRIAL && !mode);
                    output.finish(output.context, 1);
                    const uint32_t remove[]{2, 7, 1000};
                    assert(write(manager, remove, sizeof(remove)) == sizeof(remove));
                    break;
                }
                default:
                    std::abort();
            }
        }
        ++phase;
        int ready = poll(sources + 2, count - 2, 0);
        assert(ready > 0);
        return ready;
    }
    assert(count > 2 && !display_event && !ended);
    auto& output = sources[sources[0].fd == display ? 0 : 1];
    auto& input = sources[sources[0].fd == windows ? 0 : 1];
    assert(output.events & POLLIN);
    if (resizing)
    {
        if (!pending)
        {
            if (switches == 1)
            {
                assert(timeout == 25 && !(input.events & POLLIN));
                elapsed += timeout;
                return 0;
            }
            // SET_SCREEN drains the readable scene before we can read it.
            assert(switches == 50 && (input.events & POLLIN));
            ++switches;
            mode ^= 1;
            display_event = OK_DISPLAY_EVENT_MODE_CHANGED;
            input.revents = output.revents = POLLIN;
            return 2;
        }
        assert(pending);
        if (switches < 50)
        {
            ++switches;
            mode = switches == 2 ? 2 : mode ^ 1;
            pending = false;
            std::fill_n(screen, width * 120, 0xff999999);
            display_event = OK_DISPLAY_EVENT_MODE_CHANGED;
        }
        else
        {
            display_event = OK_DISPLAY_EVENT_VBLANK;
        }
        output.revents = POLLIN;
        return 1;
    }
    if (retiring && !pending)
    {
        assert(!(input.events & POLLIN) && retries < std::size(waits));
        const auto delay = waits[retries++];
        assert(timeout == (busy && elapsed + delay > 1000 ? 1000 - elapsed : delay));
        if (revoke_busy)
        {
            display_event = OK_DISPLAY_EVENT_LEASE_REVOKED;
            output.revents = POLLIN;
            return 1;
        }
        elapsed += timeout;
        return 0;
    }
    if (refused && scene == recovered)
    {
        assert(!(input.events & POLLIN) && !pending && timeout == 1000);
        elapsed += timeout;
        return 0;
    }
    if (failures > backoffs)
    {
        assert(!(input.events & POLLIN) && !pending);
        if (scene == empty)
        {
            assert(timeout == 25);
            display_event = OK_DISPLAY_EVENT_LEASE_REVOKED;
            output.revents = POLLIN;
            return 1;
        }
        assert(scene == recovered && mapped && screen[60 * width + 20] == picture[0]);
        assert(timeout == waits[backoffs++]);
        elapsed += timeout;
        return 0;
    }
    if (pending)
    {
        assert(timeout == -1);
        assert(!(input.events & POLLIN));
        display_event = OK_DISPLAY_EVENT_VBLANK;
        output.revents = POLLIN;
        return 1;
    }
    assert(input.events & POLLIN);
    if (scene >= 2 && scene < recovered)
    {
        // No further notifications while the mapping slots are exhausted.
        constexpr int mapping_waits[]{24, 50, 100, 200, 400, 800, 1000, 1000};
        assert(timeout == mapping_waits[scene - 2]);
        elapsed += timeout;
        return 0;
    }
    if (scene == locked || scene == failed_title)
    {
        assert(completed == (scene == locked ? recovered + 1 : scene) && timeout == 25);
        elapsed += timeout;
        return 0;
    }
    // A lock switches desktops immediately after the replacement fails.
    assert(timeout == (scene == 1 || scene == replaced ? 25 : -1));
    ++elapsed;
    input.revents = POLLIN;
    return 1;
}

ssize_t device_read(int fd, void* data, std::size_t size)
{
    if (fd == display)
    {
        if (!display_event)
        {
            errno = EAGAIN;
            return -1;
        }
        auto& event = *static_cast<ok_display_event*>(data);
        event.type = display_event;
        event.sequence = resizing || trials ? frames : retiring ? 1 : scene;
        display_event = 0;
    }
    else
    {
        if (resizing)
        {
            assert(switches == 51);
            errno = EAGAIN;
            return -1;
        }
        // Always another SCENE, even if the compositor reads again.
        assert(fd == windows && !pending && !display_event && reads != scene);
        reads = scene;
        auto* e = static_cast<ok_window_event*>(data);
        assert(size == sizeof(*e));
        e->size = size;
        e->type = OK_WINDOW_EVENT_SCENE;
    }
    return static_cast<ssize_t>(size);
}
} // namespace

static void* grow_snapshot(void* previous, std::size_t bytes)
{
    assert(bytes == capacity * sizeof(ok_window_scene_window));
    ++growth;
    return std::realloc(previous, bytes);
}

#define realloc grow_snapshot
#define getsockopt peer_credentials
#define main compositor_main
#define open device_open
#define clock_gettime device_clock
#define ioctl device_request
#define poll device_poll
#define read device_read
#define mmap device_map
#define munmap device_unmap
#include "../../apps/window-compositor/main.cpp"
#include "../../apps/window-compositor/pictures.cpp"
#include "../../apps/window-compositor/title_cache.cpp"
#undef realloc
#undef munmap
#undef mmap
#undef read
#undef poll
#undef ioctl
#undef clock_gettime
#undef open
#undef main
#undef getsockopt

namespace ok::screen
{
int Titles::open_fonts(const char*)
{
    assert(scene); // Never during display setup.
    return 1;
}

bool Titles::draw_title(const char*, int widest, TitleMask& mask)
{
    if (scene == failed_title)
    {
        return false;
    }
    auto* const pixels = static_cast<std::uint8_t*>(std::malloc(widest * 10));
    std::memset(pixels, 255, widest * 10);
    mask = {pixels, widest, widest, 10};
    return true;
}
} // namespace ok::screen

void mirror_retries()
{
    ok::screen::Mirror output;
    output.retry.schedule(100);
    const auto due = output.retry.due;
    const int delay = output.retry.delay;
    assert(!output.take_retry(due - 1) && output.retry.timeout(due - 1) == 1);
    assert(output.take_retry(due));
    ok::screen::Pictures missing;
    ok_window_scene_window item{};
    item.window = item.picture = 1;
    item.offset = offset;
    item.length = sizeof(picture);
    assert(!missing.get(windows, item, due));
    // No PRESENT while a picture is missing. Its timeout must win.
    assert(output.reset && output.retry.timeout(due, missing.timeout(due)) == 25);
    assert(!output.take_retry(due + 1));
    output.retry.schedule(due + 25);
    assert(output.retry.delay > delay);
    output.fd = display;
    assert(output.map() && output.reset && !output.retry.due && !output.retry.delay);
    scanout_drop(display, &output.frame);
    attempts = drops = 0;
}

void service_tests()
{
    mirror_retries();
    picture[0] = picture[320] = 0x123456;
    char name[] = "window-compositor";
    char* args[]{name, nullptr};
    const auto lose_lease = [&](unsigned long step, int error)
    {
        end_at = step;
        end_error = error;
        assert(compositor_main(1, args) == 0 && ended);
        ended = false;
    };
    ok::screen::UserDesktops users;
    assert(users.add("7", "1000") && users.allowed(7, 1000));
    assert(users.add("7", "1000") && !users.add("7", "1001") && users.count == 1);
    assert(!users.allowed(7, 1001) && !users.allowed(8, 1000));
    assert(!users.add("0", "0") && !users.add("1", "4294967296"));
    display_trial trial{};
    constexpr display_size choices[] = {{width, 120}, {width, 80}};
    assert(!display_begin(&trial, DISPLAY_ROLLBACK, choices, 2, 0));
    trial.deadline = 9;
    assert(display_wait(&trial, UINT32_MAX - 1000) == 10 && display_seconds(&trial, UINT32_MAX - 1000) == 2);
    assert(display_wait(&trial, 9) == 0 && !display_seconds(&trial, 9));
    trial.phase = display_returning;
    display_retry(&trial, 123, false);
    assert(display_wait(&trial, 124) == 9999);
    assert(display_begin(&trial, DISPLAY_ROLLBACK, choices, 2, 1));
    assert(read_size(DISPLAY_ROLLBACK, choices, 2) == 0);
    assert(!display_end(&trial, DISPLAY_ROLLBACK));
    trials = true;
    assert(!compositor_main(1, args) && phase == 17);
    assert(!unlink(DISPLAY_PREFERENCE));
    mode = frames = drops = 0;
    trials = false;
    startup = true;
    assert(!save_size(DISPLAY_PREFERENCE, {width, 80}));
    lose_lease(OK_WINDOW_IOC_GET_SCENE, ENXIO);
    assert(mode == 1);
    assert(!remember_size(DISPLAY_ROLLBACK, {width, 120}));
    lose_lease(OK_WINDOW_IOC_GET_SCENE, ENXIO);
    assert(!mode && access(DISPLAY_ROLLBACK, F_OK));
    assert(!gui_durable_write(DISPLAY_PREFERENCE, "240x80\nextra", 12));
    lose_lease(OK_WINDOW_IOC_GET_SCENE, ENXIO);
    assert(!mode && !unlink(DISPLAY_PREFERENCE));
    startup = false;
    lose_lease(OK_WINDOW_IOC_CONNECT, EPERM);
    lose_lease(OK_WINDOW_IOC_CONNECT, ENXIO);
    lose_lease(OK_WINDOW_IOC_SET_SCREEN, ENXIO);
    lose_lease(OK_WINDOW_IOC_GET_SCENE, ENXIO);
    lose_lease(OK_DISPLAY_IOC_PRESENT, EACCES);
    scene = completed = lookups = attempts = 0;
    capacity = 8;
    end_at = 0;
    retiring = true;
    elapsed = 0;
    char trace[] = "--trace";
    char* traced[]{name, trace, nullptr};
    assert(compositor_main(2, traced) == 0 && ended && retries == std::size(waits) && !pending);
    ended = false;
    for (unsigned attempt = 0; attempt < 3; ++attempt)
    {
        retiring = true;
        offered = retries = elapsed = 0;
        busy = attempt ? 8 : 2;
        revoke_busy = attempt == 2;
        assert(compositor_main(1, args) == 0 && !pending);
        assert(ended == (attempt == 0) && released && (attempt != 1 || elapsed == 1000));
        assert(offered == (attempt == 0 ? 3u : revoke_busy ? 1u : 6u));
        ended = false;
    }
    retiring = revoke_busy = false;
    busy = 0;
    mode = 0;
    resizing = true;
    assert(compositor_main(1, args) == 0 && ended && frames == 52 && screens == 51 && drops == 52);
    resizing = false;
    ended = false;
    mode = 0;
    const int result = compositor_main(1, args);
    assert(result == 0 && completed == empty && !mapped && attempts == 12);
    assert(growth > 0);
    assert(refused && backoffs == 8 && failures == 9);
}
