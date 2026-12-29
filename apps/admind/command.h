#ifndef OK_ADMIN_COMMAND_H
#define OK_ADMIN_COMMAND_H

/* Replace this process, already the administrator's, with the command, or
 * with a shell when there is none. Returns the exit status of a shell that
 * cannot start it (126 or 127), after a message on the standard error. */
int ad_execute(char* const* arguments, const char* term);

#endif
