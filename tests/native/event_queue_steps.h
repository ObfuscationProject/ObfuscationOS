/*
 * The kernel's event queue (/dev/events, lib/eq/eq.h) from both personalities.
 * Part of module_files_probe.c, whose seams and reports it uses. The queue's
 * own guest test is the kernel's tests/linux/event_queue.c. This one checks the
 * calls of okcrt and of lib/eq, and the sleep of a native program.
 */
#include "../../lib/eq/eq.h"

/* One answer to `id` with this result, or the step fails. */
static void queue_answer(int queue, uint64_t id, int64_t result, const char* step)
{
    _Alignas(8) struct eq_result answer = {0};
    const int count = eq_enter(queue, NULL, 0, &answer, 1, UINT64_MAX);
    expect(
        F_EVENTS,
        count >= 0 && (count & EQ_COUNT) == 1 && answer.id == id && answer.user_data == ~id && answer.result == result,
        step,
        count == 1 ? (long)answer.result : count
    );
}

static uint64_t queue_post(int queue, int fd, unsigned opcode, uint32_t events, void* data, uint32_t size)
{
    static uint64_t last;
    _Alignas(8) struct eq_op op = {0};
    op.id = ++last;
    op.user_data = ~op.id;
    op.addr = (uint64_t)(uintptr_t)data;
    op.len = size;
    op.aux = events;
    op.fd = fd;
    op.op = (uint16_t)opcode;
    expect(F_EVENTS, eq_enter(queue, &op, 1, NULL, 0, 0) >= 0, "events-submit", (long)opcode);
    return op.id;
}

/* A TCP listener on the loopback address, or a connection to it. */
static int queue_stream(int listener)
{
#ifdef OK_MODULE_FILES_NATIVE
    struct ok_sockaddr_in name = {.family = OK_AF_INET, .port_be = {0xb3, 0xaf}, .address = {127, 0, 0, 1}};
    const struct ok_sockaddr_un* address = (const struct ok_sockaddr_un*)(const void*)&name;
    const int fd = ok_socket(OK_AF_INET, OK_SOCK_STREAM, 0);
    const int failure = fd < 0     ? fd
                        : listener ? ok_bind(fd, address, sizeof name) || ok_listen(fd, 4)
                                   : ok_connect(fd, address, sizeof name);
#else
    struct sockaddr_in name = {.sin_family = AF_INET, .sin_port = htons(0xb3af)};
    name.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const struct sockaddr* address = (const struct sockaddr*)&name;
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    const int failure = fd < 0     ? fd
                        : listener ? bind(fd, address, sizeof name) || listen(fd, 4)
                                   : connect(fd, address, sizeof name);
#endif
    expect(F_EVENTS, !failure, listener ? "events-listen" : "events-connect", fd);
    return fd;
}

static void step_events(void)
{
    _Alignas(8) struct eq_result answer = {0};
    int pair[2] = {-1, -1};
    char byte = 0;
    const int queue = eq_open(8);
    if (!expect(F_EVENTS, queue >= 0, "events-open", queue)
        || !expect(F_EVENTS, pair_create(pair) == 0, "events-pair", 0))
    {
        return;
    }
    /* A kick from outside the sleep, and an empty poll. */
    expect(F_EVENTS, eq_enter(queue, NULL, 0, &answer, 1, 0) == 0, "events-empty", 0);
    expect(F_EVENTS, eq_kick(queue) == 0, "events-kick", 0);
    expect(F_EVENTS, eq_enter(queue, NULL, 0, &answer, 1, UINT64_MAX) == EQ_KICKED, "events-kicked", 0);
    /* The reader sleeps until another process writes. */
    uint64_t id = queue_post(queue, pair[0], EQ_WATCH, EQ_IN, NULL, 0);
    const pid_t child = fork();
    if (!child)
    {
        sleep_ms(30);
        exit(write(pair[1], "q", 1) == 1 ? 0 : 1);
    }
    expect(F_EVENTS, child > 0, "events-fork", child);
    if (child > 0)
    {
        queue_answer(queue, id, EQ_IN, "events-watch");
        expect(F_EVENTS, reaped_with(child, 0), "events-child", 0);
    }
    /* No transfers for UNIX sockets, and the error's own number. */
    id = queue_post(queue, pair[0], EQ_RECV, 0, &byte, 1);
    queue_answer(queue, id, -OK_EOPNOTSUPP, "events-unsupported");
    expect(F_EVENTS, eq_errno(-OK_EOPNOTSUPP) == EOPNOTSUPP, "events-errno", eq_errno(-OK_EOPNOTSUPP));
    /* Streams: accept, a receive that waits, its send. */
    const int listener = queue_stream(1);
    id = queue_post(queue, listener, EQ_ACCEPT, 0, NULL, 0);
    const int client = queue_stream(0);
    const int count = eq_enter(queue, NULL, 0, &answer, 1, UINT64_MAX);
    const int peer = (int)answer.result;
    if (expect(F_EVENTS, count > 0 && (count & EQ_COUNT) == 1 && answer.id == id && peer >= 0, "events-accept", peer))
    {
        const uint64_t receive = queue_post(queue, peer, EQ_RECV, 0, &byte, 1);
        id = queue_post(queue, client, EQ_SEND, 0, "s", 1);
        queue_answer(queue, id, 1, "events-send");
        queue_answer(queue, receive, 1, "events-receive");
        expect(F_EVENTS, byte == 's', "events-byte", byte);
        close(peer);
    }
    close(client);
    /* Cancelled and shut down. */
    id = queue_post(queue, listener, EQ_ACCEPT, 0, NULL, 0);
    expect(F_EVENTS, eq_cancel(queue, id) == 0, "events-cancel", 0);
    queue_answer(queue, id, -OK_ECANCELED, "events-cancelled");
    close(listener);
    expect(F_EVENTS, eq_shutdown(queue) == 0, "events-shutdown", 0);
    expect(F_EVENTS, eq_enter(queue, NULL, 0, &answer, 1, UINT64_MAX) == EQ_END, "events-end", 0);
    expect(F_EVENTS, close(queue) == 0 && close(pair[0]) == 0 && close(pair[1]) == 0, "events-close", 0);
}
