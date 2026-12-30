#include "content.h"

#include <fcntl.h>
#include <unistd.h>

#include <stdio.h>

int main(void)
{
    for (size_t i = 0; i < sizeof(about_lines) / sizeof(about_lines[0]); ++i)
    {
        puts(about_lines[i]);
    }
    int fd = open("/etc/os-release", O_RDONLY);
    if (fd < 0)
    {
        perror("os-release");
        return 1;
    }
    char buffer[256];
    ssize_t count;
    while ((count = read(fd, buffer, sizeof(buffer))) > 0)
    {
        if (write(1, buffer, (size_t)count) != count)
        {
            close(fd);
            return 1;
        }
    }
    close(fd);
    return count < 0 ? 1 : 0;
}
