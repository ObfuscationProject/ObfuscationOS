#include "driver_modules.hpp"

#include <ok/arch/arch.hpp>
#include <ok/arch/clock.hpp>
#include <ok/arch/code_publication.hpp>
#include <ok/audio/device.hpp>
#include <ok/core/fixed.hpp>
#include <ok/core/module_loader.hpp>
#include <ok/display/seat.hpp>
#include <ok/smp/bringup.hpp>
#include "../../drivers/net/wired/cards.hpp"
#if defined(OS_WIRED_NICS)
#include "../../drivers/pci/pci.hpp"
#endif
#include "../../drivers/pci/window.hpp"
#include "../../drivers/usb/usb.hpp"
#include "../../drivers/virtio/poll.hpp"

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
    bool loaded{false};

    void remember_absence(ok::Status reason)
    {
        if (!attempted)
        {
            attempted = true;
            status = reason;
        }
    }

    bool retained() const
    {
        return driver && reference.valid() && reference.slot < ok::max_native_module_devices
               && reference.object == driver;
    }

    ok::Status check(std::string_view name, const ok::Result<ok::NativeModuleInfo>& info, bool optional) const
    {
        if (!info)
        {
            if (optional && attempted && !loaded && !driver && !reference.valid() && !reference.object
                && status.code() == ok::StatusCode::not_found && info.status().code() == ok::StatusCode::not_found)
            {
                return {};
            }
            return ok::Status::unsupported("shutdown driver absence is unqualified");
        }
        const auto& owner = info.value();
        const auto address = reinterpret_cast<ok::uptr>(driver);
        if (!attempted || !loaded || !status || !retained() || owner.state != ok::NativeModuleState::live
            || owner.name.view() != name || !owner.references || !owner.devices || !owner.base || address < owner.base
            || address - owner.base >= owner.bytes)
        {
            return ok::Status::unsupported("shutdown driver owner differs from boot");
        }
        return {};
    }
};

DriverSlot<drivers::BlockDriver> block_slot;
#ifdef OS_SETUP_TARGET
ok::driver::BlockDevice* second_virtio{};
#endif
constexpr std::array<std::string_view, 2> storage_modules{"nvme", "ahci"};
DriverSlot<drivers::DiskDriver> storage_slots[storage_modules.size()];

// A USB disk shares the host gate with the seat polls, and a taken gate
// refuses at once. The filesystem expects a wait, so repeat such a request
// until the gate opens or a second passes. Pulled disks keep failing: the
// host never reuses a publication that is still referenced.
class UsbDisk final
    : public ok::driver::BlockDevice
    , public drivers::Medium
{
public:
    drivers::BlockDriver* driver{};
    drivers::usb::Host* host{};
    ok::usize slot{};
    char model[40]{};

    // Only boot and a drained removable slot may change the pin. The host
    // reference outlives this adapter, including while the slot is empty.
    void connect()
    {
        drivers::usb::Guard guard(*host);
        if (!guard)
        {
            return;
        }
        driver = host->storage(slot);
        __builtin_memset(model, 0, sizeof(model));
        if (driver)
        {
            const auto label = driver->model();
            if (!label.empty())
            {
                __builtin_memcpy(model, label.data(), label.size() < sizeof(model) ? label.size() : sizeof(model));
            }
        }
    }

    ok::driver::BlockGeometry geometry() const override
    {
        // Keep the slot pollable even when the first card uses a sector
        // size that this bridge cannot expose.
        if (driver)
        {
            const auto g = driver->device().geometry();
            if (g.block_size == 512)
            {
                return g;
            }
        }
        return {0, 512, false};
    }

    ok::Status read_blocks(ok::u64 first, std::span<std::byte> out) override
    {
        return driver ? admitted([&] { return driver->device().read_blocks(first, out); }) : ok::Status::no_device();
    }

    ok::Status write_blocks(ok::u64 first, std::span<const std::byte> in) override
    {
        return driver ? admitted([&] { return driver->device().write_blocks(first, in); }) : ok::Status::no_device();
    }

    ok::Status flush() override
    {
        return driver ? admitted([&] { return driver->device().flush(); }) : ok::Status::no_device();
    }

    ok::Status check() override
    {
        return driver ? admitted([&] { return driver->medium()->check(); }) : ok::Status::no_device();
    }

    ok::Status reopen() override
    {
        connect();
        return driver ? admitted([&] { return driver->medium()->reopen(); }) : ok::Status::no_device();
    }

    template <class Request>
    static ok::Status admitted(Request request)
    {
        constexpr drivers::detail::WaitSubject gate{"USB disk clock regressed", "USB host gate stayed taken"};
        const auto start = ok::arch::monotonic_nanoseconds();
        if (!start)
        {
            return start.status();
        }
        ok::Status result;
        const auto status = drivers::detail::poll_until(
            gate,
            [&]
            {
                result = request();
                return result.code() != ok::StatusCode::busy;
            },
            [] { return ok::arch::monotonic_nanoseconds(); },
            start.value(),
            drivers::usb::disk_request_ns
        );
        return status ? result : status;
    }
};

DriverSlot<drivers::usb::Host> usb_host_slot;
constexpr std::string_view usb_names[]{
    "usb0",
    "usb1",
    "usb2",
    "usb3",
    "usb4",
    "usb5",
    "usb6",
    "usb7",
    "usb8",
    "usb9",
    "usb10",
    "usb11",
    "usb12",
    "usb13",
    "usb14",
    "usb15"
};
static_assert(std::size(usb_names) == drivers::usb::disk_slots);
constinit std::array<UsbDisk, drivers::usb::disk_slots> usb_disks{};

void append_usb_disks(DiskCatalog& catalog)
{
    if (!usb_host_slot.retained())
    {
        return;
    }
    const auto append = [&](UsbDisk& disk)
    {
        static_cast<void>(
            catalog.append({&disk, usb_names[disk.slot], "usb", 512, {disk.model, sizeof(disk.model)}, true, &disk})
        );
    };
    for (ok::usize i = 0; i < usb_disks.size(); ++i)
    {
        auto& disk = usb_disks[i];
        disk.host = usb_host_slot.driver;
        disk.slot = i;
        disk.connect();
        if (disk.geometry().block_count)
        {
            append(disk);
        }
    }
#if !defined(OS_SETUP_TARGET) && !defined(OS_RECOVERY_TARGET)
    // Reserve empty slots only after a possible root, including earlier
    // empty LUNs when booting from a reader.
    for (auto& disk : usb_disks)
    {
        if (catalog.count && !disk.geometry().block_count)
        {
            append(disk);
        }
    }
#endif
}

class BlockDevices final : public drivers::BlockDriver
{
public:
    ok::driver::BlockDevice& device() override
    {
        return *disks.root;
    }

    ok::Status shutdown_capability() const override
    {
        return visit([](auto& owner) { return owner.shutdown_capability(); }, false);
    }

    ok::Status preflight_shutdown() const override
    {
        return visit([](auto& owner) { return owner.preflight_shutdown(); }, false);
    }

    // The root is sealed before this. A failure only spoils the verdict.
    ok::Status stop_shutdown() override
    {
        return visit([](auto& owner) { return owner.stop_shutdown(); }, true);
    }

private:
    static bool holds_root(const drivers::BlockDriver& driver)
    {
        const auto* root = disks.entries[disks.selected].device;
#ifdef OS_SETUP_TARGET
        if (second_virtio && second_virtio == root)
        {
            return true;
        }
#endif
        return &const_cast<drivers::BlockDriver&>(driver).device() == root;
    }

    static bool holds_root(const drivers::DiskDriver& driver)
    {
        for (const auto& disk : driver.disks())
        {
            if (disk.device == disks.entries[disks.selected].device)
            {
                return true;
            }
        }
        return false;
    }

    // Only the root's own driver can refuse a shutdown: another disk may be
    // broken or gone, and the root still needs its seal. The stop reaches all.
    template <class Action>
    static ok::Status visit(Action action, bool all)
    {
        ok::Status result{};
        const auto keep = [&](ok::Status status)
        {
            if (result)
            {
                result = status;
            }
        };
        if (block_slot.driver && (all || holds_root(*block_slot.driver)))
        {
            keep(action(*block_slot.driver));
        }
        for (auto& slot : storage_slots)
        {
            if (slot.driver && (all || holds_root(*slot.driver)))
            {
                keep(action(*slot.driver));
            }
        }
        for (auto& disk : usb_disks)
        {
            const bool selected = disks.entries[disks.selected].device == &disk;
            if ((!all && !selected) || !disk.driver)
            {
                continue;
            }
            if (selected)
            {
                keep(UsbDisk::admitted([&] { return action(*disk.driver); }));
            }
            else if (all)
            {
                // The host's own stop has ejected this one. Ask how that went.
                keep(disk.driver->shutdown_capability());
            }
        }
        return result;
    }
};

constinit BlockDevices block_devices;
DriverSlot<drivers::EntropyDriver> entropy_slot;
DriverSlot<drivers::EthernetDriver> ethernet_slot;
constexpr drivers::wired::Names fallback{drivers::ethernet_module, drivers::ethernet_device};
#if defined(OS_WIRED_NICS)
constinit auto network = fallback;
#else
constexpr auto network = fallback;
#endif
DriverSlot<drivers::usb::ClassDriver> usb_hid_slot;

// A sound output the kernel's playback service refused. Nobody uses it, but
// its device has queues, so its stop is part of the shutdown verdict.
constinit ok::audio::PlaybackDevice* unused_playback{};
constinit ok::Status playback_stop{};

void remember_host_probe(std::string_view module, ok::Status status)
{
    if (module == drivers::usb::host_module && !status)
    {
        // A retry can skip a PCI function already marked as claimed.
        usb_host_slot.remember_absence(status);
    }
}

ok::Status check_usb_host(const ok::Result<ok::NativeModuleInfo>& info)
{
    return usb_host_slot.check(drivers::usb::host_module, info, true);
}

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
        if (!slot.retained())
        {
            return ok::Status::fault("invalid cached module device");
        }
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
    slot.loaded = true;
    auto reference = ok::native_module_loader().acquire_device(device_class, device, interface);
    if (!reference)
    {
        return slot.status = reference.status();
    }
    slot.reference = reference.value();
    slot.driver = static_cast<Interface*>(reference.value().object);
    if (!slot.retained())
    {
        return slot.status = ok::Status::fault("invalid module device reference");
    }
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
// Check frame release and a fresh probe before retaining a device reference.
ok::Status cycle_module(std::string_view module)
{
    auto& loader = ok::native_module_loader();
    const auto pages = loader.pages_in_use();
    if (auto status = loader.unload(module); !status)
    {
        return status;
    }
    if (loader.info(module) || loader.pages_in_use() >= pages)
    {
        return ok::Status::fault("unloaded driver module kept its table slot or frames");
    }
    return load_driver_module(module);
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
static void report_load(std::string_view module, ok::Status status)
{
    report("OK_DRIVER_MODULE name=");
    report(module);
    // Only the sound driver distinguishes a missing file from absent hardware.
    const bool missing = module == drivers::sound_module ? status.code() == ok::StatusCode::no_device : absent(status);
    report(status ? " state=loaded\n" : missing ? " state=absent\n" : " state=failed");
    if (status || missing)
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

static void attach_playback(bool hda = false)
{
    auto status = load_driver_module(drivers::sound_module);
    report_load(drivers::sound_module, status);
    std::string_view name = hda ? "intel-hda0" : status ? "virtio-snd0" : "";
    if (usb_host_slot.driver)
    {
        ok::audio::PlaybackDevice* fallback = nullptr;
        if (!name.empty())
        {
            auto device = ok::native_module_loader()
                              .acquire_device(ok::ModuleDeviceClass::audio, name, ok::audio::playback_interface);
            if (device)
            {
                fallback = static_cast<ok::audio::PlaybackDevice*>(device.value().object);
            }
        }
        if (usb_host_slot.driver->bind_sound(fallback))
        {
            name = "pc-sound0";
        }
    }
    if (name.empty())
    {
        return;
    }
    status = ok::audio::attach_module_playback(name);
    if (status)
    {
        report("OK_AUDIO device=");
        report(name);
        report(" attached=pass\n");
        return;
    }
    report("OK_AUDIO unavailable\n");
    auto device =
        ok::native_module_loader().acquire_device(ok::ModuleDeviceClass::audio, name, ok::audio::playback_interface);
    if (device)
    {
        unused_playback = static_cast<ok::audio::PlaybackDevice*>(device.value().object);
    }
    else
    {
        playback_stop = device.status();
    }
}

void stop_unused_playback()
{
    if (unused_playback)
    {
        playback_stop = unused_playback->reset();
        if (playback_stop.code() == ok::StatusCode::busy)
        {
            playback_stop = unused_playback->reset(); // the interrupt's retirement was deferred
        }
    }
}

ok::Status unused_playback_status()
{
    return playback_stop;
}

ok::Status preload_driver_modules()
{
#if defined(OS_WIRED_NICS)
    drivers::pci::Function pci;
    if (auto card = drivers::wired::select(pci, OS_WIRED_NICS))
    {
        network = drivers::wired::names(card->family);
    }
#endif
    for (auto module : {drivers::block_module, drivers::entropy_module, network.module})
    {
        auto status = load_driver_module(module);
#if defined(OS_WIRED_NICS)
        if (module == network.module && module != drivers::ethernet_module)
        {
            if (!status && status.code() == ok::StatusCode::unsupported && !ok::native_module_loader().info(module))
            {
                report_load(module, status);
                network = fallback;
                module = network.module;
                status = load_driver_module(module);
            }
            else if (!status)
            {
                report("OK_DRIVER_MODULE name=");
                report(module);
                report(" state=failed\n");
                return status;
            }
        }
#endif
#if defined(OK_ENABLE_TEST_POINTS)
        if (status
            && (module == drivers::entropy_module || (module == network.module && module != drivers::ethernet_module)))
        {
            status = cycle_module(module);
            if (!status)
            {
                report("OK_DRIVER_MODULE name=");
                report(module);
                report(" cycle=fail\n");
                return status;
            }
            if (module == network.module)
            {
                report("OK_WIRED unload=pass reload=pass\n");
            }
        }
#endif
        report_load(module, status);
        if (!status && !absent(status))
        {
            return status;
        }
        // The disk root can hide the archive before entropy is requested.
        if (!status)
        {
            if (module == drivers::entropy_module)
            {
                entropy_slot.remember_absence(status);
            }
            else if (module == network.module)
            {
                ethernet_slot.remember_absence(status);
            }
            else
            {
                block_slot.remember_absence(status);
            }
        }
    }
    for (ok::usize i = 0; i < storage_modules.size(); ++i)
    {
        const auto module = storage_modules[i];
        const auto status = load_driver_module(module);
        report_load(module, status);
        if (!status)
        {
            storage_slots[i].remember_absence(status);
            if (!absent(status))
            {
                return status;
            }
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
    const auto hda = load_driver_module("intel-hda");
    report_load("intel-hda", hda);
    attach_playback(hda.ok());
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
    // An absent or failed optional driver leaves the others available.
    for (const auto module :
         {drivers::gpu_module,
          drivers::ramfb_module,
          drivers::input_module,
          drivers::ps2_module,
          drivers::usb::host_module,
          drivers::usb::hid_module})
    {
        const auto status = load_driver_module(module);
        remember_host_probe(module, status);
        report_load(module, status);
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
            if (!status)
            {
                return ok::Status::success();
            }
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
    if (disks.root)
    {
        return block_driver() ? ok::Result<drivers::BlockDriver*>(&block_devices) : ok::Status::fault();
    }
    DiskCatalog catalog{};
    auto virtio = acquire(
        block_slot,
        drivers::block_module,
        ok::ModuleDeviceClass::block,
        drivers::block_device,
        drivers::block_interface
    );
    if (virtio)
    {
        if (auto status = catalog.append({&virtio.value()->device(), "vda", "virtio", 512}); !status)
        {
            return status;
        }
#ifdef OS_SETUP_TARGET
        auto peer = virtio.value()->installation_peer();
        if (peer)
        {
            second_virtio = peer.value();
            if (auto status = catalog.append({second_virtio, "vdb", "virtio", 512}); !status)
            {
                return status;
            }
        }
        else if (peer.status().code() != ok::StatusCode::not_found)
        {
            return peer.status();
        }
#endif
    }
    else if (block_slot.loaded || !absent(virtio.status()))
    {
        return virtio.status();
    }
    for (ok::usize i = 0; i < storage_modules.size(); ++i)
    {
        const auto module = storage_modules[i];
        auto owner = acquire(storage_slots[i], module, ok::ModuleDeviceClass::block, module, drivers::disks_interface);
        if (!owner)
        {
            if (storage_slots[i].loaded || !absent(owner.status()))
            {
                return owner.status();
            }
            continue;
        }
        if (auto status = owner.value()->activate(ok::smp::online_mask()); !status)
        {
            return status;
        }
        for (auto disk : owner.value()->disks())
        {
            if (auto status = catalog.append(disk); !status)
            {
                return status;
            }
        }
    }
    append_usb_disks(catalog);
    if (!catalog.count)
    {
        return ok::Status::not_found("no supported disk");
    }
    catalog.root = catalog.entries[0].device;
    disks = catalog;
    return static_cast<drivers::BlockDriver*>(&block_devices);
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
        network.module,
        ok::ModuleDeviceClass::network,
        network.device,
        drivers::ethernet_interface
    );
}

ok::Status shutdown_driver_inventory()
{
    auto& loader = ok::native_module_loader();
    if (auto status = block_slot.check(drivers::block_module, loader.info(drivers::block_module), true); !status)
    {
        return status;
    }
    for (ok::usize i = 0; i < storage_modules.size(); ++i)
    {
        const auto name = storage_modules[i];
        if (auto status = storage_slots[i].check(name, loader.info(name), true); !status)
        {
            return status;
        }
    }
    if (!block_driver())
    {
        return ok::Status::unsupported("missing boot disk owner");
    }
    if (auto status = entropy_slot.check(drivers::entropy_module, loader.info(drivers::entropy_module), true); !status)
    {
        return status;
    }
    if (auto status = ethernet_slot.check(network.module, loader.info(network.module), true); !status)
    {
        return status;
    }
    if (auto status = check_usb_host(loader.info(drivers::usb::host_module)); !status)
    {
        return status;
    }
    return usb_host_slot.loaded
               ? usb_hid_slot.check(drivers::usb::hid_module, loader.info(drivers::usb::hid_module), true)
               : ok::Status{};
}

drivers::BlockDriver* block_driver()
{
    if (!disks.root || disks.selected >= disks.count || (block_slot.loaded && !block_slot.retained()))
    {
        return nullptr;
    }
    const auto& selected = disks.entries[disks.selected];
    bool found = block_slot.retained() && &block_slot.driver->device() == selected.device;
#ifdef OS_SETUP_TARGET
    found |= block_slot.retained() && second_virtio && second_virtio == selected.device;
#endif
    for (auto& slot : storage_slots)
    {
        if (slot.loaded && !slot.retained())
        {
            return nullptr;
        }
        if (slot.retained())
        {
            for (const auto& item : slot.driver->disks())
            {
                found |= item.device == selected.device && item.name == selected.name;
            }
        }
    }
    for (const auto& disk : usb_disks)
    {
        found |= &disk == selected.device && disk.driver;
    }
    return found ? &block_devices : nullptr;
}

drivers::EntropyDriver* entropy_driver()
{
    return entropy_slot.retained() ? entropy_slot.driver : nullptr;
}

drivers::EthernetDriver* ethernet_driver()
{
    return ethernet_slot.retained() ? ethernet_slot.driver : nullptr;
}

} // namespace os::boot
