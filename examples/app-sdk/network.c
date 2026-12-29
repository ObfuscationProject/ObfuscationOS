/* A single exchange with a UDP echo service on the local machine. */
#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gui/appkit.h>
#include <string.h>

struct client
{
    ak_app* app;
    ak_view *button, *status;
};

static int request(void* user)
{
    (void)user;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
    {
        return errno;
    }
    struct sockaddr_in server =
        {.sin_family = AF_INET, .sin_port = htons(7070), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    const char message[] = "Hello";
    char reply[32];
    struct pollfd wait = {.fd = fd, .events = POLLIN};
    int error = 0;
    if (connect(fd, (struct sockaddr*)&server, sizeof(server)) < 0 || send(fd, message, sizeof(message) - 1, 0) < 0)
    {
        error = errno;
    }
    else if (poll(&wait, 1, 2000) <= 0)
    {
        error = ETIMEDOUT;
    }
    else if (
        recv(fd, reply, sizeof(reply), MSG_DONTWAIT) != (ssize_t)sizeof(message) - 1
        || memcmp(reply, message, sizeof(message) - 1)
    )
    {
        error = EIO;
    }
    close(fd);
    return error;
}

static void complete(ak_app* app, int result, void* user)
{
    (void)app;
    struct client* client = user;
    ak_set_text(client->status, result ? "No echo from localhost:7070" : "Received Hello");
    ak_enable(client->button, 1);
    ak_focus(client->button);
}

static void start(ak_view* sender, int value, void* user)
{
    (void)value;
    struct client* client = user;
    ak_enable(sender, 0);
    ak_set_text(client->status, "Waiting for an echo...");
    int error = ak_background(client->app, request, complete, user);
    if (error)
    {
        complete(client->app, error, user);
    }
}

int main(void)
{
    struct client client = {0};
    int error = ak_create(&client.app, "org.example.network", NULL);
    if (!error)
    {
        error = ak_add(
            client.app,
            AK_LABEL,
            (ak_rect){16, 16, 300, 32},
            "UDP echo on localhost:7070",
            NULL,
            NULL,
            &client.status
        );
    }
    if (!error)
    {
        error = ak_add(client.app, AK_BUTTON, (ak_rect){16, 64, 156, 32}, "Send Hello", start, &client, &client.button);
    }
    if (!error)
    {
        error = ak_run(client.app, "Network", 332, 112);
    }
    ak_destroy(client.app);
    return !!error;
}
