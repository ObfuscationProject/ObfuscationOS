/* Work in a private empty directory. No host timezone data is required. */
#define _GNU_SOURCE
#include "../apps/gui/local_clock.h"
#include "../apps/setupd/first.h"

#include <sys/wait.h>
#include <time.h>

#include <assert.h>
#include <stdlib.h>

static int directory;

static int model_sync(int fd)
{
    return fd < 0;
}

static int full(int fd)
{
    (void)fd;
    errno = ENOSPC;
    return -1;
}

static int saved_step(void)
{
    char text[9] = {0};
    int fd = openat(directory, "settings.conf", O_RDONLY | O_CLOEXEC);
    assert(fd >= 0 && read(fd, text, 9) == 9 && !memcmp(text, "# setup ", 8) && !close(fd));
    return text[8] - '0';
}

static void save(int city, int minutes)
{
    struct ts_zone choice = {city, minutes};
    assert(!ts_zone_save(directory, ".new", choice, model_sync));
    char rule[TS_ZONE_SIZE];
    struct ts_zone actual = ts_zone_read(rule);
    assert(actual.city == city && actual.minutes == minutes);
    if (city >= 0)
    {
        assert(!strcmp(rule, ts_cities[city].rule));
    }
}

static struct gui_clock display;

static void check(time_t epoch, int minutes, int dst)
{
    struct tm local;
    assert(gui_local_time(&display, epoch, &local));
    assert(local.tm_gmtoff == minutes * 60 && local.tm_isdst == dst && local.tm_sec == epoch % 60);
}

static void stock(time_t epoch, int minutes, int dst)
{
    struct tm local;
    assert(localtime_r(&epoch, &local));
    assert(local.tm_gmtoff == minutes * 60 && local.tm_isdst == dst);
    assert(mktime(&local) == epoch);
}

static void file(const char* name, const char* bytes)
{
    FILE* stream = fopen(name, "w");
    assert(stream && fputs(bytes, stream) >= 0 && !fclose(stream));
}

static long offset(time_t epoch)
{
    struct tm local;
    assert(localtime_r(&epoch, &local));
    return local.tm_gmtoff;
}

static void catalogue(void)
{
    for (int i = 0; i < TS_CITY_COUNT; ++i)
    {
        char checkpoint[] = "# setup 411020\n";
        checkpoint[11] = ts_city_codes[i];
        assert(ts_checkpoint_zone(checkpoint, 15) == i);
        unsigned char bytes[TS_ZONE_SIZE];
        size_t size = ts_zone_encode((struct ts_zone){i, 0}, bytes);
        struct ts_zone actual;
        assert(size && !ts_zone_decode(bytes, size, &actual) && actual.city == i);
        /* Force a fresh lookup between cities, just as a new process
         * would do. Compare libc with the independent TZif parser. */
        save(i, 0);
        assert(!setenv("TZ", "UTC0", 1));
        tzset();
        assert(!setenv("TZ", getenv("TEST_LOCALTIME"), 1));
        tzset();
        long january = offset(1767225600), july = offset(1782864000);
        assert(!unsetenv("TZ"));
        assert(size <= 255 && putchar((int)size) != EOF && fwrite(bytes, 1, size, stdout) == size);
        assert(printf("%ld %ld\n", january, july) > 0);
        for (size_t k = 0; k < size; ++k)
        {
            struct ts_zone ignored;
            assert(ts_zone_decode(bytes, k, &ignored));
            bytes[k] ^= 1;
            if (!ts_zone_decode(bytes, size, &ignored))
            {
                /* Another valid city code can share this rule. */
                assert(
                    ignored.city != i && ignored.city >= 0 && !strcmp(ts_cities[i].rule, ts_cities[ignored.city].rule)
                );
            }
            bytes[k] ^= 1;
        }
    }
    assert(ts_checkpoint_zone("# setup 411!20\n", 15) < 0);
    assert(ts_checkpoint_zone("# setup 491120\n", 15) < 0);
    assert(ts_checkpoint_zone("# setup 411120", 14) < 0);
}

int main(int argc, char** argv)
{
    const time_t spring = 1774746000, autumn = 1792890000;
    if (argc > 1)
    {
        if (!strcmp(argv[1], "missing"))
        {
            stock(spring, 0, 0);
        }
        else if (!strcmp(argv[1], "fixed"))
        {
            stock(spring, 345, 0);
        }
        else if (!strcmp(argv[1], "london"))
        {
            stock(spring - 1, 0, 0);
            stock(spring, 60, 1);
            stock(autumn - 1, 60, 1);
            stock(autumn, 0, 0);
        }
        else
        {
            assert(!strcmp(argv[1], "new") && !getenv("TZ"));
            check(spring, 60, 1);
        }
        return 0;
    }
    assert(!unsetenv("TZ"));
    directory = open(TS_ZONE_DIR, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    assert(directory >= 0 && access("localtime", F_OK) < 0);
    assert(!ts_zone_migrate(directory, model_sync));
    check(spring, 0, 0);
    file(TS_ZONE_DIR "/settings.conf", "# setup 411!20\n");
    assert(!ts_zone_migrate(directory, model_sync) && access("localtime", F_OK) < 0);
    file(TS_ZONE_DIR "/settings.conf", "# setup 411120\n");
    check(spring + 60, 0, 0);
    assert(!unlink("localtime") && !symlink("../run/timed.zone", "localtime"));
    assert(!ts_zone_migrate(directory, model_sync));
    char target[32] = {0};
    assert(readlink("localtime", target, sizeof(target)) == 15 && !strcmp(target, "okgui/localtime"));
    /* A polling clock does no I/O for additional ticks in this minute. */
    check(spring + 61, 0, 0);
    check(spring + 120, 480, 0);
    file(TS_ZONE_DIR "/settings.conf", "# setup 411220\n");
    assert(!unlink("localtime"));
    assert(!ts_zone_migrate(directory, model_sync));
    assert(!access("localtime", F_OK));
    display.valid = 0;
    check(spring + 120, 480, 0);
    file(TS_ZONE_PATH, "TZif2");
    assert(!ts_zone_migrate(directory, model_sync));
    check(spring + 180, 0, 0);
    catalogue();
    assert(!fflush(stdout));
    struct setup_request request = {.magic = "OKS1", .kind = SETUP_LIVE_ZONE, .zone = 53}, parsed;
    assert(setup_parse(&request, sizeof(request), &parsed) && parsed.zone == 53);
    assert(setup_allowed(1000, 1, request.kind) && !setup_allowed(1000, 0, request.kind));
    request.step = 3;
    assert(!setup_parse(&request, sizeof(request), &parsed));
    request.kind = SETUP_PREFS;
    assert(setup_parse(&request, sizeof(request), &parsed));
    assert(setup_save(directory, &parsed, model_sync) == SAVED);
    parsed.step = 2;
    assert(setup_save(directory, &parsed, full) == SAVE_FAILED && saved_step() == 3);
    assert(faccessat(directory, ".setup", F_OK, 0) < 0 && errno == ENOENT);
    assert(!strcmp(ts_cities[53].en, "Sydney"));
    /* The last step must not count as saved before the choice to skip the
     * network is: without the marker netd would go online later. */
    parsed.step = 4;
    parsed.network = 0;
    assert(!mkdirat(directory, "offline", 0755));
    assert(setup_save(directory, &parsed, model_sync) == SAVE_FAILED && saved_step() == 3);
    assert(!unlinkat(directory, "offline", AT_REMOVEDIR));
    assert(setup_save(directory, &parsed, model_sync) == SAVED && saved_step() == 4);
    assert(!faccessat(directory, "offline", F_OK, 0));
    parsed.network = 1;
    assert(setup_save(directory, &parsed, model_sync) == SAVED && faccessat(directory, "offline", F_OK, 0));
    check(1767225600, 660, 1);
    check(1782864000, 600, 0);
    request.zone = TS_CITY_COUNT;
    assert(!setup_parse(&request, sizeof(request), &parsed));
    check(1782864000, 600, 0);
    save(-1, -210);
    check(spring, -210, 0);
    save(3, 0);
    check(spring - 1, 0, 0);
    check(spring, 60, 1);
    check(autumn - 1, 60, 1);
    check(autumn, 0, 0);
    pid_t fresh = fork();
    assert(fresh >= 0);
    if (!fresh)
    {
        execl(argv[0], argv[0], "new", (char*)NULL);
        _exit(127);
    }
    int status;
    assert(waitpid(fresh, &status, 0) == fresh && status == 0);

    /* Two independent shell environments. One follows the system, the
     * other has an explicit override equal to the initial system zone. */
    assert(!rename(TS_ZONE_PATH, "london"));
    save(2, 0);
    check(spring, 540, 0);
    int ready[2], changed[2];
    assert(!pipe(ready) && !pipe(changed));
    pid_t child = fork();
    assert(child >= 0);
    char byte;
    if (!child)
    {
        close(ready[0]);
        close(changed[1]);
        assert(!setenv("USER", "bob", 1) && !setenv("TZ", "JST-9", 1));
        tzset();
        check(spring, 540, 0);
        assert(write(ready[1], "r", 1) == 1 && read(changed[0], &byte, 1) == 1);
        check(spring, 540, 0);
        assert(!strcmp(getenv("TZ"), "JST-9"));
        assert(!setenv("TZ", "", 1));
        check(spring + 60, 0, 0);
        assert(getenv("TZ") && !*getenv("TZ"));
        assert(!unsetenv("TZ"));
        check(spring + 60, 345, 0);
        _exit(0);
    }
    close(ready[1]);
    close(changed[0]);
    assert(!setenv("USER", "alice", 1));
    assert(read(ready[0], &byte, 1) == 1);
    save(-1, 345);
    /* Simulate the desktop watch interrupting the same minute. */
    display.valid = 0;
    check(spring, 345, 0);
    assert(!getenv("TZ"));
    assert(write(changed[1], "c", 1) == 1);
    assert(waitpid(child, &status, 0) == child && status == 0);
    close(ready[0]);
    close(changed[1]);
    assert(!unlink("localtime") && !symlink("private", "localtime"));
    assert(!ts_zone_migrate(directory, model_sync));
    assert(readlink("localtime", target, sizeof(target)) == 7 && !memcmp(target, "private", 7));
    assert(!unlink("localtime") && !symlink("okgui/localtime", "localtime"));
    close(directory);
    return 0;
}
