/* Native pinyin. Window events and private streams share one poll loop. */
#define _GNU_SOURCE
#include "../../lib/startup.h"
#include "ime_native.h"
#include "indicator.h"
#include "store.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STREAMS 8
#define SAVE_MS 2000

static int stop_pipe[2] = {-1, -1};

static void stop(int number)
{
    (void)number;
    /* A stop just before an indefinite poll must wake it too. */
    int saved = errno;
    (void)!write(stop_pipe[1], "", 1);
    errno = saved;
}

/* The user's words. A slow disk must not hold a key, so a thread writes a copy;
 * the store is the thread's while it runs. */
struct words
{
    ime_store store;
    ime_learn copy;
    const ime_dict* dict;
    pthread_t thread;
    atomic_int finished;
    int completion[2];
    int running, error;
};

static void words_open(struct words* words, ime_learn* learn, const ime_dict* dict)
{
    const char* home = getenv("HOME");
    char path[sizeof(words->store.path)];
    *words = (struct words){.store = IME_STORE_CLOSED, .dict = dict};
    if (!home || *home != '/' || snprintf(path, sizeof(path), "%s/.config/okgui/pinyin-learned", home) >= 450)
    {
        return;
    }
    int error = ime_store_open(&words->store, path, learn, dict);
    if (words->store.aside)
    {
        gui_message("OK_IME learned=%s aside=%d\n", words->store.aside, words->store.unsynced ? EIO : 0);
    }
    if (error)
    {
        gui_message("OK_IME error=load errno=%d\n", error);
    }
}

static void words_result(struct words* words, ime_learn* learn, int count, int error)
{
    if (error)
    {
        /* Without a path the file is another's now and stays as it is. */
        learn->changed = 1;
        gui_message("OK_IME error=%s errno=%d\n", words->store.path[0] ? "save" : "conflict", error);
        return;
    }
    gui_report("OK_IME saved entries=%d result=0\n", count);
}

static void* words_run(void* context)
{
    struct words* words = context;
    words->error = ime_store_save(&words->store, &words->copy, words->dict);
    atomic_store_explicit(&words->finished, 1, memory_order_release);
    if (words->completion[1] >= 0)
    {
        /* POLLHUP also covers a save that finished before poll began. */
        close(words->completion[1]);
    }
    return NULL;
}

static void words_collect(struct words* words, ime_learn* learn, int wait)
{
    if (words->running && (wait || atomic_load_explicit(&words->finished, memory_order_acquire)))
    {
        pthread_join(words->thread, NULL);
        if (words->completion[0] >= 0)
        {
            close(words->completion[0]);
        }
        words->running = 0;
        words_result(words, learn, words->copy.count, words->error);
    }
}

static int words_due(const struct words* words, const ime_learn* learn)
{
    return !words->running && learn->changed && words->store.path[0];
}

static void words_save(struct words* words, ime_learn* learn)
{
    if (!words_due(words, learn) || (!words->copy.entries && ime_learn_init(&words->copy)))
    {
        return;
    }
    ime_learned* entries = words->copy.entries;
    memcpy(entries, learn->entries, (size_t)learn->count * sizeof(*entries));
    words->copy = *learn;
    words->copy.entries = entries;
    atomic_store_explicit(&words->finished, 0, memory_order_relaxed);
    if (pipe2(words->completion, O_CLOEXEC | O_NONBLOCK))
    {
        words->completion[0] = words->completion[1] = -1;
    }
    sigset_t all, before;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &before); /* the handler has to wake the event loop */
    words->running = !pthread_create(&words->thread, NULL, words_run, words);
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    if (words->running)
    {
        learn->changed = 0;
    }
    else if (words->completion[0] >= 0)
    {
        close(words->completion[0]);
        close(words->completion[1]);
    }
}

/* 0 when a word is not on the disk that should be. */
static int words_close(struct words* words, ime_learn* learn)
{
    words_collect(words, learn, 1);
    if (words_due(words, learn))
    {
        int count = learn->count;
        words_result(words, learn, count, ime_store_save(&words->store, learn, words->dict));
    }
    int lost = words_due(words, learn);
    ime_store_close(&words->store);
    ime_learn_free(&words->copy);
    return !lost;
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

static int wait_time(
    int64_t now,
    int64_t save,
    int writing,
    const ime_indicator* panel,
    const struct pollfd* fds,
    const struct ime_stream* streams,
    const int64_t* admitted
)
{
    /* Only a writer without a completion descriptor needs a periodic check. */
    int64_t due = writing ? now + SAVE_MS : save;
    if (panel->fd < 0 && panel->path[0] && (!due || (int64_t)panel->retry < due))
    {
        due = (int64_t)panel->retry;
    }
    for (int i = 0; i < STREAMS; ++i)
    {
        if (fds[i].fd >= 0 && !streams[i].last.field && (!due || admitted[i] + SAVE_MS < due))
        {
            due = admitted[i] + SAVE_MS;
        }
    }
    return !due ? -1 : due <= now ? 0 : (int)(due - now);
}

static int serve(struct ime_service* service, int listener, struct words* words)
{
    static struct ime_stream streams[STREAMS];
    int64_t admitted[STREAMS] = {0};
    struct pollfd fds[STREAMS + 5];
    for (int i = 0; i < STREAMS; ++i)
    {
        fds[i] = (struct pollfd){.fd = -1, .events = POLLIN};
    }
    fds[STREAMS] = (struct pollfd){.fd = listener, .events = POLLIN};
    fds[STREAMS + 1] = (struct pollfd){.fd = service->windows, .events = POLLIN};
    fds[STREAMS + 3] = (struct pollfd){.fd = stop_pipe[0], .events = POLLIN};
    ime_learn* learn = service->engine.learn;
    int64_t save = 0;
    int mode = service->engine.chinese;
    ime_indicator panel;
    ime_indicator_open(&panel, getenv("XDG_RUNTIME_DIR"));
    for (;;)
    {
        int64_t now = ti_now();
        words_collect(words, learn, 0);
        if (save && now >= save)
        {
            words_save(words, learn);
            save = 0;
        }
        if (!save && words_due(words, learn))
        {
            save = now + SAVE_MS;
        }
        if (mode != service->engine.chinese)
        {
            mode = service->engine.chinese;
            gui_report("OK_IME mode=%s\n", mode ? "chinese" : "english");
        }
        ime_indicator_sync(&panel, mode, (uint64_t)now);
        fds[STREAMS + 2] = (struct pollfd){.fd = panel.fd, .events = POLLIN};
        int completion = words->running ? words->completion[0] : -1;
        fds[STREAMS + 4] = (struct pollfd){.fd = completion, .events = POLLIN};
        int timeout = wait_time(now, save, words->running && completion < 0, &panel, fds, streams, admitted);
#ifndef OK_IME_HEADLESS
        timeout = ti_popup_timeout(&service->popup, timeout);
#endif
        if (poll(fds, STREAMS + 5, timeout) < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            ime_indicator_close(&panel);
            return 1;
        }
        short events = fds[STREAMS + 1].revents;
        if (fds[STREAMS + 3].revents || (events & (POLLHUP | POLLERR | POLLNVAL)) || !drain(service))
        {
            break;
        }
#ifndef OK_IME_HEADLESS
        ti_popup_draw(&service->popup, service->windows);
#endif
        now = ti_now();
        if (fds[STREAMS + 2].revents)
        {
            ime_switch(service, ime_indicator_read(&panel, (uint64_t)now));
        }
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
                    ime_indicator_close(&panel);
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
    ime_indicator_close(&panel);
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
    STARTUP("pinyin", "start");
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
    STARTUP_WAIT("pinyin", "sessiond");
    service.windows = ti_engine_open();
    if (service.windows < 0)
    {
        int error = errno;
        fprintf(stderr, "native input method unavailable (errno %d)\n", error);
        return error == EBUSY ? 3 : 1;
    }
    STARTUP("pinyin", "connected");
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
    static struct words words;
    words_open(&words, &learn, &dict);
    STARTUP("pinyin", "config");
    if (pipe2(stop_pipe, O_CLOEXEC | O_NONBLOCK))
    {
        perror("input method stop pipe");
        return 1;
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
        STARTUP("pinyin", "ready");
        gui_report(
            "OK_IME ready syllables=%u characters=%u bytes=%lu learned=%d\n",
            (unsigned)dict.syllables,
            (unsigned)dict.characters,
            (unsigned long)size,
            learn.count
        );
        result = serve(&service, listener, &words);
    }
    if (listener >= 0)
    {
        close(listener);
    }
#ifndef OK_IME_HEADLESS
    ti_popup_close(&service.popup, service.windows);
    gui_fontset_close(service.popup.fonts);
#endif
    result |= !words_close(&words, &learn);
    close(service.windows);
    ime_engine_free(&service.engine);
    ime_learn_free(&learn);
    free(data);
    return result;
}
