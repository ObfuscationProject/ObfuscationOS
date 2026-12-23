#include "modules/boot/distribution.hpp"

// The kernel's optional distribution hook (src/core/kernel_main.cpp). The
// fixture image of the prelinked desktop links modules/system-gui instead.
extern "C" ok::KernelExtension* ok_boot_extension()
{
    static os::boot::DistributionRuntime runtime;
    return &runtime;
}
