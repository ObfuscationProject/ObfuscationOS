#include <errno.h>
#include <sys/random.h>

#include <stddef.h>

int mbedtls_hardware_poll(void*, unsigned char*, size_t, size_t*);
static int calls;

ssize_t model_random(void* out, size_t size, unsigned flags)
{
    if (flags || !size)
    {
        return -1;
    }
    switch (++calls)
    {
        case 1:
            errno = EINTR;
            return -1;
        case 2:
        case 3:
            *(unsigned char*)out = (unsigned char)calls;
            return 1;
        case 4:
            return 0;
        default:
            errno = EIO;
            return -1;
    }
}

int main(void)
{
    unsigned char bytes[2] = {0};
    size_t n = 9;
    if (mbedtls_hardware_poll(NULL, bytes, 2, &n) || n != 2 || bytes[0] != 2 || bytes[1] != 3)
    {
        return 1;
    }
    if (!mbedtls_hardware_poll(NULL, bytes, 2, &n) || n)
    {
        return 2;
    }
    if (!mbedtls_hardware_poll(NULL, bytes, 2, &n) || n)
    {
        return 3;
    }
    return 0;
}
