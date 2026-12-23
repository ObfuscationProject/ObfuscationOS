/* Begin and end objects (crtbegin.o, crtend.o) for C++ programs on dynamic
 * musl, built with -DCXX_CRT_BEGIN or -DCXX_CRT_END. The freestanding
 * compilers' own objects do not link with the Linux linker on every profile.
 *
 * - Exception frames: the compilers' libgcc unwinder finds frames only
 *   through __register_frame_info (it has no dl_iterate_phdr lookup). The
 *   begin object marks the start of the program's .eh_frame and registers it;
 *   the end object terminates it. ARM EHABI uses .ARM.exidx instead and has
 *   no registration function, so the reference is weak.
 * - __dso_handle, which g++ passes to __cxa_atexit for static destructors.
 * - Static constructors: compilers built without init_array emit .ctors,
 *   which musl's ld.so does not run. The begin object's .init_array entry
 *   runs them, last to first, between the two markers.
 *
 * Built without unwind tables, so neither object adds frames of its own. */
typedef void (*function)(void);

#ifdef CXX_CRT_BEGIN
/* __cxa_atexit's key for the main program (zero in an executable). */
void* __dso_handle __attribute__((visibility("hidden"))) = 0;
static function ctor_list[1] __attribute__((section(".ctors"), used, aligned(sizeof(void*)))) = {(function)-1};
static char eh_frame_begin[0] __attribute__((section(".eh_frame"), aligned(4), used));
static void* frame_object[16];
extern function __cxx_crt_ctor_end[] __attribute__((visibility("hidden")));
extern void __register_frame_info(const void*, void*) __attribute__((weak));

static void cxx_crt_start(void)
{
    if (__register_frame_info)
    {
        __register_frame_info(eh_frame_begin, frame_object);
    }
    for (function* entry = __cxx_crt_ctor_end - 1; entry > ctor_list; --entry)
    {
        if (*entry != (function)-1 && *entry)
        {
            (*entry)();
        }
    }
}

static function cxx_crt_init __attribute__((section(".init_array"), used)) = cxx_crt_start;
#endif

#ifdef CXX_CRT_END
__attribute__((visibility("hidden"), section(".ctors"), used, aligned(sizeof(void*)))) function
    __cxx_crt_ctor_end[1] = {0};
static const int eh_frame_end[1] __attribute__((section(".eh_frame"), aligned(4), used)) = {0};
#endif
