#pragma once

#include <sys/wait.h>

// The guest enforces W^X. Run a linked image so musl also gets normal startup.
static int run_image(TCCState* compiler, char** args)
{
    const char* base = getenv("TMPDIR");
    char directory[4096], image[4096];
    int size = snprintf(directory, sizeof(directory), "%s/tcc-XXXXXX", base && *base ? base : "/tmp");
    if (size < 0 || (size_t)size + sizeof("/run") > sizeof(image) || !mkdtemp(directory))
    {
        tcc_error("cannot create private run directory");
    }
    snprintf(image, sizeof(image), "%s/run", directory);
    int result = 1;
    if (!tcc_output_file(compiler, image))
    {
        pid_t child = fork();
        if (child == 0)
        {
            execv(image, args);
            perror("tcc: exec");
            _exit(126);
        }
        if (child > 0)
        {
            int status;
            pid_t done;
            do
            {
                done = waitpid(child, &status, 0);
            } while (done == -1 && errno == EINTR);
            if (done == child)
            {
                result = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            }
            else
            {
                perror("tcc: waitpid");
            }
        }
        else
        {
            perror("tcc: fork");
        }
    }
    unlink(image);
    rmdir(directory);
    return result;
}
