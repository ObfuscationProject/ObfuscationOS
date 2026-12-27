/* One filesystem operation per window. Only the event thread touches the UI. */
#ifndef OK_GUI_FILEJOB_H
#define OK_GUI_FILEJOB_H

#include "gui.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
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

static void gui_file_join(gui_file_job* job)
{
    pthread_join(job->thread, NULL);
    gui_window_unwatch(job->window, job->pipe[0]);
    close(job->pipe[0]);
    job->work.run = NULL;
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
    gui_file_join(job);
    return 1;
}

static void gui_file_force_quit(int number)
{
    (void)number;
    _exit(1);
}

/* With no display left, finish even the save queued behind the running job. */
static inline void gui_file_drain(gui_file_job* job, gui_io_queue queue, const char* marker)
{
    signal(SIGQUIT, gui_file_force_quit);
    gui_message("%s waiting for disk, send SIGQUIT to PID %ld to force quit\n", marker, (long)getpid());
    while (job->work.run)
    {
        gui_file_join(job);
        gui_io_complete(queue, job->work);
    }
}

/* Only disposable reads may still be running at exit. */
static void gui_file_stop(gui_file_job* job)
{
    if (job->work.run)
    {
        gui_window_unwatch(job->window, job->pipe[0]);
        close(job->pipe[0]);
        pthread_detach(job->thread);
    }
}

/* Wake the window for logout even when the signal reaches a worker. */
static int gui_exit_pipe[2] = {-1, -1};
static volatile sig_atomic_t gui_exit_pending;

static void gui_file_signal(int number)
{
    int saved = errno;
    char byte = (char)number;
    if (gui_exit_pipe[1] < 0)
    {
        gui_exit_pending = 1;
    }
    else
    {
        (void)!write(gui_exit_pipe[1], &byte, 1);
    }
    errno = saved;
}

static inline void gui_file_watch_exit(gui_window* window)
{
    if (pipe2(gui_exit_pipe, O_CLOEXEC | O_NONBLOCK) || gui_window_watch(window, gui_exit_pipe[0], POLLIN))
    {
        if (gui_exit_pipe[0] >= 0)
        {
            close(gui_exit_pipe[0]);
            close(gui_exit_pipe[1]);
            gui_exit_pipe[0] = gui_exit_pipe[1] = -1;
        }
        gui_window_set_timer(window, 100);
    }
    struct sigaction action = {.sa_handler = gui_file_signal, .sa_flags = SA_RESTART};
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    sigaction(SIGINT, &action, NULL);
}

static inline int gui_file_exit_requested(int fd)
{
    if (fd != gui_exit_pipe[0])
    {
        return 0;
    }
    if (fd >= 0)
    {
        char bytes[32];
        return read(fd, bytes, sizeof(bytes)) > 0;
    }
    if (!gui_exit_pending)
    {
        return 0;
    }
    gui_exit_pending = 0;
    return 1;
}
#endif
