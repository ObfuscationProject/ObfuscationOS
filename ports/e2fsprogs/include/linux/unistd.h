/* musl ships no Linux UAPI headers; e2fsprogs includes this one only for
 * the syscall numbers, which <sys/syscall.h> provides. */
#include <sys/syscall.h>
