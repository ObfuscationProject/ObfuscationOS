#pragma once

// Boot glue for the distribution's driver modules: each driver is a native
// module in the boot archive (/lib/modules/<name>.okmod), loaded through the
// kernel loader; the glue holds one counted reference on the device each
// publishes for the rest of the boot. These are the only functions the
// storage, entropy and network glue call (host tests replace them).

#include "../../drivers/module_interfaces.hpp"

namespace os::boot
{

// Only a live module can satisfy a repeated load. Sound uses no_device
// for a discovery miss because not_found can also mean a missing file.
ok::Status load_driver_module(std::string_view module);

// Loads the selected driver modules while the boot archive is still the root (the
// first step of ok_boot_filesystem). Absent devices are reported and skipped.
// Debug images also cycle virtio-rng and a selected wired NIC before acquisition.
ok::Status preload_driver_modules();

// Loads the display and input modules and attaches the devices they publish
// to the kernel's seat0 (/dev/displayN, /dev/input/eventN); part of
// preload_driver_modules. Their failures do not stop the boot.
ok::Status attach_seat_devices();

// Filled once under the boot lock. A partition keeps its parent disk's owner.
struct DiskCatalog
{
    std::array<drivers::Disk, 38> entries{};
    ok::usize count{};
    ok::usize selected{};
    ok::driver::BlockDevice* root{};

    ok::Status append(drivers::Disk disk)
    {
        if (count == entries.size() || !disk.device || disk.name.empty() || disk.name.size() > 24
            || (disk.logical_bytes != 512 && disk.logical_bytes != 4096))
        {
            return ok::Status::fault("invalid disk publication");
        }
        for (ok::usize i = 0; i < count; ++i)
        {
            if (entries[i].name == disk.name || entries[i].device == disk.device)
            {
                return ok::Status::fault("duplicate disk publication");
            }
        }
        entries[count++] = disk;
        return {};
    }
};

inline constinit DiskCatalog disks{};

// Acquire each published device once (loading its module if needed); later
// calls return the first result.
ok::Result<drivers::BlockDriver*> acquire_block_driver();
ok::Result<drivers::EntropyDriver*> acquire_entropy_driver();
ok::Result<drivers::EthernetDriver*> acquire_ethernet_driver();

// Under the BKL, without changing the loader or the retained references.
ok::Status shutdown_driver_inventory();

// A sound output that the kernel's playback service does not own. A failed
// stop must not prevent the storage seal: the status is asked for after it.
void stop_unused_playback();
ok::Status unused_playback_status();

// The drivers acquired so far (nullptr until then, or when absent).
drivers::BlockDriver* block_driver();
drivers::EntropyDriver* entropy_driver();
drivers::EthernetDriver* ethernet_driver();

} // namespace os::boot
