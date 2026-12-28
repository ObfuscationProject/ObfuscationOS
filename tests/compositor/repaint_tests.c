/*
 * What a repaint of only the damage shows must be what a full repaint shows.
 *
 *   repaint_tests XKB_ROOT FONT_DIR|- [--first N] [--seeds N] [--steps N] [--trace]
 *
 * The real compositor runs in this process with three random clients
 * (random_client.c: two applications and the greeter), random pointer input,
 * locks and task list actions. After most steps it repaints as its main loop
 * would, and the output is compared with a repaint of everything. A seed is a
 * child process, so a crash names its seed too; --trace says every step.
 */
#define _GNU_SOURCE
#define main compositor_main
#include "../../apps/compositor/main.c"
#undef main
#include "ok-shell-v1-client-protocol.h"
#include "random_client.h"

#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>

#include <assert.h>

enum
{
    WIDTH = 400,
    HEIGHT = 300,
    CLIENTS = 3
};

static struct comp_server server;
static struct comp_session* user;
static struct random_client* clients[CLIENTS];
static int client_count;
static FILE* report;
static uint64_t state;

/* The display of this test: every frame is accepted. */

int backend_open(struct comp_server* unused)
{
    return 0;
}

int backend_acquire(struct comp_server* unused)
{
    return 0;
}

int backend_release(struct comp_server* unused)
{
    return 0;
}

int backend_present(struct comp_server* unused)
{
    return 0;
}

int backend_dark(struct comp_server* unused)
{
    (void)unused;
    return 1;
}

void backend_close(struct comp_server* unused)
{
}

int backend_suggestion(struct comp_server* unused)
{
    return 1;
}

static int refuse_mode, mode_calls;

int backend_mode(struct comp_server* s, unsigned index)
{
    ++mode_calls;
    if (index >= 2 || refuse_mode)
    {
        errno = refuse_mode;
        return -1;
    }
    if (index == s->modes.active)
    {
        return 0;
    }
    uint32_t* old = s->frame_pixels;
    unsigned w = s->modes.sizes[index].width, h = s->modes.sizes[index].height;
    uint32_t* pixels = calloc((size_t)w * h, 4);
    assert(pixels && !comp_output_resize(s, w, h, w * 4, 60000, pixels));
    free(old);
    s->modes.active = index;
    return 0;
}

static unsigned next_random(void)
{
    state = state * 6364136223846793005u + 1442695040888963407u;
    return (unsigned)(state >> 33);
}

static int below(int limit)
{
    return (int)(next_random() % (unsigned)limit);
}

/* Requests, their events and the answers to those. */
static void exchange(void)
{
    for (int round = 0; round < 4; ++round)
    {
        for (int i = 0; i < client_count; ++i)
        {
            random_client_dispatch(clients[i]);
        }
        wl_event_loop_dispatch(server.loop, 0);
        wl_display_flush_clients(server.display);
    }
}

static void connect_client(struct comp_session* session)
{
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair));
    server.accepting = session;
    assert(wl_client_create(server.display, pair[0]));
    server.accepting = NULL;
    clients[client_count] = random_client_open(pair[1], session->kind == COMP_SESSION_GREETER, exchange);
    ++client_count;
    exchange();
}

/* As the main loop does. */
static void repaint(void)
{
    if (server.repaint_needed && !server.present_pending && !server.retry_waiting)
    {
        comp_repaint(&server);
        if (server.present_pending)
        {
            comp_frame_presented(&server, server.frame_serial, comp_now_ms());
        }
    }
}

static void start(void)
{
    server.background = 0x203040;
    server.width = WIDTH;
    server.height = HEIGHT;
    server.pitch = 4 * WIDTH;
    server.refresh_mhz = 60000;
    server.seat.repeat_rate = 25;
    server.seat.repeat_delay = 400;
    server.device_count = 2;
    server.device_axes[1][0].maximum = server.device_axes[1][1].maximum = 32767;
    pixman_region32_init(&server.damage);
    wl_list_init(&server.surfaces);
    wl_list_init(&server.presenting);
    server.display = wl_display_create();
    assert(server.display);
    server.loop = wl_display_get_event_loop(server.display);
    server.frame_pixels = calloc(WIDTH * HEIGHT, 4);
    server.scene_pixels = calloc(WIDTH * HEIGHT, 4);
    assert(server.frame_pixels && server.scene_pixels);
    server.frame = pixman_image_create_bits(PIXMAN_x8r8g8b8, WIDTH, HEIGHT, server.frame_pixels, 4 * WIDTH);
    server.scene = pixman_image_create_bits(PIXMAN_x8r8g8b8, WIDTH, HEIGHT, server.scene_pixels, 4 * WIDTH);
    assert(server.frame && server.scene && !comp_cursor_init(&server) && !wl_display_init_shm(server.display));
    assert(!comp_surface_init(&server) && !comp_subcompositor_init(&server) && !comp_xdg_init(&server));
    assert(!comp_shell_init(&server) && !comp_seat_init(&server) && !comp_data_device_init(&server));
    assert(!comp_text_input_init(&server) && !comp_input_method_init(&server) && !comp_output_init(&server));
    server.modes.count = 2;
    server.modes.sizes[0].width = WIDTH;
    server.modes.sizes[0].height = HEIGHT;
    server.modes.sizes[1].width = 512;
    server.modes.sizes[1].height = 384;
    assert(!comp_modes_init(&server));
    assert(!comp_launch_init(&server, 0) && !comp_session_init(&server));
    server.lease_held = 1;
    server.greeter = comp_session_create(&server, COMP_SESSION_GREETER, 0, geteuid(), NULL);
    user = comp_session_create(&server, COMP_SESSION_USER, 1, geteuid(), NULL);
    assert(server.greeter && user);
    server.active = user;
    comp_session_update_shown(&server);
    comp_damage_all(&server);
    connect_client(server.greeter);
    connect_client(user);
    connect_client(user);
}

static unsigned create_window(void)
{
    return 0;
}

static unsigned paint_window(void)
{
    return 51;
}

static void restore_window(void)
{
    char what[80];
    assert(!backend_mode(&server, 1));
    random_client_step(clients[1], create_window, what, sizeof(what));
    exchange();
    random_client_step(clients[1], paint_window, what, sizeof(what));
    exchange();
    assert(wl_list_length(&user->stack) == 1);
    struct comp_surface* window = wl_container_of(user->stack.next, window, stack_link);
    comp_window_move(window, 425, 310);
    comp_window_set_maximized(window, 1);
    assert(!backend_mode(&server, 0));
    comp_window_set_maximized(window, 0);
    exchange();
    random_client_step(clients[1], paint_window, what, sizeof(what));
    exchange();
    assert(window->x == WIDTH - window->width && window->y == HEIGHT - window->height);

    assert(!backend_mode(&server, 1));
    comp_window_move(window, 350, 100);
    comp_window_set_maximized(window, 1);
    exchange();
    random_client_step(clients[1], paint_window, what, sizeof(what));
    exchange();
    comp_window_set_maximized(window, 0);
    assert(window->xdg->place_pending);
    assert(!backend_mode(&server, 0));
    exchange();
    random_client_step(clients[1], paint_window, what, sizeof(what));
    exchange();
    assert(window->x == WIDTH - window->width && window->y == 100);
}

static void trials(void)
{
    struct ok_display_v1* first = random_client_modes(clients[1]);
    struct ok_display_v1* second = random_client_modes(clients[2]);
    assert(first && second);
    char directory[512], path[540];
    const char* tmp = getenv("TMPDIR");
    assert(snprintf(directory, sizeof(directory), "%s/mode-test-XXXXXX", tmp ? tmp : ".") < (int)sizeof(directory));
    assert(mkdtemp(directory));
    snprintf(path, sizeof(path), "%s/size", directory);
    server.session_dir = directory;
    server.modes.path = path;

    /* Neither a failed read nor a short replacement can erase the original. */
    struct rlimit limit, saved;
    assert(!remember_size(path, server.modes.sizes[0]));
    assert(!getrlimit(RLIMIT_NOFILE, &saved));
    limit = saved;
    limit.rlim_cur = 0;
    assert(!setrlimit(RLIMIT_NOFILE, &limit));
    assert(read_size(path, server.modes.sizes, 2) == size_error);
    assert(display_begin(&server.modes.trial, path, server.modes.sizes, 2, 1));
    assert(!setrlimit(RLIMIT_NOFILE, &saved));
    assert(!getrlimit(RLIMIT_FSIZE, &saved));
    limit = saved;
    limit.rlim_cur = 2;
    void (*handler)(int) = signal(SIGXFSZ, SIG_IGN);
    assert(handler != SIG_ERR && !setrlimit(RLIMIT_FSIZE, &limit));
    assert(remember_size(path, server.modes.sizes[1]));
    assert(!setrlimit(RLIMIT_FSIZE, &saved) && signal(SIGXFSZ, handler) != SIG_ERR);
    assert(read_size(path, server.modes.sizes, 2) == 0 && !unlink(path));

    user->ready = 1;
    comp_session_update_shown(&server);
    ok_display_v1_try_mode(random_client_modes(clients[0]), 1);
    ok_display_v1_try_mode(first, 99);
    exchange();
    assert(!server.modes.owner);
    server.present_pending = 1;
    refuse_mode = EAGAIN;
    ok_display_v1_try_mode(first, 1);
    exchange();
    assert(server.present_pending && !server.modes.owner && server.width == WIDTH);
    refuse_mode = 0;
    ok_display_v1_try_mode(first, 1);
    exchange();
    assert(!server.present_pending && server.width == 512 && random_client_seconds(clients[1]) == 15);
    /* A replacement lease holder knows only the active mode and files. */
    server.modes.owner = NULL;
    server.modes.trial = (struct display_trial){0};
    comp_modes_resume(&server);
    assert(server.width == WIDTH && access(path, F_OK));
    ok_display_v1_try_mode(first, 1);
    exchange();
    ok_display_v1_keep(second);
    exchange();
    uint32_t deadline = server.modes.trial.deadline;
    comp_modes_tick(&server, deadline - 1);
    assert(server.modes.owner && server.modes.suggested == 1 && access(path, F_OK));
    refuse_mode = EAGAIN;
    comp_modes_tick(&server, deadline);
    assert(!server.modes.owner && server.width == 512);
    refuse_mode = 0;
    comp_modes_tick(&server, deadline + 1000);
    assert(server.width == WIDTH && !server.modes.owner);
    ok_display_v1_try_mode(first, 1);
    exchange();
    refuse_mode = ENOMEM;
    deadline = UINT32_MAX - 5000;
    server.modes.trial.deadline = deadline;
    comp_modes_tick(&server, deadline);
    int before = mode_calls;
    assert(!server.modes.owner);
    comp_modes_tick(&server, deadline + 9999);
    assert(mode_calls == before);
    comp_modes_tick(&server, deadline + 10000);
    comp_modes_tick(&server, deadline + 29999);
    assert(mode_calls == before + 1 && server.width == 512);
    refuse_mode = 0;
    comp_modes_tick(&server, deadline + 30000);
    assert(mode_calls == before + 2 && server.width == WIDTH && !server.modes.owner);
    assert(access(server.modes.rollback, F_OK));
    ok_display_v1_try_mode(first, 1);
    exchange();
    refuse_mode = ENOMEM;
    comp_modes_cancel(&server);
    refuse_mode = 0;
    ok_display_v1_try_mode(first, 0);
    exchange();
    assert(!server.modes.owner && server.width == 512);
    assert(!read_size(server.modes.rollback, server.modes.sizes, 2));
    comp_modes_tick(&server, server.modes.trial.deadline);
    assert(server.width == WIDTH && access(server.modes.rollback, F_OK));
    ok_display_v1_try_mode(first, 1);
    exchange();
    before = mode_calls;
    comp_seat_suspend(&server);
    assert(!server.modes.owner && !server.lease_held && mode_calls == before && !access(server.modes.rollback, F_OK));
    comp_seat_resume(&server);
    assert(server.width == WIDTH && access(server.modes.rollback, F_OK));
    ok_display_v1_try_mode(first, 1);
    exchange();
    user->locked = 1;
    comp_session_update_shown(&server);
    assert(server.width == WIDTH && !server.modes.owner);
    user->locked = 0;
    comp_session_update_shown(&server);
    ok_display_v1_try_mode(second, 1);
    ok_display_v1_destroy(second);
    exchange();
    assert(server.width == WIDTH && !server.modes.owner && access(path, F_OK));
    ok_display_v1_try_mode(first, 1);
    exchange();
    ok_display_v1_keep(first);
    exchange();
    assert(!server.modes.owner && server.width == 512 && !access(path, F_OK));
    assert(!backend_mode(&server, 0));
    comp_modes_resume(&server);
    assert(server.width == 512);
    ok_display_v1_try_mode(first, 0);
    ok_display_v1_revert(first);
    exchange();
    assert(server.width == 512 && !server.modes.owner);
    assert(!backend_mode(&server, 0));
    FILE* bad = fopen(path, "w");
    assert(bad && fputs("512x384\nextra", bad) >= 0 && !fclose(bad));
    comp_modes_resume(&server);
    assert(server.width == WIDTH);
    assert(!unlink(path) && !rmdir(directory));
    assert(!backend_mode(&server, 0));
    server.modes.path = NULL;
    server.session_dir = NULL;
    restore_window();
    user->ready = 0;
    comp_session_update_shown(&server);
    exchange();
}

/* Input and what the session does with it */

static void button(int down)
{
    comp_seat_input(&server, 0, COMP_EV_KEY, COMP_BTN_LEFT, down, UINT64_MAX);
}

static void move_pointer(char* what, size_t size)
{
    static int down;
    const int tablet = below(2);
    for (int count = 1 + below(3); count > 0; --count)
    {
        if (below(4) && tablet)
        {
            comp_seat_input(&server, 1, COMP_EV_ABS, COMP_ABS_X, below(32768), UINT64_MAX);
            comp_seat_input(&server, 1, COMP_EV_ABS, COMP_ABS_Y, below(32768), UINT64_MAX);
        }
        else if (!tablet)
        {
            comp_seat_input(&server, 0, COMP_EV_REL, COMP_REL_X, below(81) - 40, UINT64_MAX);
            comp_seat_input(&server, 0, COMP_EV_REL, COMP_REL_Y, below(81) - 40, UINT64_MAX);
        }
        if (!below(3))
        {
            down = !down;
            button(down);
        }
        for (unsigned device = 0; device < 2; ++device)
        {
            comp_seat_input(&server, device, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
        }
    }
    snprintf(
        what,
        size,
        "the pointer at %d,%d, button %s, grab %d",
        wl_fixed_to_int(server.seat.pointer_x),
        wl_fixed_to_int(server.seat.pointer_y),
        down ? "down" : "up",
        (int)server.seat.grab
    );
}

static void lock_or_unlock(char* what, size_t size)
{
    user->locked = !user->locked;
    comp_selection_withhold(&user->selection, user->locked);
    comp_session_update_shown(&server);
    snprintf(what, size, "the session %s", user->locked ? "locked" : "unlocked");
}

/* What the task list asks for. */
static void change_task(char* what, size_t size)
{
    struct comp_surface* surface;
    wl_list_for_each(surface, &user->stack, stack_link)
    {
        if (surface->role != COMP_ROLE_TOPLEVEL || below(3))
        {
            continue;
        }
        const int minimize = below(2);
        if (minimize)
        {
            comp_window_minimize(surface);
        }
        else
        {
            comp_window_activate(surface);
        }
        snprintf(what, size, "surface %u %s", surface->id, minimize ? "minimized" : "activated");
        return;
    }
}

static void step(char* what, size_t size)
{
    const int choice = below(100);
    if (choice < 55)
    {
        random_client_step(clients[1 + below(2)], next_random, what, size);
    }
    else if (choice < 60)
    {
        random_client_step(clients[0], next_random, what, size);
    }
    else if (choice < 95)
    {
        move_pointer(what, size);
    }
    else if (choice < 97)
    {
        lock_or_unlock(what, size);
    }
    else
    {
        change_task(what, size);
    }
}

/* Repaints the damage, then everything; the number of pixels that differ. */
static int compare(int number, const char* what)
{
    static uint32_t partial[600 * 500];
    const int width = server.width, height = server.height;
    const uint32_t* full = server.frame_pixels;
    repaint();
    assert(!server.repaint_needed);
    memcpy(partial, full, (size_t)width * height * 4);
    comp_damage_all(&server);
    server.cursor_changed = 1;
    repaint();
    int count = 0, left = width, top = height, right = 0, bottom = 0;
    for (int i = 0; i < width * height; ++i)
    {
        if ((partial[i] ^ full[i]) & 0xffffffu)
        {
            const int x = i % width, y = i / width;
            ++count;
            left = x < left ? x : left;
            right = x > right ? x : right;
            top = y < top ? y : top;
            bottom = y > bottom ? y : bottom;
        }
    }
    if (count)
    {
        fprintf(
            report,
            "step %d: %d stale pixels in %d,%d-%d,%d after %s\n",
            number,
            count,
            left,
            top,
            right,
            bottom,
            what
        );
    }
    return count;
}

/* 0, or 1 after saying what went wrong. */
static int run_seed(unsigned seed, int steps, int trace)
{
    state = (uint64_t)seed * 7919 + 1;
    next_random();
    start();
    trials();
    char last[160] = "the start";
    for (int number = 0; number < steps; ++number)
    {
        char what[160] = "";
        if (number % 37 == 1)
        {
            unsigned w = server.width == WIDTH ? 512 : WIDTH, h = w == WIDTH ? HEIGHT : 384;
            repaint(); /* the seat takes input only for a picture on the screen */
            comp_seat_input(&server, 1, COMP_EV_ABS, COMP_ABS_X, 32767, UINT64_MAX);
            comp_damage_all(&server);
            comp_repaint(&server);
            assert(server.present_pending);
            uint32_t* old = server.frame_pixels;
            uint32_t* pixels = calloc((size_t)w * h, 4);
            assert(pixels && !comp_output_resize(&server, w, h, w * 4, 60000, pixels));
            free(old);
            assert(!server.present_pending && server.repaint_needed);
            comp_seat_input(&server, 1, COMP_EV_SYN, COMP_SYN_REPORT, 0, UINT64_MAX);
            assert(wl_fixed_to_int(server.seat.pointer_x) == (int)w - 1);
            exchange();
            for (int i = 0; i < client_count; ++i)
            {
                random_client_check_output(clients[i], w, h);
            }
            struct comp_surface* surface;
            wl_list_for_each(surface, &server.surfaces, link)
            {
                if (surface->mapped && surface->role == COMP_ROLE_TOPLEVEL && !surface->xdg->maximized)
                {
                    assert(surface->x >= 0 && surface->x < (int)w && surface->y >= 0 && surface->y < (int)h);
                }
                if (surface->layer && surface->layer->configured_once && !surface->layer->resize_deferred
                    && !surface->layer->current.width)
                {
                    const struct comp_layer_state* layer = &surface->layer->current;
                    assert(surface->layer->sent_width == (int)w - layer->margin_left - layer->margin_right);
                }
            }
        }
        step(what, sizeof(what));
        exchange();
        if (*what)
        {
            snprintf(last, sizeof(last), "%s", what);
        }
        if (trace)
        {
            fprintf(report, "step %d: %s\n", number, what);
        }
        for (int i = 0; i < client_count; ++i)
        {
            if (random_client_error(clients[i]))
            {
                fprintf(report, "step %d: client %d lost its connection after %s\n", number, i, last);
                return 1;
            }
        }
        if (below(3) && compare(number, last))
        {
            return 1;
        }
    }
    wl_display_destroy_clients(server.display);
    return 0;
}

int main(int argc, char** argv)
{
    unsigned first = 1, seeds = 40;
    int steps = 800, trace = 0;
    for (int i = 3; i < argc; ++i)
    {
        const long value = i + 1 < argc ? strtol(argv[i + 1], NULL, 10) : 0;
        if (!strcmp(argv[i], "--trace"))
        {
            trace = 1;
        }
        else if (value > 0 && !strcmp(argv[i], "--first"))
        {
            first = (unsigned)value;
            ++i;
        }
        else if (value > 0 && !strcmp(argv[i], "--seeds"))
        {
            seeds = (unsigned)value;
            ++i;
        }
        else if (value > 0 && !strcmp(argv[i], "--steps"))
        {
            steps = (int)value;
            ++i;
        }
        else
        {
            argc = 0;
        }
    }
    if (argc < 3)
    {
        fprintf(stderr, "usage: repaint_tests XKB_ROOT FONT_DIR|- [--first N] [--seeds N] [--steps N] [--trace]\n");
        return 2;
    }
    server.xkb_root = argv[1];
    server.font_dir = strcmp(argv[2], "-") ? argv[2] : "/nonexistent";
    /* The compositor's own lines go to standard output: they are for --trace. */
    report = fdopen(dup(1), "w");
    assert(report);
    setvbuf(report, NULL, _IOLBF, 0);
    comp_tracing = trace;
    if (!trace)
    {
        const int null = open("/dev/null", O_WRONLY | O_CLOEXEC);
        assert(null >= 0 && dup2(null, 1) == 1);
        close(null);
    }
    assert(!comp_seat_keymap_init(&server));
    unsigned failures = 0;
    for (unsigned seed = first; seed < first + seeds; ++seed)
    {
        const pid_t child = fork();
        assert(child >= 0);
        if (!child)
        {
            const int result = run_seed(seed, steps, trace);
            fflush(report);
            _exit(result);
        }
        int status = 0;
        assert(waitpid(child, &status, 0) == child);
        if (status)
        {
            ++failures;
            fprintf(report, "seed %u failed, status 0x%x\n", seed, (unsigned)status);
        }
    }
    fprintf(report, "repaint: %u seeds of %d steps, %u failures\n", seeds, steps, failures);
    comp_seat_keymap_fini(&server);
    return failures != 0;
}
