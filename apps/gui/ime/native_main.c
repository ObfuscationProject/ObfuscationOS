/* Native pinyin. Window events and private streams share one poll loop. */
#define _GNU_SOURCE
#include "ime_native.h"
#include "textinput_start.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STREAMS 8
#define SAVE_MS 2000

static volatile sig_atomic_t stopping;

static void stop(int number)
{
    (void)number;
    stopping = 1;
}

static int load_words(char path[512], ime_learn* words, const ime_dict* dict, int* owner)
{
    *owner = -1;
    path[0] = 0;
    const char* home = getenv("HOME");
    if (!home || *home != '/' || strlen(home) > 450)
    {
        return 1;
    }
    snprintf(path, 512, "%s/.config", home);
    mkdir(path, 0700);
    snprintf(path, 512, "%s/.config/okgui", home);
    mkdir(path, 0700);
    /* Snapshot children inherit the open even if the engine is killed. */
    *owner = ti_lock(path, "pinyin-learned.lock");
    if (*owner < 0)
    {
        path[0] = 0;
        if (errno == EWOULDBLOCK || errno == EINTR)
        {
            return 0;
        }
        fprintf(stderr, "cannot lock learned words, persistence disabled (errno %d)\n", errno);
        return 1;
    }
    snprintf(path, 512, "%s/.config/okgui/pinyin-learned", home);
    size_t size;
    char* data;
    int error = gui_read_file(path, IME_LEARNED_FILE + 1, &data, &size);
    int damaged = error == EFBIG;
    if (!error)
    {
        damaged = ime_learn_parse(words, dict, data, size);
        free(data);
    }
    if (damaged)
    {
        char aside[520];
        snprintf(aside, sizeof(aside), "%s.bad", path);
        error = rename(path, aside) ? errno : gui_sync_parent(aside);
    }
    if (error && (damaged || error != ENOENT))
    {
        fprintf(stderr, "cannot load learned words, persistence disabled (errno %d)\n", error);
        path[0] = 0;
    }
    return 1;
}

static void save_words(const char* path, ime_engine* engine)
{
    if (!*path || !engine->learn->changed)
    {
        return;
    }
    size_t size;
    char* data = ime_learn_format(engine->learn, engine->dict, &size);
    if (!data || gui_durable_write(path, data, size))
    {
        engine->learn->changed = 1;
    }
    free(data);
}

static void collect_writer(struct ime_service* service, int wait)
{
    if (!service->writer)
    {
        return;
    }
    int status;
    pid_t result;
    do
    {
        result = waitpid(service->writer, &status, wait ? 0 : WNOHANG);
    } while (result < 0 && errno == EINTR);
    if (result)
    {
        service->writer = 0;
        if (result < 0 || !WIFEXITED(status) || WEXITSTATUS(status))
        {
            service->engine.learn->changed = 1;
            fprintf(stderr, "learned word save failed\n");
        }
    }
}

/* fork snapshots both the dictionary and the words. Keep one dirty bit behind it. */
static void schedule_write(struct ime_service* service, const char* path, struct pollfd fds[STREAMS + 2])
{
    collect_writer(service, 0);
    if (service->writer || !service->engine.learn->changed)
    {
        return;
    }
    pid_t child = fork();
    if (!child)
    {
        for (int i = 0; i < STREAMS + 2; ++i)
        {
            if (fds[i].fd >= 0)
            {
                close(fds[i].fd);
            }
        }
        save_words(path, &service->engine);
        _exit(service->engine.learn->changed != 0);
    }
    if (child > 0)
    {
        service->writer = child;
        service->engine.learn->changed = 0;
    }
}

static int drain(struct ime_service* service)
{
    for (;;)
    {
        ti_event events[16];
        ssize_t n = read(service->windows, events, sizeof(events));
        if (n < 0 && errno == EINTR)
        {
            continue;
        }
        if (n <= 0 || n % sizeof(*events))
        {
            return n < 0 && errno == EAGAIN;
        }
        for (size_t i = 0; i < (size_t)n / sizeof(*events); ++i)
        {
            if (!ime_event(service, &events[i]))
            {
                return 0;
            }
        }
    }
}

static int serve(struct ime_service* service, int listener, const char* path)
{
    static struct ime_stream streams[STREAMS];
    int64_t admitted[STREAMS] = {0};
    struct pollfd fds[STREAMS + 2];
    for (int i = 0; i < STREAMS; ++i)
    {
        fds[i] = (struct pollfd){.fd = -1, .events = POLLIN};
    }
    fds[STREAMS] = (struct pollfd){.fd = listener, .events = POLLIN};
    fds[STREAMS + 1] = (struct pollfd){.fd = service->windows, .events = POLLIN};
    int64_t save = 0;
    while (!stopping)
    {
        int64_t now = ti_now();
        collect_writer(service, 0);
        if (save && now >= save)
        {
            schedule_write(service, path, fds);
            save = 0;
        }
        if (!save && *path && service->engine.learn->changed)
        {
            save = now + SAVE_MS;
        }
        int timeout = save ? (int)(save - now) : SAVE_MS;
#ifndef OK_IME_HEADLESS
        timeout = ti_popup_timeout(&service->popup, timeout);
#endif
        if (poll(fds, STREAMS + 2, timeout) < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return 1;
        }
        short events = fds[STREAMS + 1].revents;
        if ((events & (POLLHUP | POLLERR | POLLNVAL)) || !drain(service))
        {
            break;
        }
#ifndef OK_IME_HEADLESS
        ti_popup_draw(&service->popup, service->windows);
#endif
        now = ti_now();
        int vacant = -1;
        for (int i = 0; i < STREAMS; ++i)
        {
            struct ime_stream* stream = &streams[i];
            if (fds[i].fd >= 0
                && ((!stream->last.field && now - admitted[i] >= SAVE_MS)
                    || (stream->last.field
                        && (service->owner != stream
                            || !ti_current(service->windows, stream->last.window, stream->last.field, stream->peer)))
                    || (fds[i].revents && !ime_receive(service, stream, fds[i].fd))
                    || !ime_offer(service, stream, fds[i].fd)))
            {
                ime_drop(service, stream);
                close(fds[i].fd);
                fds[i].fd = -1;
                memset(stream, 0, sizeof(*stream));
            }
            if (fds[i].fd < 0)
            {
                vacant = i;
            }
        }
        if (fds[STREAMS].revents)
        {
            int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (fd < 0)
            {
                if (errno != EINTR && errno != EAGAIN)
                {
                    return 1;
                }
                continue;
            }
            if (vacant >= 0 && ti_peer(fd, &streams[vacant].peer) && ti_send(fd, "R", 1))
            {
                admitted[vacant] = now;
                fds[vacant].fd = fd;
            }
            else
            {
                close(fd);
            }
        }
    }
    for (int i = 0; i < STREAMS; ++i)
    {
        if (fds[i].fd >= 0)
        {
            close(fds[i].fd);
        }
    }
    return 0;
}

int main(int argc, char** argv)
{
    const char* dictionary = "/usr/share/okgui/pinyin.dat";
    if (argc == 3 && !strcmp(argv[1], "--dict"))
    {
        dictionary = argv[2];
    }
    else if (argc != 1)
    {
        return 2;
    }
    umask(077);
    static struct ime_service service;
    service.windows = ti_engine_open();
    if (service.windows < 0)
    {
        int error = errno;
        fprintf(stderr, "native input method unavailable (errno %d)\n", error);
        return error == EBUSY ? 3 : 1;
    }
    ime_dict dict;
    ime_learn learn;
    size_t size;
    char* data;
    if (gui_read_file(dictionary, 4u << 20, &data, &size) || ime_dict_open(&dict, data, size) || ime_learn_init(&learn)
        || ime_engine_init(&service.engine, &dict, &learn))
    {
        fprintf(stderr, "input method dictionary %s unusable (errno %d)\n", dictionary, errno);
        return 1;
    }
    char path[512] = "";
    int owner;
    if (!load_words(path, &learn, &dict, &owner))
    {
        return 3;
    }
    struct sigaction action = {.sa_handler = stop};
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    int listener = ti_socket(1), result = 1;
    if (listener < 0)
    {
        fprintf(stderr, "input method socket unavailable (errno %d)\n", errno);
    }
    else if (!ti_engine_ready())
    {
        fprintf(stderr, "input method start refused (errno %d)\n", errno);
    }
    else
    {
        result = serve(&service, listener, path);
    }
    if (listener >= 0)
    {
        close(listener);
    }
#ifndef OK_IME_HEADLESS
    ti_popup_close(&service.popup, service.windows);
    gui_fontset_close(service.popup.fonts);
#endif
    collect_writer(&service, 1);
    save_words(path, &service.engine);
    if (*path && learn.changed)
    {
        fprintf(stderr, "final learned word save failed\n");
        result = 1;
    }
    if (owner >= 0)
    {
        close(owner);
    }
    close(service.windows);
    ime_engine_free(&service.engine);
    ime_learn_free(&learn);
    free(data);
    return result;
}
