#pragma once
#include <stdint.h>

// musl omits the Linux UDP error queue layout used by libuv.
struct sock_extended_err
{
    uint32_t ee_errno;
    unsigned char detail[12];
};

#define SO_EE_OFFENDER(error) ((struct sockaddr*)((error) + 1))
