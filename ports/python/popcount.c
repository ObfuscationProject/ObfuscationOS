/* __builtin_popcount for MIPS64: the mips64-elf libgcc has no objects of the
 * n64 ABI (ports/README.md), and GCC calls this function on MIPS. */
int __popcountsi2(unsigned value)
{
    value -= (value >> 1) & 0x55555555u;
    value = (value & 0x33333333u) + ((value >> 2) & 0x33333333u);
    value = (value + (value >> 4)) & 0x0f0f0f0fu;
    return (int)((value * 0x01010101u) >> 24);
}
