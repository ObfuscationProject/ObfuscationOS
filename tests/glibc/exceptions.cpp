#include <stdio.h>

struct Guard
{
    int& count;

    ~Guard()
    {
        ++count;
    }
};

__attribute__((noinline)) static void unwind(int& count)
{
    Guard g{count};
    throw 42;
}

int main()
{
    int count = 0;
    try
    {
        unwind(count);
    }
    catch (int value)
    {
        if (value == 42 && count == 1)
        {
            puts("GLIBC_PASS exceptions");
            return 0;
        }
    }
    return 1;
}
