#include <ok/syscall.h>

#include <errno.h>

#include <stdio.h>

int main(int argc, char** argv)
{
    int rc = 0;
    if (argc < 2)
    {
        printf("usage: kmodload MODULE.okmod...\n");
        return 2;
    }
    for (int i = 1; i < argc; ++i)
    {
        if (ok_syscall_ret(ok_syscall1(OK_SYS_LOAD_MODULE, (long)argv[i])) < 0)
        {
            printf("kmodload: failed to load %s: errno=%d\n", argv[i], errno);
            rc = 1;
        }
        else
        {
            printf("kmodload: loaded %s\n", argv[i]);
        }
    }
    return rc;
}
