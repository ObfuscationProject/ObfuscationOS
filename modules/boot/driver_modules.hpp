#pragma once

// Boot glue for the distribution's driver modules: each driver is a native
// module in the boot archive (/lib/modules/<name>.okmod), loaded through the
// kernel loader on first use; the glue holds one counted reference on the
// device it publishes for the rest of the boot.

#include "../../drivers/module_interfaces.hpp"

#include <ok/core/module_loader.hpp>

namespace os::boot
{

// Loads the module unless it is already loaded. not_found from the module's
// init means its device is absent (the loader has already unloaded it).
ok::Status load_driver_module(std::string_view module);

// Loads every driver module while the boot archive is still the root (the
// first step of ok_boot_filesystem). Absent devices are reported and skipped.
// Debug images also unload and reload virtio-rng on its real device first.
ok::Status preload_driver_modules();

template <typename Interface> struct DriverSlot
{
    Interface *driver{nullptr};
    ok::ModuleDeviceRef reference{};
    ok::Status status{ok::Status::not_initialized("driver module was not loaded")};
    bool attempted{false};
};

// Loads `module` and acquires its device once; later calls return the first result.
template <typename Interface>
ok::Result<Interface *> acquire_driver(DriverSlot<Interface> &slot, std::string_view module,
                                       ok::ModuleDeviceClass device_class, std::string_view device,
                                       std::string_view interface)
{
    if (slot.driver != nullptr)
        return slot.driver;
    if (slot.attempted)
        return slot.status;
    slot.attempted = true;
    if (auto status = load_driver_module(module); !status)
        return slot.status = status;
    auto reference = ok::native_module_loader().acquire_device(device_class, device, interface);
    if (!reference)
        return slot.status = reference.status();
    slot.reference = reference.value();
    slot.driver = static_cast<Interface *>(reference.value().object);
    slot.status = ok::Status::success();
    return slot.driver;
}

// The drivers the boot glue acquired (nullptr until then, or when absent).
drivers::EntropyDriver *entropy_driver();
drivers::BlockDriver *block_driver();
ok::Result<drivers::EthernetDriver *> ethernet_driver();
[[nodiscard]] bool ethernet_driver_loaded();

} // namespace os::boot
