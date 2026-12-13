#include "driver_modules.hpp"

#include <ok/core/fixed.hpp>

extern "C" void ok_platform_console_write_char(char);

namespace os::boot
{
namespace
{
DriverSlot<drivers::EthernetDriver> ethernet_slot;

void report(std::string_view text)
{
    for (const char c : text) ok_platform_console_write_char(c);
}

[[nodiscard]] bool absent(const ok::Status &status)
{
    return status.code() == ok::StatusCode::not_found || status.code() == ok::StatusCode::unsupported;
}

#if defined(OK_ENABLE_TEST_POINTS)
// The module lifecycle on a real device: unload (exit resets the Virtio RNG
// and the module's frames are released), then load again (a fresh probe in
// fresh memory). The unload refusal is checked once the glue holds the device
// (modules/boot/entropy.cpp).
ok::Status cycle_entropy_module()
{
    auto &loader = ok::native_module_loader();
    const auto pages = loader.pages_in_use();
    if (auto status = loader.unload(drivers::entropy_module); !status)
        return status;
    if (loader.info(drivers::entropy_module) || loader.pages_in_use() >= pages)
        return ok::Status::fault("unloaded driver module kept its table slot or frames");
    return load_driver_module(drivers::entropy_module);
}
#endif
} // namespace

ok::Status load_driver_module(std::string_view module)
{
    auto &loader = ok::native_module_loader();
    if (loader.info(module))
        return ok::Status::success();
    ok::FixedString<96> path;
    if (auto status = path.assign(drivers::module_directory); !status)
        return status;
    if (auto status = path.append(module); !status)
        return status;
    if (auto status = path.append(".okmod"); !status)
        return status;
    return loader.load_file(path.view()).status();
}

ok::Status preload_driver_modules()
{
    for (const auto module : {drivers::block_module, drivers::entropy_module, drivers::ethernet_module})
    {
        auto status = load_driver_module(module);
#if defined(OK_ENABLE_TEST_POINTS)
        if (status && module == drivers::entropy_module)
        {
            status = cycle_entropy_module();
            if (!status)
            {
                report("OK_DRIVER_MODULE name=virtio-rng cycle=fail\n");
                return status;
            }
        }
#endif
        report("OK_DRIVER_MODULE name=");
        report(module);
        report(status ? " state=loaded\n" : absent(status) ? " state=absent\n" : " state=failed\n");
        if (!status && !absent(status))
            return status;
    }
    return ok::Status::success();
}

ok::Result<drivers::EthernetDriver *> ethernet_driver()
{
    return acquire_driver(ethernet_slot, drivers::ethernet_module, ok::ModuleDeviceClass::network,
                          drivers::ethernet_device, drivers::ethernet_interface);
}

bool ethernet_driver_loaded()
{
    return ethernet_slot.driver != nullptr;
}

} // namespace os::boot
