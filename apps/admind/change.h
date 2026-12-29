#ifndef OK_ADMIN_CHANGE_H
#define OK_ADMIN_CHANGE_H

#include "protocol.h"

/* One password request by the kernel peer. NULL on success, else an ERROR code. */
const char* ad_change(uint32_t uid, struct ad_message* request);

#endif
