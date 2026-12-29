// i386-elf uses long for both types. musl uses int with the same ABI.
// Like musl's bits/alltypes.h, this header can be included repeatedly.
#ifdef __cplusplus
#if defined(__NEED_size_t) && !defined(__DEFINED_size_t)
typedef __SIZE_TYPE__ size_t;
#define __DEFINED_size_t
#endif
#if defined(__NEED_ptrdiff_t) && !defined(__DEFINED_ptrdiff_t)
typedef __PTRDIFF_TYPE__ ptrdiff_t;
#define __DEFINED_ptrdiff_t
#endif
#endif
#include_next <bits/alltypes.h>
