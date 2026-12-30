#include "commands.h"

#include <stdio.h>
#include <string.h>

long ok_syscall1(long number, long argument)
{
    (void)number;
    (void)argument;
    return 42;
}

long ok_syscall_ret(long value)
{
    return value;
}

int main(int argc, char** argv)
{
    /* The native stdio writes at once and has no buffer to flush at the end. */
    setvbuf(stdout, NULL, _IONBF, 0);
    const struct command_entry* command = argc > 1 ? find_command(argv[1]) : NULL;
    return command ? command->run(argc - 1, argv + 1) : 99;
}
