/* Real files at the whole-document boundary. */
#include "gui.h"

#include <errno.h>
#include <unistd.h>

#include <assert.h>
#include <stdlib.h>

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
    close(fd);
    unlink(name);
    return 0;
}
