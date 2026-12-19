/* powerpc-eabi GCC calls __eabi from every main (its INVOKE__main hook, not
 * controlled by -mno-eabi). Linux musl programs need no EABI startup work. */
__attribute__((visibility("hidden"))) void __eabi(void)
{
}
