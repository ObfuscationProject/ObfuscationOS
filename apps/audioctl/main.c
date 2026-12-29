#include "../../lib/audio/audio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char** argv)
{
    enum audio_action action = AUDIO_GET;
    const char* program = NULL;
    int value = 0;
    if (argc == 2 && !strcmp(argv[1], "test"))
    {
        action = AUDIO_TEST;
    }
    else if (argc == 3 && !strcmp(argv[1], "notices"))
    {
        action = AUDIO_NOTICES;
        if (!strcmp(argv[2], "on"))
        {
            value = 1;
        }
        else if (strcmp(argv[2], "off"))
        {
            goto usage;
        }
    }
    else if (argc == 2 || argc == 3)
    {
        if (argc == 3)
        {
            program = argv[2];
        }
        if (!strcmp(argv[1], "mute") || !strcmp(argv[1], "unmute"))
        {
            action = AUDIO_MUTE;
            value = !strcmp(argv[1], "mute");
        }
        else
        {
            char* end;
            long n = strtol(argv[1], &end, 10);
            if (end == argv[1] || *end || n < 0 || n > 100)
            {
                goto usage;
            }
            action = AUDIO_VOLUME;
            value = (int)n;
        }
    }
    else if (argc != 1)
    {
        goto usage;
    }
    struct audio_state state;
    if (audio_control(action, program, value, &state))
    {
        perror("audioctl");
        return 1;
    }
    printf(
        "master %d%% %s, notices %s, missed refills %u\n",
        state.master.volume,
        state.master.muted ? "muted" : "on",
        state.notices ? "on" : "off",
        (unsigned)state.missed
    );
    for (unsigned i = 0; i < state.count; i++)
    {
        const struct audio_level* l = &state.programs[i];
        printf("%s %d%% %s\n", l->name, l->volume, l->muted ? "muted" : "on");
    }
    return 0;
usage:
    fputs("usage: audioctl [test | notices on|off | 0..100|mute|unmute [PROGRAM]]\n", stderr);
    return 2;
}
