// A scripted stream, including short reads and a slow consumer.
#define SHOT_SOCKET "model.sock"
#include <ok/uapi/window.h>
#include "../../apps/gui/session/shot.h"
#include "../../lib/gui/display_client.h"

#include <cassert>
#include <cstring>

#include <poll.h>
#include <sys/stat.h>

namespace
{
ucred peer{};
unsigned char input[sizeof(shot_grant) + 1], output[512];
size_t offset, used;

int accept_client(int, sockaddr*, socklen_t*, int)
{
    return 55;
}

int credentials(int, int, int, void* destination, socklen_t*)
{
    memcpy(destination, &peer, sizeof(peer));
    return 0;
}

int retire(int)
{
    return 0;
}

ssize_t offer(int, void* bytes, size_t count, int)
{
    count = count > 4 ? 4 : count;
    assert(count && offset + count <= sizeof(input));
    memcpy(bytes, input + offset, count);
    offset += count;
    return count;
}

ssize_t drain(int, const void* bytes, size_t count, int)
{
    count = count > 7 ? 7 : count;
    assert(count && used + count <= sizeof(output));
    memcpy(output + used, bytes, count);
    used += count;
    return count;
}
} // namespace

#define accept4 accept_client
#define getsockopt credentials
#define recv offer
#define send drain
#define close retire
#include "../../apps/window-compositor/screenshot.hpp"
#undef close
#undef send
#undef recv
#undef getsockopt
#undef accept4

int main()
{
    using namespace ok::screen;
    UserDesktops users;
    assert(users.assign(7, 1000) && users.assign(8, 1001));
    Screenshot shot;
    static Scene scene;
    scene.desktop = 7;
    scene.count = 2;
    scene.items[0].content = {-1, 1, 4, 3};
    scene.items[0].focused = true;
    ok_window_scene_window entries[2]{};
    entries[0].kind = OK_WINDOW_KIND_TOPLEVEL;
    entries[1].kind = OK_WINDOW_KIND_LAYER;
    uint32_t pixels[32];
    for (unsigned i = 0; i < 32; ++i)
    {
        pixels[i] = i;
    }
    Canvas canvas{pixels, 8, {0, 0, 5, 3}};
    pollfd fds[2]{};
    auto admit = [&](uid_t uid, pid_t pid)
    {
        shot.manager = 42;
        shot.desktop = 7;
        shot.listener = 54;
        peer = {pid, uid, 0};
        shot.watch(fds);
        fds[0].revents = POLLIN;
        assert(!shot.dispatch(fds, users, 1));
        return shot.fd >= 0;
    };
    auto request = [&](shot_grant grant, int mode)
    {
        assert(admit(0, 42));
        offset = used = 0;
        memcpy(input, &grant, sizeof(grant));
        input[sizeof(grant)] = mode;
        shot.watch(fds);
        fds[1].revents = POLLIN;
        assert(!shot.dispatch(fds, users, 2));
        assert(!shot.dispatch(fds, users, 3));
        shot.capture(scene, entries, canvas, users, 3);
        assert(!shot.reply);
        return shot.dispatch(fds, users, 4);
    };
    assert(!admit(1000, 42) && !admit(0, 43));
    assert(!request({7, 1001}, SHOT_SCREEN) && !request({8, 1001}, SHOT_AREA));
    assert(!request({7, 1000}, 0) && !request({7, 1000}, 4));
    const shot_grant grant{7, 1000};
    assert(request(grant, SHOT_WINDOW));
    shot.capture(scene, entries, canvas, users, 5);
    pixels[8] = 99;
    for (int i = 0; shot.fd >= 0 && i < 10; ++i)
    {
        shot.watch(fds);
        fds[1].revents = POLLOUT;
        shot.dispatch(fds, users, 6);
    }
    uint32_t expected[]{3, 2, 8, 9, 10, 16, 17, 18};
    assert(shot.fd < 0 && used == sizeof(expected) && !memcmp(output, expected, used));
    assert(request(grant, SHOT_WINDOW));
    scene.items[0].focused = false;
    shot.capture(scene, entries, canvas, users, 5);
    assert(shot.fd < 0 && !shot.reply);
    assert(request(grant, SHOT_SCREEN));
    scene.desktop = 8;
    shot.capture(scene, entries, canvas, users, 5);
    assert(shot.fd < 0 && !shot.reply);
    scene.desktop = 7;
    assert(request(grant, SHOT_AREA));
    shot.capture(scene, entries, canvas, users, 5);
    assert(shot.reply && shot.length == 8 + 5 * 3 * 4);
    shot.shown(users, 9, 42); // greeter
    assert(!shot.reply && shot.listener < 0 && shot.fd < 0);
    assert(request(grant, SHOT_SCREEN));
    shot.shown(users, 7, 0);
    assert(shot.fd < 0);
    assert(request(grant, SHOT_SCREEN));
    shot.capture(scene, entries, canvas, users, 5004);
    assert(shot.fd < 0);
    assert(request(grant, SHOT_SCREEN));
    assert(users.remove(7, 1000));
    shot.capture(scene, entries, canvas, users, 5);
    assert(shot.fd < 0 && !shot.reply);
}
