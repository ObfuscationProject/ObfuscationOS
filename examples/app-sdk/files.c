#include <appkit/appkit.h>
#include <gui/appkit.h>
#include <stdlib.h>

int main(int argc, char** argv)
{
    const char* path = argc > 1 ? argv[1] : "/etc/os-release";
    char* data = NULL;
    size_t length;
    int error = ak_read(path, 4096, &data, &length);
    if (!error)
    {
        data[strcspn(data, "\r\n")] = '\0';
    }
    int status = appkit_show("org.example.files", "First line", error ? strerror(error) : data);
    free(data);
    return status || error;
}
