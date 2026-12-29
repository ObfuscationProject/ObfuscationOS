/* okgui reports: marker lines for the harnesses (gui.h). */
#include "gui.h"
#include "reports.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int gui_reporting(void)
{
#ifdef OK_HOSTED_GUI_TEST
    static int enabled = -1;
    if (enabled < 0)
    {
        int saved = errno;
        const char* trace = getenv("OKGUI_TRACE");
        enabled = trace && !strcmp(trace, "1");
        errno = saved;
    }
    return enabled;
#else
    return gui_reports_enabled();
#endif
}

/* Replay has the full result. Ordinary failures need no paths or payloads. */
void gui_operation_error(const char* marker, const char* operation, int error)
{
    if (error && !gui_reporting())
    {
        gui_message("%s error=%s errno=%d\n", marker, operation, error);
    }
}

uint32_t gui_frame_digest(const gui_canvas* canvas, int secret)
{
    return !secret && gui_reporting() ? gui_canvas_digest(canvas) : 0;
}

/* Messages of a program that must not wait for its console: one thread writes
 * them. Neither poll before the write nor O_NONBLOCK would do: other programs
 * share the descriptor's description, fill it in between and would see the
 * flag. Whole messages are written together; one that does not fit is lost. */
static struct
{
    pthread_mutex_t lock;
    pthread_cond_t more, written;
    int enabled, started, writing;
    size_t used;
    char *waiting, *batch;
} console = {.lock = PTHREAD_MUTEX_INITIALIZER, .more = PTHREAD_COND_INITIALIZER};

static void write_whole(const char* bytes, size_t length)
{
    while (length)
    {
        ssize_t wrote = write(STDOUT_FILENO, bytes, length);
        if (wrote > 0)
        {
            bytes += wrote;
            length -= (size_t)wrote;
        }
        else if (wrote < 0 && errno == EAGAIN)
        {
            struct pollfd output = {.fd = STDOUT_FILENO, .events = POLLOUT};
            poll(&output, 1, -1);
        }
        else if (!wrote || errno != EINTR)
        {
            return; /* nobody reads it */
        }
    }
}

static void* console_run(void* unused)
{
    (void)unused;
    pthread_mutex_lock(&console.lock);
    for (;;)
    {
        while (!console.used)
        {
            pthread_cond_broadcast(&console.written);
            pthread_cond_wait(&console.more, &console.lock);
        }
        size_t length = console.used;
        char* batch = console.waiting;
        console.waiting = console.batch;
        console.batch = batch;
        console.used = 0;
        console.writing = 1;
        pthread_mutex_unlock(&console.lock);
        write_whole(batch, length);
        pthread_mutex_lock(&console.lock);
        console.writing = 0;
    }
    return NULL;
}

/* The last messages of a program are the ones that tell how it ended. */
static void console_flush(void)
{
    struct timespec until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_nsec += 200000000;
    until.tv_sec += until.tv_nsec / 1000000000;
    until.tv_nsec %= 1000000000;
    pthread_mutex_lock(&console.lock);
    while ((console.used || console.writing) && !pthread_cond_timedwait(&console.written, &console.lock, &until))
    {
    }
    pthread_mutex_unlock(&console.lock);
}

#define MESSAGE_QUEUE 65536

static int console_start(void)
{
    pthread_condattr_t clock;
    pthread_t thread;
    console.waiting = malloc(2 * MESSAGE_QUEUE);
    if (!console.waiting)
    {
        return ENOMEM;
    }
    console.batch = console.waiting + MESSAGE_QUEUE;
    sigset_t all, before;
    pthread_condattr_init(&clock);
    pthread_condattr_setclock(&clock, CLOCK_MONOTONIC);
    pthread_cond_init(&console.written, &clock);
    pthread_condattr_destroy(&clock);
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &before); /* the program's handlers run in its own thread */
    int error = pthread_create(&thread, NULL, console_run, NULL);
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    if (error)
    {
        free(console.waiting);
        return error; /* the next message tries again */
    }
    pthread_detach(thread);
    atexit(console_flush);
    return 0;
}

void gui_best_effort_messages(void)
{
    console.enabled = 1;
}

static void try_message(const char* line, size_t length)
{
    pthread_mutex_lock(&console.lock);
    if (!console.started)
    {
        console.started = !console_start();
    }
    if (console.started && length <= MESSAGE_QUEUE - console.used)
    {
        memcpy(console.waiting + console.used, line, length);
        console.used += length;
        pthread_cond_signal(&console.more);
    }
    pthread_mutex_unlock(&console.lock);
}

void gui_message(const char* format, ...)
{
    enum
    {
        limit = 32768
    };

    char small[512], *line = small;
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(small, sizeof(small), format, arguments);
    va_end(arguments);
    if (length < 0)
    {
        return;
    }
    if ((size_t)length >= sizeof(small))
    {
        int kept = length > limit ? limit : length;
        line = malloc((size_t)kept + 1);
        if (!line)
        {
            return;
        }
        va_start(arguments, format);
        int written = vsnprintf(line, (size_t)kept + 1, format, arguments);
        va_end(arguments);
        if (written != length)
        {
            free(line);
            return;
        }
        if (length > limit)
        {
            length = limit;
            line[length - 1] = '\n';
        }
    }
    if (console.enabled)
    {
        int saved = errno;
        try_message(line, (size_t)length);
        errno = saved;
    }
    else
    {
        size_t done = 0;
        while (done < (size_t)length)
        {
            ssize_t wrote = write(1, line + done, (size_t)length - done);
            if (wrote <= 0)
            {
                break;
            }
            done += (size_t)wrote;
        }
    }
    if (line != small)
    {
        free(line);
    }
}

void gui_hex(char* out, const void* data, size_t length)
{
    static const char digits[] = "0123456789abcdef";
    const unsigned char* bytes = data;
    for (size_t index = 0; index < length; ++index)
    {
        out[2 * index] = digits[bytes[index] >> 4];
        out[2 * index + 1] = digits[bytes[index] & 15];
    }
    out[2 * length] = 0;
}

uint32_t gui_fnv1a(const void* data, size_t length)
{
    const unsigned char* bytes = data;
    uint32_t hash = 0x811c9dc5u;
    for (size_t index = 0; index < length; ++index)
    {
        hash ^= bytes[index];
        hash *= 0x01000193u;
    }
    return hash;
}

void gui_report_text(const char* marker, unsigned event, const gui_text_edit* edit)
{
    if (!gui_reporting())
    {
        return;
    }
    char *preedit = malloc(2 * edit->preedit_length + 1), *commit = malloc(2 * edit->commit_length + 1);
    if (preedit && commit)
    {
        gui_hex(preedit, edit->preedit, edit->preedit_length);
        gui_hex(commit, edit->commit, edit->commit_length);
        gui_report(
            "%s ev=%u text preedit=%s caret=%d,%d commit=%s delete=%u,%u\n",
            marker,
            event,
            *preedit ? preedit : "-",
            edit->begin,
            edit->end,
            *commit ? commit : "-",
            edit->before,
            edit->after
        );
    }
    free(preedit);
    free(commit);
}
