/* A shared object loaded with dlopen: constructor, dynamic TLS, symbols. */
static int constructed;
__thread int dlprobe_tls = 7;

__attribute__((constructor)) static void dlprobe_init(void)
{
    constructed = 1;
}

int dlprobe_value(int x)
{
    return constructed ? x * 3 + ++dlprobe_tls : -1;
}

int *dlprobe_tls_address(void)
{
    return &dlprobe_tls;
}
