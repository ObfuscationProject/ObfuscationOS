#include <ok/core/module_loader.hpp>
#include <ok/posix/posix.hpp>
#include "driver_modules.hpp"

#ifdef OS_NET_DHCP
#include <ok/net/interface.hpp>
#include "network_policy.hpp"
#endif

extern "C" void ok_platform_console_write_char(char);

namespace
{
void report(std::string_view text)
{
    for (const char c : text)
    {
        ok_platform_console_write_char(c);
    }
}
#if defined(__aarch64__) || defined(__arm__) || defined(__riscv)
constexpr auto ready = "OK_ENTROPY source=virtio-rng-mmio state=ready\n";
constexpr auto failed = "OK_ENTROPY source=virtio-rng-mmio state=failed\n";
#else
constexpr auto ready = "OK_ENTROPY source=virtio-rng-pci state=ready\n";
constexpr auto failed = "OK_ENTROPY source=virtio-rng-pci state=failed\n";
#endif
} // namespace

extern "C" ok::Status ok_boot_entropy(ok::posix::PosixService& posix)
{
    auto driver = os::boot::acquire_entropy_driver();
    if (!driver)
    {
        if (driver.status().code() == ok::StatusCode::not_found
            && !ok::native_module_loader().info(os::drivers::entropy_module))
        {
            report("OK_ENTROPY source=none state=unavailable\n");
            return ok::Status::success();
        }
        report(failed);
        return driver.status();
    }
#if defined(OK_ENABLE_TEST_POINTS)
    const bool refused = ok::native_module_loader().unload(os::drivers::entropy_module).code() == ok::StatusCode::busy;
    report(
        refused ? "OK_DRIVER_MODULE name=virtio-rng load=pass unload=pass reload=pass unload_refusal=pass\n"
                : "OK_DRIVER_MODULE name=virtio-rng load=pass unload=pass reload=pass unload_refusal=fail\n"
    );
    if (!refused)
    {
        return ok::Status::fault("driver module unload was not refused while its device is held");
    }
#endif
    posix.set_entropy_source(&driver.value()->source());
#ifdef OS_NET_DHCP
    if (os::boot::network_policy.temporary)
    {
        os::boot::network_policy.prepare<ok::net::InterfaceConfig>(driver.value()->source());
    }
#endif
    report(ready);
    return ok::Status::success();
}
