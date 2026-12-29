// The boot slot and the loader's public snapshot, with no module operations.
#include "modules/boot/driver_modules.cpp"

#include <cassert>

namespace
{
struct Output final : ok::audio::PlaybackDevice
{
    std::array<ok::Status, 2> answers{};
    unsigned resets{};

    ok::audio::Format capabilities() const override
    {
        return {};
    }

    ok::Status configure(ok::audio::Format) override
    {
        return {};
    }

    ok::Status submit(ok::audio::Token, std::span<const std::byte>) override
    {
        return {};
    }

    ok::Status start() override
    {
        return {};
    }

    ok::Result<ok::u32> reap(std::span<ok::audio::Completion>) override
    {
        return 0U;
    }

    ok::audio::Position position() const override
    {
        return {};
    }

    ok::Status stop(bool) override
    {
        return {};
    }

    ok::Status reset() override
    {
        return answers[resets++];
    }
};

// Nobody plays on it, and the shutdown verdict still knows whether it stopped.
void unused_output()
{
    using namespace os::boot;
    stop_unused_playback();
    assert(unused_playback_status());
    Output output;
    unused_playback = &output;
    output.answers = {ok::Status::busy(), ok::Status{}};
    stop_unused_playback();
    assert(output.resets == 2 && unused_playback_status());
    output.resets = 0;
    output.answers = {ok::Status::io_error(), ok::Status{}};
    stop_unused_playback();
    assert(output.resets == 1 && unused_playback_status().code() == ok::StatusCode::io_error);
    unused_playback = nullptr;
    playback_stop = {};
}

// The seat's poll holds the host gate for the first `busy` requests.
struct UsbPublication final
    : os::drivers::BlockDriver
    , ok::driver::BlockDevice
{
    ok::u32 sector{512};
    unsigned busy{}, requests{}, stops{};

    ok::Status gate()
    {
        ++requests;
        if (!busy)
        {
            return {};
        }
        --busy;
        return ok::Status::busy();
    }

    ok::driver::BlockDevice& device() override
    {
        return *this;
    }

    ok::driver::BlockGeometry geometry() const override
    {
        return {64, sector, true};
    }

    ok::Status read_blocks(ok::u64, std::span<std::byte>) override
    {
        return gate();
    }

    ok::Status write_blocks(ok::u64, std::span<const std::byte>) override
    {
        return gate();
    }

    ok::Status flush() override
    {
        return gate();
    }

    ok::Status shutdown_capability() const override
    {
        return {};
    }

    ok::Status preflight_shutdown() const override
    {
        return {};
    }

    ok::Status stop_shutdown() override
    {
        ++stops;
        return gate();
    }
};

UsbPublication usb_media[2];
ok::u64 clock_now{1};
unsigned released{};

void usb_catalog()
{
    using namespace os::boot;
    usb_media[1].sector = 4096;
    DiskCatalog catalog{};
    static_assert(catalog.entries.size() >= 2 + 2 * 16 + 4);
    append_usb_disks(catalog);
    // The filesystems count 512-byte sectors, so the other disk is given back.
    assert(catalog.count == 1 && released == 1 && catalog.entries[0].name == "usb0");
    assert(catalog.entries[0].source == "usb" && catalog.entries[0].removable);
    auto& disk = *catalog.entries[0].device;
    usb_media[0].busy = 3;
    assert(disk.flush() && usb_media[0].requests == 4);
    usb_media[0].busy = ~0U;
    assert(!disk.flush());
    usb_media[0].busy = 0;
    disks = catalog;
    disks.entries[1] = {&usb_media[1], "vda", "virtio", 512};
    disks.count = 2;
    disks.root = &disk;
    assert(block_driver() && block_driver()->stop_shutdown() && usb_media[0].stops == 1);
    // A data disk's last flush is no part of the root's seal.
    disks.selected = 1;
    assert(block_devices.stop_shutdown() && usb_media[0].stops == 1);
    disks = {};
    usb_disks = {};
}
} // namespace

namespace ok
{
Result<u64> arch::monotonic_nanoseconds()
{
    return clock_now += 1'000'000;
}

NativeModuleLoader& native_module_loader()
{
    static NativeModuleLoader loader;
    return loader;
}

Result<ModuleDeviceRef> NativeModuleLoader::acquire_device(
    ModuleDeviceClass device_class,
    std::string_view name,
    std::string_view interface
)
{
    assert(device_class == ModuleDeviceClass::block && interface == os::drivers::block_interface);
    for (u32 i = 0; i < 2; ++i)
    {
        if (name == os::boot::usb_publications[2 * i])
        {
            return ModuleDeviceRef{i, 1, static_cast<os::drivers::BlockDriver*>(&usb_media[i])};
        }
    }
    return Status::not_found();
}

Status NativeModuleLoader::release_device(ModuleDeviceRef& reference)
{
    ++released;
    reference = {};
    return {};
}
} // namespace ok

int main()
{
    using namespace ok;
    using namespace os::boot;
    unused_output();
    usb_catalog();
    DriverSlot<int> slot;
    constexpr auto name = "virtio-rng";
    const Result<NativeModuleInfo> missing = Status::not_found();
    assert(!check_usb_host(missing));
    remember_host_probe("xhci", Status::io_error());
    remember_host_probe("xhci", Status::not_found());
    assert(!check_usb_host(missing) && usb_host_slot.status.code() == StatusCode::io_error);
    usb_host_slot = {};
    remember_host_probe("xhci", Status::not_found());
    assert(check_usb_host(missing));
    assert(!slot.check(name, missing, true));
    slot.attempted = true;
    slot.status = Status::not_found();
    assert(slot.check(name, missing, true) && !slot.check(name, missing, false));
    slot.status = Status::fault();
    assert(!slot.check(name, missing, true));
    slot.loaded = true;
    slot.status = Status::not_found();
    int object{}, other{};
    NativeModuleInfo info;
    assert(info.name.assign(name));
    info.state = NativeModuleState::live;
    info.base = reinterpret_cast<uptr>(&object);
    info.bytes = sizeof(object);
    info.devices = info.references = 1;
    assert(!slot.check(name, info, true) && !slot.check(name, missing, true));
    slot.status = {};
    slot.driver = &object;
    assert(!slot.check(name, info, true));
    slot.reference = {1, 1, &object};
    assert(slot.check(name, info, true));
    slot.reference.object = &other;
    assert(!slot.check(name, info, true));
    slot.driver = &other;
    assert(!slot.check(name, info, true));
    slot.driver = &object;
    slot.reference.object = slot.driver;
    info.references = 0;
    assert(!slot.check(name, info, true));
    info.references = 1;
    info.state = NativeModuleState::defunct;
    assert(!slot.check(name, info, true));
}
