/* Run a worker directly so faults can be checked before any display request. */
#define main sessiond_main
#include "../../apps/sessiond/main.c"
#undef main
#include <assert.h>

static int run_worker(enum ss_kind kind, const char* name, const char* password)
{
    int fd;
    struct ac_result result;
    pid_t pid = ac_start(kind, name, (const unsigned char*)password, strlen(password), &fd);
    assert(pid > 0 && waitpid(pid, NULL, 0) == pid);
    assert(read(fd, &result, sizeof(result)) == sizeof(result));
    close(fd);
    return result.verdict;
}

int main(int argc, char** argv, char** env)
{
    if (argc == 1)
    {
        return sessiond_main(argc, argv, env);
    }
    assert(argc == 4);
    int verdict = run_worker(!strcmp(argv[1], "enroll") ? SS_ENROLL : SS_AUTHENTICATE, argv[2], argv[3]);
    return verdict == AC_GRANTED ? 0 : verdict == AC_FAILED ? 1 : 2;
}
