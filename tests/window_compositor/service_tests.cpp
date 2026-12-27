// Run the compositor with a scripted display, window service and clock.
#include <ok/uapi/display.h>
#include <ok/uapi/input.h>
#include "../../apps/window-compositor/titles.hpp"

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
constexpr unsigned recovered = 10, replaced = 12, locked = 13, empty = 15;
std::uint32_t screen[width * 120], picture[200 * 40];
unsigned scene, completed, lookups, attempts, reads;
int elapsed;
bool mapped, pending;
unsigned display_event;

int device_open(const char* path, int)
{
    return std::strcmp(path, "/dev/windows") == 0 ? windows : display;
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
        return screen;
    }
    assert(!mapped && length == sizeof(picture) && protection == PROT_READ && flags == MAP_SHARED);
    assert(at == offset && fd == windows);
    ++attempts;
    if (scene < recovered || scene == replaced || scene == locked)
    {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    mapped = true;
    return picture;
}

int device_unmap(void* address, std::size_t length)
{
    assert(mapped && address == picture && length == sizeof(picture));
    mapped = false;
    return 0;
}

int device_request(int, unsigned long number, void* record)
{
    switch (number)
    {
        case OK_SEAT_IOC_ACQUIRE:
        case OK_WINDOW_IOC_CONNECT:
        case OK_WINDOW_IOC_SET_SCREEN:
            break;
        case OK_DISPLAY_IOC_GET_INFO:
        {
            auto& info = *static_cast<ok_display_info*>(record);
            info.version = OK_DISPLAY_UAPI_VERSION;
            info.mode_count = 1;
            info.modes[0].width = width;
            info.modes[0].height = 120;
            break;
        }
        case OK_DISPLAY_IOC_CREATE_BUFFER:
            static_cast<ok_display_buffer_request*>(record)->pitch = width * 4;
            break;
        case OK_WINDOW_IOC_GET_SCENE:
        {
            assert(scene == completed && !pending);
            auto& next = *static_cast<ok_window_scene*>(record);
            next.serial = ++scene;
            next.desktop = scene >= locked ? 2 : 1;
            next.count = scene == empty ? 0 : 1;
            next.cursor = OK_WINDOW_CURSOR_HIDDEN;
            auto& item = *reinterpret_cast<ok_window_scene_window*>(next.windows);
            item = {};
            item.window = next.desktop;
            item.picture = scene < replaced ? 41 : (scene == replaced ? 42 : 43);
            item.offset = offset;
            item.length = sizeof(picture);
            item.kind = OK_WINDOW_KIND_TOPLEVEL;
            item.x = 20;
            item.y = 60;
            item.width = 200;
            item.height = 40;
            item.format = OK_WINDOW_FORMAT_XRGB8888;
            item.pitch = 800;
            item.title = 9;
            break;
        }
        case OK_WINDOW_IOC_GET_TITLE:
            if (++lookups == 1)
            {
                errno = ENXIO;
                return -1;
            }
            static_cast<ok_window_title*>(record)->serial = 9;
            break;
        case OK_DISPLAY_IOC_PRESENT:
            assert(!pending);
            pending = true;
            static_cast<ok_display_present*>(record)->sequence = scene;
            if (scene < locked)
            {
                assert(lookups == (scene == 1 ? 1u : 2u));
                assert(
                    screen[45 * width + 32] == (scene == 1 ? OK_THEME_TITLE_INACTIVE : OK_THEME_TITLE_INACTIVE_TEXT)
                );
            }
            assert(mapped == ((scene >= recovered && scene < replaced) || scene == locked + 1));
            assert(screen[60 * width + 20] == (mapped ? picture[0] : OK_THEME_INK));
            break;
        case OK_WINDOW_IOC_FRAME_DONE:
            assert(pending && static_cast<ok_window_frame*>(record)->serial == scene);
            pending = false;
            ++completed;
            break;
        default:
            std::abort();
    }
    return 0;
}

int device_poll(pollfd* sources, nfds_t count, int timeout)
{
    assert(count == 2 && !display_event);
    auto& output = sources[sources[0].fd == display ? 0 : 1];
    auto& input = sources[sources[0].fd == windows ? 0 : 1];
    assert(output.events & POLLIN);
    if (pending || scene == empty)
    {
        assert(timeout == -1);
        assert(!pending || !(input.events & POLLIN));
        display_event = pending ? OK_DISPLAY_EVENT_VBLANK : OK_DISPLAY_EVENT_LEASE_REVOKED;
        output.revents = POLLIN;
        return 1;
    }
    assert(input.events & POLLIN);
    if (scene >= 2 && scene < recovered)
    {
        // No further notifications while the mapping slots are exhausted.
        constexpr int waits[]{24, 50, 100, 200, 400, 800, 1000, 1000};
        assert(timeout == waits[scene - 2]);
        elapsed += timeout;
        return 0;
    }
    if (scene == locked)
    {
        // Even an empty greeter frame must complete before its retry.
        assert(completed == locked && timeout == 25);
        elapsed += timeout;
        return 0;
    }
    // A lock switches desktops immediately after the replacement fails.
    assert(timeout == (scene == 1 || scene == replaced ? 25 : -1));
    ++elapsed;
    input.revents = output.revents = POLLIN;
    display_event = OK_DISPLAY_EVENT_MODE_CHANGED;
    return 2;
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
        event.sequence = scene;
        display_event = 0;
    }
    else
    {
        // Always another SCENE, even if the compositor reads again.
        assert(fd == windows && !pending && !display_event && reads != scene);
        reads = scene;
        static_cast<ok_window_event*>(data)->type = OK_WINDOW_EVENT_SCENE;
    }
    return static_cast<ssize_t>(size);
}
} // namespace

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
#undef munmap
#undef mmap
#undef read
#undef poll
#undef ioctl
#undef clock_gettime
#undef open
#undef main

namespace ok::screen
{
int Titles::open_fonts(const char*)
{
    return 1;
}

TitleMask Titles::draw_title(const char*, int)
{
    auto* const mask = static_cast<std::uint8_t*>(std::malloc(10));
    std::memset(mask, 255, 10);
    return {mask, 1, 1, 10};
}
} // namespace ok::screen

void service_tests()
{
    picture[0] = 0x123456;
    char name[] = "window-compositor";
    char* args[]{name, nullptr};
    const int result = compositor_main(1, args);
    assert(result == 0 && completed == empty && !mapped && attempts == 12);
}
