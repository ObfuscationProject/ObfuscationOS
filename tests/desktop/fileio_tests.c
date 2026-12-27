/* Real files at the whole-document boundary. */
#include "gui.h"

#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include <assert.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    char name[] = "document-XXXXXX";
    int fd = mkstemp(name);
    assert(fd >= 0);
    const size_t limit = 1u << 20;
    size_t length;
    char* data;
    assert(!gui_read_file(name, 0, &data, &length) && !length && !data[0]);
    free(data);
    assert(!ftruncate(fd, limit));
    assert(!gui_read_file(name, limit, &data, &length) && length == limit && !data[length]);
    free(data);
    assert(!ftruncate(fd, limit + 1));
    assert(gui_read_file(name, limit, &data, &length) == EFBIG);
    assert(pwrite(fd, "tail", 4, limit - 3) == 4);
    assert(!gui_read_tail(name, 4, &data, &length, 0) && length == 4 && !memcmp(data, "tail", 4));
    free(data);
    close(fd);
    unlink(name);
    assert(gui_read_file("/dev/null", limit, &data, &length) == EINVAL);
    assert(!mkfifo(name, 0600));
    alarm(3);
    assert(gui_read_file(name, limit, &data, &length) == EINVAL);
    alarm(0);
    unlink(name);
    return 0;
}
