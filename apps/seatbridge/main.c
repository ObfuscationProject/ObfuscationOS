/*
 * seatbridge: holds the seat0 lease for a Linux-personality compositor.
 *
 *   seatbridge [--display NAME] [--mode WxH] -- PROGRAM [ARGS...]
 *
 * PROGRAM (normally /bin/compositor) starts with the bridge socket as
 * descriptor 3 and the environment of the bridge. See bridge.c for the loop
 * and protocol.h for the records and why the bridge exists.
 */
#include "bridge.h"

int main(int argc, char **argv, char **envp)
{
    struct bridge_options options;
    if (bridge_parse(argc, argv, &options) != 0)
        return 2;
    options.child_envp = envp;
    return bridge_run(&options);
}
