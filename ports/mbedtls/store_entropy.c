#include <errno.h>
#include <sys/random.h>

#include <mbedtls/entropy.h>

int mbedtls_hardware_poll(void* context, unsigned char* output, size_t size, size_t* written)
{
    (void)context;
    *written = 0;
    while (*written < size)
    {
        ssize_t count = getrandom(output + *written, size - *written, 0);
        if (count < 0 && errno == EINTR)
        {
            continue;
        }
        if (count <= 0)
        {
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
        }
        *written += (size_t)count;
    }
    return 0;
}
