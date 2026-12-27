#include "driver_modules.hpp"

#if defined(OS_AUDIO_PLAYBACK)
#include <ok/audio/device.hpp>
#endif

#include <ok/arch/arch.hpp>
#include <ok/arch/code_publication.hpp>
#include <ok/core/fixed.hpp>
#include <ok/core/module_loader.hpp>
#include <ok/display/seat.hpp>
#include <ok/smp/bringup.hpp>
#include "../../drivers/pci/window.hpp"
#include "../../drivers/usb/usb.hpp"

extern "C" void ok_platform_console_write_char(char);

namespace os::boot
{
namespace
{
template <typename Interface>
struct DriverSlot
{
    Interface* driver{nullptr};
    ok::ModuleDeviceRef reference{};
    ok::Status status{ok::Status::not_initialized("driver module was not loaded")};
    bool attempted{false};
};

DriverSlot<drivers::BlockDriver> block_slot;
DriverSlot<drivers::EntropyDriver> entropy_slot;
DriverSlot<drivers::EthernetDriver> ethernet_slot;
DriverSlot<drivers::usb::Host> usb_host_slot;
DriverSlot<drivers::usb::ClassDriver> usb_hid_slot;

template <typename Interface>
ok::Result<Interface*> acquire(
    DriverSlot<Interface>& slot,
    std::string_view module,
    ok::ModuleDeviceClass device_class,
    std::string_view device,
    std::string_view interface
)
{
    if (slot.driver != nullptr)
    {
        return slot.driver;
    }
    if (slot.attempted)
    {
        return slot.status;
    }
    slot.attempted = true;
    if (auto status = load_driver_module(module); !status)
    {
        return slot.status = status;
    }
    auto reference = ok::native_module_loader().acquire_device(device_class, device, interface);
    if (!reference)
    {
        return slot.status = reference.status();
    }
    slot.reference = reference.value();
    slot.driver = static_cast<Interface*>(reference.value().object);
    slot.status = ok::Status::success();
    return slot.driver;
}

void report(std::string_view text)
{
    for (const char c : text)
    {
        ok_platform_console_write_char(c);
    }
}

[[nodiscard]] bool absent(const ok::Status& status)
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
    auto& loader = ok::native_module_loader();
    const auto pages = loader.pages_in_use();
    if (auto status = loader.unload(drivers::entropy_module); !status)
    {
        return status;
    }
    if (loader.info(drivers::entropy_module) || loader.pages_in_use() >= pages)
    {
        return ok::Status::fault("unloaded driver module kept its table slot or frames");
    }
    return load_driver_module(drivers::entropy_module);
}
#endif
} // namespace

ok::Status load_driver_module(std::string_view module)
{
    auto& loader = ok::native_module_loader();
    if (auto info = loader.info(module); info)
    {
        // A failed reset can leave a defunct DMA owner in the inventory.
        return info.value().state == ok::NativeModuleState::live ? ok::Status{} : ok::Status::busy();
    }
    ok::FixedString<96> path;
    if (auto status = path.assign(drivers::module_directory); !status)
    {
        return status;
    }
    if (auto status = path.append(module); !status)
    {
        return status;
    }
    if (auto status = path.append(".okmod"); !status)
    {
        return status;
    }
    return loader.load_file(path.view()).status();
}

// The end of a module's OK_DRIVER_MODULE line.
static void report_load(ok::Status status)
{
    report(status ? " state=loaded\n" : absent(status) ? " state=absent\n" : " state=failed");
    if (status || absent(status))
    {
        return;
    }
    if (status.code() == drivers::pci::window_covered)
    {
        report(
            " reason=pci-window-covered message=another PCI device or PCIe configuration space lies where this "
            "driver places its registers, remove the device with the large BAR"
        );
    }
    report("\n");
}

#if defined(OS_AUDIO_PLAYBACK)
static void attach_playback()
{
    auto status = load_driver_module("virtio-snd");
    report("OK_DRIVER_MODULE name=virtio-snd");
    if (!status)
    {
        // Archive misses and incompatible devices are probe failures.
        report(status.code() == ok::StatusCode::no_device ? " state=absent\n" : " state=failed\n");
        return;
    }
    report_load(status);
    // The kernel registers the node after the distribution boot hooks.
    status = ok::audio::attach_module_playback("virtio-snd0");
    report(status ? "OK_AUDIO device=virtio-snd0 attached=pass\n" : "OK_AUDIO unavailable\n");
}
#endif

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
        report_load(status);
        if (!status && !absent(status))
        {
            return status;
        }
    }
    // The network driver is first used from a UDP or TCP call, which runs
    // without the kernel lock; the loader's device table is kernel-lock state
    // (check_bkl("module.acquire_device")). Acquire it here, at boot under
    // the lock, so later seams only read the cached slot. Block and entropy
    // are acquired by their boot glue right after this, also at boot.
    if (auto ethernet = acquire_ethernet_driver(); !ethernet && !absent(ethernet.status()))
    {
        return ethernet.status();
    }
    // The display, input and USB modules load too, before the code check.
    if (auto status = attach_seat_devices(); !status)
    {
        return status;
    }
#if defined(OS_AUDIO_PLAYBACK)
    attach_playback();
#endif
#if defined(OS_MODULE_FILES_FIXTURE)
    // The module-files fixture image only (xmake/module_files_fixture.lua):
    // the test module whose character device scripts/test_module_files.py
    // drives from user processes. User space cannot load it itself: the
    // kernel's native personality answers load_module with ENOSYS. A failure
    // is reported (the gate fails on it) and the boot goes on.
    {
        const auto status = load_driver_module("files-fixture");
        report(
            status ? "OK_DRIVER_MODULE name=files-fixture state=loaded\n"
                   : "OK_DRIVER_MODULE name=files-fixture state=failed\n"
        );
    }
#endif
    // Every online CPU must see the new module code before it can run it (on
    // x86_64, aarch64 and rv64 the kernel's publication IPI makes the other
    // CPUs synchronize; elsewhere nothing is pending). Secondary CPUs are
    // online by now.
    auto pending = ok::arch::published_code_pending();
    for (ok::u32 spin = 0; pending != 0 && spin < 50'000'000u; ++spin)
    {
        ok::arch::ArchOperations::spin_pause();
        pending = ok::arch::published_code_pending();
    }
    report(
        pending == 0 ? "OK_DRIVER_MODULE code_sync=pass online_cpus=" : "OK_DRIVER_MODULE code_sync=fail online_cpus="
    );
    const char digit = static_cast<char>('0' + ok::smp::cpu_count(ok::smp::online_mask()) % 10);
    report({&digit, 1});
    report("\n");
    return ok::Status::success();
}

ok::Status attach_seat_devices()
{
    // Optional devices: an absent device is not reported; a driver that
    // failed is reported and the boot goes on with the rest.
    for (const auto module :
         {drivers::gpu_module,
          drivers::ramfb_module,
          drivers::input_module,
          drivers::ps2_module,
          drivers::usb::host_module,
          drivers::usb::hid_module})
    {
        const auto status = load_driver_module(module);
        report("OK_DRIVER_MODULE name=");
        report(module);
        report_load(status);
    }
    // Attach order numbers the nodes: virtio-gpu first, so /dev/display0 is
    // the GPU wherever there is one.
    for (const auto device : {drivers::gpu_device, drivers::ramfb_device})
    {
        if (auto index = ok::display::attach_module_scanout(device))
        {
            report("OK_SEAT_DEVICE name=");
            report(device);
            report(" node=/dev/display");
            ok_platform_console_write_char(static_cast<char>('0' + index.value()));
            report("\n");
        }
    }
    auto attach_input = [](std::string_view device)
    {
        if (auto index = ok::display::attach_module_input(device))
        {
            report("OK_SEAT_DEVICE name=");
            report(device);
            report(" node=/dev/input/event");
            ok_platform_console_write_char(static_cast<char>('0' + index.value()));
            report("\n");
        }
    };
    for (const auto device : drivers::input_devices)
    {
        attach_input(device);
    }
    // Let the class driver reserve the remaining seat slots for hotplug.
    // Both module references are held for the boot.
    if (auto host = acquire(
            usb_host_slot,
            drivers::usb::host_module,
            ok::ModuleDeviceClass::generic,
            drivers::usb::host_device,
            drivers::usb::host_interface
        ))
    {
        if (auto hid = acquire(
                usb_hid_slot,
                drivers::usb::hid_module,
                ok::ModuleDeviceClass::generic,
                drivers::usb::hid_device,
                drivers::usb::class_interface
            ))
        {
            const auto status =
                hid.value()->bind(*host.value(), ok::display::max_inputs - ok::display::seat().input_count());
            report("OK_USB host=xhci0 devices=");
            ok_platform_console_write_char(static_cast<char>('0' + host.value()->device_count()));
            report(status ? " hid=bound\n" : " hid=failed\n");
        }
    }
    for (const auto device : drivers::usb::input_devices)
    {
        attach_input(device);
    }
    return ok::Status::success();
}

ok::Result<drivers::BlockDriver*> acquire_block_driver()
{
    return acquire(
        block_slot,
        drivers::block_module,
        ok::ModuleDeviceClass::block,
        drivers::block_device,
        drivers::block_interface
    );
}

ok::Result<drivers::EntropyDriver*> acquire_entropy_driver()
{
    return acquire(
        entropy_slot,
        drivers::entropy_module,
        ok::ModuleDeviceClass::entropy,
        drivers::entropy_device,
        drivers::entropy_interface
    );
}

ok::Result<drivers::EthernetDriver*> acquire_ethernet_driver()
{
    return acquire(
        ethernet_slot,
        drivers::ethernet_module,
        ok::ModuleDeviceClass::network,
        drivers::ethernet_device,
        drivers::ethernet_interface
    );
}

drivers::BlockDriver* block_driver()
{
    return block_slot.driver;
}

drivers::EntropyDriver* entropy_driver()
{
    return entropy_slot.driver;
}

drivers::EthernetDriver* ethernet_driver()
{
    return ethernet_slot.driver;
}

} // namespace os::boot
