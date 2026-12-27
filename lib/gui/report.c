/* okgui reports: marker lines for the harnesses (gui.h). */
#include "gui.h"
#include "reports.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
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

static int best_effort;

void gui_best_effort_messages(void)
{
    best_effort = 1;
}

static void try_message(const char* line, size_t length)
{
    struct pollfd output = {.fd = STDOUT_FILENO, .events = POLLOUT};
    if (poll(&output, 1, 0) != 1 || !(output.revents & POLLOUT))
    {
        return;
    }
    /* Another client can fill a shared pipe between poll and write. */
    int flags = fcntl(output.fd, F_GETFL);
    if (flags < 0 || (!(flags & O_NONBLOCK) && fcntl(output.fd, F_SETFL, flags | O_NONBLOCK)))
    {
        return;
    }
    (void)!write(output.fd, line, length);
    if (!(flags & O_NONBLOCK))
    {
        fcntl(output.fd, F_SETFL, flags);
    }
}

void gui_message(const char* format, ...)
{
    static char line[32769];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length < 0)
    {
        return;
    }
    if ((size_t)length >= sizeof(line))
    {
        length = (int)sizeof(line) - 1;
        line[length - 1] = '\n';
    }
    if (best_effort)
    {
        int saved = errno;
        try_message(line, (size_t)length);
        errno = saved;
        return;
    }
    size_t done = 0;
    while (done < (size_t)length)
    {
        ssize_t wrote = write(1, line + done, (size_t)length - done);
        if (wrote <= 0)
        {
            return;
        }
        done += (size_t)wrote;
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
