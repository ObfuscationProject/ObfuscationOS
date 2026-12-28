#ifndef OK_SESSIOND_LAUNCH_H
#define OK_SESSIOND_LAUNCH_H

/* Private to the files that start a session's processes. */
#include "sessiond.h"

/* "/run/user/UID" */
enum
{
    PR_RUNTIME_PATH = 24
};

void pr_runtime_path(char out[PR_RUNTIME_PATH], uint32_t uid);

/* A new member of the job, leading its own kernel session as uid.
 * Optional exec_fd receives a nonblocking channel, see pr_start(). */
pid_t pr_spawn(const struct pr_launch* launch, int job, int* exec_fd);

#endif
