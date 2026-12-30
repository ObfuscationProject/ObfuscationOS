#include "kit_internal.h"

#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void ak_set_notifier(ak_app* app, ak_notifier notify, void* user)
{
    app->notify = notify;
    app->notifier = user;
}

int ak_notify(ak_app* app, const char* message)
{
    if (!app || !message)
    {
        return EINVAL;
    }
    return app->notify ? app->notify(app->notifier, app->id, message) : ENOTSUP;
}

int ak_read(const char* path, size_t limit, char** data, size_t* length)
{
    if (!path || !data || !length || limit > SIZE_MAX / 2)
    {
        return EINVAL;
    }
    return gui_read_regular(path, limit, data, length);
}

int ak_write(const char* path, const void* data, size_t length)
{
    if (!path || (!data && length))
    {
        return EINVAL;
    }
    return gui_durable_write(path, data, length);
}

int kit_name(const char* name)
{
    if (!name || !*name || *name == '.' || strlen(name) > 31)
    {
        return 0;
    }
    return name[strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")] == 0;
}

static int directory(const char* path, int create)
{
    struct stat st;
    if (create)
    {
        if (!mkdir(path, 0700))
        {
            return gui_sync_parent(path);
        }
        if (errno != EEXIST)
        {
            return errno;
        }
    }
    if (lstat(path, &st))
    {
        return errno;
    }
    return S_ISDIR(st.st_mode) && st.st_uid == geteuid() ? 0 : EACCES;
}

static int setting(const ak_app* app, const char* key, int create, char path[512])
{
    if (!app || !kit_name(key))
    {
        return EINVAL;
    }
    const char* home = getenv("HOME");
    if (!home || home[0] != '/')
    {
        return ENOENT;
    }
    int n = snprintf(path, 512, "%s/.config", home);
    if (n < 0 || n > 512 - 65)
    {
        return ENAMETOOLONG;
    }
    int error = directory(path, create);
    if (error)
    {
        return error;
    }
    strcpy(path + n, "/");
    strcat(path, app->id);
    error = directory(path, create);
    if (error)
    {
        return error;
    }
    strcat(path, "/");
    strcat(path, key);
    return 0;
}

int ak_load(const ak_app* app, const char* key, char** value)
{
    char path[512];
    size_t length;
    int error = setting(app, key, 0, path);
    return error ? error : ak_read(path, GUI_ENTRY_LIMIT, value, &length);
}

int ak_save(const ak_app* app, const char* key, const char* value)
{
    if (!value)
    {
        return EINVAL;
    }
    if (strlen(value) > GUI_ENTRY_LIMIT)
    {
        return EFBIG;
    }
    char path[512];
    int error = setting(app, key, 1, path);
    if (error)
    {
        return error;
    }
    gui_document* doc = NULL;
    char* previous = NULL;
    size_t length;
    error = gui_document_open_private(&doc, path, GUI_ENTRY_LIMIT, &previous, &length);
    free(previous);
    if (!error || (error == ENOENT && doc))
    {
        error = gui_document_save(doc, path, value, strlen(value));
    }
    gui_document_close(doc);
    return error;
}
