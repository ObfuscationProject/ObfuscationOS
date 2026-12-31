/* Real files at the whole-document boundary. */
#include "gui.h"

#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static size_t largest;
void* __real_realloc(void*, size_t);

void* __wrap_realloc(void* old, size_t bytes)
{
    if (bytes > largest)
    {
        largest = bytes;
    }
    return __real_realloc(old, bytes);
}

static void linked_document(void)
{
    assert(!mkdir("sub", 0700));
    assert(!gui_durable_create("note", "old", 3));
    assert(!symlink("../note", "sub/document"));
    assert(!symlink("sub/document", "link"));
    gui_document* doc = NULL;
    char* data;
    size_t length;
    assert(!gui_document_open(&doc, "link", 32, &data, &length) && !strcmp(data, "old"));
    free(data);
    assert(!gui_document_save(doc, "link", "new", 3));
    assert(!gui_document_save(doc, "link", "again", 5));
    struct stat status;
    assert(!lstat("link", &status) && S_ISLNK(status.st_mode));
    assert(!lstat("sub/document", &status) && S_ISLNK(status.st_mode));
    assert(!gui_read_file("note", 32, &data, &length) && !strcmp(data, "again"));
    free(data);
    assert(!gui_document_changed(doc, "link"));
    assert(!truncate("note", 2) && gui_document_changed(doc, "link"));
    assert(gui_document_save(doc, "link", "lost", 4) == ESTALE);
    gui_document_close(doc);
    assert(!gui_document_open(&doc, "link", 32, &data, &length));
    free(data);
    assert(!chmod(".", 0700));
    assert(!link("note", "other"));
    assert(!gui_document_save(doc, "link", "longer", 6));
    assert(!gui_read_file("other", 32, &data, &length) && !strcmp(data, "longer"));
    free(data);
    assert(!gui_document_save(doc, "link", "ok", 2));
    assert(!gui_document_changed(doc, "link"));
    assert(!chmod(".", 0770));
    assert(gui_document_save(doc, "link", "lost", 4) == EMLINK);
    assert(!chmod(".", 0700));
    assert(!gui_read_file("other", 32, &data, &length) && !strcmp(data, "ok"));
    free(data);
    assert(!stat("note", &status) && status.st_nlink == 2);
    assert(!unlink("link") && !symlink("other", "link"));
    assert(gui_document_save(doc, "link", "lost", 4) == ESTALE);
    assert(!unlink("link") && !symlink("note", "link"));
    assert(!gui_durable_write("note", "changed", 7));
    assert(gui_document_save(doc, "link", "lost", 4) == ESTALE);
    gui_document_close(doc);
    doc = NULL;
    assert(!unlink("note"));
    assert(gui_document_open(&doc, "link", 32, &data, &length) == ENOLINK && !doc);
    assert(!unlink("link") && !symlink("link", "link"));
    assert(gui_document_open(&doc, "link", 32, &data, &length) == ELOOP && !doc);
    assert(gui_document_open(&doc, "note", 32, &data, &length) == ENOENT && doc);
    assert(!gui_durable_create("note", "busy", 4));
    assert(gui_document_save(doc, "note", "lost", 4) == ESTALE);
    gui_document_close(doc);
    assert(!unlink("note") && !unlink("other") && !unlink("link") && !unlink("sub/document") && !rmdir("sub"));
}

int main(void)
{
    assert(!mkdir("linked-documents", 0700) && !chdir("linked-documents"));
    linked_document();
    assert(!chdir("..") && !rmdir("linked-documents"));
    char name[] = "document-XXXXXX";
    int fd = mkstemp(name);
    assert(fd >= 0);
    const size_t limit = 1u << 20;
    size_t length;
    char* data;
    assert(!gui_read_file(name, 0, &data, &length) && !length && !data[0]);
    free(data);
    largest = 0;
    assert(!ftruncate(fd, 8192));
    assert(!gui_read_file(name, limit, &data, &length) && length == 8192);
    assert(largest >= length && largest <= length + 2);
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
