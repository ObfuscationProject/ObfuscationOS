#pragma once

#include <stdint.h>

// musl has SYS_capget but omits the optional Linux capability records.
#define _LINUX_CAPABILITY_VERSION_3 0x20080522U

struct __user_cap_header_struct
{
    uint32_t version;
    int32_t pid;
};

// htop allocates just one record. Version 3 writes two sets of three words.
struct __user_cap_data_struct
{
    uint32_t effective;
    uint32_t permitted;
    uint32_t inheritable;
    uint32_t high[3];
};
