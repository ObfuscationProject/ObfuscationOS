#define _GNU_SOURCE
#include <assert.h>
#define main sessionctl_main
#include "../apps/sessionctl/main.c"
#undef main

int st_clock(uint64_t* now)
{
    *now = 100;
    return 0;
}

int st_connect_to(const char* path)
{
    assert(!strcmp(path, SS_PATH));
    return 101;
}

int st_send_all(int fd, const char* line, size_t size, uint64_t deadline)
{
    assert(fd == 101 && size && strstr(line, "STATE") && deadline > 5100);
    return 0;
}

int st_read_line(int fd, char* buffer, size_t* used, char* line, uint64_t deadline)
{
    (void)buffer;
    (void)used;
    assert(fd == 101 && deadline > 5100);
    strcpy(line, "OKSESS1 STATE accounts=ready greeter=1 active=0\n");
    return (int)strlen(line);
}

int main(void)
{
    assert(!exchange(&(struct ss_message){.kind = SS_STATE}, 0, 0));
}
