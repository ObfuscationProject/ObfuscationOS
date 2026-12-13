#include "driver_modules.hpp"

#include <ok/posix/posix.hpp>

extern "C" void ok_platform_console_write_char(char);

namespace
{
void report(std::string_view text)
{
    for (const char c : text) ok_platform_console_write_char(c);
}
#if defined(__aarch64__) || defined(__arm__) || defined(__riscv)
constexpr auto ready = "OK_ENTROPY source=virtio-rng-mmio state=ready\n";
constexpr auto failed = "OK_ENTROPY source=virtio-rng-mmio state=failed\n";
#else
constexpr auto ready = "OK_ENTROPY source=virtio-rng-pci state=ready\n";
constexpr auto failed = "OK_ENTROPY source=virtio-rng-pci state=failed\n";
#endif

os::boot::DriverSlot<os::drivers::EntropyDriver> entropy_slot;

} // namespace

namespace os::boot
{
drivers::EntropyDriver *entropy_driver()
{
    return entropy_slot.driver;
}
} // namespace os::boot

extern "C" ok::Status ok_boot_entropy(ok::posix::PosixService &posix)
{
    auto driver = os::boot::acquire_driver(entropy_slot, os::drivers::entropy_module, ok::ModuleDeviceClass::entropy,
                                           os::drivers::entropy_device, os::drivers::entropy_interface);
    if (!driver)
    {
        if (driver.status().code() == ok::StatusCode::not_found)
        {
            report("OK_ENTROPY source=none state=unavailable\n");
            return ok::Status::success();
        }
        report(failed);
        return driver.status();
    }
#if defined(OK_ENABLE_TEST_POINTS)
    const bool refused = ok::native_module_loader().unload(os::drivers::entropy_module).code() == ok::StatusCode::busy;
    report(refused ? "OK_DRIVER_MODULE name=virtio-rng load=pass unload=pass reload=pass unload_refusal=pass\n"
                   : "OK_DRIVER_MODULE name=virtio-rng load=pass unload=pass reload=pass unload_refusal=fail\n");
    if (!refused)
        return ok::Status::fault("driver module unload was not refused while its device is held");
#endif
    posix.set_entropy_source(&driver.value()->source());
    report(ready);
    return ok::Status::success();
}
