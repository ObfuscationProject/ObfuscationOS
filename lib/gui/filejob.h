/* One filesystem operation per window. Only the event thread touches the UI. */
#ifndef OK_GUI_FILEJOB_H
#define OK_GUI_FILEJOB_H

#include "gui.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <unistd.h>

typedef struct gui_file_job
{
    gui_window* window;
    gui_io_work work;
    pthread_t thread;
    int pipe[2];
} gui_file_job;

static void* gui_file_worker(void* context)
{
    gui_file_job* job = context;
    job->work.run(job->work.data);
    /* Hangup wakes poll even if the filesystem call failed. */
    close(job->pipe[1]);
    return NULL;
}

static int gui_file_start(void* context, gui_io_work work)
{
    gui_file_job* job = context;
    if (job->work.run)
    {
        return EBUSY;
    }
    if (pipe2(job->pipe, O_CLOEXEC | O_NONBLOCK))
    {
        return errno;
    }
    int error = gui_window_watch(job->window, job->pipe[0], POLLIN) ? errno : 0;
    if (!error)
    {
        job->work = work;
        error = pthread_create(&job->thread, NULL, gui_file_worker, job);
        if (!error)
        {
            return 0;
        }
        job->work.run = NULL;
        gui_window_unwatch(job->window, job->pipe[0]);
    }
    close(job->pipe[0]);
    close(job->pipe[1]);
    return error;
}

static gui_io_queue gui_file_queue(gui_file_job* job, gui_window* window, void (*report)(void*), void* user)
{
    job->window = window;
    return (gui_io_queue){.submit = gui_file_start, .context = job, .report = report, .user = user};
}

static int gui_file_finished(gui_file_job* job, int fd, short events)
{
    if (!job->work.run || fd != job->pipe[0] || !(events & (POLLIN | POLLHUP)))
    {
        return 0;
    }
    /* Only the worker closes the write end, after all filesystem calls. */
    char byte;
    if (read(fd, &byte, 1) != 0)
    {
        return 0;
    }
    pthread_join(job->thread, NULL);
    gui_window_unwatch(job->window, fd);
    close(fd);
    job->work.run = NULL;
    return 1;
}

/* At process exit the worker owns only its static request and private buffers. */
static void gui_file_stop(gui_file_job* job)
{
    if (job->work.run)
    {
        gui_window_unwatch(job->window, job->pipe[0]);
        close(job->pipe[0]);
        pthread_detach(job->thread);
    }
}
#endif
