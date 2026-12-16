#pragma once

// Boot glue for the distribution's driver modules: each driver is a native
// module in the boot archive (/lib/modules/<name>.okmod), loaded through the
// kernel loader; the glue holds one counted reference on the device each
// publishes for the rest of the boot. These are the only functions the
// storage, entropy and network glue call (host tests replace them).

#include "../../drivers/module_interfaces.hpp"

namespace os::boot
{

// Loads the module unless it is already loaded. not_found from the module's
// init means its device is absent (the loader has already unloaded it).
ok::Status load_driver_module(std::string_view module);

// Loads every driver module while the boot archive is still the root (the
// first step of ok_boot_filesystem). Absent devices are reported and skipped.
// Debug images also unload and reload virtio-rng on its real device first.
ok::Status preload_driver_modules();

// Acquire each published device once (loading its module if needed); later
// calls return the first result.
ok::Result<drivers::BlockDriver *> acquire_block_driver();
ok::Result<drivers::EntropyDriver *> acquire_entropy_driver();
ok::Result<drivers::EthernetDriver *> acquire_ethernet_driver();

// The drivers acquired so far (nullptr until then, or when absent).
drivers::BlockDriver *block_driver();
drivers::EntropyDriver *entropy_driver();
drivers::EthernetDriver *ethernet_driver();

} // namespace os::boot
