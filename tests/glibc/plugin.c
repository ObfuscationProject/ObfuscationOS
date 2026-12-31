static _Thread_local int value = 40;

__attribute__((constructor)) static void initialize(void)
{
    ++value;
}

int increment(void)
{
    return ++value;
}
