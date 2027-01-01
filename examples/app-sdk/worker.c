#include <time.h>
#include <unistd.h>

#include <eq/eq.h>
#include <gui/appkit.h>

struct job
{
    int queue;
    ak_view* status;
};

static int wait_for_button(void* user)
{
    struct job* job = user;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now))
    {
        return -1;
    }
    uint64_t until = (uint64_t)now.tv_sec * 1000000000 + now.tv_nsec + 5000000000ULL;
    _Alignas(8) struct eq_result answer;
    /* A kick sent before the worker starts waiting is still delivered. */
    int result = eq_enter(job->queue, NULL, 0, &answer, 1, until);
    if (result < 0 || (result & (EQ_INTR | EQ_FAULT)))
    {
        return -1;
    }
    return result & EQ_KICKED ? 1 : 0;
}

static void wake(ak_view* sender, int value, void* user)
{
    (void)value;
    struct job* job = user;
    if (eq_kick(job->queue))
    {
        ak_set_text(job->status, "Wake failed");
    }
    ak_enable(sender, 0);
}

static void finished(ak_app* app, int result, void* user)
{
    (void)app;
    struct job* job = user;
    ak_set_text(job->status, result < 0 ? "Wait failed" : result ? "Worker awake" : "Time expired");
}

int main(void)
{
    struct job job = {.queue = eq_open(1)};
    if (job.queue < 0)
    {
        return 1;
    }
    ak_app* app = NULL;
    ak_view* button;
    int error = ak_create(&app, "org.example.worker", NULL);
    if (!error)
    {
        error = ak_add(app, AK_LABEL, (ak_rect){16, 16, 260, 32}, "Waiting five seconds...", NULL, NULL, &job.status);
    }
    if (!error)
    {
        error = ak_add(app, AK_BUTTON, (ak_rect){16, 64, 140, 32}, "Wake worker", wake, &job, &button);
    }
    if (!error)
    {
        error = ak_background(app, wait_for_button, finished, &job);
    }
    if (!error)
    {
        error = ak_run(app, "Event queue", 292, 112);
    }
    /* Destroy joins the worker before the queue or callback data goes away. */
    ak_destroy(app);
    close(job.queue);
    return !!error;
}
