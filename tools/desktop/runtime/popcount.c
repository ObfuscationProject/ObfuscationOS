/*
 * __popcountsi2 and __popcountdi2 for mips64 (tools/build_desktop.py links
 * this object on that profile only). HarfBuzz's set and map code calls
 * __builtin_popcount, which GCC lowers to these libgcc helpers on MIPS64r2;
 * the mips64-elf libgcc is built for another ABI than the n64 programs here
 * ("ABI is incompatible with that of the selected emulation"), as with the
 * binary128 routines tools/mips64_softfp.py supplies. Plain C bit counting,
 * so the compiler cannot turn it back into a helper call.
 */
int __popcountsi2(unsigned int value);
int __popcountdi2(unsigned long long value);

int __popcountsi2(unsigned int value)
{
    value = value - ((value >> 1) & 0x55555555u);
    value = (value & 0x33333333u) + ((value >> 2) & 0x33333333u);
    value = (value + (value >> 4)) & 0x0f0f0f0fu;
    return (int)((value * 0x01010101u) >> 24);
}

int __popcountdi2(unsigned long long value)
{
    return __popcountsi2((unsigned int)value) + __popcountsi2((unsigned int)(value >> 32));
}
